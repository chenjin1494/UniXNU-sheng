# Stealth Rootless Jailbreak Tooling (`sheng`, iPadOS 27.3.1 / `24C101`)

Adapted strictly for jailbreak-only support on `sheng` (`xnu-12377.121.6`, `arm64e`, **16 KiB CPU pages**).
Unrelated patches (timebase, display/rotation, GPU, audio, FairPlay/AppStore/AMS) are intentionally excluded.

## Stealth Root Directory

- **Physical root**: `/private/var/db/.sysdata.9c4e7a2b` (short alias `/var/db/.sysdata.9c4e7a2b`)
- **Hidden app staging dir**: `/private/var/containers/Bundle/Application/.sysdata-apps`
- **No `/var/jb` or `/private/var/jb` exists on disk.**
- **Kernel `namei()` / symlink prefix redirect** (in `sheng-rootless-jb.patch`, `#if !XNU_TARGET_OS_OSX`, gated by `jb=1`): rewrites virtual `/var/jb` and `/private/var/jb` strictly in kernel memory to `/private/var/db/.sysdata.9c4e7a2b` only for `uid == 0`, binaries under the stealth root or `.sysdata-apps`, and system paths (`/System/`, `/Applications/`, `/usr/`). Third-party App Store apps continue to receive `ENOENT`.

## Build & Deploy

```bash
python3 UniXNU-sheng/tools/rootless-jb/scripts/build.py
python3 UniXNU-sheng/tools/rootless-jb/scripts/deploy.py --stage-only
python3 UniXNU-sheng/tools/rootless-jb/scripts/bootstrap.py --downloads <dir> --port 12222
```

- `UniXNUTweakLoader.dylib` is built as a **FAT (`arm64` + `arm64e`)** dylib with `-Wl,-segalign,0x4000` and signed `--pagesize 16384`, so both `arm64e` system processes (`SpringBoard`, `Preferences`) and `arm64` third-party apps can load it.
- `jb-uicache`, `jbinit.sh` (native `arm64e` Mach-O executable, auto-registers `.sysdata-apps` asynchronously at boot), and `jbctl` (`safemode [on|off|status]` / `respring`) are built for `arm64e-apple-ios27.0` and signed `--pagesize 16384`.
- `bootstrap.py` rewrites all 42 `/var/jb` symlinks inside Procursus bootstrap to `/private/var/db/.sysdata.9c4e7a2b`, neutralizes `ellekit.postinst` / `ellekit/loader` (preventing launchd hooks), registers the virtual `firmware` (`27.3.1`) status entry (Procursus `firmware` tool checks `//var/jb/...`), stages `Sileo.app` into `.sysdata-apps` (owned by `_installd:_installd`, `giveMeRoot` symlinked and `04755` `root:wheel`), and registers it via `jb-uicache --register-disk`.
- `scripts/build_fullscreen_fix.py` builds `ShengFullScreenFix.dylib` (`arm64e`, `-Wl,-segalign,0x4000`, `--pagesize 16384`, `Filter.Bundles = ["com.apple.springboard"]`, zero file logging) from `src/ShengFullScreenFix.m`: disables iPad Classic Mode 4:3/pillarbox letterboxing (`SBApplicationInfo disablesClassicMode`, `SBApplication isClassic/_classicMode/_defaultClassicMode`) for apps supporting `UIDeviceFamily = 2` on `sheng`'s 3:2 (`3048×2032`) panel.
- `scripts/build_orientation_fix.py` builds (and with `--deploy [--respring] [--usbmux]` deploys to `/private/var/db/.sysdata.9c4e7a2b/usr/lib/TweakInject/`) `ShengOrientationFix.dylib` (`arm64e`, `-Wl,-segalign,0x4000`, `--pagesize 16384`, `Filter.Bundles = ["com.apple.springboard"]`, zero file logging) from `src/ShengOrientationFix.m` + `src/sheng_orient_math.h` (pure-C11 integer orientation math + `kern.unixnu_imu` parser, verified with ASan/UBSan via `scripts/check_orient_math.py` / `tests/orient_math_host.c`): preserves upright horizontal landscape (`3`, `UIInterfaceOrientationLandscapeRight` / `UIDeviceOrientationLandscapeLeft` under `display-rotation = 270`) across respring, CoverSheet, and power-button/deep-sleep wake on `24C101` (`FIX-16`, live-verified), distinguishes FaceUp/FaceDown (`5`/`6`) from `0` (Unknown) and `1..4`, respects Control Center Rotation Lock (portrait or landscape), prevents temporary portrait-only foreground apps from poisoning Lock/Home Screen orientation when unlocked, and includes a ready-to-activate 200 ms `kern.unixnu_imu` 4-way hardware auto-rotation feeder (pauses on screen-off via `backlightController:didTransitionToBacklightState:source:`, gracefully stops on `ENOENT` on pre-IMU kernels, and feeds live transitions via `SBFDevicePoseProvider -accelerometer:didChangeDeviceOrientation:` once the Phase-B kernel IMU module is enabled).
- `scripts/build_landscape_layout.py` builds `ShengLandscapeLayout.dylib` (`arm64e`, `--pagesize 16384`, `Filter.Bundles = ["com.apple.springboard"]`) from `src/ShengLandscapeLayout.m`: kept for historical `FIX-13` reference; **removed from device `TweakInject`** after `FIX-14` (`display-rotation = 270`).
