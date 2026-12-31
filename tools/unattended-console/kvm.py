# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-side KVM bridge for kern.unixnu_fb_frame, kern.unixnu_input_touch, and kern.unixnu_input_button."""
from __future__ import annotations

import os
import struct
import subprocess
import threading
import time
import zlib
from collections import deque

from device import DEFAULT_SSH_HOST, DeviceBridge
from safety import SafetyError

KVM_FB_MAGIC = 0x42464853  # "SHFB" LE
KVM_FB_HDR_FMT = "<IIIHHHHHHII"
KVM_FB_HDR_SIZE = struct.calcsize(KVM_FB_HDR_FMT)  # 32 bytes

KVM_FB_FLAG_UNCHANGED = 1 << 0
KVM_FB_FLAG_DIRECT_BOOT = 1 << 1
KVM_FB_FLAG_NO_GOP = 1 << 2
KVM_FB_FLAG_SNAP_SKIPPED = 1 << 3

TOUCH_MAX_X = 30480
TOUCH_MAX_Y = 20320
ALLOWED_ACTIONS = ("up", "down", "move", "rel")
ALLOWED_BUTTONS = {
    "power": 1 << 1,
    "volup": 1 << 2,
    "voldown": 1 << 3,
}


def map_normalized_to_touch_ui(nx: float, ny: float, rotation: int = 0) -> tuple[int, int]:
    """Map normalized canvas coordinates [0.0, 1.0] x [0.0, 1.0] to panel UI units (0..30480 x 0..20320)."""
    if rotation not in (0, 90, 180, 270):
        raise SafetyError(f"Invalid rotation: {rotation}")
    if nx < 0.0 or nx > 1.0 or ny < 0.0 or ny > 1.0:
        raise SafetyError(f"Normalized coordinates out of range: ({nx}, {ny})")
    if rotation == 0:
        ux, uy = nx, ny
    elif rotation == 90:
        ux, uy = ny, 1.0 - nx
    elif rotation == 180:
        ux, uy = 1.0 - nx, 1.0 - ny
    else:  # 270
        ux, uy = 1.0 - ny, nx
    x = max(0, min(TOUCH_MAX_X, int(round(ux * TOUCH_MAX_X))))
    y = max(0, min(TOUCH_MAX_Y, int(round(uy * TOUCH_MAX_Y))))
    return x, y


def parse_fb_frame(blob: bytes) -> dict:
    if len(blob) < KVM_FB_HDR_SIZE:
        raise SafetyError(f"Short SHFB frame: {len(blob)} bytes")
    magic, version, flip_count, width, height, fmt, flags, src_w, src_h, pixel_bytes, _ = struct.unpack_from(
        KVM_FB_HDR_FMT, blob, 0
    )
    if magic != KVM_FB_MAGIC:
        raise SafetyError(f"Invalid SHFB magic: 0x{magic:08x}")
    if version != 1:
        raise SafetyError(f"Unsupported SHFB version: {version}")
    pixels = blob[KVM_FB_HDR_SIZE:]
    if not (flags & (KVM_FB_FLAG_UNCHANGED | KVM_FB_FLAG_NO_GOP)):
        if len(pixels) < pixel_bytes:
            raise SafetyError(f"Truncated SHFB pixels: got {len(pixels)}, expected {pixel_bytes}")
        pixels = pixels[:pixel_bytes]
    return {
        "flip_count": flip_count,
        "width": width,
        "height": height,
        "format": fmt,
        "flags": flags,
        "src_width": src_w,
        "src_height": src_h,
        "pixel_bytes": pixel_bytes,
        "unchanged": bool(flags & KVM_FB_FLAG_UNCHANGED),
        "direct_boot": bool(flags & KVM_FB_FLAG_DIRECT_BOOT),
        "no_gop": bool(flags & KVM_FB_FLAG_NO_GOP),
        "pixels": pixels,
    }


