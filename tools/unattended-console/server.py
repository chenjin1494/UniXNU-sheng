#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Zero-dependency HTTP/SSE backend for the sheng Tailscale unattended console.

Binds strictly to 127.0.0.1:8787 (exposed only via Tailnet-private
`tailscale serve --bg --https=8787 http://127.0.0.1:8787`, never Funnel).
"""
from __future__ import annotations

import base64
import hmac
import json
import mimetypes
import os
import queue
import re
import secrets
import shlex
import subprocess
import sys
import threading
import time
import tomllib
from collections import defaultdict, deque
from http import HTTPStatus
from http.cookies import SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlparse

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from device import DeviceBridge, parse_touch_diag, parse_wifi_diag  # noqa: E402
from images import ImageStore  # noqa: E402
from jobs import EventHub, JobManager  # noqa: E402
from kvm import KvmBridge  # noqa: E402
from safety import (  # noqa: E402
    SafetyError,
    build_safe_fastboot_boot_reader_cmd,
    build_safe_fastboot_flash_cmd,
    sanitize_single_shell_cmd,
    validate_flash_boot_b,
    validate_linux_reader,
    validate_sysctl_write,
)

SHENG_ROOT = HERE.parents[1]
WORKSPACE_ROOT = SHENG_ROOT.parent
UNIXNU_ROOT = WORKSPACE_ROOT / "UniXNU"
STATIC_DIR = HERE / "static"
FEATURES_PATH = HERE / "features.toml"
STATE_DIR = Path(os.environ.get("CONSOLE_STATE_DIR", HERE / "state")).resolve()
TOKEN_FILE = Path(os.environ.get("CONSOLE_TOKEN_FILE", Path.home() / ".config" / "unixnu-console" / "token"))
COOKIE_NAME = "unixnu_console_token"

DEFAULT_ALLOWED_HOSTS = {
    "127.0.0.1",
    "localhost",
    "100.114.93.121",
    "dctc1494-macos.taildaec0a.ts.net",
}

GROUP_META = [
    {"id": "input", "label": "触控与传感器"},
    {"id": "network", "label": "Wi-Fi 与网络"},
    {"id": "display", "label": "显示与 GPU"},
    {"id": "power", "label": "CPU / 电源 / 存储"},
    {"id": "system", "label": "系统与安全"},
]

OS_PROFILE = "ipados-27.3.1-24C101"
VARIANT_DIR = UNIXNU_ROOT / "out" / "sheng" / OS_PROFILE / "sheng_ipados27"
IPSW_PATH = WORKSPACE_ROOT / "iPad17,1,iPad17,2,iPad17,3,iPad17,4_27.3.1_24C101_Restore.ipsw"
UEFI_PATH = WORKSPACE_ROOT / "uefi-sheng"


def load_or_create_token(path: Path) -> str:
    env_tok = os.environ.get("CONSOLE_TOKEN", "").strip()
    if env_tok:
        return env_tok
    if path.is_file():
        tok = path.read_text(encoding="utf-8").strip()
        if len(tok) >= 32:
            return tok
    path.parent.mkdir(parents=True, exist_ok=True)
    os.chmod(path.parent, 0o700)
    tok = secrets.token_hex(32)
    path.write_text(tok + "\n", encoding="utf-8")
    os.chmod(path, 0o600)
    return tok


class RateLimiter:
    def __init__(self, max_failures: int = 8, window_sec: float = 60.0) -> None:
        self.max_failures = max_failures
        self.window_sec = window_sec
        self._lock = threading.Lock()
        self._failures: dict[str, deque[float]] = defaultdict(deque)

    def _prune(self, ip: str, now: float) -> deque[float]:
        dq = self._failures[ip]
        while dq and now - dq[0] > self.window_sec:
            dq.popleft()
        return dq

    def is_blocked(self, ip: str) -> bool:
        with self._lock:
            return len(self._prune(ip, time.monotonic())) >= self.max_failures

    def record_failure(self, ip: str) -> None:
        with self._lock:
            self._prune(ip, time.monotonic()).append(time.monotonic())

    def reset(self, ip: str) -> None:
        with self._lock:
            self._failures.pop(ip, None)


class FeatureRegistry:
    def __init__(self, path: Path) -> None:
        self.path = path
        self._lock = threading.Lock()
        self._mtime = 0.0
        self._data: dict = {}
        self.reload(force=True)

    def reload(self, force: bool = False) -> dict:
        with self._lock:
            st = self.path.stat()
            if force or st.st_mtime != self._mtime:
                self._data = tomllib.loads(self.path.read_text(encoding="utf-8"))
                self._mtime = st.st_mtime
            return self._data

    def get(self) -> dict:
        return self.reload(force=False)

    def find_sysctl(self, name: str) -> dict | None:
        for entry in self.get().get("sysctl", []):
            if entry["name"] == name:
                return entry
        return None

    def find_test(self, test_id: str) -> dict | None:
        for entry in self.get().get("test", []):
            if entry["id"] == test_id:
                return entry
        return None

    def find_build(self, build_id: str) -> dict | None:
        for entry in self.get().get("build", []):
            if entry["id"] == build_id:
                return entry
        return None


class ConsoleApp:
    def __init__(self, listen_host: str, listen_port: int, token: str, state_dir: Path) -> None:
        self.listen_host = listen_host
        self.listen_port = listen_port
        self.token = token
        self.started_at = time.time()
        self.state_dir = state_dir
        self.state_dir.mkdir(parents=True, exist_ok=True)
        self.linux_logs_dir = self.state_dir / "linux-logs"
        self.linux_logs_dir.mkdir(parents=True, exist_ok=True)
        self.uefi_logs_dir = self.state_dir / "uefi-logs"
        self.uefi_logs_dir.mkdir(parents=True, exist_ok=True)

        self.registry = FeatureRegistry(FEATURES_PATH)
        self.hub = EventHub()
        self.jobs = JobManager(self.state_dir, self.hub)
        self.images = ImageStore(WORKSPACE_ROOT, self.state_dir)
        self.device = DeviceBridge(WORKSPACE_ROOT)
        self.kvm = KvmBridge(self.device)
        self.limiter = RateLimiter()

        extra_hosts = {
            h.strip().lower()
            for h in os.environ.get("CONSOLE_ALLOWED_HOSTS", "").split(",")
            if h.strip()
        }
        self.allowed_hosts = DEFAULT_ALLOWED_HOSTS | extra_hosts
        self._watcher_stop = threading.Event()
        self._last_status_sig = ""
        self._sse_count = 0
        self._sse_lock = threading.Lock()

    def host_allowed(self, host_header: str) -> bool:
        if not host_header:
            return True
        host = host_header.strip().lower()
        if host.startswith("["):
            host = host.split("]", 1)[0].lstrip("[")
        elif ":" in host:
            host = host.split(":", 1)[0]
        if host in self.allowed_hosts:
            return True
        if host.endswith(".ts.net"):
            return True
        return False

    def origin_allowed(self, origin: str, host_header: str) -> bool:
        if not origin:
            return True
        parsed = urlparse(origin)
        if parsed.scheme not in ("http", "https") or not parsed.hostname:
            return False
        oh = parsed.hostname.lower()
        if not self.host_allowed(oh):
            return False
        if host_header:
            hh = host_header.strip().lower().split(":", 1)[0]
            if hh and oh != hh and not (oh in ("127.0.0.1", "localhost") and hh in ("127.0.0.1", "localhost")):
                return False
        return True

    def inc_sse(self, delta: int) -> None:
        with self._sse_lock:
            self._sse_count = max(0, self._sse_count + delta)

    def start_watcher(self) -> None:
        def _loop() -> None:
            while not self._watcher_stop.is_set():
                with self._sse_lock:
                    watching = self._sse_count > 0
                if watching:
                    try:
                        snap = self.build_status(force=False)
                        sig = json.dumps(
                            {
                                "state": snap["device"]["state"],
                                "slot": snap["device"]["current_slot"],
                                "serial": snap["device"]["fastboot_serial"],
                                "usbmux": snap["device"]["usbmux"]["port_open"],
                                "uefi_log": snap["uefi_log"]["running"],
                                "job": snap["active_job"]["id"] if snap["active_job"] else None,
                            },
                            sort_keys=True,
                        )
                        if sig != self._last_status_sig:
                            self._last_status_sig = sig
                            self.hub.publish("status", snap)
                    except Exception:
                        pass
                self._watcher_stop.wait(3.0)

        threading.Thread(target=_loop, daemon=True, name="status-watcher").start()

    def build_status(self, force: bool = False) -> dict:
        kg = self.images.get_known_good()
        return {
            "device": self.device.probe_state(force=force),
            "active_job": self.jobs.active_job(),
            "uefi_log": self.jobs.uefi_log_status(),
            "known_good": str(kg) if kg else None,
            "uptime_sec": int(time.time() - self.started_at),
            "listen": f"{self.listen_host}:{self.listen_port}",
            "tailscale_port": self.registry.get().get("console", {}).get("tailscale_serve_port", 8787),
        }

    def list_linux_logs(self) -> list[dict]:
        items: list[dict] = []
        for label, base in (("console", self.linux_logs_dir), ("sheng-logs", SHENG_ROOT / "build" / "sheng-logs")):
            if not base.is_dir():
                continue
            for entry in sorted(base.iterdir(), key=lambda p: p.stat().st_mtime, reverse=True):
                if entry.is_dir():
                    files = sorted(f.name for f in entry.iterdir() if f.is_file())
                    hdr_path = entry / "header.txt"
                    tag = ""
                    if hdr_path.is_file():
                        for line in hdr_path.read_text(errors="replace").splitlines():
                            if line.startswith("tag="):
                                tag = line[4:]
                                break
                    items.append(
                        {
                            "source": label,
                            "name": entry.name,
                            "mtime": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(entry.stat().st_mtime)),
                            "tag": tag,
                            "files": files,
                        }
                    )
        return items[:40]

    def resolve_linux_log_file(self, source: str, dirname: str, filename: str) -> Path:
        base_map = {
            "console": self.linux_logs_dir.resolve(),
            "sheng-logs": (SHENG_ROOT / "build" / "sheng-logs").resolve(),
        }
        if source not in base_map:
            raise SafetyError("Invalid log source")
        if not re.fullmatch(r"[A-Za-z0-9._-]+", dirname) or not re.fullmatch(r"[A-Za-z0-9._-]+", filename):
            raise SafetyError("Invalid log path")
        target = (base_map[source] / dirname / filename).resolve()
        target.relative_to(base_map[source])
        if not target.is_file():
            raise FileNotFoundError(target.name)
        return target

    def list_uefi_logs(self) -> list[dict]:
        items = []
        for p in sorted(self.uefi_logs_dir.glob("*.log"), key=lambda x: x.stat().st_mtime, reverse=True)[:30]:
            st = p.stat()
            items.append(
                {
                    "name": p.name,
                    "size": st.st_size,
                    "mtime": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)),
                }
            )
        return items

    def git_status_summary(self) -> list[dict]:
        repos = [
            ("UniXNU-sheng", SHENG_ROOT),
            ("UniXNU", UNIXNU_ROOT),
            ("XnuSU", WORKSPACE_ROOT / "XnuSU"),
            ("iOS-Env-Check", WORKSPACE_ROOT / "iOS-Env-Check"),
            ("ShengNovatekTouch", SHENG_ROOT / "drivers" / "ShengNovatekTouch"),
            ("Ath12kWifi", SHENG_ROOT / "drivers" / "Ath12kWifi"),
            ("QcaBluetooth", SHENG_ROOT / "drivers" / "QcaBluetooth"),
        ]
        result = []
        for name, path in repos:
            if not (path / ".git").exists():
                continue
            try:
                proc = subprocess.run(
                    ["git", "-C", str(path), "status", "-s", "--branch"],
                    capture_output=True,
                    text=True,
                    timeout=5,
                )
                lines = proc.stdout.splitlines()
                branch = lines[0] if lines else ""
                changes = lines[1:40]
                result.append({"repo": name, "branch": branch, "changes": changes, "total_changes": max(0, len(lines) - 1)})
            except Exception as exc:
                result.append({"repo": name, "error": str(exc)})
        return result

    def build_command_for(self, build_id: str) -> tuple[list[str], Path, str]:
        if build_id == "build-kernel":
            cmd = [
                "bash",
                "-c",
                "set -euo pipefail; unset SDKROOT; "
                'if ! command -v llvm-objcopy >/dev/null 2>&1 && [ -d /opt/local/libexec/llvm-23/bin ]; then '
                'export PATH="$PATH:/opt/local/libexec/llvm-23/bin"; fi; '
                "export SHENG_RAM_GB=12 UNIXNU_REUSE_FILESET_REFERENCE=1 JOBS=12; "
                f"./unixnu kernel -D ../UniXNU-sheng --os {OS_PROFILE} "
                f"--uefi {shlex.quote(str(UEFI_PATH))} --ipsw {shlex.quote(str(IPSW_PATH))}",
            ]
            return cmd, UNIXNU_ROOT, f"增量编译内核 ({OS_PROFILE})"
        if build_id == "build-payload-bootimg":
            helper = f"""
