# sheng Tailscale Unattended Console (Phase 1–5)

Zero-dependency control panel (Python 3.14 stdlib + vanilla responsive HTML/CSS/ES6) for Xiaomi Pad 6S Pro (`sheng`).

## Access & Security

- **Local listen**: `127.0.0.1:8787` (refuses non-loopback bind)
- **Tailscale exposure**: `https://dctc1494-macos.taildaec0a.ts.net:8787` (**tailnet only**, separate from port 443 Funnel)
- **Token file**: `~/.config/unixnu-console/token` (`0600`, auto-generated 32-byte hex; used via `Authorization: Bearer` or `HttpOnly; SameSite=Strict` cookie)
- **Hard-coded safety gate (`safety.py`)**: `fastboot flash` is restricted strictly to `boot_b` with `current-slot == b`, `ANDROID!` header v4, and non-`linux-log` check; `fastboot boot` is restricted strictly to `*linux-log*.img`; `dtbo_b`, `slot_a`, `*_a`, `erase`, `format`, `set_active`, and `oem` are permanently blocked.
- **Audit log**: `state/audit.jsonl` (git-ignored)

## Layout

- `server.py` — HTTP/SSE backend, auth, CSRF/Host/Origin checks, rate limiter, REST API
- `features.toml` — declarative registry of all 42 sysctls (including 3 root-only Phase 5 KVM sysctls), 11 host tests, 2 build actions, and 7 `unixnu-sh` presets
- `kvm.py` — host-side KVM bridge (`kern.unixnu_fb_frame` SHFB parser + `zlib`, SSH `ControlMaster`, normalized rotation coordinate mapping, touch/button/gesture injection)
- `safety.py` — hard-coded flashing, sysctl, and shell validators
- `images.py` — image discovery (`UniXNU/out/sheng/*/*/boot/*.img` + `state/archive/`), archiving, notes, `known-good` pointer
- `device.py` — 5-state probe (`FASTBOOT`/`UEFI_USB_LOG`/`LINUX_LOG`/`IPADOS_ONLINE`/`OFFLINE`), `usbmux-forward.py`, `root@127.0.0.1:12222` SSH, UEFI CDC-ACM commands, 40×60 touch & Wi-Fi parsers
- `jobs.py` — global mutation lock, SSE `EventHub`, persistent `uefi-usb-log.py` streamer, `audit.jsonl`
- `static/` — responsive dark UI (PC sidebar + mobile bottom bar), 40×60 touch heatmap Canvas, SSE log viewer with host-side filtering & highlight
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
