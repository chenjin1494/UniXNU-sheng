# sheng Tailscale Unattended Console (Phase 1–5)

Zero-dependency control panel (Python 3.14 stdlib + vanilla responsive HTML/CSS/ES6) for Xiaomi Pad 6S Pro (`sheng`).

## Access & Security

- **Local listen**: `127.0.0.1:8787` (refuses non-loopback bind)
- **Tailscale exposure**: `https://dctc1494-macos.taildaec0a.ts.net:8787` (**tailnet only**, separate from port 443 Funnel)
- **Token file**: `~/.config/unixnu-console/token` (`0600`, auto-generated 32-byte hex; used via `Authorization: Bearer` or `HttpOnly; SameSite=Strict` cookie)
- **Hard-coded safety gate (`safety.py`)**: `fastboot flash` is restricted strictly to `boot_b` with `current-slot == b`, `ANDROID!` header v4, and non-`linux-log` check; `fastboot boot` is restricted strictly to `*linux-log*.img`; `dtbo_b`, `slot_a`, `*_a`, `erase`, `format`, `set_active`, and `oem` are permanently blocked.
- **Audit log**: `state/audit.jsonl` (git-ignored)

## Layout

- `server.py` — HTTP/SSE backend, auth, CSRF/Host/Origin checks, rate limiter, REST API (incl. `/api/xnusu/*`, `/api/sysctl-batch`, `/api/device/quick-health`, `/api/kvm/frame-hd?download=1`), and AGENTS.md-compliant incremental build commands
- `features.toml` — declarative registry of all 45 sysctls (including 4 root-only KVM sysctls), 17 host tests (incl. `console-unit` & `xnusu-host`), 2 build actions, and 11 `unixnu-sh` presets
- `kvm.py` — host-side KVM bridge (`kern.unixnu_fb_frame` / `kern.unixnu_fb_frame_hd` SHFB parser + `zlib`, HD PNG flip-count cache, SSH `ControlMaster`, normalized rotation coordinate mapping, touch/button/gesture injection)
- `safety.py` — hard-coded flashing, sysctl, and shell validators
- `images.py` — image discovery (`UniXNU/out/sheng/*/*/boot/*.img` + `state/archive/`), archiving, notes, `known-good` pointer
- `device.py` — low-overhead 5-state probe (`FASTBOOT`/`UEFI_USB_LOG`/`LINUX_LOG`/`IPADOS_ONLINE`/`OFFLINE`, skips redundant `ioreg -l` / `fastboot` when online), shared SSH `ControlMaster`, `usbmux-forward.py`, batch sysctl reader, allow-listed XnuSU control bridge, 40×60 touch & Wi-Fi/XnuSU parsers
- `jobs.py` — global mutation lock, persistent `state/jobs/index.json` history across restarts, SSE `EventHub`, persistent `uefi-usb-log.py` streamer, `audit.jsonl`
- `static/` — responsive dark UI (PC sidebar + mobile bottom bar), SSE connection indicator, XnuSU stealth/module control panel, HD KVM screenshot & coalesced pointer queue + touch ripple + fullscreen shortcuts, incremental SSE log rendering, sysctl search & batch read, modal dialogs, 40×60 touch heatmap Canvas
- `launchd/` — `org.unixnu.console.plist` (`caffeinate -is`) + `install-launchd.sh`
- `test_console.py` — host-only unit tests

## Usage

```sh
# Install / reload LaunchAgent and enable Tailnet-only HTTPS :8787
bash tools/unattended-console/launchd/install-launchd.sh

# Verify declarative registry alignment and host unit tests
python3 scripts/check-console-sync.py
python3 tools/unattended-console/test_console.py

# Disable Tailscale serve on :8787 (does not affect :443 Funnel)
/Applications/Tailscale.app/Contents/MacOS/Tailscale serve --https=8787 off
```

Note: on the Mac host itself, if a local TUN fake-IP proxy intercepts `*.ts.net` DNS, open `http://127.0.0.1:8787` locally (or pass `--resolve dctc1494-macos.taildaec0a.ts.net:8787:100.114.93.121` to `curl`). Remote Tailnet devices (`huawei-pura-70-pro`) connect directly to `https://dctc1494-macos.taildaec0a.ts.net:8787`.