import json, pathlib, shutil, subprocess, sys, hashlib
out = pathlib.Path({str(VARIANT_DIR)!r})
unixnu_dir = pathlib.Path({str(UNIXNU_ROOT)!r})
runtime = out / "runtime"
inputs_file = runtime / "inputs.json"
if not inputs_file.is_file():
    sys.exit(f"missing {{inputs_file}}")
inp = json.loads(inputs_file.read_text())["inputs"]
# Always prefer clean base gpuaddon.bin & owner-trust.bundle (never feed merged stage artifacts back in).
clean_gpu = runtime / "gpuaddon.bin"
clean_trust = runtime / "owner-trust.bundle"
gpu_addon = str(clean_gpu) if clean_gpu.is_file() else inp["gpu_addon"]["path"]
trust_cache = str(clean_trust) if clean_trust.is_file() else inp["trust_cache"]["path"]
data_ramdisk = inp["data_ramdisk"]["path"]
if "firmware-stage-" in pathlib.Path(gpu_addon).name:
    sys.exit(f"refusing to reuse already-merged gpu addon: {{gpu_addon}}")
if "bluetooth-owner-trust" in pathlib.Path(trust_cache).name:
    sys.exit(f"refusing to reuse already-merged owner-trust: {{trust_cache}}")
for p in (gpu_addon, trust_cache, data_ramdisk):
    if not pathlib.Path(p).is_file():
        sys.exit(f"missing build input: {{p}}")
