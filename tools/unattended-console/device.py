# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Device state detection, SSH/usbmux helpers, fastboot wrappers, and telemetry parsers."""
from __future__ import annotations

import glob
import os
import re
import select
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import termios
import threading
import time
from pathlib import Path

from safety import SafetyError, sanitize_single_shell_cmd

DEFAULT_SSH_PORT = 12222
DEFAULT_SSH_HOST = "127.0.0.1"
DEFAULT_SSH_USER = "root"
FALLBACK_SSH_USER = "mobile"


class DeviceBridge:
    def __init__(self, workspace_root: Path) -> None:
        self.workspace_root = workspace_root.resolve()
        self.usbmux_script = self.workspace_root / "UniXNU" / "scripts" / "usbmux-forward.py"
        self.ssh_port = int(os.environ.get("CONSOLE_SSH_PORT", DEFAULT_SSH_PORT))
        self.ssh_user = os.environ.get("CONSOLE_SSH_USER", DEFAULT_SSH_USER)
        self._usbmux_proc: subprocess.Popen | None = None
        self._lock = threading.Lock()
        self._last_probe: dict = {}
        self._last_probe_ts = 0.0
        self._fb_meta_cache: dict[str, tuple[str | None, str | None]] = {}

    def _run_quick(self, cmd: list[str], timeout: float = 4.0) -> tuple[int, str, str]:
        try:
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
            return proc.returncode, proc.stdout, proc.stderr
        except subprocess.TimeoutExpired:
            return 124, "", "timeout"
        except FileNotFoundError as exc:
            return 127, "", str(exc)

    def _usb_devices(self) -> list[dict]:
        rc, out, _ = self._run_quick(["ioreg", "-r", "-c", "IOUSBHostDevice", "-w0"], timeout=3.0)
        if rc != 0:
            return []
        found: list[dict] = []
        cur: dict = {}
        for line in out.splitlines():
            if "+-o " in line and "IOUSBHostDevice" in line:
                if cur.get("vid") is not None:
                    found.append(cur)
                cur = {}
            elif '"idVendor" =' in line:
                m = re.search(r"=\s*(\d+)", line)
                if m:
                    cur["vid"] = int(m.group(1))
            elif '"idProduct" =' in line:
                m = re.search(r"=\s*(\d+)", line)
                if m:
                    cur["pid"] = int(m.group(1))
            elif '"USB Product Name" =' in line:
                m = re.search(r'=\s*"([^"]*)"', line)
                if m:
                    cur["name"] = m.group(1)
            elif '"USB Serial Number" =' in line:
                m = re.search(r'=\s*"([^"]*)"', line)
                if m:
                    cur["serial"] = m.group(1)
        if cur.get("vid") is not None:
            found.append(cur)
        return found

    def fastboot_devices(self) -> list[str]:
        rc, out, _ = self._run_quick(["fastboot", "devices"], timeout=3.0)
        if rc != 0:
            return []
        return [line.split()[0] for line in out.splitlines() if line.split() and "fastboot" in line]

    def fastboot_getvar(self, serial: str, name: str) -> str | None:
        rc, out, err = self._run_quick(["fastboot", "-s", serial, "getvar", name], timeout=4.0)
        if rc != 0:
            return None
        m = re.search(rf"^{re.escape(name)}:\s*(\S+)", out + "\n" + err, re.M)
        return m.group(1) if m else None

    def find_uefi_modem(self) -> str | None:
        for path in sorted(glob.glob("/dev/cu.usbmodem*")):
            if "SHENGUEFILOG" in path.upper():
                return path
        rc, out, _ = self._run_quick(["ioreg", "-r", "-c", "IOUSBHostDevice", "-l", "-w0"], timeout=2.0)
        if rc == 0:
            in_target = False
            for line in out.splitlines():
                if '"idVendor" = 4617' in line or '"USB Serial Number" = "SHENGUEFILOG"' in line:
                    in_target = True
                elif in_target and '"IOCalloutDevice" =' in line:
                    dev = line.split('"')[-2]
                    if os.path.exists(dev):
                        return dev
                elif "+-o " in line and "IOUSBHostDevice" in line:
                    in_target = False
        return None

    def find_linux_log_modem(self) -> str | None:
        for path in sorted(glob.glob("/dev/cu.usbmodem*")):
            if "SHENGUEFILOG" not in path.upper():
                return path
        return None

    @staticmethod
    def _is_verified_usbmux_cmdline(cmdline: str, local_port: int) -> bool:
        try:
            tokens = shlex.split(cmdline)
        except ValueError:
            tokens = cmdline.split()
        if not tokens:
            return False
        exe_base = os.path.basename(tokens[0])
        script_idx: int | None = None
        if exe_base == "usbmux-forward.py":
            script_idx = 0
        elif re.fullmatch(r"python(?:\d+(?:\.\d+)*)?", exe_base, re.IGNORECASE):
            idx = 1
            while idx < len(tokens):
                tok = tokens[idx]
                if tok in ("-c", "-m"):
                    return False
                if tok.startswith("-") and tok != "-":
                    if tok in ("-W", "-X") and idx + 1 < len(tokens):
                        idx += 2
                        continue
                    idx += 1
                    continue
                if os.path.basename(tok) == "usbmux-forward.py":
                    script_idx = idx
                break
        if script_idx is None:
            return False

        pos: list[str] = []
        idx = script_idx + 1
        while idx < len(tokens):
            tok = tokens[idx]
            if tok == "--quiet":
                idx += 1
                continue
            if tok in ("--udid", "--log-file"):
                idx += 2
                continue
            if tok.startswith("--udid=") or tok.startswith("--log-file="):
                idx += 1
                continue
            if tok.startswith("-"):
                idx += 1
                continue
            pos.append(tok)
            idx += 1
        port_tok = pos[0] if pos else "2222"
        try:
            return int(port_tok) == int(local_port)
        except ValueError:
            return False

    def _find_external_usbmux_pids(self, exclude_pid: int | None = None) -> list[int]:
        ps_bin = shutil.which("ps") or "/bin/ps"
        rc, out, _ = self._run_quick([ps_bin, "-eo", "pid=,uid=,command="], timeout=2.0)
        if rc != 0:
            return []
        my_uid = os.getuid()
        my_pid = os.getpid()
        found: list[int] = []
        for line in out.splitlines():
            parts = line.strip().split(None, 2)
            if len(parts) < 3:
                continue
            try:
                pid = int(parts[0])
                uid = int(parts[1])
            except ValueError:
                continue
            if uid != my_uid or pid == my_pid or (exclude_pid is not None and pid == exclude_pid):
                continue
            if self._is_verified_usbmux_cmdline(parts[2], self.ssh_port):
                found.append(pid)
        return sorted(set(found))

    def _listener_pids(self, pid: int | None = None) -> list[int] | None:
        lsof_bin = shutil.which("lsof") or ("/usr/sbin/lsof" if os.path.exists("/usr/sbin/lsof") else "lsof")
        if pid is not None:
            cmd = [lsof_bin, "-nP", "-a", "-p", str(pid), f"-iTCP:{self.ssh_port}", "-sTCP:LISTEN", "-F", "pn"]
        else:
            cmd = [lsof_bin, "-nP", f"-iTCP:{self.ssh_port}", "-sTCP:LISTEN", "-F", "pn"]
        rc, out, _ = self._run_quick(cmd, timeout=2.0)
        if rc in (124, 127):
            return None
        if rc != 0 and not out.strip():
            return []
        valid_addrs = {
            f"{DEFAULT_SSH_HOST}:{self.ssh_port}",
            f"*:{self.ssh_port}",
            f"localhost:{self.ssh_port}",
        }
        found: set[int] = set()
        cur_pid: int | None = None
        for line in out.splitlines():
            if line.startswith("p"):
                try:
                    cur_pid = int(line[1:])
                except ValueError:
                    cur_pid = None
            elif line.startswith("n") and cur_pid is not None:
                if line[1:].strip() in valid_addrs:
                    found.add(cur_pid)
        return sorted(found)

    def _tcp_probe(self) -> bool:
        try:
            with socket.create_connection((DEFAULT_SSH_HOST, self.ssh_port), timeout=0.4):
                return True
        except OSError:
            return False

    def ssh_port_open(self) -> bool:
        with self._lock:
            managed_alive = self._usbmux_proc is not None and self._usbmux_proc.poll() is None
            managed_pid = self._usbmux_proc.pid if managed_alive and self._usbmux_proc else None
        if managed_alive and managed_pid is not None:
            l_pids = self._listener_pids(pid=managed_pid)
            return (managed_pid in l_pids) if l_pids is not None else True
        l_pids = self._listener_pids(pid=None)
        if l_pids is not None:
            return bool(l_pids)
        return self._tcp_probe()

    def usbmux_status(self) -> dict:
        with self._lock:
            managed_alive = self._usbmux_proc is not None and self._usbmux_proc.poll() is None
            managed_pid = self._usbmux_proc.pid if managed_alive and self._usbmux_proc else None

        ext_pid: int | None = None
        if managed_alive and managed_pid is not None:
            l_pids = self._listener_pids(pid=managed_pid)
            port_open = (managed_pid in l_pids) if l_pids is not None else True
        else:
            ext_pids = self._find_external_usbmux_pids()
            port_open = False
            if ext_pids:
                for cand in ext_pids:
                    l_pids = self._listener_pids(pid=cand)
                    if l_pids is None:
                        ext_pid = cand
                        port_open = self._tcp_probe()
                        break
                    if cand in l_pids:
                        ext_pid = cand
                        port_open = True
                        break
                if ext_pid is None:
                    ext_pid = ext_pids[0]
            else:
                l_pids = self._listener_pids(pid=None)
                if l_pids is not None:
                    port_open = bool(l_pids)
                else:
                    port_open = self._tcp_probe()
        return {
            "port": self.ssh_port,
            "port_open": port_open,
            "managed_alive": managed_alive,
            "pid": managed_pid or ext_pid,
            "external": bool(ext_pid and not managed_alive),
        }

    def start_usbmux(self) -> dict:
        if not self.usbmux_script.is_file():
            raise SafetyError(f"usbmux-forward.py not found: {self.usbmux_script}")
        st = self.usbmux_status()
        if st["port_open"] or st["managed_alive"]:
            return st
        with self._lock:
            proc = subprocess.Popen(
                [sys.executable or "python3", str(self.usbmux_script), str(self.ssh_port), "2222", "--quiet"],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
            self._usbmux_proc = proc
        deadline = time.monotonic() + 1.0
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                break
            l_pids = self._listener_pids(pid=proc.pid)
            if l_pids is not None and proc.pid in l_pids:
                break
            time.sleep(0.05)
        return self.usbmux_status()

    def _terminate_external_pid(self, pid: int, timeout: float = 3.0) -> None:
        try:
            os.kill(pid, signal.SIGTERM)
        except (ProcessLookupError, PermissionError):
            return
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                os.kill(pid, 0)
            except (ProcessLookupError, PermissionError):
                return
            time.sleep(0.05)
        if pid in self._find_external_usbmux_pids():
            try:
                os.kill(pid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError):
                return
            end = time.monotonic() + 0.5
            while time.monotonic() < end:
                try:
                    os.kill(pid, 0)
                except (ProcessLookupError, PermissionError):
                    return
                time.sleep(0.05)

    def stop_usbmux(self, force_external: bool = False) -> dict:
        with self._lock:
            proc = self._usbmux_proc
            self._usbmux_proc = None
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                try:
                    proc.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    pass
        if force_external:
            for ext_pid in self._find_external_usbmux_pids():
                self._terminate_external_pid(ext_pid, timeout=3.0)
        return self.usbmux_status()

    def probe_state(self, force: bool = False) -> dict:
        now = time.monotonic()
        if not force and self._last_probe and now - self._last_probe_ts < 1.2:
            return self._last_probe

        fb = self.fastboot_devices()
        usb = self._usb_devices()
        uefi_port = self.find_uefi_modem()
        linux_port = self.find_linux_log_modem()
        has_ipad_usb = any(d.get("vid") == 1452 and d.get("pid") == 4779 for d in usb)
        has_uefi_usb = any(d.get("vid") == 0x1209 and d.get("pid") == 0x316E for d in usb) or bool(uefi_port)
        usbmux = self.usbmux_status()

        serial = fb[0] if fb else None
        current_slot = None
        product = None
        if fb:
            state = "FASTBOOT"
            cached = self._fb_meta_cache.get(fb[0]) if not force else None
            if cached is not None:
                current_slot, product = cached
            else:
                current_slot = self.fastboot_getvar(fb[0], "current-slot")
                product = self.fastboot_getvar(fb[0], "product")
                if current_slot is not None or product is not None:
                    self._fb_meta_cache[fb[0]] = (current_slot, product)
        elif has_uefi_usb:
            self._fb_meta_cache.clear()
            state = "UEFI_USB_LOG"
        elif linux_port:
            self._fb_meta_cache.clear()
            state = "LINUX_LOG"
        elif has_ipad_usb:
            self._fb_meta_cache.clear()
            state = "IPADOS_ONLINE"
        else:
            self._fb_meta_cache.clear()
            state = "OFFLINE"

        result = {
            "state": state,
            "timestamp": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime()),
            "fastboot_serial": serial,
            "fastboot_devices": fb,
            "current_slot": current_slot,
            "product": product,
            "uefi_port": uefi_port,
            "linux_port": linux_port,
            "ipad_usb": has_ipad_usb,
            "usbmux": usbmux,
            "ssh_user": self.ssh_user,
            "usb_interesting": [
                {
                    "vid": f"{d['vid']:04x}",
                    "pid": f"{d['pid']:04x}",
                    "name": d.get("name", ""),
                    "serial": d.get("serial", ""),
                }
                for d in usb
                if d.get("vid") in (0x18D1, 0x1209, 0x05AC)
            ],
        }
        self._last_probe = result
        self._last_probe_ts = now
        return result

    def ssh_exec(
        self,
        remote_cmd: str,
        user: str | None = None,
        timeout: float = 10.0,
        binary: bool = False,
        allow_fallback_mobile: bool = False,
    ) -> tuple[int, str | bytes, str]:
        if not self.ssh_port_open():
            raise SafetyError(
                f"SSH port {DEFAULT_SSH_HOST}:{self.ssh_port} is not open; start usbmux-forward first"
            )
        target_user = user or self.ssh_user
        cmd = [
            "ssh",
            "-o", "BatchMode=yes",
            "-o", "ConnectTimeout=5",
            "-o", "StrictHostKeyChecking=no",
            "-o", "UserKnownHostsFile=/dev/null",
            "-p", str(self.ssh_port),
            f"{target_user}@{DEFAULT_SSH_HOST}",
            remote_cmd,
        ]
        try:
            proc = subprocess.run(cmd, capture_output=True, text=not binary, timeout=timeout)
        except subprocess.TimeoutExpired:
            return 124, b"" if binary else "", "SSH command timed out"
        if proc.returncode == 255 and allow_fallback_mobile and target_user == "root":
            return self.ssh_exec(remote_cmd, user=FALLBACK_SSH_USER, timeout=timeout, binary=binary, allow_fallback_mobile=False)
        err = proc.stderr.decode("utf-8", "replace") if binary else proc.stderr
        return proc.returncode, proc.stdout, err

    def read_sysctl(self, name: str, binary: bool = False) -> dict:
        if not re.fullmatch(r"(?:kern|hw)\.[a-zA-Z0-9_]+", name):
            raise SafetyError(f"Invalid sysctl name: {name!r}")
        flag = "-b" if binary else ""
        remote = f"sysctl {flag} {name}".strip()
        rc, out, err = self.ssh_exec(remote, allow_fallback_mobile=True)
        if rc != 0:
            return {"ok": False, "name": name, "rc": rc, "error": err.strip() or (out.decode("utf-8", "replace") if binary else out).strip()}
        if binary:
            data = out if isinstance(out, bytes) else out.encode()
            return {"ok": True, "name": name, "bytes": len(data), "raw_bytes": data}
        text = str(out)
        prefix = f"{name}: "
        if text.startswith(prefix):
            text = text[len(prefix):]
        return {"ok": True, "name": name, "value": text.rstrip("\n")}

    def write_sysctl(self, name: str, value: int) -> dict:
        if not re.fullmatch(r"(?:kern|hw)\.[a-zA-Z0-9_]+", name):
            raise SafetyError(f"Invalid sysctl name: {name!r}")
        rc, out, err = self.ssh_exec(f"sysctl -w {name}={int(value)}", user="root", allow_fallback_mobile=False)
        return {
            "ok": rc == 0,
            "name": name,
            "value": int(value),
            "rc": rc,
            "stdout": str(out).strip(),
            "stderr": err.strip(),
        }

    def run_single_shell_cmd(self, raw_cmd: str, filter_text: str = "") -> dict:
        cmd = sanitize_single_shell_cmd(raw_cmd)
        rc, out, err = self.ssh_exec(cmd, allow_fallback_mobile=True, timeout=15.0)
        text = str(out)
        if filter_text:
            needle = filter_text.lower()
            text = "\n".join(line for line in text.splitlines() if needle in line.lower())
        return {"ok": rc == 0, "cmd": cmd, "rc": rc, "stdout": text, "stderr": err.strip()}

    def uefi_send_command(self, command: str) -> dict:
        if command not in ("PING", "FASTBOOT"):
            raise SafetyError(f"Unsupported UEFI USB command: {command!r}")
        port = self.find_uefi_modem()
        if not port:
            raise SafetyError("Sheng UEFI USB log port (1209:316e / SHENGUEFILOG) is not connected")
        fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        chunks: list[bytes] = []
        try:
            attrs = termios.tcgetattr(fd)
            attrs[0] = 0
            attrs[1] = 0
            attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
            attrs[3] = 0
            attrs[4] = termios.B115200
            attrs[5] = termios.B115200
            attrs[6][termios.VMIN] = 0
            attrs[6][termios.VTIME] = 0
            termios.tcsetattr(fd, termios.TCSANOW, attrs)
            os.write(fd, (command + "\n").encode("ascii"))
            deadline = time.monotonic() + (0.6 if command == "FASTBOOT" else 1.0)
            while time.monotonic() < deadline:
                rlist, _, _ = select.select([fd], [], [], 0.1)
                if fd in rlist:
                    try:
                        data = os.read(fd, 4096)
                    except OSError:
                        break
                    if not data:
                        break
                    chunks.append(data)
        finally:
            try:
                os.close(fd)
            except OSError:
                pass
        return {
            "ok": True,
            "port": port,
            "command": command,
            "reply": b"".join(chunks).decode("utf-8", "replace"),
        }