class KvmBridge:
    def __init__(self, device: DeviceBridge) -> None:
        self.device = device
        self._lock = threading.Lock()
        self._latest_frame: dict | None = None
        self._latest_zlib: bytes = b""
        self._latest_seq = 0
        self._last_fetch_ts = 0.0
        self._latest_hd_flip: int | None = None
        self._latest_hd_png: bytes = b""
        self._latest_hd_meta: dict | None = None
        self._frame_times: deque[float] = deque(maxlen=20)
        self._bytes_window: deque[tuple[float, int]] = deque(maxlen=30)
        self._ctrl_path = f"/tmp/unixnu-kvm-{device.ssh_port}-{os.getuid()}"
        self._mux_ok = True
        self._gesture_lock = threading.Lock()

    def _ssh_cmd(self, remote_cmd: str) -> list[str]:
        base = [
            "ssh",
            "-o", "BatchMode=yes",
            "-o", "ConnectTimeout=4",
            "-o", "StrictHostKeyChecking=no",
            "-o", "UserKnownHostsFile=/dev/null",
        ]
        if self._mux_ok:
            base += [
                "-o", "ControlMaster=auto",
                "-o", f"ControlPath={self._ctrl_path}",
                "-o", "ControlPersist=60",
            ]
        base += ["-p", str(self.device.ssh_port), f"root@{DEFAULT_SSH_HOST}", remote_cmd]
        return base

    def _exec_root(self, remote_cmd: str, binary: bool = False, timeout: float = 6.0) -> tuple[int, bytes | str, str]:
        if not self.device.ssh_port_open():
            raise SafetyError(
                f"SSH port {DEFAULT_SSH_HOST}:{self.device.ssh_port} is not open; start usbmux-forward first"
            )
        proc = subprocess.run(self._ssh_cmd(remote_cmd), capture_output=True, text=not binary, timeout=timeout)
        err = proc.stderr.decode("utf-8", "replace") if binary else proc.stderr
        if proc.returncode == 255 and self._mux_ok and "Control" in err:
            self._mux_ok = False
            proc = subprocess.run(self._ssh_cmd(remote_cmd), capture_output=True, text=not binary, timeout=timeout)
            err = proc.stderr.decode("utf-8", "replace") if binary else proc.stderr
        return proc.returncode, proc.stdout, err

    def fetch_frame(self, force: bool = False, compress: bool = True) -> dict:
        now = time.monotonic()
        with self._lock:
            cached = self._latest_frame
            cached_zlib = self._latest_zlib
            cached_seq = self._latest_seq
            recent = (now - self._last_fetch_ts) < 0.08
        if cached is not None and recent and not force:
            return {
                "seq": cached_seq,
                "meta": cached,
                "payload": cached_zlib if compress else cached["pixels"],
                "compressed": compress,
            }

        rc, out, err = self._exec_root("sysctl -b kern.unixnu_fb_frame", binary=True, timeout=6.0)
        if rc != 0:
            raise SafetyError(f"kern.unixnu_fb_frame failed (rc={rc}): {err.strip() or 'kernel missing KVM sysctl?'}")
        raw = out if isinstance(out, bytes) else out.encode()
        parsed = parse_fb_frame(raw)

        now = time.monotonic()
        with self._lock:
            self._last_fetch_ts = now
            self._bytes_window.append((now, len(raw)))
            if parsed["no_gop"]:
                return {"seq": self._latest_seq, "meta": parsed, "payload": b"", "compressed": False}
            if parsed["unchanged"] and self._latest_frame is not None:
                # Re-serve cached frame metadata with unchanged flag so UI knows stream is alive.
                meta = dict(self._latest_frame)
                meta["unchanged"] = True
                return {
                    "seq": self._latest_seq,
                    "meta": meta,
                    "payload": self._latest_zlib if compress else self._latest_frame["pixels"],
                    "compressed": compress,
                }
            if not parsed["unchanged"]:
                zbytes = zlib.compress(parsed["pixels"], level=1) if compress else b""
                self._latest_frame = parsed
                self._latest_zlib = zbytes
                self._latest_seq += 1
                self._frame_times.append(now)
                return {
                    "seq": self._latest_seq,
                    "meta": parsed,
                    "payload": zbytes if compress else parsed["pixels"],
                    "compressed": compress,
                }
            raise SafetyError("Kernel returned UNCHANGED before any full frame was cached; retry")

    def fetch_frame_hd(self) -> dict:
        rc, out, err = self._exec_root("sysctl -b kern.unixnu_fb_frame_hd", binary=True, timeout=15.0)
        if rc != 0:
            raise SafetyError(
                f"kern.unixnu_fb_frame_hd failed (rc={rc}): {err.strip() or 'kernel missing HD KVM sysctl?'}"
            )
        raw = out if isinstance(out, bytes) else out.encode()
        parsed = parse_fb_frame(raw)
        if parsed["no_gop"]:
            return {"meta": parsed, "png": b""}
        if parsed["format"] != 2:
            raise SafetyError(f"Unexpected HD frame format: {parsed['format']}")
        flip = int(parsed["flip_count"])
        with self._lock:
            if self._latest_hd_flip == flip and self._latest_hd_png and self._latest_hd_meta:
                return {"meta": self._latest_hd_meta, "png": self._latest_hd_png}
        w = int(parsed["width"])
        h = int(parsed["height"])
        pix = parsed["pixels"]
        rows = bytearray()
        stride = w * 3
        for y in range(h):
            rows.append(0)
            off = y * stride
            rows.extend(pix[off:off + stride])

        def _chunk(tag: bytes, data: bytes) -> bytes:
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)

        png = (
            b"\x89PNG\r\n\x1a\n"
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(bytes(rows), level=3))
            + _chunk(b"IEND", b"")
        )
        with self._lock:
            self._latest_hd_flip = flip
            self._latest_hd_png = png
            self._latest_hd_meta = parsed
        return {"meta": parsed, "png": png}

    def stats(self) -> dict:
        now = time.monotonic()
        with self._lock:
            times = [t for t in self._frame_times if now - t <= 5.0]
            fps = 0.0
            if len(times) >= 2 and times[-1] > times[0]:
                fps = round((len(times) - 1) / (times[-1] - times[0]), 2)
            bw = [(t, b) for t, b in self._bytes_window if now - t <= 5.0]
            kbps = round(sum(b for _, b in bw) / 5.0 / 1024.0, 1) if bw else 0.0
            meta = self._latest_frame
            return {
                "seq": self._latest_seq,
                "fps": fps,
                "kbps": kbps,
                "flip_count": meta["flip_count"] if meta else None,
                "width": meta["width"] if meta else 0,
                "height": meta["height"] if meta else 0,
                "src_width": meta["src_width"] if meta else 0,
                "src_height": meta["src_height"] if meta else 0,
                "flags": meta["flags"] if meta else 0,
            }

    def send_touch(self, action: str, touch_id: int = 1, nx: float = 0.0, ny: float = 0.0, rotation: int = 0) -> dict:
        act = action.strip().lower()
        if act not in ALLOWED_ACTIONS:
            raise SafetyError(f"Unsupported touch action: {action!r}")
        if act == "rel":
            remote = "sysctl -w kern.unixnu_input_touch=rel"
            x = y = 0
            tid = 0
        else:
            tid = int(touch_id)
            if tid < 1 or tid > 8:
                raise SafetyError(f"Touch id must be in 1..8, got {tid}")
            if act == "up":
                remote = f"sysctl -w kern.unixnu_input_touch=up,{tid}"
                x = y = 0
            else:
                x, y = map_normalized_to_touch_ui(float(nx), float(ny), int(rotation))
                remote = f"sysctl -w kern.unixnu_input_touch={act},{tid},{x},{y}"
        rc, out, err = self._exec_root(remote, binary=False, timeout=4.0)
        return {"ok": rc == 0, "rc": rc, "cmd": remote, "x": x, "y": y, "id": tid, "stdout": str(out).strip(), "stderr": err.strip()}

    def send_button(self, button: str | int, ms: int = 150) -> dict:
        if isinstance(button, str):
            key = button.strip().lower()
            if key in ALLOWED_BUTTONS:
                mask = ALLOWED_BUTTONS[key]
            else:
                mask = int(key, 0)
        else:
            mask = int(button)
        if mask == 0 or (mask & ~0x0E) != 0:
            raise SafetyError(f"Invalid button mask: {mask}")
        dur = int(ms)
        if dur < 20 or dur > 5000:
            raise SafetyError(f"Button hold ms must be in 20..5000, got {dur}")
        remote = f"sysctl -w kern.unixnu_input_button={mask},{dur}"
        rc, out, err = self._exec_root(remote, binary=False, timeout=4.0)
        return {"ok": rc == 0, "rc": rc, "cmd": remote, "mask": mask, "ms": dur, "stdout": str(out).strip(), "stderr": err.strip()}

    def send_gesture(self, gesture: str, rotation: int = 0) -> dict:
        presets = {
            "home": ((0.50, 0.99), (0.50, 0.45), 14),
            "app_switcher": ((0.50, 0.99), (0.50, 0.70), 18),
            "control_center": ((0.90, 0.01), (0.90, 0.45), 16),
            "notifications": ((0.15, 0.01), (0.15, 0.58), 16),
            "swipe_left": ((0.78, 0.50), (0.22, 0.50), 14),
            "swipe_right": ((0.22, 0.50), (0.78, 0.50), 14),
            "scroll_up": ((0.50, 0.75), (0.50, 0.28), 12),
            "scroll_down": ((0.50, 0.28), (0.50, 0.75), 12),
        }
        if gesture not in presets:
            raise SafetyError(f"Unknown gesture: {gesture!r}")
        (x0, y0), (x1, y1), steps = presets[gesture]
        if not self._gesture_lock.acquire(blocking=False):
            raise SafetyError("Another gesture is already in progress")
        try:
            res = self.send_touch("down", 1, x0, y0, rotation)
            if not res["ok"]:
                return res
            for i in range(1, steps + 1):
                t = i / steps
                self.send_touch("move", 1, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, rotation)
                time.sleep(0.012)
            return self.send_touch("up", 1, x1, y1, rotation)
        finally:
            try:
                self.send_touch("up", 1, x1, y1, rotation)
            except Exception:
                pass
            self._gesture_lock.release()
