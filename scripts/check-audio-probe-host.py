#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host ASan/UBSan verification for AudioProbe.cpp BUG-3 fixes:
  - RC1: Device-GRE safe zeroDspBuffer()/copyToDspBuffer() + cacheClean()
  - RC2: Ring phase non-overlap ([readPos, readPos+480) disjoint from [S+144, S+2192) mod 4096),
         output_epoch sync, negative-index silence without skipping frame 0, zero-on-consume,
         silent vol==0 pre-Q15 ring peak telemetry
  - RC3: Cold-start & warm kKeepMs-restart ZTS continuity with NativeIOA2Core.c (zero freeze,
         zero kKeepMs jump across 15+ wraps)
  - HPMic: input_epoch + mic_anchor_host ring & ZTS alignment
  - BootDiagExport.c: kern.unixnu_audio_diag wiring contract
"""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package"
IOA2_CANDIDATES = (
    ROOT.parent / "UniXNU" / "drivers" / "NativeIOA2Audio",
    ROOT / "drivers" / "NativeIOA2Audio",
)
IOA2 = next((p for p in IOA2_CANDIDATES if (p / "include" / "NativeIOA2Audio.h").is_file()), None)
if IOA2 is None:
    raise SystemExit("FAIL: NativeIOA2Audio driver directory not found")

AUDIO_PROBE = (PACKAGE / "AudioProbe.cpp").read_text(encoding="utf-8")
BOOT_DIAG = (PACKAGE / "BootDiagExport.c").read_text(encoding="utf-8")


def extract_function(source: str, signature: str) -> str:
    start = source.index(signature)
    opening = source.index("{", start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def resolve_tool(env_name: str, default_name: str) -> str:
    if os.environ.get(env_name):
        return os.environ[env_name]
    xcode_bin = Path("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin") / default_name
    if xcode_bin.is_file():
        return str(xcode_bin)
    found = shutil.which(default_name)
    return found or default_name


def check_source_contracts() -> None:
    submit_src = extract_function(AUDIO_PROBE, "bool submit(")
    assert "zeroDspBuffer(dst, pBytes)" in submit_src, "submit() must use zeroDspBuffer(dst, pBytes)"
    assert "copyToDspBuffer(dst, tmp, pBytes)" in submit_src, "submit() must use copyToDspBuffer(dst, tmp, pBytes)"
    assert "cacheClean(dst, pBytes)" in submit_src, "submit() must call cacheClean(dst, pBytes)"
    assert "dsb st" not in submit_src, "submit() must not use dsb st-only flush on Device-GRE"
    assert "(void)&cacheClean" not in submit_src, "submit() must not suppress cacheClean"
    assert "memcpy(dst," not in submit_src, "submit() must not call memcpy directly on Device-GRE dst"
    assert "memset(dst," not in submit_src, "submit() must not call memset directly on Device-GRE dst"

    pub_src = extract_function(AUDIO_PROBE, "bool publishService(")
    assert "on_io_state_change" in pub_src, "publishService() must wire on_io_state_change callback"
    assert "native_ioa2_config_set_slew_19_2mhz" in pub_src, "publishService() must keep 19.2 MHz-only slew guard"

    for marker in (
        "unixnu_audio_diag",
        "sheng_audio_ioa2_diag_snapshot",
        "native_audio_service",
        "ring_peak=%u",
        "CTLFLAG_RD",
    ):
        assert marker in BOOT_DIAG, f"BootDiagExport.c missing {marker!r}"


HARNESS_CPP = r'''
// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define SHENG_NATIVE_IOA2_AUDIO 1
#undef XNU_TARGET_OS_OSX

extern "C" {
#include "NativeIOA2Audio.h"
#include "NativeIOA2Core.h"
#include "ShengAudioAbi.h"
#include "ShengAudioOob.h"
#include "ShengAudioReach.h"
#include "ShengAudioStream.h"
#include "ShengCs35Halo.h"
#include "ShengCs35l43.h"
#include "ShengGpr.h"
#include "ShengStockAudio.h"
#include "ShengStockFallbackEq.h"
}

static unsigned gChecks = 0;
#define CHECK(cond) do { \
    ++gChecks; \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
        std::exit(1); \
    } \
} while (0)

#define IOLog(...) ((void)0)

constexpr uint32_t kPort = 0x2001;
constexpr uint32_t kRate = SHENG_AUDIO_RATE;
constexpr uint32_t kChannels = SHENG_AUDIO_OUT_CHANNELS;
constexpr uint32_t kPeriodFrames = SHENG_AUDIO_PERIOD_FRAMES;
constexpr uint32_t kPeriodBytes = kPeriodFrames * kChannels * 2;
constexpr uint32_t kCapBytes = kPeriodFrames * 2;
constexpr uint32_t kSlots = 8;
constexpr uint32_t kCapSlots = 8;
constexpr uint32_t kInFlight = 4;
constexpr uint32_t kRingFrames = SHENG_AUDIO_RING_FRAMES;
constexpr uint32_t kBufferBytes = 64 * 1024;
constexpr uint32_t kCapOffset = 32 * 1024;
constexpr uint32_t kAudioOutputMuted = 1u << 4;
const uint32_t kMicUp[2] = {AR_SG_MIC, AR_SG_CAPTURE};
const uint32_t kMicDown[2] = {AR_SG_CAPTURE, AR_SG_MIC};

// Simulated 24 MHz host timebase (500 ticks/frame @ 48 kHz, numer=125, denom=3).
static uint64_t gHostTicks = 24000000ULL * 10ULL; // start at 10 s uptime
static uint64_t mach_absolute_time() { return gHostTicks; }
static void absolutetime_to_nanoseconds(uint64_t ticks, uint64_t *ns) {
    *ns = (uint64_t)(((__uint128_t)ticks * 125ULL) / 3ULL);
}
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *ticks) {
    *ticks = (uint64_t)(((__uint128_t)ns * 3ULL) / 125ULL);
}
static uint64_t nowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(gHostTicks, &ns);
    return ns / 1000000ULL;
}
static uint64_t framesNow() {
    // Deliberately non-zero boot-uptime frame timeline (~480000 frames) to verify
    // IOA2 HPMic/Speaker indexing is completely decoupled from boot-uptime capPos/framesNow().
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(gHostTicks, &ns);
    return (ns / 1000000000ULL) * kRate + ((ns % 1000000000ULL) * kRate) / 1000000000ULL;
}

struct CacheCleanRec {
    const void *ptr;
    size_t len;
};
static std::vector<CacheCleanRec> gCacheCleans;
static void cacheClean(const void *p, size_t len) {
    gCacheCleans.push_back({p, len});
}

static volatile int32_t native_audio_stats[16];
static volatile int32_t native_audio_service[8];
static volatile int32_t native_mic_capture[8];
static volatile int32_t native_audio_sync[5];
static volatile uint32_t native_audio_ring_peak;
static volatile uint32_t sheng_audio_mic_active;
static ShengStockAudio gStockDesc;
#define native_stock_audio gStockDesc

static void setMicActive(bool active) { sheng_audio_mic_active = active ? 1u : 0u; }
static void syncPlayback() {}
static void syncCapture() {}
static void readAmpStatus() {}
static void powerDownAmps() {}
static bool powerUpAmps() { return true; }
static bool prepareStockAmps() { return true; }
static bool playStockAmps() { return true; }
static bool outputStockAmps() { return true; }
static bool pauseStockAmps() { return true; }
static void stockFault(uint32_t, uint32_t = UINT32_MAX) {}
static uint32_t captureMapHandle() { return 9u; }
static bool graphs(uint32_t) { return true; }
static bool command(uint32_t, const uint8_t *, uint32_t) { return true; }
static bool nextAnswer(ArAnswer &, uint32_t) { return false; }

static void notePeak(const int16_t *p, uint32_t count, unsigned shift) {
    int32_t peak = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t v = p[i] < 0 ? -p[i] : p[i];
        if (v > peak) peak = v;
    }
    if (peak > 0x7fff) peak = 0x7fff;
    const uint32_t now = (uint32_t)native_audio_service[7];
    const uint32_t mine = (now >> shift) & 0xffffu;
    if ((uint32_t)peak > mine) {
        native_audio_service[7] = (int32_t)((now & ~(0xffffu << shift)) | ((uint32_t)peak << shift));
    }
}

// Simulated NativeIOA2Audio runtime backed by real NativeIOA2Core.c clock math.
struct ZtsEvent {
    uint64_t sample_time;
    uint64_t host_time;
    bool from_dma;
};

static NativeIOA2Timebase gTb24;
static NativeIOA2Slew gSlewOff = {0u, {0u, 0u, 0u}};
static NativeIOA2ClockState gSpkClock;
static NativeIOA2ClockState gMicClock;
static std::vector<ZtsEvent> gSpkZts;
static std::vector<ZtsEvent> gMicZts;
static NativeIOA2SharedState gIoa2State;
alignas(64) static int16_t gSpkRing[NATIVE_IOA2_RING_FRAMES * kChannels];
alignas(64) static int16_t gMicRing[NATIVE_IOA2_RING_FRAMES];

extern "C" void native_ioa2_audio_tick(void) {
    uint64_t st = 0, ht = 0;
    if (gIoa2State.speaker_running &&
        native_ioa2_clock_tick(&gSpkClock, &gTb24, &gSlewOff, gHostTicks, &st, &ht)) {
        gSpkZts.push_back({st, ht, false});
    }
    if (gIoa2State.mic_running &&
        native_ioa2_clock_tick(&gMicClock, &gTb24, &gSlewOff, gHostTicks, &st, &ht)) {
        gMicZts.push_back({st, ht, false});
    }
}

extern "C" void native_ioa2_on_output_dma(uint32_t route, uint64_t dma_frames, uint64_t now_host) {
    CHECK(route == NATIVE_IOA2_ROUTE_SPEAKER);
    uint64_t st = 0, ht = 0;
    if (gIoa2State.speaker_running &&
        native_ioa2_clock_on_dma(&gSpkClock, &gSlewOff, dma_frames, now_host, &st, &ht)) {
        gSpkZts.push_back({st, ht, true});
    }
}

extern "C" void native_ioa2_on_input_dma(uint64_t dma_frames, uint64_t now_host) {
    uint64_t st = 0, ht = 0;
    if (gIoa2State.mic_running &&
        native_ioa2_clock_on_dma(&gMicClock, &gSlewOff, dma_frames, now_host, &st, &ht)) {
        gMicZts.push_back({st, ht, true});
    }
}

alignas(64) static uint8_t gDmaBuf[kBufferBytes];
static int16_t gLegacyOut[kRingFrames * kChannels];
static int16_t gLegacyIn[kRingFrames];
static ShengAudioControl gCtl;

static struct {
    uint32_t token, handle, captureHandle, up, want, serving;
    uint64_t dspAddr;
    uint8_t *bufferVa;
    int16_t *out, *in;
    ShengAudioControl *ctl;
    bool running, statusRead, tone, micReady, capturing, outputFault, inputFault, outputBlocked, inputBlocked;
    bool legacyGraphs, stockGraphs, priming, stockDapEnabled, hwMuted;
    uint64_t next, done, first, capNext, capDone, capPos, outputProgress, inputProgress, outputRetry, inputRetry;
    uint32_t inFlight, capInFlight;
    uint32_t periodFrames, periodBytes, capBytes, inFlightMax;
    ArStream playback, capture;
    ShengFbEqState legacyEq;
    NativeIOA2SharedState *ioa2;
    uint32_t ioa2OutEpoch;
    bool ioa2OutSynced;
    bool ioa2OutPriming;
    uint64_t ioa2OutDmaFrames;
    int64_t ioa2OutReadPos;
    uint32_t ioa2InEpoch;
    bool ioa2InSynced;
    uint64_t ioa2InDmaFrames;
    uint64_t ioa2InWritePos;
} gAudio;

static uint32_t nextToken() { return ++gAudio.token; }
static uint32_t gWriteSends = 0;
static uint32_t gReadSends = 0;
static uint32_t gLastWriteSlot = 0;
static bool send(const uint8_t *b, uint32_t n) {
    GprPacket p = {};
    CHECK(gpr_decode(b, n, &p) == GprOk && p.token != 0);
    if (p.opcode == AR_OP_WRITE) {
        ++gWriteSends;
        const uint32_t off = ar_oob_word(p.payload) - (uint32_t)gAudio.dspAddr;
        gLastWriteSlot = off / gAudio.periodBytes;
    } else if (p.opcode == AR_OP_READ) {
        ++gReadSends;
    }
    return true;
}

static void stopOutput();
static void stopInput();
static void handle(const ArAnswer &a);

#include "audio-probe-production.inc"

static ArAnswer makeWriteDone(uint32_t slot) {
    ArAnswer a = {};
    a.kind = ArWriteDone;
    a.opcode = AR_OP_WRITE_DONE;
    a.src_domain = GPR_DOMAIN_ADSP;
    a.dst_domain = GPR_DOMAIN_APPS;
    a.src_port = gAudio.playback.endpoint;
    a.dst_port = kPort;
    a.token = gAudio.playback.slot[slot].token;
    a.address = gAudio.playback.base + slot * gAudio.playback.bytes;
    a.handle = gAudio.playback.handle;
    a.data_bytes = gAudio.playback.bytes;
    return a;
}

static ArAnswer makeReadDone(uint32_t slot, uint32_t frames) {
    ArAnswer a = {};
    a.kind = ArReadDone;
    a.opcode = AR_OP_READ_DONE;
    a.src_domain = GPR_DOMAIN_ADSP;
    a.dst_domain = GPR_DOMAIN_APPS;
    a.src_port = gAudio.capture.endpoint;
    a.dst_port = kPort;
    a.token = gAudio.capture.slot[slot].token;
    a.address = gAudio.capture.base + slot * gAudio.capture.bytes;
    a.handle = gAudio.capture.handle;
    a.offset = 0;
    a.data_bytes = frames * 2u;
    return a;
}

static void resetHarness() {
    gAudio = {};
    gCtl = {};
    gIoa2State = {};
    gStockDesc = {};
    std::memset(gDmaBuf, 0xA5, sizeof gDmaBuf);
    std::memset(gLegacyOut, 0, sizeof gLegacyOut);
    std::memset(gLegacyIn, 0, sizeof gLegacyIn);
    std::memset(gSpkRing, 0, sizeof gSpkRing);
    std::memset(gMicRing, 0, sizeof gMicRing);
    std::memset((void *)native_audio_stats, 0, sizeof native_audio_stats);
    std::memset((void *)native_audio_service, 0, sizeof native_audio_service);
    std::memset((void *)native_mic_capture, 0, sizeof native_mic_capture);
    std::memset((void *)native_audio_sync, 0, sizeof native_audio_sync);
    native_audio_ring_peak = 0;
    gCacheCleans.clear();
    gSpkZts.clear();
    gMicZts.clear();
    gWriteSends = gReadSends = 0;
    gHostTicks = 24000000ULL * 10ULL;

    CHECK(native_ioa2_timebase_init(kRate, 125u, 3u, &gTb24));
    gIoa2State.speaker_ring = gSpkRing;
    gIoa2State.mic_ring = gMicRing;
    gIoa2State.published = 1u;
    gIoa2State.speaker_volume = 100u;

    gAudio.up = 1u;
    gAudio.handle = 7u;
    gAudio.captureHandle = 9u;
    gAudio.dspAddr = 0x1d0000000ULL;
    gAudio.bufferVa = gDmaBuf;
    gAudio.out = gLegacyOut;
    gAudio.in = gLegacyIn;
    gAudio.ctl = &gCtl;
    gAudio.ioa2 = &gIoa2State;
    gAudio.micReady = true;
    gAudio.serving = 1u;
    gAudio.periodFrames = kPeriodFrames;
    gAudio.periodBytes = kPeriodBytes;
    gAudio.capBytes = kCapBytes;
    gAudio.inFlightMax = kInFlight;
    // Set stockGraphs = true only for bypassing fallback biquad EQ? No, keep stockGraphs = false
    // and test exact signal on both paths; for exact sample-value verification we check raw ring
    // & zero-on-consume, and bypass EQ by setting stockGraphs=true when checking bit-exact Q15.
}

static bool modRangesDisjoint(uint64_t a0, uint64_t aLen, uint64_t b0, uint64_t bLen, uint64_t mod) {
    std::vector<uint8_t> mark(mod, 0);
    for (uint64_t i = 0; i < aLen; ++i) mark[(a0 + i) % mod] = 1;
    for (uint64_t i = 0; i < bLen; ++i) {
        if (mark[(b0 + i) % mod]) return false;
    }
    return true;
}

static void test_rc1_dsp_copy_and_zero() {
    // Test 8-byte aligned, 4-byte aligned, and 1-byte unaligned buffers across edge lengths.
    alignas(64) uint8_t dst[2048];
    alignas(64) uint8_t src[2048];
    for (size_t i = 0; i < sizeof src; ++i) src[i] = (uint8_t)((i * 37u + 11u) & 0xffu);

    const size_t offsets[] = {0, 4, 1, 3, 7, 8};
    const size_t lengths[] = {0, 1, 2, 3, 4, 7, 8, 9, 12, 15, 16, 63, 64, 192, 960, 1920};
    for (size_t off : offsets) {
        for (size_t len : lengths) {
            std::memset(dst, 0x5A, sizeof dst);
            const size_t base = 64u + off;
            copyToDspBuffer(dst + base, src + base, len);
            for (size_t k = 0; k < base; ++k) CHECK(dst[k] == 0x5A);
            for (size_t k = 0; k < len; ++k) CHECK(dst[base + k] == src[base + k]);
            for (size_t k = base + len; k < sizeof dst; ++k) CHECK(dst[k] == 0x5A);

            zeroDspBuffer(dst + base, len);
            for (size_t k = 0; k < base; ++k) CHECK(dst[k] == 0x5A);
            for (size_t k = 0; k < len; ++k) CHECK(dst[base + k] == 0u);
            for (size_t k = base + len; k < sizeof dst; ++k) CHECK(dst[k] == 0x5A);
        }
    }
}

static void test_rc2_rc3_cold_start_and_non_overlap() {
    resetHarness();
    // Simulate CoreAudio startIO at t0.
    const uint64_t t0 = gHostTicks;
    native_ioa2_clock_reset(&gSpkClock, t0);
    gIoa2State.speaker_anchor_host = t0;
    gIoa2State.output_epoch = 1u;
    gIoa2State.speaker_running = 1u;
    gIoa2State.speaker_volume = 100u;

    // Seed recognizable non-zero frames in speaker_ring for the entire startup window.
    for (uint32_t f = 0; f < NATIVE_IOA2_RING_FRAMES; ++f) {
        gSpkRing[2 * f] = (int16_t)(1000 + (f & 0x3ff));
        gSpkRing[2 * f + 1] = (int16_t)(-1000 - (f & 0x3ff));
    }

    // Simulate 600 ms startup delay (amp bring-up) while ioa2TickCallback runs every 5 ms.
    // On 24 MHz (24000 ticks/ms), 600 ms = 28800 frames = 7.03 wraps.
    for (unsigned step = 0; step < 120; ++step) {
        gHostTicks += 5ULL * 24000ULL;
        native_ioa2_audio_tick();
    }
    CHECK(gSpkClock.wrap_count == 7u);
    CHECK(gSpkZts.size() == 7u);

    // startOutput() must pre-queue inFlightMax silent slots (zeroDspBuffer + cacheClean)
    // and NOT consume speaker_ring or advance ioa2OutReadPos.
    gCacheCleans.clear();
    startOutput();
    CHECK(gAudio.running && gAudio.inFlight == kInFlight);
    CHECK(gAudio.ioa2OutPriming);
    CHECK(!gAudio.ioa2OutSynced);
    CHECK(gCacheCleans.size() == kInFlight);
    for (uint32_t s = 0; s < kInFlight; ++s) {
        CHECK(gCacheCleans[s].ptr == gDmaBuf + s * kPeriodBytes);
        CHECK(gCacheCleans[s].len == kPeriodBytes);
        for (uint32_t b = 0; b < kPeriodBytes; ++b) {
            CHECK(gDmaBuf[s * kPeriodBytes + b] == 0u);
        }
    }
    // speaker_ring must still be untouched during priming!
    CHECK(gSpkRing[0] == 1000 && gSpkRing[2 * 4095] != 0);

    // Run 200 DSP periods (2.0 s = ~23.4 wraps) at exact 10 ms (480 frames = 240000 ticks).
    // Verify CoreAudio's write window [S+144, S+2192) is strictly disjoint from our read window,
    // consumed slots are zeroed, and ZTS advances continuously every 4096 frames with zero freeze.
    uint32_t nextSlot = 0;
    for (unsigned p = 0; p < 200; ++p) {
        gHostTicks += 480ULL * 500ULL; // +10 ms
        const uint64_t sExpected = ioa2FramesSince(t0, gHostTicks);

        // Model CoreAudio writing ahead into [S+144, S+1168) before DSP interrupt fires.
        for (uint64_t f = sExpected + 144u; f < sExpected + 1168u; ++f) {
            const uint32_t idx = (uint32_t)(f % NATIVE_IOA2_RING_FRAMES) * kChannels;
            gSpkRing[idx] = 12345;
            gSpkRing[idx + 1] = -12345;
        }

        const size_t cleansBefore = gCacheCleans.size();
        const ArAnswer wd = makeWriteDone(nextSlot);
        nextSlot = (nextSlot + 1u) % kSlots;
        handle(wd);

        CHECK(!gAudio.ioa2OutPriming);
        CHECK(gAudio.ioa2OutSynced);
        CHECK(gCacheCleans.size() == cleansBefore + 1u);

        // Just-consumed window was [readPos - 480, readPos).
        const int64_t consumedStart = gAudio.ioa2OutReadPos - (int64_t)kPeriodFrames;
        CHECK(consumedStart >= 0);
        // Must equal [S - 960, S - 480).
        CHECK(consumedStart == (int64_t)gAudio.ioa2OutDmaFrames - 2 * (int64_t)kPeriodFrames);
        // Strictly disjoint from CoreAudio's worst-case 2x1024 write window [S+144, S+2192) mod 4096!
        CHECK(modRangesDisjoint((uint64_t)consumedStart, kPeriodFrames,
                                gAudio.ioa2OutDmaFrames + 144u, 2048u,
                                NATIVE_IOA2_RING_FRAMES));
        // Zero-on-consume: every slot just read must now be 0 in speaker_ring!
        for (uint32_t i = 0; i < kPeriodFrames; ++i) {
            const uint32_t idx = (uint32_t)(((uint64_t)consumedStart + i) % NATIVE_IOA2_RING_FRAMES) * kChannels;
            CHECK(gSpkRing[idx] == 0 && gSpkRing[idx + 1] == 0);
        }
        // CoreAudio's newly written [S+144, S+1168) must remain completely intact (not clobbered)!
        for (uint64_t f = sExpected + 144u; f < sExpected + 1168u; ++f) {
            const uint32_t idx = (uint32_t)(f % NATIVE_IOA2_RING_FRAMES) * kChannels;
            CHECK(gSpkRing[idx] == 12345 && gSpkRing[idx + 1] == -12345);
        }
    }

    // Verify zero ZTS freeze across all ~30 wraps (7 fallback + 23 DMA wraps):
    CHECK(gSpkZts.size() >= 28u);
    CHECK(gSpkZts.back().from_dma);
    for (size_t i = 1; i < gSpkZts.size(); ++i) {
        CHECK(gSpkZts[i].sample_time == gSpkZts[i - 1].sample_time + NATIVE_IOA2_RING_FRAMES);
        const uint64_t dt = gSpkZts[i].host_time - gSpkZts[i - 1].host_time;
        const uint64_t nominal = (uint64_t)NATIVE_IOA2_RING_FRAMES * 500ULL; // 2,048,000 ticks
        const uint64_t diff = dt > nominal ? (dt - nominal) : (nominal - dt);
        // Tight continuity: within 2 ms (48000 ticks) of exact wrap period — zero 1..2.1 s freeze!
        CHECK(diff <= 48000ULL);
    }
    CHECK(native_audio_ring_peak == 12345u);
    CHECK((native_audio_service[7] & 0xffff) > 0);
}

static void test_rc3_warm_kkeepms_restart_and_silent_vol0() {
    resetHarness();
    // Session 1: cold start, run 100 periods (~1.0 s, out_frames = 48000).
    const uint64_t t1 = gHostTicks;
    native_ioa2_clock_reset(&gSpkClock, t1);
    gIoa2State.speaker_anchor_host = t1;
    gIoa2State.output_epoch = 1u;
    gIoa2State.speaker_running = 1u;
    gIoa2State.speaker_volume = 100u;

    startOutput();
    uint32_t nextSlot = 0;
    for (unsigned p = 0; p < 100; ++p) {
        gHostTicks += 480ULL * 500ULL;
        handle(makeWriteDone(nextSlot));
        nextSlot = (nextSlot + 1u) % kSlots;
    }
    CHECK(gCtl.out_frames == 48000u);

    // CoreAudio stops IO while AudioProbe keeps running (within 5 s kKeepMs).
    gIoa2State.speaker_running = 0u;
    for (unsigned p = 0; p < 150; ++p) {
        gHostTicks += 480ULL * 500ULL; // 1.5 s idle tail
        handle(makeWriteDone(nextSlot));
        nextSlot = (nextSlot + 1u) % kSlots;
    }
    CHECK(!gAudio.ioa2OutSynced);
    CHECK(gAudio.running); // still warm!

    // Session 2: warm startIO with Speaker vol == 0 (100% silent test verification)!
    gSpkZts.clear();
    native_audio_service[7] = 0;
    native_audio_ring_peak = 0;
    std::memset(gSpkRing, 0, sizeof gSpkRing);

    const uint64_t t2 = gHostTicks;
    native_ioa2_clock_reset(&gSpkClock, t2);
    gIoa2State.speaker_anchor_host = t2;
    gIoa2State.output_epoch = 2u;
    gIoa2State.speaker_volume = 0u; // STRICT DIGITAL MUTE
    gIoa2State.speaker_running = 1u;

    // Write unique non-zero marker at frame 0..2047 (CoreAudio initial write).
    for (uint32_t f = 0; f < 2048u; ++f) {
        gSpkRing[2 * f] = (int16_t)(2000 + f);
        gSpkRing[2 * f + 1] = (int16_t)(-2000 - f);
    }

    // First WRITE_DONE arrives only 5 ms (240 frames) after t2:
    // S_now = 240, ioa2OutReadPos = 240 - 960 = -720 (negative -> outputs silence without skipping frame 0!).
    gHostTicks += 240ULL * 500ULL;
    handle(makeWriteDone(nextSlot));
    nextSlot = (nextSlot + 1u) % kSlots;
    CHECK(gAudio.ioa2OutEpoch == 2u);
    CHECK(gAudio.ioa2OutDmaFrames == 240u); // NO jump to Session 1's 120000 out_frames!
    CHECK(gAudio.ioa2OutReadPos == -240);   // advanced from -720 by +480
    // Frame 0 must NOT have been consumed yet!
    CHECK(gSpkRing[0] == 2000);
    // And DSP buffer must be strictly 0!
    for (uint32_t b = 0; b < kPeriodBytes; ++b) {
        CHECK(gDmaBuf[gLastWriteSlot * kPeriodBytes + b] == 0u);
    }

    // Second WRITE_DONE (+10 ms, S = 720): consumes [-240, +240) -> [-240, 0) silence, [0, 240) read & zeroed!
    gHostTicks += 480ULL * 500ULL;
    handle(makeWriteDone(nextSlot));
    nextSlot = (nextSlot + 1u) % kSlots;
    CHECK(gAudio.ioa2OutDmaFrames == 720u);
    CHECK(gAudio.ioa2OutReadPos == 240);
    // Frame 0..239 consumed & zeroed; frame 240 untouched!
    CHECK(gSpkRing[0] == 0 && gSpkRing[2 * 239] == 0 && gSpkRing[2 * 240] == 2240);
    // With vol == 0: DSP output and post-Q15 peak are STRICTLY ZERO, while pre-Q15 ring_peak is non-zero!
    for (uint32_t b = 0; b < kPeriodBytes; ++b) {
        CHECK(gDmaBuf[gLastWriteSlot * kPeriodBytes + b] == 0u);
    }
    CHECK((native_audio_service[7] & 0xffff) == 0);
    CHECK(native_audio_ring_peak == 2239u);

    // Continue for 150 periods (~1.5 s = ~17.6 wraps) and assert smooth ZTS starting at wrap 1 = 4096.
    for (unsigned p = 0; p < 150; ++p) {
        gHostTicks += 480ULL * 500ULL;
        handle(makeWriteDone(nextSlot));
        nextSlot = (nextSlot + 1u) % kSlots;
    }
    CHECK(gSpkZts.size() >= 17u);
    CHECK(gSpkZts[0].sample_time == NATIVE_IOA2_RING_FRAMES); // started cleanly at wrap 1 (no jump!)
    for (size_t i = 1; i < gSpkZts.size(); ++i) {
        CHECK(gSpkZts[i].sample_time == gSpkZts[i - 1].sample_time + NATIVE_IOA2_RING_FRAMES);
        const uint64_t dt = gSpkZts[i].host_time - gSpkZts[i - 1].host_time;
        const uint64_t nominal = (uint64_t)NATIVE_IOA2_RING_FRAMES * 500ULL;
        const uint64_t diff = dt > nominal ? (dt - nominal) : (nominal - dt);
        CHECK(diff <= 48000ULL);
    }
}

static void test_hpmic_alignment_and_zts() {
    resetHarness();
    // Start HPMic with 250 ms startup delay (3 wraps) before startInput().
    const uint64_t tm0 = gHostTicks;
    native_ioa2_clock_reset(&gMicClock, tm0);
    gIoa2State.mic_anchor_host = tm0;
    gIoa2State.input_epoch = 1u;
    gIoa2State.mic_running = 1u;

    for (unsigned step = 0; step < 50; ++step) {
        gHostTicks += 5ULL * 24000ULL; // +250 ms = 12000 frames (2 wraps)
        native_ioa2_audio_tick();
    }
    CHECK(gMicClock.wrap_count == 2u);

    startInput();
    CHECK(gAudio.capturing && gAudio.capInFlight == kInFlight);
    CHECK(!gAudio.ioa2InSynced);

    // Feed 150 capture completions with alternating 478 / 480 frame short periods (matching real ADSP).
    uint32_t nextSlot = 0;
    for (unsigned p = 0; p < 150; ++p) {
        const uint32_t frames = (p % 3 == 0) ? 478u : 480u;
        gHostTicks += (uint64_t)frames * 500ULL;
        auto *capSrc = reinterpret_cast<int16_t *>(gDmaBuf + kCapOffset + nextSlot * kCapBytes);
        for (uint32_t i = 0; i < frames; ++i) capSrc[i] = (int16_t)(100 + ((p + i) & 0x7ff));

        const uint64_t expectedEnd = (p == 0) ? ioa2FramesSince(tm0, gHostTicks) : (gAudio.ioa2InDmaFrames + frames);
        const ArAnswer rd = makeReadDone(nextSlot, frames);
        nextSlot = (nextSlot + 1u) % kCapSlots;
        handle(rd);

        CHECK(gAudio.ioa2InSynced);
        CHECK(gAudio.ioa2InDmaFrames == expectedEnd);
        CHECK(gAudio.ioa2InWritePos == gAudio.ioa2InDmaFrames);
        // Verify latest captured sample landed at (expectedEnd - 1) % 4096 (aligned to mSampleTime, NOT capPos!).
        const uint32_t lastIdx = (uint32_t)((expectedEnd - 1u) % NATIVE_IOA2_RING_FRAMES);
        CHECK(gMicRing[lastIdx] == capSrc[frames - 1u]);
    }
    CHECK(gMicZts.size() >= 19u);
    for (size_t i = 1; i < gMicZts.size(); ++i) {
        CHECK(gMicZts[i].sample_time == gMicZts[i - 1].sample_time + NATIVE_IOA2_RING_FRAMES);
        const uint64_t dt = gMicZts[i].host_time - gMicZts[i - 1].host_time;
        const uint64_t nominal = (uint64_t)NATIVE_IOA2_RING_FRAMES * 500ULL;
        const uint64_t diff = dt > nominal ? (dt - nominal) : (nominal - dt);
        CHECK(diff <= 48000ULL);
    }

    // Warm HPMic epoch restart where first READ_DONE arrives only 4 ms (192 frames < 480) after anchor:
    gMicZts.clear();
    std::memset(gMicRing, 0, sizeof gMicRing);
    const uint64_t tm1 = gHostTicks;
    native_ioa2_clock_reset(&gMicClock, tm1);
    gIoa2State.mic_anchor_host = tm1;
    gIoa2State.input_epoch = 2u;
    gHostTicks += 192ULL * 500ULL;
    auto *capSrc = reinterpret_cast<int16_t *>(gDmaBuf + kCapOffset + nextSlot * kCapBytes);
    for (uint32_t i = 0; i < 480u; ++i) capSrc[i] = (int16_t)(5000 + i);
    handle(makeReadDone(nextSlot, 480u));
    CHECK(gAudio.ioa2InEpoch == 2u);
    CHECK(gAudio.ioa2InDmaFrames == 192u);
    CHECK(gAudio.ioa2InWritePos == 192u);
    // Tail 192 samples of capSrc (indices 288..479) land at mic_ring[0..191]; index 192 remains 0!
    CHECK(gMicRing[0] == (int16_t)(5000 + 288));
    CHECK(gMicRing[191] == (int16_t)(5000 + 479));
    CHECK(gMicRing[192] == 0);
}

int main() {
    test_rc1_dsp_copy_and_zero();
    test_rc2_rc3_cold_start_and_non_overlap();
    test_rc3_warm_kkeepms_restart_and_silent_vol0();
    test_hpmic_alignment_and_zts();
    std::printf("PASS audio probe host (RC1+RC2+RC3+HPMic): %u checks\n", gChecks);
    return 0;
}
'''


def main() -> int:
    check_source_contracts()
    signatures = (
        "void zeroDspBuffer(",
        "void copyToDspBuffer(",
        "uint64_t ioa2FramesSince(",
        "bool submit(",
        "void startOutput(",
        "void stopOutput() {",
        "bool askCapture(",
        "void startInput(",
        "void stopInput() {",
        "void captured(",
        "void handle(const ArAnswer &a) {",
    )
    cc = resolve_tool("CC", "clang")
    cxx = resolve_tool("CXX", "clang++")
    sdk = Path("/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk")
    sdk_flags = ["-isysroot", str(sdk)] if sdk.is_dir() else []

    with tempfile.TemporaryDirectory(prefix="sheng-audio-probe-") as tmp_s:
        out = Path(tmp_s)
        (out / "audio-probe-production.inc").write_text(
            "\n\n".join(extract_function(AUDIO_PROBE, s) for s in signatures) + "\n",
            encoding="utf-8",
        )
        harness = out / "audio_probe_host.cpp"
        harness.write_text(HARNESS_CPP, encoding="utf-8")

        common = [
            *sdk_flags,
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O1",
            "-g",
            "-fsanitize=address,undefined",
            "-I",
            str(PACKAGE),
            "-I",
            str(IOA2 / "include"),
        ]
        objects: list[str] = []
        for src_path in (
            PACKAGE / "ShengGpr.c",
            PACKAGE / "ShengAudioReach.c",
            PACKAGE / "ShengCs35l43.c",
            IOA2 / "src" / "NativeIOA2Core.c",
        ):
            obj = out / (src_path.stem + ".o")
            subprocess.run([cc, "-std=c11", *common, "-c", str(src_path), "-o", str(obj)], check=True)
            objects.append(str(obj))

        exe = out / "audio-probe-host"
        subprocess.run(
            [cxx, "-std=c++17", *common, "-Wno-unused-function", "-I", str(out), str(harness), *objects, "-o", str(exe)],
            check=True,
        )
        result = subprocess.run(
            [str(exe)],
            capture_output=True,
            text=True,
            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1"},
        )
        print(result.stdout.strip())
        if result.stderr:
            print(result.stderr, end="")
        if result.returncode != 0 or not result.stdout.startswith("PASS"):
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
