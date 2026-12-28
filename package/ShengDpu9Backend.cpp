// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DPU 9.0 Display Backend for Xiaomi Pad 6S Pro (sheng, NT36532E 3048x2032).
//
// Registers with GopFramebuffer's NativeDpuBackend.h interface and uses the shared
// SM8550 DPU 9.0 kit (Sm8550Dpu9Catalog/Planes/Color/Sync.h) to provide:
//   - 2-LM / 2-pipe (3048x2032, 1524 px/LM, DSC 1.1 762x16, splash 0xb8000000)
//   - Multi-layer SSPP allocation (VIG0..3 + DMA0..5) and SmartDMA v2.5 Multi-Rect
//   - QSEED4 v3.2 scaling, NV12/P010 CSC10, 10-bit l10r, FP16 RGhA
//   - UBWC 4.0 (MDSS+0x58 readback + FDT highest_bank_bit) and per-pipe error counters
//   - Same-layout FetchLayout fast-flip (address + CTL_FLUSH only)
//   - DSPP PCC/GC/IGC/Dither helpers and GPU<->DPU scanout sync (RecoveryDrain,
//     ProofCache, ScanoutWaitCoordinator, DeferredFenceQuery)
//   - VFP-scheduled DSI DCS (DSI_DMA_SCHEDULE_CTRL @ DSI + 0x100)
//
// All MMIO mappings align down to PAGE_SIZE so this driver works identically on
// 16 KiB CPU + 4 KiB GPU hybrid kernels and 4 KiB CPU kernels.

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "NativeDpuBackend.h"
#include "dpu/Sm8550Dpu9Catalog.h"
#include "dpu/Sm8550Dpu9Planes.h"
#include "dpu/Sm8550Dpu9Color.h"
#include "dpu/Sm8550Dpu9Sync.h"

extern "C" bool sheng_dp_dpu_is_active(void) __attribute__((weak_import));

#ifndef SHENG_DPU9_HOST_TEST
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>

extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern "C" bool sheng_display_standby_wait_awake(void) __attribute__((weak_import));
extern "C" uint32_t native_ufs_dpu_writeback(IOBufferMemoryDescriptor *memory) __attribute__((weak_import));
extern "C" uint32_t native_ufs_dpu_live(unsigned reg) __attribute__((weak_import));
#endif

namespace {

constexpr uint32_t kShengPanelWidth  = 3048u;
constexpr uint32_t kShengPanelHeight = 2032u;
constexpr uint8_t  kShengPanelMixers = 2u;
constexpr uint32_t kShengDscSliceW   = 762u;
constexpr uint32_t kShengDscSliceH   = 16u;
constexpr uint64_t kShengSplashBase  = 0xb8000000ull;
constexpr uint32_t kShengDefaultHz   = 120u;
constexpr uint32_t kDsiDmaSchedCtrl  = 0x0100u;

// NT36532E video-mode vertical timing constants (vertical sync + back porch).
constexpr uint32_t kNt36532eVpw = 2u;
constexpr uint32_t kNt36532eVbp = 14u;

// SM8550 DPU 9.0 / MDSS UBWC 4.0 register offsets & bitfields (aligned with
// ianchb/sm8550-mainline: drivers/gpu/drm/msm/registers/display/mdss.xml,
// drivers/gpu/drm/msm/msm_mdss.c, include/linux/soc/qcom/ubwc.h,
// drivers/soc/qcom/ubwc_config.c, drivers/gpu/drm/msm/disp/dpu1/dpu_hw_sspp.c).
constexpr uint32_t kMdssUbwcDecHwVer     = 0x0058u;
constexpr uint32_t kMdssUbwcStaticReg    = 0x0144u;
constexpr uint32_t kMdssUbwcCtrl2Reg     = 0x0150u;
constexpr uint32_t kMdssUbwcPredModeReg  = 0x0154u;
constexpr uint32_t kSsppSwPixExtC0Lr     = 0x0100u;
constexpr uint32_t kSsppSwPixExtC0Tb     = 0x0104u;
constexpr uint32_t kSsppSwPixExtC0Req    = 0x0108u;
constexpr uint32_t kSsppSwPixExtC1Lr     = 0x0110u;
constexpr uint32_t kSsppSwPixExtC1Tb     = 0x0114u;
constexpr uint32_t kSsppSwPixExtC1Req    = 0x0118u;
constexpr uint32_t kSsppSwPixExtC3Lr     = 0x0120u;
constexpr uint32_t kSsppSwPixExtC3Tb     = 0x0124u;
constexpr uint32_t kSsppSwPixExtC3Req    = 0x0128u;
constexpr uint32_t kDpuFetchCfgReset     = 0x00000087u;
constexpr uint32_t kMdpOpBwcEn           = 1u << 0;
constexpr uint32_t kMdpOpPeOverride      = 1u << 31;
constexpr uint32_t kUbwcFetchMode        = 2u << 30;
constexpr uint32_t kUbwcBgraUnpackWzyx   = 0x03010002u;
constexpr uint32_t kUbwcStaticCtrlRgb40  = 1u << 30;
constexpr uint32_t kUbwcErrClearBit      = 1u << 31;

// Mainline msm_mdss_6x_setup_ubwc() encoding for MDSS_UBWC_STATIC (0x144).
constexpr uint32_t encodeMainlineMdssUbwcStatic(uint32_t swizzle, uint32_t hbb,
                                                bool bankSpread, bool macrotile) {
    const uint32_t hbbEnc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return (swizzle & 0x7u) |
           (bankSpread ? (1u << 3) : 0u) |
           ((hbbEnc & 0x7u) << 4) |
           (macrotile ? (1u << 12) : 0u);
}

// Mainline qcom_ubwc_version_tag() encoding for MDSS_UBWC_CTRL_2 (0x150).
// SM8550 uses UBWC 4.0 encoding (ubwc_config.c: ubwc_4_0_hbb16 -> tag 2),
// even though MDSS_UBWC_DEC_HW_VERSION reports a 4.3-capable decoder (0x40030001).
constexpr uint32_t mainlineUbwcCtrl2Tag(uint32_t decHwVer) {
    (void)decHwVer;
    return 2u; // UBWC 4.0
}

// Mainline dpu_hw_sspp.c SSPP_FETCH_CONFIG (0x48) encoding for UBWC fetch.
constexpr uint32_t encodeMainlineFetchConfig(uint32_t hbb) {
    const uint32_t hbbEnc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return kDpuFetchCfgReset | (hbbEnc << 18);
}

extern "C" void syncUbwcDiag(void);
constexpr uint32_t kSsppRec1SrcSize   = 0x0160u;
constexpr uint32_t kSsppRec1OutSize   = 0x0164u;
constexpr uint32_t kSsppRec1SrcXy     = 0x0168u;
constexpr uint32_t kSsppRec1OutXy     = 0x016cu;
constexpr uint32_t kSsppMultirectOp   = 0x0158u;
constexpr uint32_t kSsppMultirectOpV9 = 0x0170u; // mainline dpu_hw_sspp.c SSPP_MULTIRECT_OPMODE

// CTL flush bits for Layer Mixers 0..1.
// Note: BIT(31) in CTL_FLUSH is the CTL_INTF_FLUSH summary bit in DPU 9.0
// (dpu_hw_ctl.c); it only clears once CTL_INTF_FLUSH is also written and cleared.
// Setting it without programming CTL_INTF_FLUSH keeps CTL_FLUSH & pendingFlushMask
// permanently non-zero, forcing every direct flip into the 50 ms latch timeout (20 FPS).
constexpr uint32_t kCtlFlushLm0       = 1u << 6;
constexpr uint32_t kCtlFlushLm1       = 1u << 7;

// SM8550 DPU 9.0 Offline Writeback (WB_2) register offsets relative to MDP_BASE (0x0ae01000).
// Verified against mainline Linux drivers/gpu/drm/msm/disp/dpu1/{catalog/dpu_9_0_sm8550.h,
// dpu_hw_wb.c,dpu_hw_ctl.c,dpu_hw_merge3d.c,dpu_hw_interrupts.c,dpu_hw_vbif.c} and Sm8550Dpu9Catalog.h.
// Uses strictly disjoint idle blocks: DMA_2(0x28000)+DMA_3(0x2a000) -> LM_2(0x46000)+LM_3(0x47000)
// -> PP_2(0x6b000)+PP_3(0x6c000) -> MERGE_3D_1(0x4f000) -> WB_2(0x65000) driven by CTL_2(0x17000).
constexpr uint32_t kMdpIntr2Status      = 0x000cu;
constexpr uint32_t kMdpIntrStatus       = 0x0014u;
constexpr uint32_t kMdpIntrClear        = 0x0018u;
constexpr uint32_t kMdpIntrWb2DoneBit   = 1u << 4; // MDP_SSPP_TOP0_INTR bit 4 (WB_2_DONE; never enable GIC bit!)

constexpr uint32_t kWb2Base             = 0x65000u;
constexpr uint32_t kWbDstFormat         = 0x0000u;
constexpr uint32_t kWbDstOpMode         = 0x0004u;
constexpr uint32_t kWbDstPackPattern    = 0x0008u;
constexpr uint32_t kWbDst0Addr          = 0x000cu;
constexpr uint32_t kWbDst1Addr          = 0x0010u;
constexpr uint32_t kWbDst2Addr          = 0x0014u;
constexpr uint32_t kWbDst3Addr          = 0x0018u;
constexpr uint32_t kWbDstYstride0       = 0x001cu;
constexpr uint32_t kWbDstYstride1       = 0x0020u;
constexpr uint32_t kWbDstWriteConfig    = 0x0048u;
constexpr uint32_t kWbOutSize           = 0x0074u;
constexpr uint32_t kWbAlphaXValue       = 0x0078u;
constexpr uint32_t kWbDangerLut         = 0x0084u;
constexpr uint32_t kWbSafeLut           = 0x0088u;
constexpr uint32_t kWbQosCtrl           = 0x0090u;
constexpr uint32_t kWbCreqLut0          = 0x0098u;
constexpr uint32_t kWbCreqLut1          = 0x009cu;
constexpr uint32_t kWbUbwcStaticCtrl    = 0x0144u;
constexpr uint32_t kWbMux               = 0x0150u;
constexpr uint32_t kWbCropCtrl          = 0x0154u;
constexpr uint32_t kWbCropOffset        = 0x0158u;
constexpr uint32_t kWbClkCtrl           = 0x0178u;
constexpr uint32_t kWbDstAddrSwStatus   = 0x02b0u;
constexpr uint32_t kWbCdpCntl           = 0x02b4u;
constexpr uint32_t kWbOutImageSize      = 0x02c0u;
constexpr uint32_t kWbOutXy             = 0x02c4u;

constexpr uint32_t kPp2Base             = 0x6b000u;
constexpr uint32_t kPp3Base             = 0x6c000u;
constexpr uint32_t kPpTearCheckEn       = 0x0000u;
constexpr uint32_t kPpDscMode           = 0x00a0u;
constexpr uint32_t kPpDitherEn          = 0x00e0u;
constexpr uint32_t kLmBlend0Op          = 0x0020u;
constexpr uint32_t kLmBlend0ConstAlpha  = 0x0024u;
constexpr uint32_t kMerge3d1Base        = 0x4f000u;
constexpr uint32_t kMerge3dMux          = 0x0000u;
constexpr uint32_t kMerge3dMode         = 0x0004u;

// Exact SM8550 DPU 9.0 CTL_LAYER* offsets (mainline drivers/gpu/drm/msm/disp/dpu1/dpu_hw_ctl.c).
// Sm8550Dpu9Catalog.h uses 0-indexed names (kCtlLayerExt0=0x40, Ext1=0x70, Ext2=0xa0, Ext3=0xb0),
// whereas Linux CTL_LAYER_EXT2 (DMA_2/DMA_3) is 0x70 and CTL_LAYER_EXT3 (VIG0..3 REC1) is 0xa0.
constexpr uint32_t kCtlLayerExtReg      = 0x0040u; // CTL_LAYER_EXT(lm)  = 0x40 + lm*4
constexpr uint32_t kCtlLayerExt2Reg     = 0x0070u; // CTL_LAYER_EXT2(lm) = 0x70 + lm*4 (DMA_2 [3:0], DMA_3 [7:4])
constexpr uint32_t kCtlLayerExt3Reg     = 0x00a0u; // CTL_LAYER_EXT3(lm) = 0xA0 + lm*4 (VIG_0..3 REC1)
constexpr uint32_t kCtlLayerExt4Reg     = 0x00b8u; // CTL_LAYER_EXT4(lm) = 0xB8 + lm*4 (DMA_4 [3:0], DMA_5 [7:4])
constexpr uint32_t ctlLayerReg(uint32_t lmIdx) {
    return (lmIdx == 5u) ? 0x0024u : (lmIdx * 4u);
}
static_assert(ctlLayerReg(0u) == 0x0000u && ctlLayerReg(2u) == 0x0008u &&
              ctlLayerReg(3u) == 0x000cu && ctlLayerReg(5u) == 0x0024u,
              "SM8550 DPU 9.0 CTL_LAYER(lm) offsets");

constexpr uint32_t kCtlTop              = 0x0014u;
constexpr uint32_t kCtlStart            = 0x001cu;
constexpr uint32_t kCtlSwReset          = 0x0030u;
constexpr uint32_t kCtlMerge3dActive    = 0x00e4u;
constexpr uint32_t kCtlDscActive        = 0x00e8u;
constexpr uint32_t kCtlWbActive         = 0x00ecu;
constexpr uint32_t kCtlCwbActive        = 0x00f0u;
constexpr uint32_t kCtlIntfActive       = 0x00f4u;
constexpr uint32_t kCtlCdmActive        = 0x00f8u;
constexpr uint32_t kCtlMerge3dFlush     = 0x0100u;
constexpr uint32_t kCtlWbFlush          = 0x0108u;
constexpr uint32_t kCtlIntfMaster       = 0x0134u;

constexpr uint32_t kCtlFlushLm2         = 1u << 8;
constexpr uint32_t kCtlFlushLm3         = 1u << 9;
constexpr uint32_t kCtlFlushWb          = 1u << 16; // WB_IDX = 16 (dpu_hw_ctl.c)
constexpr uint32_t kCtlFlushCtl         = 1u << 17; // CTL_FLUSH_MASK_CTL = BIT(17)
constexpr uint32_t kCtlFlushMerge3d     = 1u << 23; // MERGE_3D_IDX = 23
constexpr uint32_t kCtlFlushDma2        = 1u << 24; // Sm8550Dpu9Planes ctlFlushBit(pipe 6)
constexpr uint32_t kCtlFlushDma3        = 1u << 25; // Sm8550Dpu9Planes ctlFlushBit(pipe 7)

// SM8550 MDSS VBIF_RT (sm8550.dtsi reg 0x0aeb0000 len 0x3000; wb_2 xin_id = 6, sm8550_vbif).
constexpr uint64_t kVbifPhysBase        = 0x0aeb0000ull;
constexpr uint64_t kVbifRegionSize      = 0x00001000ull; // 64 KiB aligned; covers +0x000..+0x5ff
constexpr uint32_t kVbifWriteGatherEn   = 0x00acu;
constexpr uint32_t kVbifOutAxiMemtype0  = 0x0160u;
constexpr uint32_t kVbifQosRpRemap000   = 0x0550u;
constexpr uint32_t kVbifQosLvlRemap000  = 0x0590u; // qos_rp_remap_size = 0x40
constexpr uint32_t kWb2XinId            = 6u;
constexpr uint32_t kWbMaxConsecTimeouts = 3u;

enum WbDiagErr : int32_t {
    kWbErrOk       =  0,
    kWbErrNotReady = -1,
    kWbErrBadArgs  = -2,
    kWbErrPanelOff = -3,
    kWbErrPipeBusy = -4,
    kWbErrBufAlloc = -5,
    kWbErrSmmuMap  = -6,
    kWbErrTimeout  = -7,
};

// Linear BGRA8888 (Apple BGRX/BGRA = DRM XRGB8888, opaque alpha 0xFF):
// tight(1<<17) | DST_ALPHA_X(1<<14) | 4-comp(3<<12) | 4-bpp(3<<9) | DSTC3_EN(1<<8) | 8888(0xff)
constexpr uint32_t kWbFmtBgrx8888       = 0x000277ffu;
constexpr uint32_t kWbPackBgrx8888      = 0x03020001u; // [B, G, R, A] in memory
constexpr uint32_t kWbMaxSlotBytes      = 64u << 20;   // NativeUfs SMMU slot 12 capacity (64 MiB)

// MMIO abstraction (real IODeviceMemory in kernel, mock register bank in host tests).
struct MmioOps {
    void *cookie;
    uint32_t (*rdMdss)(void *cookie, uint32_t off);
    void     (*wrMdss)(void *cookie, uint32_t off, uint32_t val);
    uint32_t (*rdMdp)(void *cookie, uint32_t off);
    void     (*wrMdp)(void *cookie, uint32_t off, uint32_t val);
    uint32_t (*rdDsi)(void *cookie, unsigned dsiIdx, uint32_t off);
    void     (*wrDsi)(void *cookie, unsigned dsiIdx, uint32_t off, uint32_t val);
    uint64_t (*nowAbs)(void *cookie);
    uint32_t (*fdtHbb)(void *cookie);
    void     (*barrier)(void *cookie);
    uint32_t (*rdVbif)(void *cookie, uint32_t off) = nullptr;
    void     (*wrVbif)(void *cookie, uint32_t off, uint32_t val) = nullptr;
};

#ifndef SHENG_DPU9_HOST_TEST
struct MmioRegion {
    OSSharedPtr<IOMemoryMap> map;
    volatile uint8_t *va = nullptr;