payload_cmd = [
    "./unixnu", "payload", "-D", "../UniXNU-sheng", "--os", {OS_PROFILE!r},
    "--uefi", {str(UEFI_PATH)!r},
    "--ipsw", {str(IPSW_PATH)!r},
    "--unique-chip-id", "00000001",
    "--gpu-addon", gpu_addon,
    "--owner-trust-cache", trust_cache,
    "--data-ramdisk", data_ramdisk,
]
print("$ " + " ".join(payload_cmd), flush=True)
subprocess.run(payload_cmd, cwd=str(unixnu_dir), check=True)
bootimg_cmd = [
    "./unixnu", "bootimg", "-D", "../UniXNU-sheng", "--os", {OS_PROFILE!r},
    "--uefi", {str(UEFI_PATH)!r},
    "--ipsw", {str(IPSW_PATH)!r},
]
print("$ " + " ".join(bootimg_cmd), flush=True)
subprocess.run(bootimg_cmd, cwd=str(unixnu_dir), check=True)
boot_img = out / "boot" / "boot.img"
boot_12 = out / "boot" / "boot-12gb.img"
shutil.copy2(boot_img, boot_12)
h = hashlib.sha256(boot_12.read_bytes()).hexdigest()
print(f"OK: updated {{boot_12}} sha256={{h}}", flush=True)
"""
            return ["python3", "-c", helper], UNIXNU_ROOT, f"打包 payload + boot-12gb.img ({OS_PROFILE})"
        raise SafetyError(f"Unknown build id: {build_id!r}")

    def make_flash_boot_b_job(self, image_path: Path, mode: str, wait_seconds: int) -> tuple[list[str], Path, str, dict, dict[str, str] | None]:
        dev = self.device.probe_state(force=True)
        if dev["state"] != "FASTBOOT" or not dev["fastboot_serial"]:
            raise SafetyError(f"Device must be in FASTBOOT (current: {dev['state']})")
        serial = dev["fastboot_serial"]
        cmd, info = build_safe_fastboot_flash_cmd(serial, image_path, self.images.allowed_flash_roots, dev["current_slot"])
        if mode == "watch":
            script = SHENG_ROOT / "scripts" / "run-sheng-unattended.sh"
            wait_sec = max(60, min(int(wait_seconds), 1200))
            run_cmd = ["bash", str(script), str(info["path"]), str(wait_sec)]
            title = f"刷入 boot_b 并监控回退 ({Path(info['path']).name})"
            env = {
                "BOOT_MODE": "flash-boot-b",
                "NO_REPACK": "1",
                "COLLECT_LOG": "0",
                "UEFI_LOG": "1",
                "SERIAL": serial,
            }
            return run_cmd, SHENG_ROOT, title, info, env
        # Default: safe flash boot_b + reboot while streaming UEFI USB log via EventHub.
        uefi_script = UNIXNU_ROOT / "scripts" / "uefi-usb-log.py"
        if uefi_script.is_file():
            self.jobs.start_uefi_log(uefi_script)
        shell_line = (
            f"{shlex.join(cmd)} && "
            f"{shlex.join(['fastboot', '-s', serial, 'reboot'])}"
        )
        title = f"安全刷入 boot_b 并重启 ({Path(info['path']).name})"
        return ["bash", "-c", f"set -euo pipefail; {shell_line}"], SHENG_ROOT, title, info, None

    def make_collect_linux_log_job(self, reader_path: Path, wait_seconds: int) -> tuple[list[str], Path, str, dict]:
        dev = self.device.probe_state(force=True)
        if dev["state"] != "FASTBOOT" or not dev["fastboot_serial"]:
            raise SafetyError(f"Device must be in FASTBOOT (current: {dev['state']})")
        serial = dev["fastboot_serial"]
        boot_cmd, info = build_safe_fastboot_boot_reader_cmd(serial, reader_path, self.images.allowed_reader_roots)
        read_script = SHENG_ROOT / "scripts" / "read-sheng-log.py"
        wait_sec = max(30, min(int(wait_seconds), 240))
        helper = f"""
import subprocess, sys
print("$ " + " ".join({boot_cmd!r}), flush=True)
try:
    subprocess.run({boot_cmd!r}, check=True, timeout=120)
except subprocess.TimeoutExpired:
    print("reader boot ack timed out; waiting for USB log modem", flush=True)
