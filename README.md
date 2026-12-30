# UniXNU sheng

[中文](README.zh-CN.md)

Part of [UniXNU](https://github.com/UniXNU/UniXNU). Xiaomi Pad 6S Pro 12.4 (`sheng`, SM8550), based on [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common).

Target: **macOS 27.3 (`26C5035r`)** (16K CPU / 4K GPU hybrid, `NativeMetal`).
Local worktree alignment also targets **iPadOS 27.3.1 (`24C101`)** (16K CPU / 4K GPU hybrid, `NativeMetal` `19d7e70` + local fixes; synced upstream across `ArmCpu` `3c8744f`, `DarwinBoot` `e27fa7b`, `NativeIOA2Audio` `7811db0`, `GopFramebuffer` `526b52c`, `Adreno740` `9bf9160`, `Ath12kWifi` `73de387`, `QcomCamera` `8d4d131`, `QcomDwc3` `7a21e1b`; older iPadOS `26` / `17` remain unmaintained).

## Status (macOS 27.3)

| Feature | Status | Details |
| --- | --- | --- |
| CPU | ✅ Working | SM8550 8-core, 16K/4K hybrid, Edge, DVFS, DDR BCM, thermal |
| GPU | ✅ Working | Adreno 740 (`NativeMetal`), DCVS, LLCC |
| Internal Display | ✅ Working | 120 Hz dual-DSI, DPU 9.0 4-layer scanout, UBWC 4.0, HW VSync, backlight |
| External Display | ✅ Working | USB-C DP Alt-Mode, DPU 9.0 UBWC 4.0, HW VSync, hotplug |
| Video Decode | ✅ Working | `QcomIris` + VideoToolbox HW decode (H.264 / HEVC / VP9 / AV1) |
| Storage | ✅ Working | Native UFS root, persistent APFS Data |
| Touch | ✅ Working | Novatek SPI touch, palm rejection, wake & stuck-negative recovery, root-only KVM inject (verified live) |
| Keyboard & Input | ✅ Working | Pogo cover, trackpad, backlight, lid Hall, USB/BT keyboards & mice |
| USB-C & OTG | ✅ Working | DWC3 Device + xHCI Host/OTG (drives, docks, hubs), UCSI, PS5169 |
| Wi-Fi & Net | ✅ Working | WCN7850 2.4/5 GHz, AWDL, USB Ethernet, stale-cache rescan fix (verified live on 24C101) |
| AirDrop | ✅ Working | Everyone only |
| Bluetooth | ✅ Working | WCN7850 HCI, audio & HID |
| Audio & Mic | ✅ Working | 8-speaker Dolby/CS35L43 HAL, 4-mic SoundWire |
| Battery & Charge | ✅ Working | Dual-gauge, PD/MiPPS, official thermal & bypass, pogo coordination |
| Sleep & Wake | ✅ Working | Display standby, lid/power-button sleep & wake, core PSCI wait |
| Ambient Light | ✅ Working | QMI/SNS ALS auto-brightness |
| Touch ID | ✅ Working | Native Touch ID (FPC1020 + `NativeTouchID` / `sheng-biometricd`, auto TA extraction) |
| Buttons & LED | ✅ Working | Power/volume keys, status LED |
| Camera | ✅ Working | Virtual UVC 1.1 (`QcomCamera` via `cam=1`) |
| Apple Services | ✅ Working | Apple ID / iCloud, Mac App Store, AirPlay, Apple Music |

### Checking internal display layers

On macOS 27.3 (`26C5035r`), take two snapshots with
`sysctl -n kern.unixnu_disp_diag` during native video playback on the internal
panel. Compare the `[dpu9 layers]` **latched** counters for 0 through 4 layers.
Four layers are enabled by default (dedicated cursor in slot 3). The compositor can combine several windows into one surface.

The `[dpu9 motion]` row counts successful submissions. `flip` updates addresses,
`cursor` moves a pointer, `combined` moves the dedicated cursor and switches
desktop buffers in one flush, `video` moves a video plane, and `full` programs
the entire route. `split_crop` and `fallback` are subsets. A submission can
still be waiting for the panel. Check the latched counters separately.

The `[dpu9 video]` row counts video submissions and transitions off video.
After a flush, `done` requires the CTL bits to clear and both DSI links to
advance. `wait_left` and `wait_right` count submissions that waited on one
link. `catchup` counts cases where the slower link caught up while its peer
stayed still. Check `superseded` when a stop replaces a pending flush.

The sheng builder stages its own frontend for the pinned GopFramebuffer
`9c23b508` on `26C5035r`. It verifies the two source files before patching
build copies. When updating the pin, review the patch and both sets of
hashes in `scripts/sheng_dpu9_frontend.py`. The iPadOS build keeps the
shared frontend. Use `dpu-layers=1` for a single-layer comparison.

**Device retest pending.** With screen capture and mirroring off, play two
distinct native videos side by side, then in picture-in-picture, and move the
pointer. Compare the counters over each interval.

- `[planes in]` shows which slots received new surfaces and how many YUV
  requests were accepted. An unchanged YUV count can mean the application
  or compositor already combined the videos.
- `[planes out] desktop_pair_cursor` increases only on a confirmed frame
  with a panel-sized RGB layer, two distinct video backings and a small top
  RGB plane on slot 3. `active=f yuv=6` is one possible layout. These masks
  describe the last confirmed frame.
- `[video store]` counts fenced CPU writeback for updated NV12 and P010
  planes. Check for increases in `fail` or `stale` and watch `max_us` on
  high-resolution video.

On sheng, save a sample before and after each scene. Keep these files
private. The first line contains a boot identifier.

```sh
(sysctl kern.bootsessionuuid && sysctl -n kern.unixnu_disp_diag) > before.txt
# Exercise the scene, then run the second capture.
(sysctl kern.bootsessionuuid && sysctl -n kern.unixnu_disp_diag) > after.txt
```

On the host, run `python3 scripts/read-dpu9-frames.py before.txt after.txt`.
Exit 0 requires increases in `latched4`, `four_dual` and `desktop_pair_cursor`.
Exit 1 means the interval did not establish that combination. Exit 2 means
the samples cannot be compared. Check `store_fail`, `stale` and the visible
picture even when the counters confirm the layer combination.

Run the host checks from this repository with the pinned companion
checkouts in sibling directories. Pass `--gop` and `--kit` to the frontend
check for other checkout locations.

```sh
python3 scripts/check-sheng-dpu9-frontend-host.py
python3 scripts/check-dpu9-planar-host.py
python3 scripts/check-plane-diag-host.py
python3 scripts/check-dpu9-video-diag-host.py
python3 scripts/check-vmm-hide-policy-host.py
python3 scripts/check-sheng-dp-host.py
```

## Setup, CI Build, and Flashing

### 1. Fork and Select Release

Fork [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng). Run CI from the latest Release tag or `main`.

> **Note**: [configs/companion-pins.toml](configs/companion-pins.toml) pins `UniXNU`, `NativeMetal`, and `uefi-sheng` automatically, so leave `unixnu_ref` and `nativemetal_ref` empty.

### 2. Account, Seed, and Data Size

- **Username / Password**: Default admin is `unixnu` (auto-login, OOBE skipped). Set GitHub Secret `UNIXNU_LAB_PASSWORD` (defaults to `password`; change after login). Local builds accept `--user NAME:PASSWORD` in `make-macos-data-seed.py`.
- **Seed (optional)**: Input `unique_chip_id` or Secret `UNIXNU_UNIQUE_CHIP_ID` (8 hex digits, default `00000001`). `aks-data-identity=2` generates a unique AKS ID per device; a custom seed also sets unique Wi-Fi/BT MACs.
- **Data Size (`data_size_gib`)**: Default `210` GiB (`215` GiB on iPadOS 27). Set `data_size_gib` for dual-boot or partitions under 210 GiB (used when `init_data=true`).

### 3. Optional Proprietary Files

- **Fingerprint (optional)**: Extract signed `fpcsheng.mbn` + `keymint.mbn` (matching `firmware/fingerprint/manifest.json`) from your `sheng` dump. Place in `.cache/firmware/qcom/sm8550/sheng/` (local build) or `/private/var/ngpu/firmware/qcom/sm8550/sheng/` (on device), reboot, and enroll in `Xiaomi Fingerprint.app`.
- **Apple Music FairPlay (optional)**: Works via `MusicBridge` (EME) out of the box. For native FairPlay, extract `libCoreFP.so`, `libFPDIFor3P.so`, `libCoreADI.so`, `libCoreLSKD.so`, and `libstoreapi.so` from an `arm64-v8a` Android Apple Music APK to `/private/var/db/unixnu-corefp/lib/` on the tablet and reload `org.unixnu.corefp-helper`.

### 4. Official Apple IPSW and Root Image (First Install)

1. Download Apple's `UniversalMac_27.3_26C5035r_Restore.ipsw` (URL in `UniXNU/profiles/os/macos-27.3-26C5035r/profile.toml`).
2. Partition per the [dual-system guide](https://unixnu.com/porting/dual-system-partition) (or dedicate `userdata`).
3. Check out `UniXNU` at the commit pinned in `configs/companion-pins.toml` and build `userdata-root.img`:

```sh
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw --dry-run
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw
```

### 5. Run CI

In your fork: **Actions -> `package` -> Run workflow**, pick the latest Release tag or `main`, leave `unixnu_ref` and `nativemetal_ref` empty (pinned automatically by `configs/companion-pins.toml`), and set `os=macos`, `page_size=16k`, `ram` (`8gb`/`12gb`/`16gb`/`all`), `init_data=true`, and `data_size_gib` if needed. Download `images-macos-16k-*` (and optionally back up `installation-seed-macos-16k`).

### 6. Flash (Match RAM SKU)

```sh
# First install: flash root image
fastboot flash userdata out/sheng/macos-27.3-26C5035r/sheng_macos/userdata/userdata-root.img
fastboot reboot bootloader

# Pick boot-8gb.img / boot-12gb.img / boot-16gb.img matching your RAM SKU
fastboot boot boot-8gb.img
# Or flash active slot (boot_a / boot_b)
fastboot flash boot_a boot-8gb.img
```

## Record and License

Unattended testing notes: `scripts/run-sheng-unattended.sh` defaults to `BOOT_MODE=flash-boot-b` (with `current-slot=b` check and `UEFI_LOG=1` live CDC-ACM capture via `uefi-usb-log.py`) while keeping `fastboot boot` strictly for fastboot-boot-only Linux reader images; `scripts/build-uefi-sheng.sh` defaults to `SHENG_BOOT_GUARD=1`. On iPadOS 27.3.1 (`24C101`, verified baseline `e0224532...`; latest JB-enabled pending image `boot-12gb.img` `d22a727f...`), `FIX-07` (`audio=4`, no 150 s synthetic power-button lock), `FIX-08` (`CI_ENABLE_METAL_GPU="1"`, `CI_ENABLE_MPS="0"`, `FORCE_SOFTWARE_RENDERER="0"` on `iconservicesagent`, 42/42 Settings graphic icons OK), and `FIX-09` (`com.apple.siriactionsd` removed from `lite_jobs`, restoring Control Center Timer/Camera/Calculator icons) are live-verified; `FIX-10`/`FIX-11`/`FIX-12` add and live-verify stealth rootless jailbreak (`9f25dfa1...`) plus AppSync `24C101` (`2c463148...`, `appsync=true`, `jb=1`, `appsync=1`, `kernel_args=956 B`) under `/private/var/db/.sysdata.9c4e7a2b` and hidden app stage `.sysdata-apps` (no `/var/jb` on disk, kernel `namei()` prefix redirect scoped to root/JB/system callers, `#if !XNU_TARGET_OS_OSX`, fixed `unixnu-sh` `PATH`, Procursus + ElleKit 1.2 with `loader` neutralized + Sileo 2.5.1 + `iOSEnvCheck` running live in `UserApps` as a non-platform third-party app, see [tools/rootless-jb/](tools/rootless-jb/README.md)); `FIX-14` (`8d512538...`, live-verified, following `Allenwdk/UniXNU-uke`, superseding `FIX-13` `05bfd83b...`): `/chosen/display-rotation = 270` on `ipados-27.3.1-24C101` (`LegacyDisplayProbe.cpp` preserves ADT `display-rotation`), QuartzCore `MetalContext::get_surface` `text_fixup` (`.01 +0x3f8a61c`, `88101037` -> `1f2003d5` so render targets stay on physical `3048x2032` axes with zero CPU transpose, keeping UBWC `2`/multi-layer direct scanout intact), and `NativeHidInput.cpp` digitizer/edge-threshold rotation mapping from `/chosen/display-rotation` (`ShengLandscapeLayout.{dylib,plist}` removed; Lock Screen/4x6 Home/Control Center upright portrait and Honkai: Star Rail native full-screen landscape live-verified via KVM, `flips=14696 mapfail=0 copied=0`); `FIX-15` (live-verified) deploys [ShengFullScreenFix.m](tools/rootless-jb/src/ShengFullScreenFix.m) (`arm64e`, `--pagesize 16384`, SpringBoard-only, zero file logging) to disable iPad Classic Mode pillarbox letterboxing (`Honkai: Star Rail` side bars reduced from `72/68 phys px` to `0/0 phys px`); `FIX-16` (live-verified across full CoverSheet/sleep-wake/Rotation Lock/stealth matrix) deploys [ShengOrientationFix.m](tools/rootless-jb/src/ShengOrientationFix.m) + [sheng_orient_math.h](tools/rootless-jb/src/sheng_orient_math.h) via [build_orientation_fix.py](tools/rootless-jb/scripts/build_orientation_fix.py) (`arm64e`, `-Wl,-segalign,0x4000`, `--pagesize 16384`, SpringBoard-only, zero file logging; host ASan/UBSan tests in `scripts/check_orient_math.py`) to preserve upright natural landscape (`3` under `display-rotation = 270`) across respring, CoverSheet, and sleep/wake with Rotation Lock OFF while respecting Control Center Rotation Lock (portrait/landscape) and embedding a ready-to-activate `kern.unixnu_imu` 4-way hardware auto-rotation client. The latest unified `24C101` build (`boot-12gb.img` `c810d1a0...`, `90927104 B`, `kernel.macho` `94ded420...`, `payload.img` `53ae3193...`, `owner-trust.bundle` `73a3b1be...`, `kernel_args=951 B`, rollback archives `boot-12gb-07744b67.img` and `boot-12gb-8d512538.img` preserved) builds on the 5/8 live-verified `39cb352f...` run (Wi-Fi auto-connect `APPLE80211_IOC_RSSI_BOUNDS=106`, Apple ID 2FA via `X-Apple-I-SRL-NO` + non-destructive Anisette + `24C101` BAA hooks, silent Bilibili HD audio `4 ms` drift with `Device-GRE` `dc cvac` + `NativeIOA2Audio` wakeup + `kern.unixnu_audio_diag`, `ISS-12` widget YCbCr->BGRA8 compute CSC fix, Portrait-natural `FIX-17` IMU orientation `4f907587...` + GLINK lock + `fskitd` disable + `ISS-07` fix + `usbmux-forward.py` `--quiet` EIO resilience + global `0%` `BoMap` errors / `5-7x` faster `BoFree` / `-96%` `mem_bcm` churn) and adds 3 pending-verification fixes: `FIX-19` `BUG-1D/1E` (`kEnvPoolInfo` `0x19/69`, two-phase `sel 15`, empty-passcode ACM context), `FIX-22` `BUG-8b` (SM8550 DPU 9.0 `WB_2` `CTL_LAYER_EXT2/3/4` fix, `VBIF_RT` xin6, `native_dpu9_wb_diag[10]`, `native_adreno_clear_ubwc_by_anchor`, `ubwcStoreEntry` retain-before-publish, `native_legacy_direct_snapshot_ok`, `g_kvm_fb_lock`), and `FIX-23` `OPT-7` (`com.miHoYo.hkrpg` Shared-RT UBWC 4.0 `26.36 -> 46.76-47.54 FPS` / `-95%` `rdTP`, with A740 `HW-VSC` and `TILE6_3` mips restored default-off). On `c810d1a0...`, `BUG-2` Apple ID / iCloud full sign-in is now live-verified end-to-end: after GSA `o=init`/`o=complete` returned HTTP 200, `setup.icloud.com/setup/signin/v2/login` failed with HTTP 400 `x-apple-reason-code: 3005` (`bridge=0`); enabling `macos_nac_relay` (`build_macos_nac_relay.sh` updated with auto `MacOSX*.sdk` `-isysroot` detection) over an auto-reconnecting SSH `-R 19836:127.0.0.1:19836` tunnel with a `root:wheel 0644` `/private/var/db/unixnu-auth/nac_signer.conf` produced 3/3 valid NAC signatures (`533 B` / `1221 B`) and completed sign-in. For App Store, `macos_sapd_relay` (`build_macos_sapd_relay.sh`, `AMSMescal` `type=1` on `127.0.0.1:8099`) forwarded over the same SSH `-R` tunnel cleared `NSURLErrorDomain -1004` (`http://127.0.0.1:8099/sign`) and logged `128 -> 501 B` Mescal signatures plus `captured storefront apiToken (256 chars)` in `AppStore`, and the operator confirmed App Store opens. For App Store sign-in (`BUG-2c`: sign-in sheet closes without signing in; `55.tracev3` showed `accountsd[36]` `ACM constraint verification failed: -6` and `NSOSStatusErrorDomain -25330`), `FIX-24` adds zero-PII `KC interpose[accountsd]` and `ACD auth_native_done` observers to `ios_auth_compat.m` (host-verified `arm64e` 16K `CDHash=deaf1c7b...`, `__AUTH_CONST,__interpose` `size=0x20`, `6/6` tests PASS). Offline fixes `FIX-25` and `FIX-26` were built into `boot-12gb.img` (`8631fe07...`, `90931200 B`, `kernel.macho` `8798c6e8...`, `payload.img` `8e1b3f41...`, `gpuaddon.bin` `f0ba355f...`, `owner-trust.bundle` `162956a5...`, including `FIX-24`; flashed to `slot_b`; rollback `boot-12gb-c810d1a0.img` preserved): `FIX-25` widens `NativeIOA2Audio` from `-36..0 dB` to `-60..0 dB` (`0.60 dB/step`, `v=1: 541->35`, `v=6: 666->50`, `~22.6 dB` quieter at 1/16 step with `+18.5 dB` CS35L43 amp gain intact, verified `old_vol=False new_vol=True` in `kernel.macho`) and is **live-verified** (`IOAudio2Device` IOReg reports `start db value = -60 << 32` and `db per step = (60 << 32) / 100`; operator confirmed OK); `FIX-26` adds `dsb sy` + `nm_v2_resource_mark_cpu_written_range()` after UBWC 4.0 `0x1F` flag-plane init, defaults recycled non-UBWC textures to zero-init (`NM_V2_SKIP_POOL_ZERO=1` opt-in), excludes non-UBWC `NO_CPU_MAP` Private/Memoryless RTs from pooling, zeroes pooled `rot_iosurf_gpu` BOs, sets a `4 MiB` `RealtimeExecutor` worker stack, and fixes `ShengDpu9Backend.cpp` `kSsppSrcImgSize` (`(sy+sh)<<16|(sx+sw)`) and `kSsppMultirectOpV9 (0x170)` (host tests PASS; app-launch top-edge garbled blocks still reproduced on device and are archived as `ISS-15` in `TRACKING.md`, while the stack and DPU9 fixes remain kept; intermittent Bilibili HD black video plus `VtHost` `dfin` `-19092` timeout and 120 Hz `SID: 0x0` log spam are archived as `ISS-16`). `FIX-27` (`boot-12gb.img` `04c88c87...`, `90931200 B`, `payload.img` `3950be1c...`, clean base `gpuaddon.bin` `bedc9c7d...`, final `appsync-addon.bin` `7441a21b...`, `owner-trust.bundle` `5b8476d6...`, reusing `kernel.macho` `8798c6e8...`, `kernel_args=951 B`; flashed to `slot_b`; rollback `boot-12gb-8631fe07.img` preserved) scopes `MTLGPUFamilyApple4..7` advertisement in `NativeAdrenoMetalV2.mm` strictly to `com.apple.WebKit.GPU` (with `NM_V2_DISABLE_WEBKIT_GPU_APPLE_FAMILY` / `NM_V2_FORCE_WEBKIT_GPU_APPLE_FAMILY` overrides, keeping `supportsTileShaders=NO` / `supportsImageBlocks=NO` and non-WebKit.GPU apps isolated) and is **live-verified** on `https://ruanyoutech.com/test` in MobileSafari (**`2/35 · 23 fail` -> `35/35` ALL PASS, `0` fail** across WebGL 2, GLSL ES 3.00, FP16/FP32/HDR/sRGB/Depth24Stencil8/4x MSAA, ASTC/ETC2/BC/16x anisotropy, WebGPU Adapter/Compute/advanced features, and shader translation); Safari `rAF` `Measured Refresh: 60 Hz` while `IOMFB`/`CADisplay`/`CADisplayLink` run at true `120.00 Hz` is archived as `ISS-17` (`com.apple.mobilesafari.plist` restored clean). `FIX-28` v2 (`boot-12gb.img` `543e4069...`, `90927104 B`, `payload.img` `db0c884e...`, `kernel.macho` `97ccfa1c...`, clean base `gpuaddon.bin` `bedc9c7d...`, `owner-trust.bundle` `5b8476d6...`, rollback `boot-12gb-29e0dc06.img` preserved) is **live-verified** on `slot_b` for both root causes: (1) lowers `kCredTypePasscodeValidated (1)` TTL to `5 s` and always writes `kScopeGlobal` (mirroring to `kScopeContext` when resolved) so `LocalAuthenticationUIService` -> `coreauthd` `BiometricRatchetAuthentication` passes and `AKS sel=15` returns `0x0` (`has_passcode=0 locked=0 sls=3 epoch=3`, `/private/var/.unixnu-aks-keybag-v1` `slot0` `flags=0 gen=3`, `LocalAuthentication` `Disabled`, `appprotection` `Device has no passcode!`), and (2) swaps `kAksMsgLockStateChanged` (`0xe3ffd00d`) / `kAksMsgFirstUnlock` (`0xe3ffd00f`) with idempotent `Unlocked -> Locked` lock emission (eliminating the `First unlock occurred` storm and `sel=8` spam; `SpringBoardFoundation` cleanly logs `Revoking -> Locked -> Revoked`), plus adds `verified=`/`cleared=` ACM counters to `kern.unixnu_aks_diag` (all 4 host test suites incl. ASan/UBSan/TSan and arm64 0 FP/NEON PASS). Live testing also uncovered Root Cause 3: `keybagd` failed `KBChangeSystemNonSeSecret` with `Can't find EffaceableStorage kext!` after `sel=15` succeeded (causing a "密码更改失败" alert and stale 6-digit keypad vs 4-digit passcode mismatch). `FIX-28` v3 (built, flashed to `slot_b`, and **end-to-end live-verified**: `boot-12gb.img` `3f382f04...`, `90927104 B`, `payload.img` `5155990e...`, reusing `kernel.macho` `97ccfa1c...`, rollback `boot-12gb-543e4069.img` preserved) adds `"no-effaceable-storage" = 1` to `board.toml` `["adt"."defaults"."u32"]` (`IODeviceTree:/defaults` reports `<01000000>`) so `keybagd` saves `/private/var/keybags/*.kb` directly via atomic rename + `F_FULLFSYNC`: across 5 passcode enroll/change/remove cycles (`sel=15` x5 `0x0`, `sel=105` x5 `0x0`, `verified=20 cleared=17`, `epoch=7`) and 3 lock/unlock cycles (`Revoking -> Locked -> Revoked -> Unlocked`), `tracev3` shows zero `EffaceableStorage` / `unable to save bag` / `First unlock` storm errors and zero `.writing` leftovers (`systembag.kb` `4314 B`), and the operator confirmed full pass with zero "密码更改失败" alerts. On the same `3f382f04...` live image, `FIX-18` (`bright_save=0`, idle `d1=499`/`d2=595 MHz`, `m3` `0` err, `m4` `212.7 us`, `touch doze 57/0`, `ufs timeouts=0`, `LITE_JOBS_CLEAN`), `FIX-19`, `FIX-22` (`ubwc=2` `99.96%` non-black KVM, `touch_diag`/`disp_diag` `5/5`), and `FIX-23` (device `NativeAdrenoMetal` `c641153d...` `SHARED_RT_UBWC=True`/`_fsync=False`, muted `hkrpg` full-screen 3:2 clean, `+369 flips/~5s`, `mapfail=0`) are now **live-verified**; `FIX-17` Phase B kernel IMU sampling and screen-off `on=0` pause are verified (4-way hand tilt pending), alongside `FIX-01` (palm press), `FIX-03` (panic drill), and `FIX-24` (interactive App Store login). Note: on `24C101`, `iOSEnvCheck`, `Clash` (`com.hako.network`), and `Chrome` (`com.google.chrome.ios`) were installed cleanly via `InstallCoordination` (`+[IXAppInstallCoordinator installApplication:consumeSource:options:legacyProgressBlock:completion:]`) and persisted across reboot. The zero-dependency Tailscale unattended console lives in [tools/unattended-console/](tools/unattended-console/README.md) (Phase 1-5 live-verified including root-only kernel KVM, `FIX-05` Dropbear root login, `FIX-06` 16B/8B/4B ASCII decode + user-activity tickle, and `jobs.py` `RLock` re-entrant fix; Tailnet-only `https://dctc1494-macos.taildaec0a.ts.net:8787`, declarative `features.toml` verified via `scripts/check-console-sync.py`). The latest unified `24C101` build (`boot-12gb.img` `b7034739...`, `91713536 B`, `kernel.macho` `1d182cf0...`, `payload.img` `862bdee7...`, clean base `runtime/gpuaddon.bin` `bedc9c7d...`, `runtime/owner-trust.bundle` `5b8476d6...`, rollback backups `boot-12gb-45b53b48.img`, `boot-12gb-dd3099d5.img`, `boot-12gb-4b3e9d88.img`, `boot-12gb-934d0ca7.img`, and `boot-12gb-3f382f04.img` preserved) builds on `45b53b48...` with **`FIX-31` (`VtParavirt.cpp` `NativeSandboxGrantProcess = "*"`)**, allowing sandboxed processes without the user-client entitlement (notably `com.apple.WebKit.GPU` for `ruanyoutech.com/test/` `navigator.mediaCapabilities.decodingInfo()`) to open `AppleVideoToolboxParavirtualizationUserClient` (`buffers()` maps in-kernel via `createMappingInTask`, no XNU patch needed); unentitled probes now report `VTCopyVideoDecoderList` `count=21` (5 `paravirtualized:UniXNU` entries `hw=1 rate=400`), `VTIsHardwareDecodeSupported` `avc1=1 hvc1=1 hev1=1 vp09=1 av01=1` (after `vp09` supplemental registration), and zero MACF denials (awaiting MobileSafari page reload verification). Prior `FIX-29` (Touch ID auto-unlock, archived pending live check), `FIX-30` (4-codec `QcomIris` HW decode, live-verified 21/21 streams PASS), and `FIX-31` (`VtParavirt.cpp` `NativeSandboxGrantProcess = "*"`, unblocking `com.apple.WebKit.GPU` and restoring `H.264 HW` / `VP9 HW` in `ruanyoutech.com/test/`) remain intact. Latest `24C101` build (`boot-12gb.img` `cb8a846c...`, `91717632 B`, `kernel.macho` `97eb5cb4...`, `payload.img` `78250717...`; backup `boot-12gb-b7034739.img` preserved) adds `FIX-32` (`VtHost.cpp` `vtpv` `dcap` handler, returning honest SM8550 capability dicts for `avc1` 66/77/100, `hvc1`/`hev1` 1/2, and `av01` 0 4:2:0 8/10-bit to `VTCopyHEVCDecoderCapabilitiesDictionary()` / `VTCopyAV1DecoderCapabilitiesDictionary()`, and `-12900` for unsupported codecs like `dvh1`); `vt_caps_probe` now reports `HEVC` `VTSupportedProfiles=(1,2)` and `AV1` `VTSupportedProfiles=(0)` with `VTIsHardwareAccelerated=1`; user reload of `https://ruanyoutech.com/test/` confirmed `H.264 HW  HEVC HW  VP9 HW  AV1 SW` (`FIX-31` and `FIX-32` HEVC verified; remaining `AV1 SW` archived as `ISS-18`). See [TRACKING.md](TRACKING.md) for known issues, pending fixes, and TODOs, and [porting.toml](porting.toml) for subsystem records. Licensed under [BSD-2-Clause-Patent](LICENSE).