    bool mapPhys(uint64_t phys, uint64_t bytes) {
        const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
        const uint64_t offset = phys & pageMask;
        const uint64_t span = (bytes + offset + pageMask) & ~pageMask;
        IODeviceMemory *mem = IODeviceMemory::withRange(phys - offset, span);
        if (!mem) return false;
        map = OSSharedPtr<IOMemoryMap>(mem->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
        mem->release();
        va = map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress() + offset) : nullptr;
        return va != nullptr;
    }

    void unmap() {
        map.reset();
        va = nullptr;
    }

    uint32_t rd32(uint32_t off) const {
        return va ? *reinterpret_cast<const volatile uint32_t *>(va + off) : 0u;
    }

    void wr32(uint32_t off, uint32_t val) const {
        if (va) *reinterpret_cast<volatile uint32_t *>(va + off) = val;
    }
};

struct KernelMmio {
    MmioRegion mdss;
    MmioRegion mdp;
    MmioRegion dsi[2];
    MmioRegion vbif;

    bool mapAll() {
        const bool ok = mdss.mapPhys(sm8550_dpu9::kMdssPhysBase, sm8550_dpu9::kMdssRegionSize) &&
                        mdp.mapPhys(sm8550_dpu9::kMdpPhysBase, sm8550_dpu9::kMdpRegionSize) &&
                        dsi[0].mapPhys(sm8550_dpu9::kDsi0PhysBase, 0x1000u) &&
                        dsi[1].mapPhys(sm8550_dpu9::kDsi1PhysBase, 0x1000u);
        if (ok) (void)vbif.mapPhys(kVbifPhysBase, kVbifRegionSize);
        return ok;
    }

    void unmapAll() {
        vbif.unmap();
        dsi[1].unmap();
        dsi[0].unmap();
        mdp.unmap();
        mdss.unmap();
    }
};

KernelMmio gKernelMmio;

uint32_t kRdMdss(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->mdss.rd32(off); }
void     kWrMdss(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->mdss.wr32(off, v); }
uint32_t kRdMdp(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->mdp.rd32(off); }
void     kWrMdp(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->mdp.wr32(off, v); }
uint32_t kRdDsi(void *c, unsigned i, uint32_t off) { return i < 2u ? static_cast<KernelMmio *>(c)->dsi[i].rd32(off) : 0u; }
void     kWrDsi(void *c, unsigned i, uint32_t off, uint32_t v) { if (i < 2u) static_cast<KernelMmio *>(c)->dsi[i].wr32(off, v); }
uint32_t kRdVbif(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->vbif.rd32(off); }
void     kWrVbif(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->vbif.wr32(off, v); }
uint64_t kNowAbs(void *) { return mach_absolute_time(); }
void     kBarrier(void *) { __asm__ volatile("dsb sy" ::: "memory"); }

uint32_t kFdtHbb(void *) {
    static const char *const kPaths[] = {
        "/soc@0/display-subsystem@ae00000",
        "/soc/display-subsystem@ae00000",
        "/chosen",
    };
    for (const char *path : kPaths) {
        IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
        if (!entry) continue;
        OSData *prop = OSDynamicCast(OSData, entry->getProperty("qcom,highest-bank-bit"));
        if (!prop) prop = OSDynamicCast(OSData, entry->getProperty("highest-bank-bit"));
        uint32_t hbb = 0u;
        if (prop && prop->getLength() == 4u) {
            memcpy(&hbb, prop->getBytesNoCopy(), 4u);
            // FDT cells are big-endian if raw; handle both little and big endian values in 14..16.
            if (hbb < 14u || hbb > 16u) {
                const uint32_t swapped = __builtin_bswap32(hbb);
                if (swapped >= 14u && swapped <= 16u) hbb = swapped;
            }
        }
        entry->release();
        if (hbb >= 14u && hbb <= 16u) return hbb;
    }
    return 0u;
}
#endif

struct Dpu9State {
    MmioOps io{};
    sm8550_dpu9::PanelTopology topo{kShengPanelWidth, kShengPanelHeight, kShengPanelMixers};
    sm8550_dpu9::UbwcConfig ubwc{};
    sm8550_dpu9::UbwcErrorCounters ubwcErrors{};
    sm8550_dpu9::RecoveryDrain recoveryDrain{};
    sm8550_dpu9::ProofCache proofCache{};
    sm8550_dpu9::ScanoutWaitCoordinator waitCoord{};
    sm8550_dpu9::DeferredFenceQuery deferredFence{};

    bool started = false;
    bool blanked = false;
    bool hasLayout = false;
    bool ubwcReady = false;
    uint32_t ubwcPipeMask = 0u;
    uint32_t ubwcDecVer = 0u;
    uint32_t ubwcMdss144 = 0u;
    uint32_t ubwcCtrl2 = 0u;
    uint32_t ubwcPred = 0u;
    uint32_t refreshHz = kShengDefaultHz;
    uint32_t defaultBgraFmt = 0x237ffu;
    uint32_t defaultBgraPat = 0x03020001u;
    uint32_t pendingFlushMask = 0u;
    uint64_t splashBase = kShengSplashBase;
    uint32_t dscSliceW = kShengDscSliceW;
    uint32_t dscSliceH = kShengDscSliceH;

    native_dpu::FetchLayout lastLayout{};
    sm8550_dpu9::rm::Plan lastPlan{};
    native_dpu::SurfaceKey liveKeys[native_dpu::kMaxLayers]{};
    uint32_t liveKeyCount = 0u;
    native_dpu::SurfaceKey stagedKeys[native_dpu::kMaxLayers]{};
    uint32_t stagedKeyCount = 0u;