def parse_touch_diag(text: str) -> dict:
    """Parse `kern.unixnu_touch_diag` text including its 40x60 delta matrix."""
    metrics: dict[str, int | str] = {}
    rows: list[list[int]] = []
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        m_row = re.match(r"^row\s+(\d+):\s*(.+)$", line)
        if m_row:
            vals = [int(tok) for tok in m_row.group(2).split() if re.fullmatch(r"-?\d+", tok)]
            rows.append(vals)
            continue
        for tok in line.split():
            if "=" not in tok:
                continue
            k, v = tok.split("=", 1)
            if re.fullmatch(r"-?\d+", v):
                metrics[k] = int(v)
            else:
                metrics[k] = v

    under300 = int(metrics.get("under300", 0)) if isinstance(metrics.get("under300"), int) else 0
    over300 = int(metrics.get("over300", 0)) if isinstance(metrics.get("over300"), int) else 0
    poisoned_hint = under300 >= 110 and over300 < 70
    return {
        "metrics": metrics,
        "rows": rows,
        "row_count": len(rows),
        "col_count": len(rows[0]) if rows else 0,
        "poisoned_hint": poisoned_hint,
        "raw": text,
    }


def parse_wifi_diag(text: str) -> dict:
    metrics: dict[str, str] = {}
    notes: list[str] = []
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("note:"):
            notes.append(s[5:].strip())
            continue
        for tok in s.split():
            if "=" in tok:
                k, v = tok.split("=", 1)
                metrics[k] = v
    return {"metrics": metrics, "notes": notes, "raw": text}