cmd = [sys.executable, {str(read_script)!r}, "--wait", {str(wait_sec)!r}, "--out", {str(self.linux_logs_dir)!r}]
print("$ " + " ".join(cmd), flush=True)
rc = subprocess.run(cmd, timeout=270).returncode
print(f"read-sheng-log exit={{rc}}", flush=True)
sys.exit(rc)
"""
        return ["python3", "-c", helper], SHENG_ROOT, f"采集 Linux BootLog ({Path(info['path']).name})", info


def make_handler(app: ConsoleApp):
    class ConsoleHandler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt: str, *args) -> None:
            return

        def handle_one_request(self) -> None:
            try:
                super().handle_one_request()
            except (BrokenPipeError, ConnectionResetError):
                self.close_connection = True

        def do_HEAD(self) -> None:
            parsed = urlparse(self.path)
            if not self._check_host_and_origin(False):
                return
            if parsed.path in ("/", "/index.html", "/api/health"):
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "application/json; charset=utf-8" if parsed.path == "/api/health" else "text/html; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self._send_security_headers()
                self.end_headers()
                return
            self.send_response(HTTPStatus.NO_CONTENT)
            self._send_security_headers()
            self.end_headers()

        def _client_ip(self) -> str:
            xff = self.headers.get("X-Forwarded-For", "")
            if xff:
                return xff.split(",")[0].strip()
            return self.client_address[0]

        def _is_https(self) -> bool:
            proto = self.headers.get("X-Forwarded-Proto", "").lower()
            if proto == "https":
                return True
            origin = self.headers.get("Origin", "").lower()
            return origin.startswith("https://")

        def _send_security_headers(self) -> None:
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("X-Frame-Options", "DENY")
            self.send_header("Referrer-Policy", "no-referrer")
            self.send_header(
                "Content-Security-Policy",
                "default-src 'self'; img-src 'self' data:; style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self'",
            )

        def _send_json(self, code: int, payload: object, extra_headers: dict[str, str] | None = None) -> None:
            body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self._send_security_headers()
            if extra_headers:
                for k, v in extra_headers.items():
                    self.send_header(k, v)
            self.end_headers()
            self.wfile.write(body)

        def _send_bytes(self, code: int, data: bytes, content_type: str, download_name: str | None = None) -> None:
            self.send_response(code)
            self.send_header("Content-Type", content_type)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(data)))
            if download_name:
                self.send_header("Content-Disposition", f'attachment; filename="{download_name}"')
            self._send_security_headers()
            self.end_headers()
            self.wfile.write(data)

        def _read_json_body(self) -> dict:
            length = int(self.headers.get("Content-Length", "0") or 0)
            if length > 1 << 20:
                raise SafetyError("Request body too large")
            if length == 0:
                return {}
            raw = self.rfile.read(length)
            try:
                val = json.loads(raw.decode("utf-8"))
                return val if isinstance(val, dict) else {}
            except json.JSONDecodeError as exc:
                raise SafetyError(f"Invalid JSON: {exc}") from exc

        def _extract_token(self) -> str:
            auth = self.headers.get("Authorization", "")
            if auth.lower().startswith("bearer "):
                return auth[7:].strip()
            cookie_hdr = self.headers.get("Cookie", "")
            if cookie_hdr:
                c = SimpleCookie()
                try:
                    c.load(cookie_hdr)
                    if COOKIE_NAME in c:
                        return c[COOKIE_NAME].value.strip()
                except Exception:
                    pass
            return ""

        def _check_auth(self) -> bool:
            ip = self._client_ip()
            if app.limiter.is_blocked(ip):
                self._send_json(HTTPStatus.TOO_MANY_REQUESTS, {"ok": False, "error": "Too many failed auth attempts"})
                return False
            supplied = self._extract_token()
            if supplied and hmac.compare_digest(supplied, app.token):
                return True
            self._send_json(HTTPStatus.UNAUTHORIZED, {"ok": False, "error": "Unauthorized"})
            return False

        def _check_host_and_origin(self, require_origin_match: bool = False) -> bool:
            host_hdr = self.headers.get("Host", "")
            if not app.host_allowed(host_hdr):
                self._send_json(HTTPStatus.FORBIDDEN, {"ok": False, "error": "Forbidden Host"})
                return False
            if require_origin_match:
                origin = self.headers.get("Origin", "")
                if origin and not app.origin_allowed(origin, host_hdr):
                    self._send_json(HTTPStatus.FORBIDDEN, {"ok": False, "error": "Forbidden Origin"})
                    return False
            return True

        def _serve_static(self, rel_path: str) -> None:
            target = (STATIC_DIR / rel_path).resolve()
            try:
                target.relative_to(STATIC_DIR.resolve())
            except ValueError:
                self._send_json(HTTPStatus.FORBIDDEN, {"ok": False, "error": "Forbidden"})
                return
            if not target.is_file():
                self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "Not found"})
                return
            ctype, _ = mimetypes.guess_type(target.name)
            if target.suffix == ".js":
                ctype = "application/javascript; charset=utf-8"
            elif target.suffix == ".css":
                ctype = "text/css; charset=utf-8"
            elif target.suffix == ".html":
                ctype = "text/html; charset=utf-8"
            self._send_bytes(HTTPStatus.OK, target.read_bytes(), ctype or "application/octet-stream")

        def do_GET(self) -> None:
            parsed = urlparse(self.path)
            path = parsed.path
            qs = parse_qs(parsed.query)
            if not self._check_host_and_origin(False):
                return

            if path == "/" or path == "/index.html":
                self._serve_static("index.html")
                return
            if path.startswith("/static/"):
                self._serve_static(path[len("/static/"):])
                return
            if path == "/api/health":
                self._send_json(HTTPStatus.OK, {"ok": True, "auth_required": True})
                return
            if not path.startswith("/api/"):
                self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "Not found"})
                return
            if not self._check_auth():
                return

            try:
                if path == "/api/auth/check":
                    self._send_json(HTTPStatus.OK, {"ok": True})
                elif path == "/api/status":
                    force = qs.get("force", ["0"])[0] == "1"
                    self._send_json(HTTPStatus.OK, app.build_status(force=force))
                elif path == "/api/features":
                    reg = app.registry.get()
                    self._send_json(
                        HTTPStatus.OK,
                        {
                            "console": reg.get("console", {}),
                            "groups": GROUP_META,
                            "sysctl": reg.get("sysctl", []),
                            "tests": reg.get("test", []),
                            "builds": reg.get("build", []),
                            "shell_presets": reg.get("shell_preset", []),
                        },
                    )
                elif path == "/api/events":
                    self._handle_sse()
                elif path == "/api/images":
                    self._send_json(HTTPStatus.OK, app.images.list_images())
                elif path == "/api/audit":
                    limit = max(1, min(int(qs.get("limit", ["120"])[0]), 500))
                    self._send_json(HTTPStatus.OK, {"entries": app.jobs.read_audit(limit=limit)})
                elif path == "/api/jobs":
                    self._send_json(HTTPStatus.OK, {"active": app.jobs.active_job(), "jobs": app.jobs.list_jobs()})
                elif path.startswith("/api/jobs/") and path.endswith("/log"):
                    job_id = path[len("/api/jobs/"):-len("/log")]
                    if not re.fullmatch(r"[0-9A-Za-z-]+", job_id):
                        raise SafetyError("Invalid job id")
                    self._send_json(HTTPStatus.OK, {"job_id": job_id, "log": app.jobs.get_job_log(job_id)})
                elif path == "/api/uefi-logs":
                    self._send_json(HTTPStatus.OK, {"logs": app.list_uefi_logs(), "status": app.jobs.uefi_log_status()})
                elif path.startswith("/api/uefi-logs/"):
                    fname = unquote(path[len("/api/uefi-logs/"):])
                    if not re.fullmatch(r"[A-Za-z0-9._-]+\.log", fname):
                        raise SafetyError("Invalid log name")
                    fpath = (app.uefi_logs_dir / fname).resolve()
                    fpath.relative_to(app.uefi_logs_dir.resolve())
                    if not fpath.is_file():
                        self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "Not found"})
                        return
                    self._send_bytes(HTTPStatus.OK, fpath.read_bytes(), "text/plain; charset=utf-8", fname)
                elif path == "/api/linux-logs":
                    self._send_json(HTTPStatus.OK, {"runs": app.list_linux_logs()})
                elif path.startswith("/api/linux-logs/"):
                    parts = [unquote(p) for p in path[len("/api/linux-logs/"):].split("/")]
                    if len(parts) != 3:
                        raise SafetyError("Expected /api/linux-logs/<source>/<dir>/<file>")
                    fpath = app.resolve_linux_log_file(parts[0], parts[1], parts[2])
                    dl = qs.get("download", ["0"])[0] == "1"
                    self._send_bytes(
                        HTTPStatus.OK,
                        fpath.read_bytes(),
                        "text/plain; charset=utf-8" if fpath.suffix in (".txt", ".log", ".json") else "application/octet-stream",
                        fpath.name if dl else None,
                    )
                elif path == "/api/touch-diag":
                    res = app.device.read_sysctl("kern.unixnu_touch_diag")
                    if not res["ok"]:
                        self._send_json(HTTPStatus.OK, res)
                    else:
                        parsed_diag = parse_touch_diag(res["value"])
                        parsed_diag["ok"] = True
                        self._send_json(HTTPStatus.OK, parsed_diag)
                elif path == "/api/wifi-diag":
                    res = app.device.read_sysctl("kern.unixnu_wifi_diag")
                    if not res["ok"]:
                        self._send_json(HTTPStatus.OK, res)
                    else:
                        parsed_diag = parse_wifi_diag(res["value"])
                        parsed_diag["ok"] = True
                        self._send_json(HTTPStatus.OK, parsed_diag)
                elif path == "/api/wifi-log":
                    res = app.device.read_sysctl("kern.unixnu_wifi_log")
                    if not res["ok"]:
                        self._send_json(HTTPStatus.OK, res)
                    else:
                        q = qs.get("q", [""])[0].strip().lower()
                        lines = res["value"].splitlines()
                        if q:
                            lines = [ln for ln in lines if q in ln.lower()]
                        self._send_json(HTTPStatus.OK, {"ok": True, "total_lines": len(res["value"].splitlines()), "filtered_lines": len(lines), "text": "\n".join(lines)})
                elif path == "/api/prev-log":
                    res = app.device.read_sysctl("kern.unixnu_prev_log", binary=True)
                    if not res["ok"]:
                        self._send_json(HTTPStatus.OK, res)
                    else:
                        raw = res["raw_bytes"]
                        if qs.get("download", ["0"])[0] == "1":
                            self._send_bytes(HTTPStatus.OK, raw, "application/octet-stream", "prev-log.bin")
                        else:
                            tmp_path = app.state_dir / "prev-log.bin"
                            tmp_path.write_bytes(raw)
                            dec = subprocess.run(
                                ["python3", str(SHENG_ROOT / "scripts" / "read-sheng-log.py"), "--prev", str(tmp_path)],
                                capture_output=True,
                                text=True,
                                timeout=10,
                            )
                            self._send_json(
                                HTTPStatus.OK,
                                {
                                    "ok": dec.returncode == 0,
                                    "bytes": len(raw),
                                    "text": dec.stdout if dec.returncode == 0 else raw[:8192].decode("utf-8", "replace"),
                                    "stderr": dec.stderr.strip(),
                                },
                            )
                elif path == "/api/device/quick-health":
                    self._send_json(HTTPStatus.OK, app.device.read_quick_health())
                elif path == "/api/xnusu/overview":
                    self._send_json(HTTPStatus.OK, app.device.read_xnusu_overview())
                elif path == "/api/sysctl-batch":
                    group = qs.get("group", ["all"])[0].strip()
                    reg_items = app.registry.get().get("sysctl", [])
                    names = [
                        e["name"]
                        for e in reg_items
                        if e.get("type") != "opaque" and (group == "all" or e.get("group") == group)
                    ]
                    self._send_json(HTTPStatus.OK, {"ok": True, "group": group, "items": app.device.read_sysctls_batch(names)})
                elif path.startswith("/api/sysctl/"):
                    name = unquote(path[len("/api/sysctl/"):])
                    entry = app.registry.find_sysctl(name)
                    if not entry:
                        raise SafetyError(f"Unregistered sysctl: {name}")
                    is_opaque = entry.get("type") == "opaque"
                    res = app.device.read_sysctl(name, binary=is_opaque)
                    if res["ok"] and is_opaque:
                        raw = res.pop("raw_bytes")
                        res["preview_b64"] = base64.b64encode(raw[:256]).decode("ascii")
                        res["preview_hex"] = raw[:128].hex()
                    self._send_json(HTTPStatus.OK, res)
                elif path == "/api/docs/tracking":
                    p = SHENG_ROOT / "TRACKING.md"
                    self._send_json(HTTPStatus.OK, {"ok": p.is_file(), "markdown": p.read_text(encoding="utf-8") if p.is_file() else ""})
                elif path == "/api/docs/porting":
                    p = SHENG_ROOT / "porting.toml"
                    data = tomllib.loads(p.read_text(encoding="utf-8"))
                    self._send_json(HTTPStatus.OK, {"ok": True, "project": data.get("project", {}), "areas": data.get("area", [])})
                elif path == "/api/docs/git-status":
                    self._send_json(HTTPStatus.OK, {"ok": True, "repos": app.git_status_summary()})
                elif path == "/api/kvm/stats":
                    self._send_json(HTTPStatus.OK, {"ok": True, **app.kvm.stats()})
                elif path == "/api/kvm/frame-hd":
                    res = app.kvm.fetch_frame_hd()
                    meta = res["meta"]
                    if meta["no_gop"]:
                        self._send_json(HTTPStatus.OK, {"ok": False, "no_gop": True, "error": "GOP framebuffer unavailable"})
                    else:
                        png = res["png"]
                        dl = qs.get("download", ["0"])[0] == "1"
                        self.send_response(HTTPStatus.OK)
                        self.send_header("Content-Type", "image/png")
                        self.send_header("Cache-Control", "no-store")
                        self.send_header("Content-Length", str(len(png)))
                        if dl:
                            fname = f"sheng-hd-{time.strftime('%Y%m%d-%H%M%S')}.png"
                            self.send_header("Content-Disposition", f'attachment; filename="{fname}"')
                        self.send_header("X-Kvm-Flip", str(meta["flip_count"]))
                        self.send_header("X-Kvm-Width", str(meta["width"]))
                        self.send_header("X-Kvm-Height", str(meta["height"]))
                        self.send_header("X-Kvm-Src-Width", str(meta["src_width"]))
                        self.send_header("X-Kvm-Src-Height", str(meta["src_height"]))
                        self.send_header("X-Kvm-Flags", str(meta["flags"]))
                        self._send_security_headers()
                        self.end_headers()
                        self.wfile.write(png)
                elif path == "/api/kvm/frame":
                    since = int(qs.get("since", ["0"])[0] or 0)
                    use_z = qs.get("z", ["1"])[0] != "0"
                    force = qs.get("force", ["0"])[0] == "1"
                    res = app.kvm.fetch_frame(force=force, compress=use_z)
                    meta = res["meta"]
                    st = app.kvm.stats()
                    if meta["no_gop"]:
                        self._send_json(HTTPStatus.OK, {"ok": False, "no_gop": True, "error": "GOP framebuffer unavailable"})
                    elif since > 0 and res["seq"] == since and not force:
                        self.send_response(HTTPStatus.NO_CONTENT)
                        self.send_header("Cache-Control", "no-store")
                        self.send_header("X-Kvm-Seq", str(res["seq"]))
                        self.send_header("X-Kvm-Flip", str(meta["flip_count"]))
                        self.send_header("X-Kvm-Fps", str(st["fps"]))
                        self.send_header("X-Kvm-Kbps", str(st["kbps"]))
                        self._send_security_headers()
                        self.end_headers()
                    else:
                        payload = res["payload"]
                        self.send_response(HTTPStatus.OK)
                        self.send_header("Content-Type", "application/octet-stream")
                        self.send_header("Cache-Control", "no-store")
                        self.send_header("Content-Length", str(len(payload)))
                        self.send_header("X-Kvm-Seq", str(res["seq"]))
                        self.send_header("X-Kvm-Flip", str(meta["flip_count"]))
                        self.send_header("X-Kvm-Width", str(meta["width"]))
                        self.send_header("X-Kvm-Height", str(meta["height"]))
                        self.send_header("X-Kvm-Src-Width", str(meta["src_width"]))
                        self.send_header("X-Kvm-Src-Height", str(meta["src_height"]))
                        self.send_header("X-Kvm-Flags", str(meta["flags"]))
                        self.send_header("X-Kvm-Compressed", "zlib" if res["compressed"] else "raw")
                        self.send_header("X-Kvm-Fps", str(st["fps"]))
                        self.send_header("X-Kvm-Kbps", str(st["kbps"]))
                        self._send_security_headers()
                        self.end_headers()
                        self.wfile.write(payload)
                else:
                    self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "Not found"})
            except SafetyError as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"ok": False, "error": str(exc)})
            except FileNotFoundError as exc:
                self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": str(exc)})
            except Exception as exc:
                self._send_json(HTTPStatus.INTERNAL_SERVER_ERROR, {"ok": False, "error": str(exc)})

        def _handle_sse(self) -> None:
            self.close_connection = True
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "keep-alive")
            self.send_header("X-Accel-Buffering", "no")
            self._send_security_headers()
            self.end_headers()

            q = app.hub.subscribe()
            app.inc_sse(1)
            try:
                hello = {
                    "status": app.build_status(force=False),
                    "uefi_history": app.hub.history("uefi_line"),
                    "job_history": app.hub.history("job_line"),
                }
                self.wfile.write(f"event: hello\ndata: {json.dumps(hello, ensure_ascii=False)}\n\n".encode("utf-8"))
                self.wfile.flush()
                while True:
                    try:
                        event, msg = q.get(timeout=15.0)
                        chunk = f"event: {event}\ndata: {msg}\n\n".encode("utf-8")
                    except queue.Empty:
                        chunk = b": heartbeat\n\n"
                    self.wfile.write(chunk)
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
            finally:
                app.hub.unsubscribe(q)
                app.inc_sse(-1)

        def do_POST(self) -> None:
            parsed = urlparse(self.path)
            path = parsed.path
            ip = self._client_ip()
            if not self._check_host_and_origin(True):
                return

            try:
                body = self._read_json_body()
            except SafetyError as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"ok": False, "error": str(exc)})
                return

            if path == "/api/auth/login":
                if app.limiter.is_blocked(ip):
                    self._send_json(HTTPStatus.TOO_MANY_REQUESTS, {"ok": False, "error": "Too many failed attempts"})
                    return
                tok = str(body.get("token", "")).strip()
                if tok and hmac.compare_digest(tok, app.token):
                    app.limiter.reset(ip)
                    app.jobs.audit("auth.login", ip, {}, True, "ok")
                    secure_attr = "; Secure" if self._is_https() else ""
                    cookie = f"{COOKIE_NAME}={app.token}; Path=/; HttpOnly; SameSite=Strict{secure_attr}; Max-Age=2592000"
                    self._send_json(HTTPStatus.OK, {"ok": True}, {"Set-Cookie": cookie})
                else:
                    app.limiter.record_failure(ip)
                    app.jobs.audit("auth.login", ip, {}, False, "invalid token")
                    self._send_json(HTTPStatus.UNAUTHORIZED, {"ok": False, "error": "Invalid token"})
                return

            if path == "/api/auth/logout":
                self._send_json(
                    HTTPStatus.OK,
                    {"ok": True},
                    {"Set-Cookie": f"{COOKIE_NAME}=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0"},
                )
                return

            if not path.startswith("/api/"):
                self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "Not found"})
                return
            if not self._check_auth():
                return

            try:
                if path == "/api/features/reload":
                    app.registry.reload(force=True)
                    self._send_json(HTTPStatus.OK, {"ok": True})
                elif path == "/api/images/archive":
                    rec = app.images.archive_image(Path(str(body.get("path", ""))), str(body.get("note", "")))
                    app.jobs.audit("image.archive", ip, {"src": body.get("path")}, True, rec["path"])
                    self._send_json(HTTPStatus.OK, {"ok": True, "archive": rec})
                elif path == "/api/images/note":
                    app.images.set_note(str(body.get("path", "")), str(body.get("note", "")))
                    app.jobs.audit("image.note", ip, {"path": body.get("path")}, True, str(body.get("note", "")))
                    self._send_json(HTTPStatus.OK, {"ok": True})
                elif path == "/api/images/known-good":
                    res = app.images.mark_known_good(str(body.get("path", "")), str(body.get("note", "")))
                    app.jobs.audit("image.known_good", ip, {"path": body.get("path")}, True, res["known_good"])
                    self._send_json(HTTPStatus.OK, {"ok": True, **res})
                elif path == "/api/action/flash-boot-b":
                    if not body.get("confirm"):
                        raise SafetyError("Confirmation required (confirm=true)")
                    img_path = Path(str(body.get("image_path", "")))
                    mode = str(body.get("mode", "flash-reboot"))
                    if mode not in ("flash-reboot", "watch"):
                        raise SafetyError("Invalid flash mode")
                    wait_sec = int(body.get("wait_seconds", 300))
                    cmd, cwd, title, info, env = app.make_flash_boot_b_job(img_path, mode, wait_sec)
                    job = app.jobs.start_job("flash", title, cmd, cwd, env=env)
                    app.jobs.audit("flash.boot_b", ip, {"image": info["path"], "sha256": info["sha256"], "mode": mode}, True, job["id"])
                    self._send_json(HTTPStatus.OK, {"ok": True, "job": job, "image": info})
                elif path == "/api/action/rollback-known-good":
                    if not body.get("confirm"):
                        raise SafetyError("Confirmation required (confirm=true)")
                    kg = app.images.get_known_good()
                    if not kg:
                        raise SafetyError("No known-good image has been marked yet")
                    mode = str(body.get("mode", "flash-reboot"))
                    cmd, cwd, title, info, env = app.make_flash_boot_b_job(kg, mode, 300)
                    job = app.jobs.start_job("rollback", f"回滚 Known-Good: {title}", cmd, cwd, env=env)
                    app.jobs.audit("flash.rollback", ip, {"image": info["path"], "sha256": info["sha256"]}, True, job["id"])
                    self._send_json(HTTPStatus.OK, {"ok": True, "job": job, "image": info})
                elif path == "/api/action/unattended-cycle":
                    if not body.get("confirm"):
                        raise SafetyError("Confirmation required (confirm=true)")
                    dev = app.device.probe_state(force=True)
                    if dev["state"] != "FASTBOOT":
                        raise SafetyError(f"Device must be in FASTBOOT (current: {dev['state']})")
                    img_info = validate_flash_boot_b(Path(str(body.get("image_path", ""))), app.images.allowed_flash_roots, dev["current_slot"])
                    reader_str = str(body.get("reader_path", "")).strip()
                    if not reader_str:
                        readers = app.images.list_images()["readers"]
                        if not readers:
                            raise SafetyError("No *linux-log*.img reader image found")
                        reader_str = readers[0]["path"]
                    reader_info = validate_linux_reader(Path(reader_str), app.images.allowed_reader_roots)
                    autoreset = max(60, min(int(body.get("autoreset_seconds", 180)), 600))
                    wait_sec = max(autoreset + 120, min(int(body.get("wait_seconds", 420)), 1200))
                    extra = str(body.get("extra_kernel_args", "")).strip()
                    if extra and any(ch in extra for ch in (";", "|", "&", "`", "$", "\n", "\r")):
                        raise SafetyError("Invalid characters in extra_kernel_args")
                    env = {
                        "BOOT_MODE": "flash-boot-b",
                        "COLLECT_LOG": "1",
                        "UEFI_LOG": "1",
                        "NO_REPACK": "0",
                        "READER": reader_info["path"],
                        "AUTORESET_SECONDS": str(autoreset),
                        "OUT": str(app.linux_logs_dir),
                        "SERIAL": dev["fastboot_serial"],
                    }
                    if extra:
                        env["EXTRA_KERNEL_ARGS"] = extra
                    cmd = ["bash", str(SHENG_ROOT / "scripts" / "run-sheng-unattended.sh"), img_info["path"], str(wait_sec)]
                    job = app.jobs.start_job("unattended", f"完整无人值守回归 ({Path(img_info['path']).name})", cmd, SHENG_ROOT, env=env)
                    app.jobs.audit("unattended.cycle", ip, {"image": img_info["path"], "reader": reader_info["path"], "autoreset": autoreset}, True, job["id"])
                    self._send_json(HTTPStatus.OK, {"ok": True, "job": job})
                elif path == "/api/action/collect-linux-log":
                    if not body.get("confirm"):
                        raise SafetyError("Confirmation required (confirm=true)")
                    reader_str = str(body.get("reader_path", "")).strip()
                    if not reader_str:
                        readers = app.images.list_images()["readers"]
                        if not readers:
                            raise SafetyError("No *linux-log*.img reader image found")
                        reader_str = readers[0]["path"]
                    wait_sec = int(body.get("wait_seconds", 120))
                    cmd, cwd, title, info = app.make_collect_linux_log_job(Path(reader_str), wait_sec)
                    job = app.jobs.start_job("linux-log", title, cmd, cwd)
                    app.jobs.audit("linux_log.collect", ip, {"reader": info["path"], "sha256": info["sha256"]}, True, job["id"])
                    self._send_json(HTTPStatus.OK, {"ok": True, "job": job, "reader": info})
                elif path == "/api/action/uefi-cmd":
                    command = str(body.get("command", "")).upper()
                    if command == "FASTBOOT" and not body.get("confirm"):
                        raise SafetyError("Confirmation required for UEFI FASTBOOT")
                    res = app.device.uefi_send_command(command)
                    app.jobs.audit("uefi.cmd", ip, {"command": command}, True, res["reply"][:120])
                    self._send_json(HTTPStatus.OK, res)
                elif path == "/api/action/uefi-log":
                    action = str(body.get("action", "start"))
                    if action == "start":
                        st = app.jobs.start_uefi_log(UNIXNU_ROOT / "scripts" / "uefi-usb-log.py")
                    elif action == "stop":
                        st = app.jobs.stop_uefi_log()
                    else:
                        raise SafetyError("action must be start or stop")
                    app.jobs.audit("uefi_log." + action, ip, {}, True, str(st.get("log_path")))
                    self._send_json(HTTPStatus.OK, {"ok": True, **st})
                elif path == "/api/action/usbmux":
                    action = str(body.get("action", "start"))
                    if action == "start":
                        st = app.device.start_usbmux()
                    elif action == "stop":
                        st = app.device.stop_usbmux(force_external=bool(body.get("force_external", False)))
                    elif action == "restart":
                        app.device.stop_usbmux(force_external=True)
                        st = app.device.start_usbmux()
                    else:
                        raise SafetyError("action must be start, stop, or restart")
                    app.jobs.audit("usbmux." + action, ip, {}, True, f"open={st['port_open']} pid={st['pid']}")
                    self._send_json(HTTPStatus.OK, {"ok": True, "usbmux": st})
                elif path == "/api/action/reboot-fastboot":
                    mode = str(body.get("mode", "orderly"))
                    if mode in ("orderly", "force") and not body.get("confirm"):
                        raise SafetyError("Confirmation required (confirm=true)")
                    cmd_map = {
                        "orderly": "/usr/libexec/reboot-fastboot",
                        "force": "/usr/libexec/reboot-fastboot -f",
                        "clear": "/usr/libexec/reboot-fastboot --clear",
                    }
                    if mode not in cmd_map:
                        raise SafetyError("mode must be orderly, force, or clear")
                    rc, out, err = app.device.ssh_exec(cmd_map[mode], user="root", timeout=10.0)
                    app.jobs.audit("device.reboot_fastboot", ip, {"mode": mode}, rc == 0, f"rc={rc} {out} {err}")
                    self._send_json(HTTPStatus.OK, {"ok": rc == 0, "rc": rc, "stdout": str(out).strip(), "stderr": err.strip()})
                elif path == "/api/device/quick-health":
                    self._send_json(HTTPStatus.OK, app.device.read_quick_health())
                elif path == "/api/xnusu/overview":
                    self._send_json(HTTPStatus.OK, app.device.read_xnusu_overview())
                elif path == "/api/sysctl-batch":
                    group = qs.get("group", ["all"])[0].strip()
                    reg_items = app.registry.get().get("sysctl", [])
                    names = [
                        e["name"]
                        for e in reg_items
                        if e.get("type") != "opaque" and (group == "all" or e.get("group") == group)
                    ]
                    self._send_json(HTTPStatus.OK, {"ok": True, "group": group, "items": app.device.read_sysctls_batch(names)})
                elif path.startswith("/api/sysctl/"):
                    name = unquote(path[len("/api/sysctl/"):])
                    entry = app.registry.find_sysctl(name)
                    if not entry:
                        raise SafetyError(f"Unregistered sysctl: {name}")
                    if entry.get("confirm") and not body.get("confirm"):
                        raise SafetyError(f"Confirmation required to write {name}")
                    if name == "kern.unixnu_input_touch":
                        raw = str(body.get("value", "")).strip()
                        parts = [p.strip() for p in raw.split(",")]
                        act = parts[0] if parts else ""
                        if act == "rel":
                            res = app.kvm.send_touch("rel")
                        elif act == "up" and len(parts) >= 2:
                            res = app.kvm.send_touch("up", int(parts[1]))
                        elif act in ("down", "move") and len(parts) == 4:
                            res = app.kvm.send_touch(act, int(parts[1]), int(parts[2]) / 30480.0, int(parts[3]) / 20320.0, 0)
                        else:
                            raise SafetyError("Expected 'rel', 'up,<id>', or 'down|move,<id>,<x>,<y>'")
                        app.jobs.audit("sysctl.write", ip, {"name": name, "value": raw}, res["ok"], res.get("stderr") or res.get("stdout", ""))
                        self._send_json(HTTPStatus.OK, res)
                    elif name == "kern.unixnu_input_button":
                        raw = str(body.get("value", "")).strip()
                        parts = [p.strip() for p in raw.split(",")]
                        res = app.kvm.send_button(parts[0], int(parts[1]) if len(parts) > 1 else 150)
                        app.jobs.audit("sysctl.write", ip, {"name": name, "value": raw}, res["ok"], res.get("stderr") or res.get("stdout", ""))
                        self._send_json(HTTPStatus.OK, res)
                    else:
                        val = validate_sysctl_write(entry, body.get("value"))
                        res = app.device.write_sysctl(name, val)
                        app.jobs.audit("sysctl.write", ip, {"name": name, "value": val}, res["ok"], res.get("stderr") or res.get("stdout", ""))
                        self._send_json(HTTPStatus.OK, res)
                elif path == "/api/kvm/touch":
                    act = str(body.get("action", "")).strip().lower()
                    res = app.kvm.send_touch(
                        act,
                        int(body.get("id", 1)),
                        float(body.get("nx", 0.0)),
                        float(body.get("ny", 0.0)),
                        int(body.get("rotation", 0)),
                    )
                    if act != "move":
                        app.jobs.audit("kvm.touch", ip, {"action": act, "id": res["id"], "x": res["x"], "y": res["y"]}, res["ok"], res.get("stderr", ""))
                    self._send_json(HTTPStatus.OK, res)
                elif path == "/api/kvm/button":
                    res = app.kvm.send_button(body.get("button", ""), int(body.get("ms", 150)))
                    app.jobs.audit("kvm.button", ip, {"mask": res["mask"], "ms": res["ms"]}, res["ok"], res.get("stderr", ""))
                    self._send_json(HTTPStatus.OK, res)
                elif path == "/api/kvm/gesture":
                    gesture = str(body.get("gesture", "")).strip().lower()
                    rot = int(body.get("rotation", 0))
                    res = app.kvm.send_gesture(gesture, rot)
                    app.jobs.audit("kvm.gesture", ip, {"gesture": gesture, "rotation": rot}, res["ok"], res.get("stderr", ""))
                    self._send_json(HTTPStatus.OK, res)
                elif path == "/api/xnusu/control":
                    target = str(body.get("target", "")).strip()
                    action = str(body.get("action", "")).strip()
                    arg = str(body.get("arg", "")).strip()
                    res = app.device.run_xnusu_control(target, action, arg)
                    app.jobs.audit("xnusu.control", ip, {"target": target, "action": action, "arg": arg}, res["ok"], res.get("stdout") or res.get("stderr", ""))
                    self._send_json(HTTPStatus.OK, res)
                elif path == "/api/shell":
                    raw_cmd = str(body.get("cmd", ""))
                    san = sanitize_single_shell_cmd(raw_cmd)
                    if "reboot-fastboot" in san and "--clear" not in san and not body.get("confirm"):
                        raise SafetyError("Confirmation required for reboot-fastboot")
                    res = app.device.run_single_shell_cmd(san, str(body.get("filter", "")))
                    app.jobs.audit("shell.exec", ip, {"cmd": san}, res["ok"], f"rc={res['rc']}")
                    self._send_json(HTTPStatus.OK, res)
                elif path == "/api/jobs/cancel":
                    res = app.jobs.cancel_active_job()
                    app.jobs.audit("job.cancel", ip, {}, res["ok"], str(res))
                    self._send_json(HTTPStatus.OK, res)
                elif path.startswith("/api/tests/"):
                    tid = unquote(path[len("/api/tests/"):])
                    if tid == "wifi-all":
                        wifi_tests = [t for t in app.registry.get().get("test", []) if t["id"].startswith("wifi-")]
                        script = " && ".join(
                            f"echo '=== {t['id']} ===' && {shlex.join(t['cmd'])}" for t in wifi_tests
                        )
                        job = app.jobs.start_job("test", "全部 7 项 Wi-Fi 宿主机测试", ["bash", "-c", f"set -euo pipefail; {script}"], SHENG_ROOT)
                    else:
                        t = app.registry.find_test(tid)
                        if not t:
                            raise SafetyError(f"Unknown test id: {tid}")
                        job = app.jobs.start_job("test", f"测试: {t['label']}", list(t["cmd"]), SHENG_ROOT)
                    app.jobs.audit("test.run", ip, {"id": tid}, True, job["id"])
                    self._send_json(HTTPStatus.OK, {"ok": True, "job": job})
                elif path.startswith("/api/builds/"):
                    bid = unquote(path[len("/api/builds/"):])
                    if not body.get("confirm"):
                        raise SafetyError("Confirmation required (confirm=true)")
                    b = app.registry.find_build(bid)
                    if not b:
                        raise SafetyError(f"Unknown build id: {bid}")
                    cmd, cwd, title = app.build_command_for(bid)
                    job = app.jobs.start_job("build", title, cmd, cwd)
                    app.jobs.audit("build.run", ip, {"id": bid}, True, job["id"])
                    self._send_json(HTTPStatus.OK, {"ok": True, "job": job})
                else:
                    self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "Not found"})
            except SafetyError as exc:
                app.jobs.audit("api.rejected", ip, {"path": path}, False, str(exc))
                self._send_json(HTTPStatus.BAD_REQUEST, {"ok": False, "error": str(exc)})
            except RuntimeError as exc:
                self._send_json(HTTPStatus.CONFLICT, {"ok": False, "error": str(exc)})
            except Exception as exc:
                self._send_json(HTTPStatus.INTERNAL_SERVER_ERROR, {"ok": False, "error": str(exc)})

    return ConsoleHandler


def main() -> int:
    reg = tomllib.loads(FEATURES_PATH.read_text(encoding="utf-8"))
    cfg = reg.get("console", {})
    host = os.environ.get("CONSOLE_HOST", cfg.get("listen_host", "127.0.0.1"))
    port = int(os.environ.get("CONSOLE_PORT", cfg.get("listen_port", 8787)))
    if host not in ("127.0.0.1", "localhost", "::1"):
        raise SystemExit(f"Refusing to bind non-loopback address {host!r}; expose via tailscale serve instead")
    token = load_or_create_token(TOKEN_FILE)
    app = ConsoleApp(host, port, token, STATE_DIR)
    app.start_watcher()
    server = ThreadingHTTPServer((host, port), make_handler(app))
    server.daemon_threads = True
    print(f"sheng unattended console listening on http://{host}:{port} (token file: {TOKEN_FILE})", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        app._watcher_stop.set()
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