    // Telemetry counters for diagnostics.
    uint32_t presents = 0u;
    uint32_t fastFlips = 0u;
    uint32_t fullPrograms = 0u;
    uint32_t latches = 0u;
    uint32_t ubwcFlips = 0u;
    uint32_t vfpDcsCount = 0u;
    uint32_t lastDsiSched = 0u;
    uint32_t wbCaptures = 0u;
    uint32_t wbTimeouts = 0u;
    uint32_t wbSkipped = 0u;
    uint32_t wbConsecTimeouts = 0u;
    int32_t  wbLastErr = kWbErrOk;
    uint32_t wbLastUs = 0u;
    uint32_t wbLastFlush = 0u;
    uint32_t wbLastIntr = 0u;
    uint32_t wbLastUbwcErr = 0u;
    uint32_t wbLastNonZero = 0u;
    uint32_t wbOkLogged = 0u;
    uint32_t wbFailLogged = 0u;
};

Dpu9State gDpu9;
volatile uint32_t gWbEnabled = 1u;      // default ON when UBWC active; dpu-wb-snap=0 disables
volatile uint32_t gWbAutoDisabled = 0u; // latched to 1 on any WB_2 timeout

#ifndef SHENG_DPU9_HOST_TEST
IOLock *gWbLock = nullptr;
IOBufferMemoryDescriptor *gWbBuf = nullptr;
uint64_t gWbBufBytes = 0u;
uint32_t gWbIova = 0u;

static void wbCleanInvDcache(const void *va, uint64_t bytes) {
    if (!va || !bytes) return;
    constexpr uintptr_t kLine = 64u;
    uintptr_t p = reinterpret_cast<uintptr_t>(va) & ~(kLine - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(va) + uintptr_t(bytes);
    __asm__ volatile("dsb sy" ::: "memory");
    for (; p < end; p += kLine) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void wbReleaseBufferLocked() {
    if (gWbIova && &native_ufs_dpu_writeback) {
        (void)native_ufs_dpu_writeback(nullptr);
    }
    gWbIova = 0u;
    if (gWbBuf) {
        gWbBuf->complete(kIODirectionInOut);
        gWbBuf->release();
        gWbBuf = nullptr;
    }
    gWbBufBytes = 0u;
}
#endif

static void wbProgramDmaUbwc(Dpu9State &st, uint32_t dmaBase, uint32_t sx, uint32_t outX,
                             uint32_t sliceW, uint32_t fullW, uint32_t fullH,
                             uint32_t srcIova, uint32_t pixelOffset, uint32_t pixelPitch,
                             uint32_t flagPitch) {
    const uint32_t vig0 = sm8550_dpu9::vigBase(0u);
    uint32_t dangerLut = st.io.rdMdp(st.io.cookie, vig0 + 0x060u);
    uint32_t safeLut   = st.io.rdMdp(st.io.cookie, vig0 + 0x064u);
    const uint32_t qosCtrl = st.io.rdMdp(st.io.cookie, vig0 + 0x06cu);
    const uint32_t creq0   = st.io.rdMdp(st.io.cookie, vig0 + 0x074u);
    const uint32_t creq1   = st.io.rdMdp(st.io.cookie, vig0 + 0x078u);
    const uint32_t cdpCntl = st.io.rdMdp(st.io.cookie, vig0 + 0x134u);
    const uint32_t clkCtrl = st.io.rdMdp(st.io.cookie, vig0 + 0x330u);
    if (!dangerLut) dangerLut = 0x3ffffu;
    if (!safeLut)   safeLut   = 0xfe00u;

    const uint32_t reqSize = (fullH << 16) | sliceW;
    const uint32_t bgraFmt = st.defaultBgraFmt ? (st.defaultBgraFmt & ~(3u << 30)) : 0x237ffu;

    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcSize,    reqSize);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcImgSize, (fullH << 16) | fullW);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcXy,      sx);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppOutSize,    reqSize);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppOutXy,      outX);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrc0Addr,   srcIova + pixelOffset);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrc1Addr,   0u);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrc2Addr,   srcIova);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrc3Addr,   0u);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcYstride0, pixelPitch);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcYstride1, flagPitch);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcFormat,  bgraFmt | kUbwcFetchMode);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcUnpackPat, kUbwcBgraUnpackWzyx);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppUbwcStaticCtrl, kUbwcStaticCtrlRgb40);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppFetchConfig,
                encodeMainlineFetchConfig(st.ubwc.highestBankBit));
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC0Lr,  0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC0Tb,  0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC0Req, reqSize);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC1Lr,  0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC1Tb,  0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC1Req, reqSize);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC3Lr,  0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC3Tb,  0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppSwPixExtC3Req, reqSize);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcOpMode, kMdpOpBwcEn | kMdpOpPeOverride);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
    st.io.wrMdp(st.io.cookie, dmaBase + 0x060u, dangerLut);
    st.io.wrMdp(st.io.cookie, dmaBase + 0x064u, safeLut);
    st.io.wrMdp(st.io.cookie, dmaBase + 0x06cu, qosCtrl);
    st.io.wrMdp(st.io.cookie, dmaBase + 0x074u, creq0);
    st.io.wrMdp(st.io.cookie, dmaBase + 0x078u, creq1);
    st.io.wrMdp(st.io.cookie, dmaBase + 0x0b4u, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + 0x134u, cdpCntl);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppMultirectOp,   0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppMultirectOpV9, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + 0x330u, clkCtrl);
}

static void wbResetDmaPipe(Dpu9State &st, uint32_t dmaBase) {
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrc1Addr, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrc2Addr, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrc3Addr, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcYstride1, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppUbwcStaticCtrl, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppFetchConfig, kDpuFetchCfgReset);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppSrcOpMode, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppMultirectOp, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + kSsppMultirectOpV9, 0u);
    st.io.wrMdp(st.io.cookie, dmaBase + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
}

static void wbConfigureVbifNrt(Dpu9State &st) {
    if (!st.io.rdVbif || !st.io.wrVbif) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (st.io.cookie == &gKernelMmio && !gKernelMmio.vbif.va) return;
#endif
    // Mainline dpu_vbif_init_memtypes() + dpu_encoder_phys_wb_set_{ot_limit,qos_remap}()
    // for SM8550 WB_2 (xin_id = 6, sm8550_vbif memtype=3, sdm845_nrt_pri_lvl={3..3}).
    const uint32_t xinShift = (kWb2XinId & 7u) * 4u;
    const uint32_t xinMask = 0x7u << xinShift;
    const uint32_t memtypeVal = (st.io.rdVbif(st.io.cookie, kVbifOutAxiMemtype0) & ~xinMask) | (3u << xinShift);
    st.io.wrVbif(st.io.cookie, kVbifOutAxiMemtype0, memtypeVal);

    const uint32_t gatherVal = st.io.rdVbif(st.io.cookie, kVbifWriteGatherEn) | (1u << kWb2XinId);
    st.io.wrVbif(st.io.cookie, kVbifWriteGatherEn, gatherVal);

    const uint32_t regHighBase = ((kWb2XinId & 8u) >> 3) * 4u;
    for (uint32_t lvl = 0u; lvl < 8u; ++lvl) {
        const uint32_t off = regHighBase + lvl * 8u;
        const uint32_t rp = (st.io.rdVbif(st.io.cookie, kVbifQosRpRemap000 + off) & ~xinMask) | (3u << xinShift);
        const uint32_t lv = (st.io.rdVbif(st.io.cookie, kVbifQosLvlRemap000 + off) & ~xinMask) | (3u << xinShift);
        st.io.wrVbif(st.io.cookie, kVbifQosRpRemap000 + off, rp);
        st.io.wrVbif(st.io.cookie, kVbifQosLvlRemap000 + off, lv);
    }
}

static void wbClearCtlLmStage(Dpu9State &st, uint32_t ctlBase, uint32_t lmIdx) {
    st.io.wrMdp(st.io.cookie, ctlBase + ctlLayerReg(lmIdx), 0u);
    st.io.wrMdp(st.io.cookie, ctlBase + kCtlLayerExtReg  + lmIdx * 4u, 0u);
    st.io.wrMdp(st.io.cookie, ctlBase + kCtlLayerExt2Reg + lmIdx * 4u, 0u);
    st.io.wrMdp(st.io.cookie, ctlBase + kCtlLayerExt3Reg + lmIdx * 4u, 0u);
    st.io.wrMdp(st.io.cookie, ctlBase + kCtlLayerExt4Reg + lmIdx * 4u, 0u);
}

static uint32_t wbElapsedUs(uint64_t startTicks, uint64_t endTicks) {
    if (endTicks <= startTicks) return 0u;
    const uint64_t delta = endTicks - startTicks;
#ifndef SHENG_DPU9_HOST_TEST
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(delta, &ns);
    const uint64_t us = ns / 1000ull;
    return us > 0xffffffffull ? 0xffffffffu : uint32_t(us);
#else
    return delta > 0xffffffffull ? 0xffffffffu : uint32_t(delta);
#endif
}

static bool dpu9RunWb2Hardware(Dpu9State &st, uint32_t srcIova, uint32_t dstIova,
                               uint32_t width, uint32_t height,
                               uint32_t pixelOffset, uint32_t pixelPitch, uint32_t flagPitch,
                               uint32_t dstStride, uint64_t timeoutTicks, uint64_t resetTicks) {
    if (!st.started || st.blanked || !st.ubwcReady || !st.io.rdMdp || !st.io.wrMdp || !st.io.barrier) {
        ++st.wbSkipped;
        st.wbLastErr = kWbErrNotReady;
        return false;
    }
    if (!srcIova || !dstIova || !width || !height || width > 4096u || height > 4096u ||
        dstStride < width * 4u || (dstStride & 255u) != 0u) {
        ++st.wbSkipped;
        st.wbLastErr = kWbErrBadArgs;
        return false;
    }
    if (!__atomic_load_n(&gWbEnabled, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gWbAutoDisabled, __ATOMIC_ACQUIRE)) {
        ++st.wbSkipped;
        st.wbLastErr = kWbErrNotReady;
        return false;
    }
    // Strictly verify live DSI (CTL_0) is not using DMA_2 (bit 2) or DMA_3 (bit 3).
    const uint32_t ctl0Fetch = st.io.rdMdp(st.io.cookie, sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFetchPipeActive);
    if ((ctl0Fetch & ((1u << 2) | (1u << 3))) != 0u ||
        (st.lastPlan.pipeMask & ((1u << 6) | (1u << 7))) != 0u) {
        ++st.wbSkipped;
        st.wbLastErr = kWbErrPipeBusy;
        return false;
    }

    const bool dual = (width > 2048u) && ((width & 1u) == 0u);
    const uint32_t sliceL = dual ? (width / 2u) : width;
    const uint32_t sliceR = dual ? (width - sliceL) : 0u;
    const uint32_t dma2 = sm8550_dpu9::dmaBase(2u);
    const uint32_t dma3 = sm8550_dpu9::dmaBase(3u);
    const uint32_t lm2  = sm8550_dpu9::lmBase(2u);
    const uint32_t lm3  = sm8550_dpu9::lmBase(3u);
    const uint32_t ctl2 = sm8550_dpu9::ctlBase(2u);

    // 1. Force WB_2 clock on (DPU >= 9.0, dpu_hw_wb.c) and configure VBIF_RT NRT QoS/memtype/write-gather.
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbClkCtrl, 1u);
    st.io.barrier(st.io.cookie);
    wbConfigureVbifNrt(st);

    // 2. Program DMA_2 (+ DMA_3 when dual-LM) for UBWC 4.0 fetch with DPU_MIXER_SOURCESPLIT.
    wbProgramDmaUbwc(st, dma2, 0u, 0u, sliceL, width, height,
                     srcIova, pixelOffset, pixelPitch, flagPitch);
    if (dual) {
        wbProgramDmaUbwc(st, dma3, sliceL, sliceL, sliceR, width, height,
                         srcIova, pixelOffset, pixelPitch, flagPitch);
    }

    // 3. Program LM_2 (+ LM_3 with SPLIT_LEFT_RIGHT when dual) with opaque Stage-0 replace blend.
    st.io.wrMdp(st.io.cookie, lm2 + sm8550_dpu9::kLmOpMode, 0u);
    st.io.wrMdp(st.io.cookie, lm2 + sm8550_dpu9::kLmOutSize, (height << 16) | sliceL);
    st.io.wrMdp(st.io.cookie, lm2 + sm8550_dpu9::kLmBorderColor0, 0u);
    st.io.wrMdp(st.io.cookie, lm2 + sm8550_dpu9::kLmBorderColor1, 0u);
    st.io.wrMdp(st.io.cookie, lm2 + kLmBlend0ConstAlpha, 0x00ff0000u);
    st.io.wrMdp(st.io.cookie, lm2 + kLmBlend0Op, 0x00000400u);
    if (dual) {
        st.io.wrMdp(st.io.cookie, lm3 + sm8550_dpu9::kLmOpMode, 1u << 31);
        st.io.wrMdp(st.io.cookie, lm3 + sm8550_dpu9::kLmOutSize, (height << 16) | sliceR);
        st.io.wrMdp(st.io.cookie, lm3 + sm8550_dpu9::kLmBorderColor0, 0u);
        st.io.wrMdp(st.io.cookie, lm3 + sm8550_dpu9::kLmBorderColor1, 0u);
        st.io.wrMdp(st.io.cookie, lm3 + kLmBlend0ConstAlpha, 0x00ff0000u);
        st.io.wrMdp(st.io.cookie, lm3 + kLmBlend0Op, 0x00000400u);
    } else {
        st.io.wrMdp(st.io.cookie, lm3 + sm8550_dpu9::kLmOpMode, 0u);
        st.io.wrMdp(st.io.cookie, lm3 + sm8550_dpu9::kLmOutSize, 0u);
    }

    // 4. Program PP_2/PP_3 (disable TE, DSC, dither) and MERGE_3D_1 (BLEND_3D_H_ROW_INT = 3 when dual).
    st.io.wrMdp(st.io.cookie, kPp2Base + kPpTearCheckEn, 0u);
    st.io.wrMdp(st.io.cookie, kPp2Base + kPpDscMode, 0u);
    st.io.wrMdp(st.io.cookie, kPp2Base + kPpDitherEn, 0u);
    if (dual) {
        st.io.wrMdp(st.io.cookie, kPp3Base + kPpTearCheckEn, 0u);
        st.io.wrMdp(st.io.cookie, kPp3Base + kPpDscMode, 0u);
        st.io.wrMdp(st.io.cookie, kPp3Base + kPpDitherEn, 0u);
    }
    st.io.wrMdp(st.io.cookie, kMerge3d1Base + kMerge3dMux, 0u);
    st.io.wrMdp(st.io.cookie, kMerge3d1Base + kMerge3dMode, dual ? 3u : 0u);

    // 5. Program WB_2 NRT QoS/CDP, linear BGRX8888 format, destination IOVA & PINGPONG_2 mux.
    const uint32_t wbSize = (height << 16) | width;
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDangerLut, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbSafeLut, 0xffffu);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbCreqLut0, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbCreqLut1, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbQosCtrl, 1u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbCdpCntl, 8u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbAlphaXValue, 0xffu);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDstFormat, kWbFmtBgrx8888);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDstOpMode, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDstPackPattern, kWbPackBgrx8888);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDstYstride0, dstStride);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDstYstride1, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDstWriteConfig, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDstAddrSwStatus, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbUbwcStaticCtrl, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbCropCtrl, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbCropOffset, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbOutImageSize, wbSize);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbOutXy, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbOutSize, wbSize);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDst0Addr, dstIova);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDst1Addr, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDst2Addr, 0u);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbDst3Addr, 0u);
    const uint32_t wbMuxVal = (st.io.rdMdp(st.io.cookie, kWb2Base + kWbMux) & ~0xfu) | 2u; // PINGPONG_2
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbMux, wbMuxVal);

    // 6. Program CTL_2 active masks & LM_2/LM_3 blend staging for DMA_2 (+ DMA_3).
    // Clear CTL_2's own unused mixer staging registers (LM_0, LM_1, LM_4, LM_5) before staging LM_2/LM_3.
    wbClearCtlLmStage(st, ctl2, 0u);
    wbClearCtlLmStage(st, ctl2, 1u);
    wbClearCtlLmStage(st, ctl2, 4u);
    wbClearCtlLmStage(st, ctl2, 5u);

    st.io.wrMdp(st.io.cookie, ctl2 + kCtlTop, 0xf0000000u); // CTL_DEFAULT_GROUP_ID << 28, WB line mode
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlMerge3dActive, dual ? (1u << 1) : 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlDscActive, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlWbActive, 1u << 2);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlCwbActive, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlIntfActive, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlCdmActive, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlIntfMaster, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + sm8550_dpu9::kCtlFetchPipeActive,
                dual ? ((1u << 2) | (1u << 3)) : (1u << 2));

    // Mainline dpu_hw_ctl.c: DMA_2 [3:0] and DMA_3 [7:4] stage in CTL_LAYER_EXT2 (0x70 + lm*4),
    // NOT CTL_LAYER_EXT3 (0xA0 + lm*4, which stages VIG0..3 REC1)!
    const uint32_t ext2Pair = dual ? (2u | (2u << 4)) : 2u; // DMA_2 [3:0], DMA_3 [7:4] at STAGE_0 (2)
    st.io.wrMdp(st.io.cookie, ctl2 + ctlLayerReg(2u),           1u << 24);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlLayerExtReg  + 2u * 4u, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlLayerExt2Reg + 2u * 4u, ext2Pair);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlLayerExt3Reg + 2u * 4u, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlLayerExt4Reg + 2u * 4u, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + ctlLayerReg(3u),           dual ? (1u << 24) : 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlLayerExtReg  + 3u * 4u, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlLayerExt2Reg + 3u * 4u, dual ? ext2Pair : 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlLayerExt3Reg + 3u * 4u, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlLayerExt4Reg + 3u * 4u, 0u);

    // 7. Clear stale WB_2_DONE raw status bit (never touch MDP_INTR_EN), flush CTL_2, and trigger one-shot CTL_START.
    st.io.wrMdp(st.io.cookie, kMdpIntrClear, kMdpIntrWb2DoneBit);
    const uint32_t flushMask = kCtlFlushDma2 | (dual ? kCtlFlushDma3 : 0u) |
                               kCtlFlushLm2 | (dual ? kCtlFlushLm3 : 0u) |
                               kCtlFlushWb | kCtlFlushCtl | (dual ? kCtlFlushMerge3d : 0u);
    if (dual) st.io.wrMdp(st.io.cookie, ctl2 + kCtlMerge3dFlush, 1u << 1);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlWbFlush, 1u << 2);
    st.io.wrMdp(st.io.cookie, ctl2 + sm8550_dpu9::kCtlFlush, flushMask);
    st.io.barrier(st.io.cookie);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlStart, 1u);
    st.io.barrier(st.io.cookie);

    // 8. Bounded poll (<= 50 ms in kernel) for WB_2_DONE raw status.
    bool done = false;
    const uint64_t tStart = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : 0u;
    uint64_t tEnd = tStart;
    for (;;) {
        if ((st.io.rdMdp(st.io.cookie, kMdpIntrStatus) & kMdpIntrWb2DoneBit) != 0u) {
            tEnd = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : tStart;
            st.io.wrMdp(st.io.cookie, kMdpIntrClear, kMdpIntrWb2DoneBit);
            st.io.barrier(st.io.cookie);
            done = true;
            break;
        }
        tEnd = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : (tStart + timeoutTicks + 1u);
        if (tEnd - tStart >= timeoutTicks) break;
#ifndef SHENG_DPU9_HOST_TEST
        IODelay(50);
#endif
    }
    st.wbLastUs = wbElapsedUs(tStart, tEnd);

    // Observe & clear any DMA_2/DMA_3 UBWC decode error flags from this WB_2 run.
    const uint32_t uerr2 = st.io.rdMdp(st.io.cookie, dma2 + sm8550_dpu9::kSsppUbwcErrorStatus);
    const uint32_t uerr3 = dual ? st.io.rdMdp(st.io.cookie, dma3 + sm8550_dpu9::kSsppUbwcErrorStatus) : 0u;
    st.wbLastUbwcErr = uerr2 | uerr3;

    // 9. On timeout, record live hardware state, soft-reset CTL_2 (<= 2 ms bounded poll), and auto-disable
    //    after kWbMaxConsecTimeouts consecutive failures so a persistent stall can never harm live DSI scanout.
    if (!done) {
        st.wbLastFlush = st.io.rdMdp(st.io.cookie, ctl2 + sm8550_dpu9::kCtlFlush);
        st.wbLastIntr  = st.io.rdMdp(st.io.cookie, kMdpIntrStatus);
        const uint32_t intr2 = st.io.rdMdp(st.io.cookie, kMdpIntr2Status);
        (void)intr2;
        ++st.wbTimeouts;
        ++st.wbConsecTimeouts;
        st.wbLastErr = kWbErrTimeout;
        if (st.wbConsecTimeouts >= kWbMaxConsecTimeouts) {
            __atomic_store_n(&gWbAutoDisabled, 1u, __ATOMIC_RELEASE);
        }
#ifndef SHENG_DPU9_HOST_TEST
        if (st.wbFailLogged < 4u) {
            ++st.wbFailLogged;
            const uint32_t smmuFsr = &native_ufs_dpu_live ? native_ufs_dpu_live(1u) : 0xffffffffu;
            IOLog("sheng dpu9 wb2: timeout #%u (%u us) %ux%u flush=0x%x intr=0x%x intr2=0x%x uerr=0x%x/%x fsr=0x%x autoOff=%u\n",
                  st.wbTimeouts, st.wbLastUs, width, height, st.wbLastFlush, st.wbLastIntr, intr2,
                  uerr2, uerr3, smmuFsr, __atomic_load_n(&gWbAutoDisabled, __ATOMIC_RELAXED));
        }
#endif
        st.io.wrMdp(st.io.cookie, ctl2 + kCtlSwReset, 1u);
        st.io.barrier(st.io.cookie);
        const uint64_t rStart = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : 0u;
        while ((st.io.rdMdp(st.io.cookie, ctl2 + kCtlSwReset) & 1u) != 0u) {
            const uint64_t rNow = st.io.nowAbs ? st.io.nowAbs(st.io.cookie) : (rStart + resetTicks + 1u);
            if (rNow - rStart >= resetTicks) break;
#ifndef SHENG_DPU9_HOST_TEST
            IODelay(50);
#endif
        }
    } else {
        st.wbConsecTimeouts = 0u;
        st.wbLastErr = kWbErrOk;
        ++st.wbCaptures;
    }

    // 10. Always teardown CTL_2, WB_2, MERGE_3D_1, LM_2/3, DMA_2/3 and latch idle state
    //     (mainline dpu_encoder_helper_phys_cleanup() on DPU >= 5.0: flush + CTL_START with active=0),
    //     then gate WB_2 clock off.
    const uint32_t wbUnbind = (st.io.rdMdp(st.io.cookie, kWb2Base + kWbMux) & ~0xfu) | 0xfu; // PINGPONG_NONE
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbMux, wbUnbind);
    st.io.wrMdp(st.io.cookie, kMerge3d1Base + kMerge3dMux, 0u);
    st.io.wrMdp(st.io.cookie, kMerge3d1Base + kMerge3dMode, 0u);
    st.io.wrMdp(st.io.cookie, lm2 + sm8550_dpu9::kLmOpMode, 0u);
    st.io.wrMdp(st.io.cookie, lm2 + sm8550_dpu9::kLmOutSize, 0u);
    st.io.wrMdp(st.io.cookie, lm3 + sm8550_dpu9::kLmOpMode, 0u);
    st.io.wrMdp(st.io.cookie, lm3 + sm8550_dpu9::kLmOutSize, 0u);
    wbClearCtlLmStage(st, ctl2, 2u);
    wbClearCtlLmStage(st, ctl2, 3u);
    st.io.wrMdp(st.io.cookie, ctl2 + sm8550_dpu9::kCtlFetchPipeActive, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlMerge3dActive, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlWbActive, 0u);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlMerge3dFlush, 1u << 1);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlWbFlush, 1u << 2);
    st.io.wrMdp(st.io.cookie, ctl2 + sm8550_dpu9::kCtlFlush,
                kCtlFlushDma2 | kCtlFlushDma3 | kCtlFlushLm2 | kCtlFlushLm3 |
                kCtlFlushWb | kCtlFlushCtl | kCtlFlushMerge3d);
    st.io.barrier(st.io.cookie);
    st.io.wrMdp(st.io.cookie, ctl2 + kCtlStart, 1u);
    st.io.barrier(st.io.cookie);
    wbResetDmaPipe(st, dma2);
    if (dual) wbResetDmaPipe(st, dma3);
    st.io.wrMdp(st.io.cookie, kWb2Base + kWbClkCtrl, 0u);
    st.io.barrier(st.io.cookie);
    return done;
}

static void convertLayers(const native_dpu::LayerDesc *layers, uint32_t count,
                          bool active[sm8550_dpu9::kMaxLayers],
                          sm8550_dpu9::Geometry geom[sm8550_dpu9::kMaxLayers],
                          sm8550_dpu9::Video video[sm8550_dpu9::kMaxLayers],
                          sm8550_dpu9::UbwcSurface ubwc[sm8550_dpu9::kMaxLayers],
                          sm8550_dpu9::rm::LayerCaps caps[sm8550_dpu9::kMaxLayers]) {
    const uint32_t n = count < sm8550_dpu9::kMaxLayers ? count : sm8550_dpu9::kMaxLayers;
    for (uint32_t i = 0; i < sm8550_dpu9::kMaxLayers; ++i) {
        active[i] = false;
        geom[i] = {};
        video[i] = {};
        ubwc[i] = {};
        caps[i] = {false};
    }
    for (uint32_t i = 0; i < n; ++i) {
        const auto &L = layers[i];
        active[i] = L.active;
        if (!L.active) continue;
        geom[i] = {L.geom.sx, L.geom.sy, L.geom.sw, L.geom.sh,
                   L.geom.dx, L.geom.dy, L.geom.dw, L.geom.dh};
        video[i] = {L.video.yBase, L.video.uvBase, L.video.yPitch, L.video.uvPitch,
                    L.video.bytes, L.video.matrix, L.video.tenBit, L.video.fullRange, L.video.transfer};
        ubwc[i] = {L.ubwc.active, L.ubwc.pixelOffset, L.ubwc.pixelPitch, L.ubwc.flagPitch, L.ubwc.totalBytes};
        const bool isRgbSingle = !L.video.enabled() && L.format != native_dpu::kFmtRgba16f && !L.ubwc.active;
        caps[i] = {L.mrEligible && isRgbSingle && !geom[i].scaled()};
    }
}

static bool validateAndPlan(const Dpu9State &st, const native_dpu::LayerDesc *layers, uint32_t count,
                            sm8550_dpu9::rm::Plan &plan) {
    if (!layers || !count || count > native_dpu::kMaxLayers) return false;
    bool active[sm8550_dpu9::kMaxLayers];
    sm8550_dpu9::Geometry geom[sm8550_dpu9::kMaxLayers];
    sm8550_dpu9::Video video[sm8550_dpu9::kMaxLayers];
    sm8550_dpu9::UbwcSurface ubwc[sm8550_dpu9::kMaxLayers];
    sm8550_dpu9::rm::LayerCaps caps[sm8550_dpu9::kMaxLayers];
    convertLayers(layers, count, active, geom, video, ubwc, caps);

    for (uint32_t i = 0; i < count; ++i) {
        if (!layers[i].active) continue;
        const auto &L = layers[i];
        if (!L.iova) return false;
        if (L.video.enabled()) {
            if (!sm8550_dpu9::isVideoFourcc(L.format)) return false;
            sm8550_dpu9::Qseed4Config qcfg{};
            if (!sm8550_dpu9::computeQseed4Config(L.geom.sw, L.geom.sh, L.geom.dw, L.geom.dh, true, qcfg))
                return false;
        } else {
            sm8550_dpu9::PixelFormat pf{};
            if (!sm8550_dpu9::decodePixelFormat(L.format, 0u, st.defaultBgraFmt, st.defaultBgraPat, pf))
                return false;
            if (L.ubwc.active) {
                if (!sm8550_dpu9::ubwcCovers(L.ubwc.totalBytes, L.ubwc.pixelOffset, L.ubwc.pixelPitch,
                                             L.ubwc.flagPitch, uint64_t(L.geom.sx) + L.geom.sw,
                                             uint64_t(L.geom.sy) + L.geom.sh))
                    return false;
            } else if (!L.stride || L.stride < L.geom.sw * pf.bpp) {
                return false;
            }
            if (geom[i].scaled()) {
                sm8550_dpu9::Qseed4Config qcfg{};
                if (!sm8550_dpu9::computeQseed4Config(L.geom.sw, L.geom.sh, L.geom.dw, L.geom.dh, false, qcfg))
                    return false;
            }
        }
    }
    const bool allowDma45 = !(&sheng_dp_dpu_is_active && sheng_dp_dpu_is_active());
    return sm8550_dpu9::rm::allocate(st.topo, active, geom, video, caps, allowDma45, true, plan);
}

static void programPipeAddresses(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                                 const native_dpu::LayerDesc &L) {
    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    if (L.video.enabled()) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.video.yBase);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, L.iova + L.video.uvBase);
    } else if (L.ubwc.active) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.ubwc.pixelOffset);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, L.iova);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    } else {
        const uint32_t addrReg = (a.rect == 0u) ? sm8550_dpu9::kSsppSrc0Addr : sm8550_dpu9::kSsppSrc1Addr;
        st.io.wrMdp(st.io.cookie, base + addrReg, L.iova);
    }
}

static void programPipeFull(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                            const native_dpu::LayerDesc &L) {
    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    const uint32_t sliceW = st.topo.sliceWidth();
    const uint32_t outW = uint32_t(a.ox1 - a.ox0);
    const uint32_t outH = uint32_t(a.oy1 - a.oy0);
    const uint32_t lmX = a.ox0 - uint32_t(a.slice) * sliceW;
    const uint32_t lmY = a.oy0;

    // Proportional source crop for multi-LM horizontal split.
    const uint32_t srcRelX = L.geom.dw ? uint32_t((uint64_t(a.ox0 - L.geom.dx) * L.geom.sw) / L.geom.dw) : 0u;
    const uint32_t srcW = L.geom.dw ? uint32_t((uint64_t(outW) * L.geom.sw) / L.geom.dw) : outW;
    const uint32_t srcH = L.geom.sh;
    const uint32_t srcX = L.geom.sx + srcRelX;
    const uint32_t srcY = L.geom.sy;

    if (a.rect == 0u) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcSize,    (srcH << 16) | srcW);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcImgSize,
                    ((L.geom.sy + L.geom.sh) << 16) | (L.geom.sx + L.geom.sw));
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcXy,      (srcY << 16) | srcX);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppOutSize,    (outH << 16) | outW);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppOutXy,      (lmY << 16) | lmX);

        uint32_t opMode = 0u;
        if (L.video.enabled()) {
            const sm8550_dpu9::Video v{L.video.yBase, L.video.uvBase, L.video.yPitch, L.video.uvPitch,
                                       L.video.bytes, L.video.matrix, L.video.tenBit, L.video.fullRange, L.video.transfer};
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, (v.uvPitch << 16) | v.yPitch);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, sm8550_dpu9::encodeVideoSrcFormat(v));
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, 0x03020001u);

            const auto csc = sm8550_dpu9::encodeCsc10Regs(v);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10Offset, csc.opMode);
            for (unsigned j = 0; j < 5u; ++j)
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10CoeffBase + j * 4u, csc.coeff[j]);
        } else {
            sm8550_dpu9::PixelFormat pf{};
            (void)sm8550_dpu9::decodePixelFormat(L.format, 0u, st.defaultBgraFmt, st.defaultBgraPat, pf);
            const uint32_t pBit = 1u << a.pipe;
            if (L.ubwc.active) {
                // Mainline dpu_hw_sspp.c (UBWC 4.0 RGB + WZYX unpack).
                const uint32_t reqSize = (srcH << 16) | srcW;
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.ubwc.pixelOffset);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, L.iova);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, L.ubwc.pixelPitch);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, L.ubwc.flagPitch);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, pf.srcFormat | kUbwcFetchMode);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, kUbwcBgraUnpackWzyx);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcStaticCtrl, kUbwcStaticCtrlRgb40);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFetchConfig,
                            encodeMainlineFetchConfig(st.ubwc.highestBankBit));
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Req, reqSize);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Req, reqSize);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Req, reqSize);
                opMode |= kMdpOpBwcEn | kMdpOpPeOverride;
                st.ubwcPipeMask |= pBit;
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
            } else {
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, pf.srcFormat);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, pf.unpackPattern);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, L.stride);
                if (st.ubwcPipeMask & pBit) {
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, 0u);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, 0u);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcStaticCtrl, 0u);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFetchConfig, kDpuFetchCfgReset);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
                    st.ubwcPipeMask &= ~pBit;
                }
            }
            if (pf.isFp16) {
                const auto srcTr = static_cast<sm8550_dpu9::Transfer>(L.transfer);
                const uint32_t fpOp = sm8550_dpu9::fp16OpMode(srcTr, sm8550_dpu9::Transfer::Sdr);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, fpOp);
            }
        }
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcOpMode, opMode);

        // QSEED4 v3.2 programming on VIG pipes.
        if (sm8550_dpu9::rm::isVig(a.pipe)) {
            sm8550_dpu9::Qseed4Config qcfg{};
            if (sm8550_dpu9::computeQseed4Config(srcW, srcH, outW, outH, L.video.enabled(), qcfg)) {
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4OpMode, qcfg.opMode);
                if (qcfg.enabled) {
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4Offset + 0x10u, qcfg.phaseStepX);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4Offset + 0x14u, qcfg.phaseStepY);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4Offset + 0x20u, (qcfg.preloadY << 16) | qcfg.preloadX);
                }
            }
        }
        // SmartDMA Multi-Rect mode control (write both legacy 0x158 and mainline DPU9 0x170).
        const uint32_t mrCtl = (a.mrMode == sm8550_dpu9::rm::kParallel) ? 0x1u :
                               (a.mrMode == sm8550_dpu9::rm::kTimeMx)   ? 0x3u : 0x0u;
        st.io.wrMdp(st.io.cookie, base + kSsppMultirectOp, 0u);
        st.io.wrMdp(st.io.cookie, base + kSsppMultirectOpV9, mrCtl);
    } else {
        // SmartDMA REC1 secondary rectangle.
        st.io.wrMdp(st.io.cookie, base + kSsppRec1SrcSize, (srcH << 16) | srcW);
        st.io.wrMdp(st.io.cookie, base + kSsppRec1SrcXy,   (srcY << 16) | srcX);
        st.io.wrMdp(st.io.cookie, base + kSsppRec1OutSize, (outH << 16) | outW);
        st.io.wrMdp(st.io.cookie, base + kSsppRec1OutXy,   (lmY << 16) | lmX);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, L.stride);
    }

    programPipeAddresses(st, a, L);
}

static void programCtl0Mixers(Dpu9State &st, const sm8550_dpu9::rm::Plan &plan, bool blank) {
    const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
    uint32_t fetchActive = 0u;
    uint32_t flushMask = kCtlFlushLm0 | kCtlFlushLm1;

    for (unsigned s = 0; s < st.topo.mixers; ++s) {
        uint32_t ext[5] = {};
        if (!blank) {
            for (unsigned i = 0; i < plan.count; ++i) {
                const auto &a = plan.items[i];
                if (a.slice != s) continue;
                sm8550_dpu9::rm::encodeStage(a.pipe, a.rect, a.stage, ext);
                fetchActive |= sm8550_dpu9::rm::fetchActiveBit(a.pipe);
                flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
            }
        } else {
            uint32_t c0 = 0u, c1 = 0u;
            sm8550_dpu9::packBorderColor(0xff000000u, c0, c1);
            const uint32_t lm = sm8550_dpu9::lmBase(s);
            st.io.wrMdp(st.io.cookie, lm + sm8550_dpu9::kLmBorderColor0, c0);
            st.io.wrMdp(st.io.cookie, lm + sm8550_dpu9::kLmBorderColor1, c1);
        }
        st.io.wrMdp(st.io.cookie, ctl + ctlLayerReg(s),           ext[0]);
        st.io.wrMdp(st.io.cookie, ctl + kCtlLayerExtReg  + s * 4u, ext[1]);
        st.io.wrMdp(st.io.cookie, ctl + kCtlLayerExt2Reg + s * 4u, ext[2]);
        st.io.wrMdp(st.io.cookie, ctl + kCtlLayerExt3Reg + s * 4u, ext[3]);
        st.io.wrMdp(st.io.cookie, ctl + kCtlLayerExt4Reg + s * 4u, ext[4]);
    }

    st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFetchPipeActive, fetchActive);
    st.io.barrier(st.io.cookie);
    st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFlush, flushMask);
    st.io.barrier(st.io.cookie);
    st.pendingFlushMask = flushMask;
}

static bool dpu9Start(void *ctx, uint32_t width, uint32_t height, uint32_t hz) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    if (!width) width = kShengPanelWidth;
    if (!height) height = kShengPanelHeight;
    const uint8_t mixers = (width >= 2048u && (width % 2u) == 0u) ? 2u : 1u;
    const sm8550_dpu9::PanelTopology topo{width, height, mixers};
    if (!topo.valid()) return false;

#ifndef SHENG_DPU9_HOST_TEST
    if (!st->io.rdMdp) {
        if (!gKernelMmio.mapAll()) return false;
        st->io = {&gKernelMmio, kRdMdss, kWrMdss, kRdMdp, kWrMdp, kRdDsi, kWrDsi,
                  kNowAbs, kFdtHbb, kBarrier, kRdVbif, kWrVbif};
    }
#else
    if (!st->io.rdMdp) return false;
#endif

    st->topo = topo;
    st->refreshHz = (hz == 60u || hz == 90u || hz == 120u || hz == 144u) ? hz : kShengDefaultHz;
    const uint32_t decVer = st->io.rdMdss(st->io.cookie, kMdssUbwcDecHwVer);
    const uint32_t fdtHbb = st->io.fdtHbb ? st->io.fdtHbb(st->io.cookie) : 0u;
    // Match ianchb/sm8550-mainline ubwc_config.c (sm8550 = ubwc_4_0_hbb16) and GpuPowerProbe.cpp (hbb=16).
    const uint32_t hbb = (fdtHbb >= 14u && fdtHbb <= 16u) ? fdtHbb : sm8550_dpu9::kUbwcDefaultHbb;
    st->ubwc = {sm8550_dpu9::kUbwcVersion, hbb, sm8550_dpu9::kUbwcDefaultSwizzle, 1u, 1u, sm8550_dpu9::kUbwcMinAccLength};
    st->ubwcErrors.reset();
    st->ubwcReady = false;
    st->ubwcPipeMask = 0u;
    st->ubwcDecVer = decVer;
    st->ubwcMdss144 = st->io.rdMdss(st->io.cookie, kMdssUbwcStaticReg);
    st->ubwcCtrl2 = st->io.rdMdss(st->io.cookie, kMdssUbwcCtrl2Reg);
    st->ubwcPred = st->io.rdMdss(st->io.cookie, kMdssUbwcPredModeReg);

    // Configure global MDSS UBWC 4.0 decoder registers per mainline msm_mdss_6x_setup_ubwc()
    // with readback verification and rollback on mismatch.
    if ((decVer >> 24) == 0x40u) {
        const uint32_t bootRegs[3] = {st->ubwcMdss144, st->ubwcCtrl2, st->ubwcPred};
        const uint32_t targetRegs[3] = {
            encodeMainlineMdssUbwcStatic(st->ubwc.swizzle, hbb, true, true),
            mainlineUbwcCtrl2Tag(decVer),
            1u,
        };
        const bool alreadyOk = (bootRegs[0] == targetRegs[0] &&
                                bootRegs[1] == targetRegs[1] &&
                                bootRegs[2] == targetRegs[2]);
        if (alreadyOk) {
            st->ubwcReady = true;
        } else {
            st->io.wrMdss(st->io.cookie, kMdssUbwcStaticReg, targetRegs[0]);
            st->io.wrMdss(st->io.cookie, kMdssUbwcCtrl2Reg, targetRegs[1]);
            st->io.wrMdss(st->io.cookie, kMdssUbwcPredModeReg, targetRegs[2]);
            st->io.barrier(st->io.cookie);
            const uint32_t rb0 = st->io.rdMdss(st->io.cookie, kMdssUbwcStaticReg);
            const uint32_t rb1 = st->io.rdMdss(st->io.cookie, kMdssUbwcCtrl2Reg);
            const uint32_t rb2 = st->io.rdMdss(st->io.cookie, kMdssUbwcPredModeReg);
            if (rb0 == targetRegs[0] && rb1 == targetRegs[1] && rb2 == targetRegs[2]) {
                st->ubwcMdss144 = rb0;
                st->ubwcCtrl2 = rb1;
                st->ubwcPred = rb2;
                st->ubwcReady = true;
            } else {
                st->io.wrMdss(st->io.cookie, kMdssUbwcStaticReg, bootRegs[0]);
                st->io.wrMdss(st->io.cookie, kMdssUbwcCtrl2Reg, bootRegs[1]);
                st->io.wrMdss(st->io.cookie, kMdssUbwcPredModeReg, bootRegs[2]);
                st->io.barrier(st->io.cookie);
            }
        }
    }

    // Capture bootloader's live VIG0 BGRA format/unpack pattern if valid.
    const uint32_t liveFmt = st->io.rdMdp(st->io.cookie, sm8550_dpu9::vigBase(0u) + sm8550_dpu9::kSsppSrcFormat);
    const uint32_t livePat = st->io.rdMdp(st->io.cookie, sm8550_dpu9::vigBase(0u) + sm8550_dpu9::kSsppSrcUnpackPat);
    if (liveFmt) st->defaultBgraFmt = liveFmt;
    if (livePat) st->defaultBgraPat = livePat;

    // Record counters on every start/present/latch so BootLog always reflects live state.
    st->started = true;
    st->blanked = false;
    st->hasLayout = false;
    st->pendingFlushMask = 0u;
    st->wbConsecTimeouts = 0u;
    __atomic_store_n(&gWbAutoDisabled, 0u, __ATOMIC_RELEASE);
    syncUbwcDiag();
    return true;
}

static void dpu9Stop(void *ctx) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return;
    st->started = false;
    st->hasLayout = false;
    st->ubwcReady = false;
    st->ubwcPipeMask = 0u;
    st->pendingFlushMask = 0u;
    for (unsigned i = 0; i < native_dpu::kMaxLayers; ++i) st->waitCoord.setLiveSlot(i, 0u);
    st->liveKeyCount = 0u;
    st->stagedKeyCount = 0u;
#ifndef SHENG_DPU9_HOST_TEST
    if (gWbLock) {
        IOLockLock(gWbLock);
        wbReleaseBufferLocked();
        IOLockUnlock(gWbLock);
    }
    if (st->io.cookie == &gKernelMmio) {
        gKernelMmio.unmapAll();
        st->io = {};
    }
#endif
}

static bool dpu9CanScanout(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    sm8550_dpu9::rm::Plan plan{};
    return validateAndPlan(*st, layers, layerCount, plan);
}

static bool dpu9Present(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount,
                        bool fastFlip, uint64_t *outLatchHint) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;

    const native_dpu::FetchLayout nextLayout = native_dpu::FetchLayout::fromLayers(layers, layerCount);
    const bool reusePlan = fastFlip && st->hasLayout && !st->blanked && st->lastLayout.matches(nextLayout);

    if (reusePlan) {
        uint32_t flushMask = 0u;
        for (unsigned i = 0; i < st->lastPlan.count; ++i) {
            const auto &a = st->lastPlan.items[i];
            programPipeAddresses(*st, a, layers[a.layer]);
            flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
        }
        st->io.barrier(st->io.cookie);
        st->io.wrMdp(st->io.cookie, sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFlush, flushMask);
        st->io.barrier(st->io.cookie);
        st->pendingFlushMask = flushMask;
        ++st->fastFlips;
    } else {
        sm8550_dpu9::rm::Plan plan{};
        if (!validateAndPlan(*st, layers, layerCount, plan)) return false;
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            programPipeFull(*st, a, layers[a.layer]);
        }
        programCtl0Mixers(*st, plan, false);
        st->lastPlan = plan;
        st->lastLayout = nextLayout;
        st->hasLayout = true;
        st->blanked = false;
        ++st->fullPrograms;
    }

    // Track staged surface keys so pollLatched promotes them to live scanout keys.
    st->stagedKeyCount = 0u;
    for (uint32_t i = 0; i < layerCount && st->stagedKeyCount < native_dpu::kMaxLayers; ++i) {
        if (!layers[i].active) continue;
        st->stagedKeys[st->stagedKeyCount++] = layers[i].surface;
        const uint64_t key = layers[i].surface.first ? layers[i].surface.first : layers[i].iova;
        st->waitCoord.setLiveSlot(st->stagedKeyCount - 1u, key);
    }
    for (uint32_t i = st->stagedKeyCount; i < native_dpu::kMaxLayers; ++i)
        st->waitCoord.setLiveSlot(i, 0u);

    // Observe & W1C clear per-pipe UBWC error status on active pipes.
    for (unsigned i = 0; i < st->lastPlan.count; ++i) {
        const unsigned p = st->lastPlan.items[i].pipe;
        const uint32_t err = st->io.rdMdp(st->io.cookie, sm8550_dpu9::ssppBase(p) + sm8550_dpu9::kSsppUbwcErrorStatus);
        if (err) {
            st->ubwcErrors.observe(p, err);
            st->io.wrMdp(st->io.cookie, sm8550_dpu9::ssppBase(p) + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
        }
    }

    for (uint32_t i = 0; i < layerCount; ++i) {
        if (layers[i].active && layers[i].ubwc.active) {
            ++st->ubwcFlips;
            break;
        }
    }
    ++st->presents;
    if (outLatchHint && st->io.nowAbs) *outLatchHint = st->io.nowAbs(st->io.cookie);
    syncUbwcDiag();
    return true;
}

static bool dpu9Blank(void *ctx, bool blankOn) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    if (blankOn) {
        programCtl0Mixers(*st, st->lastPlan, true);
        st->blanked = true;
        for (unsigned i = 0; i < native_dpu::kMaxLayers; ++i) st->waitCoord.setLiveSlot(i, 0u);
        st->liveKeyCount = 0u;
        st->stagedKeyCount = 0u;
    } else {
        st->blanked = false;
        st->hasLayout = false; // force full re-program on next present
    }
    return true;
}

static bool dpu9PollLatched(void *ctx, uint64_t *outConfirmAbs) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    const uint32_t pending = st->io.rdMdp(st->io.cookie, sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFlush);
    if ((pending & st->pendingFlushMask) != 0u) return false;

    st->pendingFlushMask = 0u;
    for (uint32_t i = 0; i < st->stagedKeyCount; ++i) st->liveKeys[i] = st->stagedKeys[i];
    st->liveKeyCount = st->stagedKeyCount;
    ++st->latches;
    if (outConfirmAbs && st->io.nowAbs) *outConfirmAbs = st->io.nowAbs(st->io.cookie);
    syncUbwcDiag();
    if (st->waitCoord.scanoutReleased()) {
#ifndef SHENG_DPU9_HOST_TEST
        if (&native_dpu_scanout_released) native_dpu_scanout_released();
#endif
    }
    return true;
}

static bool dpu9ScanoutBusy(void *ctx, uint64_t surfaceKey) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    return st ? st->waitCoord.scanoutBusy(surfaceKey) : false;
}

static void dpu9ScanoutReleased(void *ctx) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (st) (void)st->waitCoord.scanoutReleased();
}

static uint32_t dpu9ActiveScanoutKeys(void *ctx, native_dpu::SurfaceKey *outKeys, uint32_t maxKeys) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    if (!st || !outKeys || !maxKeys) return 0u;
    const uint32_t n = st->liveKeyCount < maxKeys ? st->liveKeyCount : maxKeys;
    for (uint32_t i = 0; i < n; ++i) outKeys[i] = st->liveKeys[i];
    return n;
}

static bool dpu9SetRefreshRate(void *ctx, uint32_t hz) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    if (hz != 60u && hz != 90u && hz != 120u && hz != 144u) return false;
    st->refreshHz = hz;
    return true;
}

static uint32_t dpu9GetRefreshRate(void *ctx) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    return st ? st->refreshHz : kShengDefaultHz;
}

static bool dpu9ScheduleVfpDcs(void *ctx, const uint8_t *packet, uint32_t length, uint32_t flags) {
    (void)flags;
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started || !packet || !length || length > 256u) return false;
    const uint32_t sched = sm8550_dpu9::computeVfpDcsSchedule(kNt36532eVpw, kNt36532eVbp,
                                                              st->topo.height, !st->blanked);
    if (!sched) return false;
    for (unsigned d = 0; d < st->topo.mixers && d < 2u; ++d) {
        st->io.wrDsi(st->io.cookie, d, kDsiDmaSchedCtrl, sched);
    }
    st->io.barrier(st->io.cookie);
    st->lastDsiSched = sched;
    ++st->vfpDcsCount;
    return true;
}

const NativeDpuBackendOps gShengDpu9Ops = {
    native_dpu::kBackendAbiVersion,
    sizeof(NativeDpuBackendOps),
    native_dpu::kCapMultiLayer |
        native_dpu::kCapSmartDma |
        native_dpu::kCapQseed4 |
        native_dpu::kCapYuvNv12P010 |
        native_dpu::kCap10BitL10r |
        native_dpu::kCapFp16Rgha |
        native_dpu::kCapUbwcDirect |
        native_dpu::kCapFastFlip |
        native_dpu::kCapSmmuLeafAudit |
        native_dpu::kCapDynamicRefresh |
        native_dpu::kCapVfpDcs,
    "sm8550-dpu9-sheng",
    &gDpu9,
    dpu9Start,
    dpu9Stop,
    dpu9CanScanout,
    dpu9Present,
    dpu9Blank,
    dpu9PollLatched,
    // Delegate per-surface producer fence waiting to NativeLegacyDisplay's OPT-E1
    // native_adreno_surface_fence() path (with lock-free ring-done fallback and IRQ wakes).
    nullptr,
    dpu9ScanoutBusy,
    dpu9ScanoutReleased,
    dpu9ActiveScanoutKeys,
    dpu9SetRefreshRate,
    dpu9GetRefreshRate,
    dpu9ScheduleVfpDcs,
};

} // namespace

// Fixed-size UBWC surface/companion registry (mirrors PadDpuUbwc.h: never evicts
// an active entry mid-stream; direct entries are refcounted; companion descriptors
// are unique and retained while registered).
namespace {
constexpr unsigned kUbwcMaxEntries = 64u;
constexpr unsigned kScanoutMaxSlots = 8u;

struct UbwcRegistryEntry {
    uint64_t physical = 0u;
    void *compDesc = nullptr;
    uint32_t totalBytes = 0u;
    uint32_t pixelOffset = 0u;
    uint32_t pixelPitch = 0u;
    uint32_t flagPitch = 0u;
    uint32_t users = 0u;
    uint64_t compGen = 0u;
    uint64_t ownerId = 0u;
    bool ready = true;
    uint64_t compPa = 0u;
};

UbwcRegistryEntry gUbwcEntries[kUbwcMaxEntries];
uint64_t gScanoutSlotPa[kScanoutMaxSlots];
uint32_t gUbwcEntryCount = 0u;
#ifndef SHENG_DPU9_HOST_TEST
IOLock *gUbwcLock = nullptr;

void ubwcLock() {
    if (!gUbwcLock) return;
    IOLockLock(gUbwcLock);
}
void ubwcUnlock() {
    if (!gUbwcLock) return;
    IOLockUnlock(gUbwcLock);
}
#else
void (*gUbwcHostRetainHook)(void *comp) = nullptr;
void (*gUbwcHostReleaseHook)(void *comp) = nullptr;
void ubwcLock() {}
void ubwcUnlock() {}
using HostCompPaFn = uint64_t (*)(void *);
using HostCompRefFn = void (*)(void *);
using HostCompPrepareFn = bool (*)(void *);
static HostCompPaFn gHostCompPaFn = nullptr;
static HostCompRefFn gHostCompRetainFn = nullptr;
static HostCompRefFn gHostCompReleaseFn = nullptr;
static HostCompPrepareFn gHostCompPrepareFn = nullptr;
#endif

void ubwcRetainComp(void *comp) {
    if (!comp) return;
#ifndef SHENG_DPU9_HOST_TEST
    static_cast<IOMemoryDescriptor *>(comp)->retain();
#else
    if (gHostCompRetainFn) gHostCompRetainFn(comp);
#endif
}

void ubwcReleaseComp(void *comp) {
    if (!comp) return;
#ifndef SHENG_DPU9_HOST_TEST
    static_cast<IOMemoryDescriptor *>(comp)->release();
#else
    if (gHostCompReleaseFn) gHostCompReleaseFn(comp);
#endif
}

bool ubwcRetainAndQueryCompPa(void *comp, uint64_t *outPa) {
    if (!comp || !outPa) return false;
    ubwcRetainComp(comp);
#ifndef SHENG_DPU9_HOST_TEST
    IOByteCount seg0Len = 0;
    const uint64_t pa = static_cast<IOMemoryDescriptor *>(comp)->getPhysicalSegment(0, &seg0Len, kIOMemoryMapperNone);
    if (seg0Len == 0 || pa == 0u) {
        ubwcReleaseComp(comp);
        return false;
    }
    *outPa = pa;
    return true;
#else
    const uint64_t pa = gHostCompPaFn
        ? gHostCompPaFn(comp)
        : static_cast<uint64_t>(reinterpret_cast<uintptr_t>(comp));
    if (pa == 0u) {
        ubwcReleaseComp(comp);
        return false;
    }
    *outPa = pa;
    return true;
#endif
}

bool ubwcPrepareComp(void *comp) {
    if (!comp) return true;
#ifndef SHENG_DPU9_HOST_TEST
    return static_cast<IOMemoryDescriptor *>(comp)->prepare() == kIOReturnSuccess;
#else
    return !gHostCompPrepareFn || gHostCompPrepareFn(comp);
#endif
}

bool ubwcStoreEntry(uint64_t physical, void *compDesc, uint32_t totalBytes,
                    uint32_t pixelOffset, uint32_t pixelPitch, uint32_t flagPitch) {
    if (!physical || (physical & 4095u) ||
        !sm8550_dpu9::ubwcCovers(totalBytes, pixelOffset, pixelPitch, flagPitch, pixelPitch / 4u, 1u))
        return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool ok = false;
    bool addedComp = false;
    uint64_t compPa = 0u;
    // Retain BEFORE publishing into gUbwcEntries so a concurrent native_adreno_clear_ubwc_by_companion()
    // cannot release compDesc before our retain runs (eliminates post-unlock UAF race).
    if (compDesc && !ubwcRetainAndQueryCompPa(compDesc, &compPa)) return false;
    ubwcLock();
    int emptyIdx = -1;
    bool matched = false;
    for (unsigned i = 0; i < kUbwcMaxEntries; ++i) {
        auto &e = gUbwcEntries[i];
        if (!e.physical) {
            if (emptyIdx < 0) emptyIdx = int(i);
            continue;
        }
        if (e.physical != physical) {
            if (compDesc && (e.compDesc == compDesc || (compPa && e.compPa == compPa))) { matched = true; break; }
            continue;
        }
        matched = true;
        // Legacy unowned writes must never match, increment, or overwrite an owner-bound entry.
        if (e.ownerId == 0u && e.compDesc == compDesc && e.compPa == compPa && e.totalBytes == totalBytes &&
            e.pixelOffset == pixelOffset && e.pixelPitch == pixelPitch &&
            e.flagPitch == flagPitch && e.users != UINT32_MAX) {
            if (!e.compDesc) ++e.users;
            ok = true;
        }
        break;
    }
    if (!matched && emptyIdx >= 0) {
        auto &e = gUbwcEntries[emptyIdx];
        e = {physical, compDesc, totalBytes, pixelOffset, pixelPitch, flagPitch, 1u, 0u, 0u, true, compPa};
        ++gUbwcEntryCount;
        addedComp = (compDesc != nullptr);
        ok = true;
    }
    ubwcUnlock();
    if (!addedComp && compDesc) ubwcReleaseComp(compDesc);
    return ok;
}

} // namespace

extern "C" {
// [0] registered (1=yes, 0=off, -1=failed), [1] presents, [2] fastFlips, [3] fullPrograms,
// [4] latches, [5] ubwcHbb, [6] ubwcErrorEvents, [7] vfpDcsCount
volatile int32_t native_dpu9_stats[8];
// [0] ready, [1] decVer, [2] mdss144, [3] ctrl2, [4] pred,
// [5] ubwcFlips, [6] uerrEvents, [7] lastErr, [8] regEntries, [9] hbb
volatile uint32_t native_dpu9_ubwc_diag[10];
// [0] wb_ok, [1] wb_fail (timeouts), [2] wb_skipped, [3] wb_last_err (int32),
// [4] wb_last_us, [5] wb_auto_disabled, [6] wb_last_flush, [7] wb_last_intr,
// [8] wb_last_ubwc_err, [9] wb_last_nonzero_samples
volatile uint32_t native_dpu9_wb_diag[10];
volatile int32_t native_dpu9_ubwc_mode = 0;

void syncUbwcDiag(void) {
    native_dpu9_stats[1] = int32_t(gDpu9.presents);
    native_dpu9_stats[2] = int32_t(gDpu9.fastFlips);
    native_dpu9_stats[3] = int32_t(gDpu9.fullPrograms);
    native_dpu9_stats[4] = int32_t(gDpu9.latches);
    native_dpu9_stats[5] = int32_t(gDpu9.ubwc.highestBankBit);
    native_dpu9_stats[6] = int32_t(gDpu9.ubwcErrors.totalEvents);
    native_dpu9_stats[7] = int32_t(gDpu9.vfpDcsCount);
    native_dpu9_ubwc_diag[0] = gDpu9.ubwcReady ? 1u : 0u;
    native_dpu9_ubwc_diag[1] = gDpu9.ubwcDecVer;
    native_dpu9_ubwc_diag[2] = gDpu9.ubwcMdss144;
    native_dpu9_ubwc_diag[3] = gDpu9.ubwcCtrl2;
    native_dpu9_ubwc_diag[4] = gDpu9.ubwcPred;
    native_dpu9_ubwc_diag[5] = gDpu9.ubwcFlips;
    native_dpu9_ubwc_diag[6] = gDpu9.ubwcErrors.totalEvents;
    native_dpu9_ubwc_diag[7] = gDpu9.ubwcErrors.lastMask;
    native_dpu9_ubwc_diag[8] = __atomic_load_n(&gUbwcEntryCount, __ATOMIC_RELAXED);
    native_dpu9_ubwc_diag[9] = gDpu9.ubwc.highestBankBit;
    native_dpu9_wb_diag[0] = gDpu9.wbCaptures;
    native_dpu9_wb_diag[1] = gDpu9.wbTimeouts;
    native_dpu9_wb_diag[2] = gDpu9.wbSkipped;
    native_dpu9_wb_diag[3] = uint32_t(gDpu9.wbLastErr);
    native_dpu9_wb_diag[4] = gDpu9.wbLastUs;
    native_dpu9_wb_diag[5] = __atomic_load_n(&gWbAutoDisabled, __ATOMIC_RELAXED);
    native_dpu9_wb_diag[6] = gDpu9.wbLastFlush;
    native_dpu9_wb_diag[7] = gDpu9.wbLastIntr;
    native_dpu9_wb_diag[8] = gDpu9.wbLastUbwcErr;
    native_dpu9_wb_diag[9] = gDpu9.wbLastNonZero;
}

bool native_dpu_ubwc_ready(void) {
    return __atomic_load_n(&gDpu9.ubwcReady, __ATOMIC_ACQUIRE);
}

bool native_adreno_dpu_ubwc_ready(void) {
    return native_dpu_ubwc_ready();
}

uint32_t native_dpu_ubwc_hbb(void) {
    return __atomic_load_n(&gDpu9.ubwcReady, __ATOMIC_ACQUIRE)
        ? gDpu9.ubwc.highestBankBit
        : sm8550_dpu9::kUbwcDefaultHbb;
}

void native_dpu_set_scanout_slot(unsigned slot, uint64_t physical) {
    if (slot < kScanoutMaxSlots) __atomic_store_n(&gScanoutSlotPa[slot], physical, __ATOMIC_RELEASE);
}

bool native_adreno_is_dpu_scanout_surface(uint64_t first_pa) {
    if (!first_pa) return false;
    for (unsigned i = 0; i < kScanoutMaxSlots; ++i) {
        if (__atomic_load_n(&gScanoutSlotPa[i], __ATOMIC_ACQUIRE) == first_pa) return true;
    }
    return false;
}

bool native_adreno_note_ubwc_surface(uint64_t first_pa, uint32_t bytes,
                                     uint32_t m0, uint32_t m1, uint32_t m2) {
    const bool ok = ubwcStoreEntry(first_pa, nullptr, bytes, m0, m1, m2);
    syncUbwcDiag();
    return ok;
}

bool native_adreno_note_ubwc_companion(uint64_t anchor_pa, void *companion_desc,
                                       uint32_t bytes, uint32_t m0, uint32_t m1, uint32_t m2) {
    const bool ok = companion_desc && ubwcStoreEntry(anchor_pa, companion_desc, bytes, m0, m1, m2);
    syncUbwcDiag();
    return ok;
}

bool native_adreno_ubwc_companion_state_ready(void) {
    return true;
}

bool native_adreno_note_ubwc_companion_pending_owned(uint64_t owner_id, uint64_t anchor_pa,
                                                     void *companion_desc, uint32_t bytes,
                                                     uint32_t m0, uint32_t m1, uint32_t m2,
                                                     uint64_t gen) {
    if (!owner_id || !anchor_pa || (anchor_pa & 4095u) || !companion_desc || gen == 0u ||
        !sm8550_dpu9::ubwcCovers(bytes, m0, m1, m2, m1 / 4u, 1u))
        return false;
    uint64_t compPa = 0u;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    if (!ubwcRetainAndQueryCompPa(companion_desc, &compPa)) return false;
    bool ok = false;
    bool addedComp = false;
    void *oldComp = nullptr;
    ubwcLock();
    int emptyIdx = -1;
    int anchorIdx = -1;
    bool conflict = false;
    for (unsigned i = 0; i < kUbwcMaxEntries; ++i) {
        auto &e = gUbwcEntries[i];
        if (!e.physical) {
            if (emptyIdx < 0) emptyIdx = int(i);
            continue;
        }
        if (e.ownerId == owner_id && e.compGen == gen && e.compDesc != companion_desc) {
            conflict = true;
            break;
        }
        if (e.physical == anchor_pa) {
            anchorIdx = int(i);
        } else if (e.compDesc == companion_desc || (compPa && e.compPa == compPa)) {
            conflict = true;
            break;
        }
    }
    if (!conflict) {
        if (anchorIdx >= 0) {
            auto &e = gUbwcEntries[anchorIdx];
            if (e.ownerId == owner_id && e.compDesc != nullptr) {
                const bool layoutParity = (e.compPa == compPa && e.totalBytes == bytes &&
                                           e.pixelOffset == m0 && e.pixelPitch == m1 &&
                                           e.flagPitch == m2);
                if (e.compDesc == companion_desc && e.compGen == gen) {
                    // Idempotent re-registration requires exact layout metadata and physical address parity.
                    if (layoutParity) ok = true;
                } else if (gen > e.compGen) {
                    // Reject same-descriptor layout-changing replacements so identity-only cache consumers
                    // can never silently reuse obsolete UBWC layout metadata for the same descriptor.
                    if (e.compDesc != companion_desc || layoutParity) {
                        oldComp = e.compDesc;
                        e = {anchor_pa, companion_desc, bytes, m0, m1, m2, 1u, gen, owner_id, false, compPa};
                        addedComp = true;
                        ok = true;
                    }
                }
            }
        } else if (emptyIdx >= 0) {
            auto &e = gUbwcEntries[emptyIdx];
            e = {anchor_pa, companion_desc, bytes, m0, m1, m2, 1u, gen, owner_id, false, compPa};
            ++gUbwcEntryCount;
            addedComp = true;
            ok = true;
        }
    }
    ubwcUnlock();
    if (oldComp) ubwcReleaseComp(oldComp);
    if (!addedComp) ubwcReleaseComp(companion_desc);
    syncUbwcDiag();
    return ok;
}

bool native_adreno_commit_ubwc_companion_owned(uint64_t owner_id, uint64_t anchor_pa,
                                               void *companion_desc, uint64_t gen) {
    if (!owner_id || !anchor_pa || !companion_desc || gen == 0u) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool ok = false;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.ownerId == owner_id && e.physical == anchor_pa &&
            e.compDesc == companion_desc && e.compGen == gen) {
            e.ready = true;
            ok = true;
            break;
        }
    }
    ubwcUnlock();
    if (ok) syncUbwcDiag();
    return ok;
}

bool native_adreno_invalidate_ubwc_companion_owned(uint64_t owner_id, uint64_t anchor_pa,
                                                   void *companion_desc, uint64_t gen) {
    if (!owner_id || !anchor_pa || !companion_desc || gen == 0u) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    void *oldComp = nullptr;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.ownerId == owner_id && e.physical == anchor_pa &&
            e.compDesc == companion_desc && e.compGen == gen) {
            oldComp = e.compDesc;
            e = {};
            if (gUbwcEntryCount) --gUbwcEntryCount;
            break;
        }
    }
    ubwcUnlock();
    if (oldComp) ubwcReleaseComp(oldComp);
    if (oldComp) syncUbwcDiag();
    return oldComp != nullptr;
}

bool native_adreno_ubwc_companion_ready(uint64_t anchor_pa, uint64_t comp_pa,
                                        uint32_t bytes, uint32_t m0,
                                        uint32_t m1, uint32_t m2) {
    if (!anchor_pa || !comp_pa) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool ok = false;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa && e.ready && e.compDesc != nullptr &&
            e.compPa == comp_pa && e.totalBytes == bytes &&
            e.pixelOffset == m0 && e.pixelPitch == m1 && e.flagPitch == m2) {
            ok = true;
            break;
        }
    }
    ubwcUnlock();
    return ok;
}

void native_adreno_clear_ubwc_surface(uint64_t first_pa) {
    if (!first_pa) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return;
#endif
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.physical == first_pa && !e.compDesc && e.users) {
            if (!--e.users) { e = {}; if (gUbwcEntryCount) --gUbwcEntryCount; }
            break;
        }
    }
    ubwcUnlock();
    syncUbwcDiag();
}

void native_adreno_clear_ubwc_by_companion(void *companion_desc) {
    if (!companion_desc) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return;
#endif
    bool found = false;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.compDesc == companion_desc) {
            e = {};
            if (gUbwcEntryCount) --gUbwcEntryCount;
            found = true;
            break;
        }
    }
    ubwcUnlock();
    if (found) ubwcReleaseComp(companion_desc);
    syncUbwcDiag();
}

void native_adreno_clear_ubwc_by_anchor(uint64_t anchor_pa) {
    if (!anchor_pa) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return;
#endif
    void *comp = nullptr;
    bool changed = false;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa) {
            // Restrict legacy anchor-wide clear strictly to unowned companion entries (ownerId == 0).
            if (e.ownerId == 0u && e.compDesc) {
                comp = e.compDesc;
                e = {};
                if (gUbwcEntryCount) --gUbwcEntryCount;
                changed = true;
            }
            break;
        }
    }
    ubwcUnlock();
    if (comp) ubwcReleaseComp(comp);
    if (changed) syncUbwcDiag();
}

bool native_dpu_capture_ubwc_writeback(uint32_t src_iova, uint32_t width, uint32_t height,
                                       uint32_t pixel_offset, uint32_t pixel_pitch, uint32_t flag_pitch,
                                       uint8_t *dst_out, uint32_t dst_row_bytes, uint64_t dst_out_len) {
    if (!src_iova || !dst_out || !width || !height || width > 4096u || height > 4096u) {
        gDpu9.wbLastErr = kWbErrBadArgs;
        syncUbwcDiag();
        return false;
    }
    const uint64_t copyRow = uint64_t(width) * 4u;
    if (dst_row_bytes < copyRow || uint64_t(height) * uint64_t(dst_row_bytes) > dst_out_len) {
        gDpu9.wbLastErr = kWbErrBadArgs;
        syncUbwcDiag();
        return false;
    }
    if (!__atomic_load_n(&gWbEnabled, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gWbAutoDisabled, __ATOMIC_ACQUIRE) ||
        !native_dpu_ubwc_ready()) {
        ++gDpu9.wbSkipped;
        gDpu9.wbLastErr = kWbErrNotReady;
        syncUbwcDiag();
        return false;
    }
    const uint32_t wbStride = (width * 4u + 255u) & ~255u;
    if (!wbStride || uint64_t(wbStride) * height > kWbMaxSlotBytes) {
        gDpu9.wbLastErr = kWbErrBadArgs;
        syncUbwcDiag();
        return false;
    }
#ifndef SHENG_DPU9_HOST_TEST
    if (!gWbLock || !&native_ufs_dpu_writeback) {
        gDpu9.wbLastErr = kWbErrSmmuMap;
        syncUbwcDiag();
        return false;
    }
    if (&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0u) {
        ++gDpu9.wbSkipped;
        gDpu9.wbLastErr = kWbErrPanelOff;
        syncUbwcDiag();
        return false;
    }
    if (&sheng_display_standby_wait_awake && !sheng_display_standby_wait_awake()) {
        ++gDpu9.wbSkipped;
        gDpu9.wbLastErr = kWbErrPanelOff;
        syncUbwcDiag();
        return false;
    }
    if (&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0u) {
        ++gDpu9.wbSkipped;
        gDpu9.wbLastErr = kWbErrPanelOff;
        syncUbwcDiag();
        return false;
    }
    const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
    const uint64_t needBytes = (uint64_t(wbStride) * height + pageMask) & ~pageMask;
    if (!needBytes || needBytes > kWbMaxSlotBytes) {
        gDpu9.wbLastErr = kWbErrBadArgs;
        syncUbwcDiag();
        return false;
    }

    uint64_t timeoutAbs = 0u, resetAbs = 0u;
    nanoseconds_to_absolutetime(50000000ull, &timeoutAbs);
    nanoseconds_to_absolutetime(2000000ull, &resetAbs);

    IOLockLock(gWbLock);
    bool ok = false;
    if (gDpu9.started && !gDpu9.blanked &&
        !(&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0u)) {
        if (!gWbBuf || gWbBufBytes < needBytes || !gWbIova) {
            wbReleaseBufferLocked();
            IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithOptions(
                kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryMapperNone),
                needBytes, PAGE_SIZE);
            if (buf) {
                if (buf->prepare(kIODirectionInOut) == kIOReturnSuccess) {
                    const uint32_t mapped = native_ufs_dpu_writeback(buf);
                    if (mapped) {
                        gWbBuf = buf;
                        gWbBufBytes = needBytes;
                        gWbIova = mapped;
                    } else {
                        gDpu9.wbLastErr = kWbErrSmmuMap;
                        buf->complete(kIODirectionInOut);
                        buf->release();
                    }
                } else {
                    gDpu9.wbLastErr = kWbErrBufAlloc;
                    buf->release();
                }
            } else {
                gDpu9.wbLastErr = kWbErrBufAlloc;
            }
        }
        uint8_t *wbVa = (gWbBuf && gWbIova) ? static_cast<uint8_t *>(gWbBuf->getBytesNoCopy()) : nullptr;
        if (wbVa) {
            // Flush/invalidate any dirty CPU cache lines before WB_2 DMA writes DRAM.
            wbCleanInvDcache(wbVa, needBytes);
            ok = dpu9RunWb2Hardware(gDpu9, src_iova, gWbIova, width, height,
                                    pixel_offset, pixel_pitch, flag_pitch,
                                    wbStride, timeoutAbs, resetAbs);
            if (ok) {
                // Invalidate any speculatively prefetched cache lines after WB_2 completes.
                wbCleanInvDcache(wbVa, needBytes);
                uint32_t nonZero = 0u;
                for (uint32_t sy = 0u; sy < 4u; ++sy) {
                    const uint32_t y = ((2u * sy + 1u) * height) / 8u;
                    const uint8_t *row = wbVa + uint64_t(y) * wbStride;
                    for (uint32_t sx = 0u; sx < 4u; ++sx) {
                        const uint32_t x = ((2u * sx + 1u) * width) / 8u;
                        uint32_t px = 0u;
                        memcpy(&px, row + uint64_t(x) * 4u, 4u);
                        if ((px & 0x00ffffffu) != 0u) ++nonZero;
                    }
                }
                gDpu9.wbLastNonZero = nonZero;
                for (uint32_t y = 0; y < height; ++y) {
                    memcpy(dst_out + uint64_t(y) * dst_row_bytes,
                           wbVa + uint64_t(y) * wbStride, size_t(copyRow));
                }
                if (!gDpu9.wbOkLogged) {
                    gDpu9.wbOkLogged = 1u;
                    IOLog("sheng dpu9 wb2: ok %ux%u %u us src=0x%x dst=0x%x nz=%u/16 uerr=0x%x\n",
                          width, height, gDpu9.wbLastUs, src_iova, gWbIova, nonZero, gDpu9.wbLastUbwcErr);
                }
            }
        } else if (gDpu9.wbLastErr == kWbErrOk) {
            gDpu9.wbLastErr = kWbErrBufAlloc;
        }
    } else {
        ++gDpu9.wbSkipped;
        gDpu9.wbLastErr = kWbErrPanelOff;
    }
    syncUbwcDiag();
    IOLockUnlock(gWbLock);
    return ok;
#else
    const bool ok = dpu9RunWb2Hardware(gDpu9, src_iova, 0x40000000u, width, height,
                                       pixel_offset, pixel_pitch, flag_pitch,
                                       wbStride, 64u, 16u);
    syncUbwcDiag();
    return ok;
#endif
}

#ifndef SHENG_DPU9_HOST_TEST
bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, IOMemoryDescriptor **out_comp,
                                      uint32_t *out_total_bytes, uint32_t *out_pixel_offset,
                                      uint32_t *out_pixel_pitch, uint32_t *out_flag_pitch) {
    if (!out_comp) return false;
    *out_comp = nullptr;
#else
bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, void **out_comp,
                                      uint32_t *out_total_bytes, uint32_t *out_pixel_offset,
                                      uint32_t *out_pixel_pitch, uint32_t *out_flag_pitch) {
    if (!out_comp) return false;
    *out_comp = nullptr;
#endif
    if (!anchor_pa) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool found = false;
    void *comp = nullptr;
    uint32_t total = 0u, off = 0u, pitch = 0u, flag = 0u;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa && e.ready) {
            comp = e.compDesc;
            total = e.totalBytes;
            off = e.pixelOffset;
            pitch = e.pixelPitch;
            flag = e.flagPitch;
            if (comp) ubwcRetainComp(comp);
            found = true;
            break;
        }
    }
    ubwcUnlock();
    if (!found) return false;
    if (comp && !ubwcPrepareComp(comp)) {
        ubwcReleaseComp(comp);
        return false;
    }
#ifndef SHENG_DPU9_HOST_TEST
    *out_comp = static_cast<IOMemoryDescriptor *>(comp);
#else
    *out_comp = comp;
#endif
    if (out_total_bytes) *out_total_bytes = total;
    if (out_pixel_offset) *out_pixel_offset = off;
    if (out_pixel_pitch) *out_pixel_pitch = pitch;
    if (out_flag_pitch) *out_flag_pitch = flag;
    syncUbwcDiag();
    return true;
}

bool native_dpu_query_ubwc_surface(uint64_t anchor_pa, uint32_t *out_total_bytes,
                                   uint32_t *out_pixel_offset, uint32_t *out_pixel_pitch,
                                   uint32_t *out_flag_pitch) {
    if (!anchor_pa) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool found = false;
    uint32_t total = 0u, off = 0u, pitch = 0u, flag = 0u;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa && e.ready) {
            total = e.totalBytes;
            off = e.pixelOffset;
            pitch = e.pixelPitch;
            flag = e.flagPitch;
            found = true;
            break;
        }
    }
    ubwcUnlock();
    if (!found) return false;
    if (out_total_bytes) *out_total_bytes = total;
    if (out_pixel_offset) *out_pixel_offset = off;
    if (out_pixel_pitch) *out_pixel_pitch = pitch;
    if (out_flag_pitch) *out_flag_pitch = flag;
    return true;
}

#ifndef SHENG_DPU9_HOST_TEST
bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const IOMemoryDescriptor *comp_desc, bool cur_active) {
#else
bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const void *comp_desc, bool cur_active) {
#endif
    if (!anchor_pa) return !cur_active;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return !cur_active;
#endif
    bool found = false;
    const void *cur = nullptr;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa && e.ready) {
            found = true;
            cur = e.compDesc;
            break;
        }
    }
    ubwcUnlock();
    return (found == cur_active) && (!found || cur == comp_desc);
}

void sheng_dpu9_backend_probe(void) {
#ifndef SHENG_DPU9_HOST_TEST
    unsigned enabled = 1u;
    if (PE_parse_boot_argn("dpu9", &enabled, sizeof(enabled)) && enabled == 0u) return;
    unsigned scanout = 0u;
    if (!PE_parse_boot_argn("dpu-scanout", &scanout, sizeof(scanout)) || scanout < 2u) return;
    if (!gUbwcLock) gUbwcLock = IOLockAlloc();
    if (!gWbLock) gWbLock = IOLockAlloc();
    unsigned wbSnap = 1u;
    if (PE_parse_boot_argn("dpu-wb-snap", &wbSnap, sizeof(wbSnap))) {
        __atomic_store_n(&gWbEnabled, wbSnap ? 1u : 0u, __ATOMIC_RELEASE);
    }
    unsigned ubwcMode = 0u;
    if (PE_parse_boot_argn("dpu-ubwc", &ubwcMode, sizeof(ubwcMode)) && ubwcMode <= 2u) {
        __atomic_store_n(&native_dpu9_ubwc_mode, int32_t(ubwcMode), __ATOMIC_RELEASE);
    }
    if (!native_dpu_register_backend) {
        native_dpu9_stats[0] = -1;
        return;
    }
    const int rc = native_dpu_register_backend(&gShengDpu9Ops);
    native_dpu9_stats[0] = (rc == 0) ? 1 : -2;
#endif
}

const NativeDpuBackendOps *sheng_dpu9_backend_ops(void) {
    return &gShengDpu9Ops;
}
}
