#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-only unit tests for the sheng unattended console (never touches hardware)."""
from __future__ import annotations

import errno
import importlib.util
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import device  # noqa: E402
import jobs  # noqa: E402
import kvm  # noqa: E402
import safety  # noqa: E402
import server  # noqa: E402


def make_boot_v4(path: Path) -> None:
    hdr = bytearray(64)
    hdr[0:8] = b"ANDROID!"
    struct.pack_into("<IIII", hdr, 8, 4096, 8192, 0, 1580)
    struct.pack_into("<I", hdr, 40, 4)
    path.write_bytes(bytes(hdr) + b"\x00" * 1024)


class TestSafetyGate(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.boot_img = self.root / "boot-12gb.img"
        self.linux_img = self.root / "linux-log.img"
        make_boot_v4(self.boot_img)
        make_boot_v4(self.linux_img)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def test_allow_flash_boot_b_on_slot_b(self) -> None:
        cmd, info = safety.build_safe_fastboot_flash_cmd("bb064ca7", self.boot_img, [self.root], "b")
        self.assertEqual(cmd, ["fastboot", "-s", "bb064ca7", "flash", "boot_b", str(self.boot_img.resolve())])
        self.assertEqual(info["header_version"], 4)

    def test_reject_flash_when_slot_a(self) -> None:
        with self.assertRaises(safety.SafetyError):
            safety.build_safe_fastboot_flash_cmd("bb064ca7", self.boot_img, [self.root], "a")

    def test_reject_flash_linux_log_to_boot_b(self) -> None:
        with self.assertRaises(safety.SafetyError):
            safety.build_safe_fastboot_flash_cmd("bb064ca7", self.linux_img, [self.root], "b")

    def test_allow_fastboot_boot_linux_log(self) -> None:
        cmd, _ = safety.build_safe_fastboot_boot_reader_cmd("bb064ca7", self.linux_img, [self.root])
        self.assertEqual(cmd, ["fastboot", "-s", "bb064ca7", "boot", str(self.linux_img.resolve())])

    def test_reject_fastboot_boot_unixnu_image(self) -> None:
        with self.assertRaises(safety.SafetyError):
            safety.build_safe_fastboot_boot_reader_cmd("bb064ca7", self.boot_img, [self.root])

    def test_reject_forbidden_args(self) -> None:
        bad_cmds = [
            ["fastboot", "flash", "boot_a", str(self.boot_img)],
            ["fastboot", "flash", "dtbo_b", str(self.boot_img)],
            ["fastboot", "flash", "vendor_boot_b", str(self.boot_img)],
            ["fastboot", "erase", "userdata"],
            ["fastboot", "set_active", "a"],
            ["fastboot", "boot", str(self.boot_img)],
            ["fastboot", "oem", "unlock"],
            ["fastboot", "format", "super"],
            ["fastboot", "flash", "slot_a", str(self.boot_img)],
        ]
        for cmd in bad_cmds:
            with self.subTest(cmd=cmd):
                with self.assertRaises(safety.SafetyError):
                    safety.assert_no_forbidden_fastboot_args(cmd)

    def test_reject_path_traversal(self) -> None:
        outside = tempfile.TemporaryDirectory()
        try:
            other = Path(outside.name) / "boot-12gb.img"
            make_boot_v4(other)
            with self.assertRaises(safety.SafetyError):
                safety.validate_flash_boot_b(other, [self.root], "b")
        finally:
            outside.cleanup()

    def test_reject_bad_header_version(self) -> None:
        bad = self.root / "bad.img"
        hdr = bytearray(64)
        hdr[0:8] = b"ANDROID!"
        struct.pack_into("<I", hdr, 40, 2)
        bad.write_bytes(bytes(hdr))
        with self.assertRaises(safety.SafetyError):
            safety.parse_android_boot_header(bad)

    def test_sysctl_validation(self) -> None:
        entry = {"name": "kern.unixnu_kb_backlight", "access": "rw", "min": 0, "max": 100}
        self.assertEqual(safety.validate_sysctl_write(entry, "50"), 50)
        with self.assertRaises(safety.SafetyError):
            safety.validate_sysctl_write(entry, 101)
        with self.assertRaises(safety.SafetyError):
            safety.validate_sysctl_write({"name": "kern.x", "access": "rd"}, 1)
        enum_entry = {"name": "kern.unixnu_sleep_psci", "access": "rw", "allowed_values": [0, 0x40000004]}
        self.assertEqual(safety.validate_sysctl_write(enum_entry, "0x40000004"), 0x40000004)
        with self.assertRaises(safety.SafetyError):
            safety.validate_sysctl_write(enum_entry, 7)

    def test_shell_sanitizer(self) -> None:
        self.assertEqual(safety.sanitize_single_shell_cmd("  ifconfig en0  "), "ifconfig en0")
        for bad in ("ls | grep a", "ls && id", "ls; id", "echo $(id)", "ls\nid", ""):
            with self.subTest(bad=bad):
                with self.assertRaises(safety.SafetyError):
                    safety.sanitize_single_shell_cmd(bad)


class TestTelemetryParsers(unittest.TestCase):
    def test_touch_poisoned_hint(self) -> None:
        rows = "\n".join(f"row {r}: " + " ".join("-500" if (r < 3 and c < 50) else "0" for c in range(60)) for r in range(40))
        sample = f"frames=1234 min=-583 max=12 under300=148 over300=0 lid=0 heal=0 abnormal=12\n{rows}"
        parsed = device.parse_touch_diag(sample)
        self.assertTrue(parsed["poisoned_hint"])
        self.assertEqual(parsed["row_count"], 40)
        self.assertEqual(parsed["col_count"], 60)
        self.assertEqual(parsed["metrics"]["min"], -583)
        self.assertEqual(parsed["metrics"]["under300"], 148)

    def test_touch_healthy(self) -> None:
        parsed = device.parse_touch_diag("min=-18 max=24 under300=0 over300=0\nrow 0: 0 1 -2")
        self.assertFalse(parsed["poisoned_hint"])
        self.assertEqual(parsed["rows"], [[0, 1, -2]])

    def test_wifi_diag(self) -> None:
        parsed = device.parse_wifi_diag("st=ready scans=5 bss2g=3 bss5g=2 power=1\nnote: scan type 3 held (0 fresh)")
        self.assertEqual(parsed["metrics"]["scans"], "5")
        self.assertEqual(parsed["metrics"]["bss5g"], "2")
        self.assertEqual(parsed["notes"], ["scan type 3 held (0 fresh)"])

    def test_xnusu_diag_parser_and_control_gate(self) -> None:
        sample = "en=1 pre=1 safe=0 rules=3 ports=14 hprocs=12 phit=54 hw=1 hwhit=504 clktrap=671118 rh=1 rphit=1261 rmhit=474 rlshit=341\n"
        parsed = device.parse_xnusu_diag(sample)
        self.assertEqual(parsed["metrics"]["rh"], "1")
        self.assertEqual(parsed["metrics"]["rphit"], "1261")
        self.assertEqual(parsed["metrics"]["hprocs"], "12")

        bridge = device.DeviceBridge(HERE.parents[2])
        with mock.patch.object(bridge, "ssh_exec", return_value=(0, "ok", "")) as mock_ssh:
            res = bridge.run_xnusu_control("root-hide", "mode", "denylist")
            self.assertTrue(res["ok"])
            self.assertIn("module action root-hide mode denylist", mock_ssh.call_args[0][0])
            res2 = bridge.run_xnusu_control("hw-spoof", "preset", "ipad17_3_m5")
            self.assertTrue(res2["ok"])
        for bad in (
            ("hw-spoof", "preset", "bad;rm -rf /"),
            ("root-hide", "mode", "evil"),
            ("module", "enable", "../bad"),
            ("shell", "exec", "id"),
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(safety.SafetyError):
                    bridge.run_xnusu_control(*bad)


class TestHttpAuthAndMockedStatus(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.token = "a" * 64
        self.app = server.ConsoleApp("127.0.0.1", 0, self.token, Path(self.tmp.name))
        self.app.device.probe_state = lambda force=False: {
            "state": "FASTBOOT",
            "timestamp": "2026-12-26 12:00:00",
            "fastboot_serial": "bb064ca7",
            "fastboot_devices": ["bb064ca7"],
            "current_slot": "b",
            "product": "sheng",
            "uefi_port": None,
            "linux_port": None,
            "ipad_usb": False,
            "usbmux": {"port": 12222, "port_open": False, "managed_alive": False, "pid": None, "external": False},
            "ssh_user": "root",
            "usb_interesting": [],
        }
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), server.make_handler(self.app))
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()
        self.tmp.cleanup()

    def _get(self, path: str, headers: dict[str, str] | None = None) -> tuple[int, str]:
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}{path}", headers=headers or {})
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                return r.status, r.read().decode("utf-8")
        except urllib.error.HTTPError as e:
            try:
                return e.code, e.read().decode("utf-8")
            finally:
                e.close()

    def _post(self, path: str, payload: dict, headers: dict[str, str] | None = None) -> tuple[int, str]:
        hdrs = {"Content-Type": "application/json", **(headers or {})}
        req = urllib.request.Request(
            f"http://127.0.0.1:{self.port}{path}",
            data=json.dumps(payload).encode("utf-8"),
            headers=hdrs,
            method="POST",
        )
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                return r.status, r.read().decode("utf-8")
        except urllib.error.HTTPError as e:
            try:
                return e.code, e.read().decode("utf-8")
            finally:
                e.close()

    def test_auth_and_endpoints(self) -> None:
        code, body = self._get("/")
        self.assertEqual(code, 200)
        self.assertIn("sheng 无人值守控制台", body)

        code, _ = self._get("/api/status")
        self.assertEqual(code, 401)

        code, body = self._get("/api/status", {"Authorization": f"Bearer {self.token}"})
        self.assertEqual(code, 200)
        data = json.loads(body)
        self.assertEqual(data["device"]["state"], "FASTBOOT")
        self.assertEqual(data["device"]["fastboot_serial"], "bb064ca7")

        code, body = self._get("/api/features", {"Authorization": f"Bearer {self.token}"})
        self.assertEqual(code, 200)
        feats = json.loads(body)
        expected_sysctls = len(self.app.registry.get().get("sysctl", []))
        self.assertGreaterEqual(expected_sysctls, 45)
        self.assertEqual(len(feats["sysctl"]), expected_sysctls)

        code, _ = self._post("/api/xnusu/control", {"target": "hw-spoof", "action": "status"})
        self.assertEqual(code, 401)

        code, _ = self._post(
            "/api/xnusu/control",
            {"target": "hw-spoof", "action": "preset", "arg": "evil;id"},
            {"Authorization": f"Bearer {self.token}"},
        )
        self.assertEqual(code, 400)

        code, _ = self._get("/api/kvm/stats")
        self.assertEqual(code, 401)

        code, body = self._get("/api/kvm/stats", {"Authorization": f"Bearer {self.token}"})
        self.assertEqual(code, 200)
        self.assertTrue(json.loads(body)["ok"])

        code, _ = self._post(
            "/api/kvm/touch",
            {"action": "down", "id": 9, "nx": 0.5, "ny": 0.5},
            {"Authorization": f"Bearer {self.token}"},
        )
        self.assertEqual(code, 400)

        code, _ = self._post(
            "/api/kvm/button",
            {"button": "power", "ms": 9999},
            {"Authorization": f"Bearer {self.token}"},
        )
        self.assertEqual(code, 400)

        code, _ = self._post(
            "/api/sysctl/kern.sheng_reboot_bootloader",
            {"value": 1, "confirm": False},
            {"Authorization": f"Bearer {self.token}"},
        )
        self.assertEqual(code, 400)

        code, _ = self._post(
            "/api/action/flash-boot-b",
            {"image_path": "/tmp/evil.img", "confirm": True},
            {"Authorization": f"Bearer {self.token}"},
        )
        self.assertEqual(code, 400)

        code, _ = self._get("/api/status", {"Host": "evil.example.com", "Authorization": f"Bearer {self.token}"})
        self.assertEqual(code, 403)


class TestKvmBridge(unittest.TestCase):
    def test_coord_mapping_rotations(self) -> None:
        self.assertEqual(kvm.map_normalized_to_touch_ui(0.0, 0.0, 0), (0, 0))
        self.assertEqual(kvm.map_normalized_to_touch_ui(1.0, 1.0, 0), (30480, 20320))
        self.assertEqual(kvm.map_normalized_to_touch_ui(0.0, 1.0, 90), (30480, 20320))
        self.assertEqual(kvm.map_normalized_to_touch_ui(0.0, 0.0, 180), (30480, 20320))
        self.assertEqual(kvm.map_normalized_to_touch_ui(1.0, 0.0, 270), (30480, 20320))
        with self.assertRaises(safety.SafetyError):
            kvm.map_normalized_to_touch_ui(1.2, 0.5, 0)
        with self.assertRaises(safety.SafetyError):
            kvm.map_normalized_to_touch_ui(0.5, 0.5, 45)

    def test_parse_fb_frame(self) -> None:
        pix = b"\x00\xf8" * 4
        hdr = struct.pack(kvm.KVM_FB_HDR_FMT, kvm.KVM_FB_MAGIC, 1, 7, 2, 2, 1, 0, 8, 8, len(pix), 0)
        parsed = kvm.parse_fb_frame(hdr + pix)
        self.assertEqual(parsed["flip_count"], 7)
        self.assertEqual(parsed["width"], 2)
        self.assertEqual(parsed["pixels"], pix)
        self.assertFalse(parsed["unchanged"])
        hdr_u = struct.pack(kvm.KVM_FB_HDR_FMT, kvm.KVM_FB_MAGIC, 1, 7, 2, 2, 1, kvm.KVM_FB_FLAG_UNCHANGED, 8, 8, 0, 0)
        self.assertTrue(kvm.parse_fb_frame(hdr_u)["unchanged"])
        with self.assertRaises(safety.SafetyError):
            kvm.parse_fb_frame(b"BAD!")


class TestJobsDeadlockRegression(unittest.TestCase):
    def test_start_uefi_log_twice_does_not_deadlock(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fake = Path(tmp) / "fake_uefi.py"
            fake.write_text("import time; time.sleep(10)\n", encoding="utf-8")
            jm = jobs.JobManager(Path(tmp), jobs.EventHub())
            st1 = jm.start_uefi_log(fake)
            self.assertTrue(st1["running"])
            st2 = jm.start_uefi_log(fake)
            self.assertTrue(st2["running"])
            self.assertEqual(st1["pid"], st2["pid"])
            st3 = jm.stop_uefi_log()
            self.assertFalse(st3["running"])

    def test_jobs_persist_across_restart_and_mark_interrupted(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            jm1 = jobs.JobManager(Path(tmp), jobs.EventHub())
            meta = jm1.start_job("test", "quick echo", [sys.executable, "-c", "print('hi')"], Path(tmp))
            for _ in range(50):
                if jm1.active_job() is None:
                    break
                import time as _t
                _t.sleep(0.05)
            # Simulate an interrupted running entry written before crash
            idx_path = Path(tmp) / "jobs" / "index.json"
            items = json.loads(idx_path.read_text(encoding="utf-8"))
            items.append({"id": "crashed-job", "kind": "build", "title": "crashed", "status": "running", "started_epoch": 1.0, "started_at": "2026-12-31 00:00:00"})
            idx_path.write_text(json.dumps(items), encoding="utf-8")

            jm2 = jobs.JobManager(Path(tmp), jobs.EventHub())
            listed = {j["id"]: j for j in jm2.list_jobs()}
            self.assertIn(meta["id"], listed)
            self.assertEqual(listed[meta["id"]]["status"], "succeeded")
            self.assertEqual(listed["crashed-job"]["status"], "interrupted")

    def test_build_commands_enforce_incremental_and_clean_base_rules(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            app = server.ConsoleApp("127.0.0.1", 0, "c" * 64, Path(tmp))
            kcmd, _, _ = app.build_command_for("build-kernel")
            kstr = " ".join(kcmd)
            self.assertIn("UNIXNU_REUSE_FILESET_REFERENCE=1", kstr)
            self.assertIn("--uefi", kstr)
            pcmd, _, _ = app.build_command_for("build-payload-bootimg")
            pstr = " ".join(pcmd)
            self.assertIn("00000001", pstr)
            self.assertIn("firmware-stage-", pstr)
            self.assertIn("bluetooth-owner-trust", pstr)


def _load_usbmux_module():
    script_path = HERE.parents[2] / "UniXNU" / "scripts" / "usbmux-forward.py"
    spec = importlib.util.spec_from_file_location("usbmux_forward_under_test", script_path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class _RaisingStream:
    def __init__(self, exc: BaseException) -> None:
        self.exc = exc
        self.closed = False
        self.write_calls = 0

    def write(self, _data: str) -> int:
        self.write_calls += 1
        raise self.exc

    def flush(self) -> None:
        raise self.exc

    def isatty(self) -> bool:
        return False


class TestUsbmuxForwardSafety(unittest.TestCase):
    def setUp(self) -> None:
        self.mod = _load_usbmux_module()
        self.mod.configure_logging(quiet=False, log_file=None)

    def tearDown(self) -> None:
        self.mod.configure_logging(quiet=False, log_file=None)

    def test_cli_backward_compatible_and_new_flags(self) -> None:
        parser = self.mod.build_arg_parser()
        a0 = parser.parse_args([])
        self.assertEqual((a0.local_port, a0.device_port, a0.quiet, a0.log_file), (2222, 2222, False, None))

        a1 = parser.parse_args(["12222", "2222"])
        self.assertEqual((a1.local_port, a1.device_port, a1.quiet, a1.log_file), (12222, 2222, False, None))

        a2 = parser.parse_args(["12222", "2222", "--quiet"])
        self.assertEqual((a2.local_port, a2.device_port, a2.quiet), (12222, 2222, True))

        a3 = parser.parse_args(["--quiet", "12222", "2222"])
        self.assertEqual((a3.local_port, a3.device_port, a3.quiet), (12222, 2222, True))

        a4 = parser.parse_args(["12222", "2222", "--log-file", "/tmp/usbmux.log", "--udid", "UDID1"])
        self.assertEqual((a4.local_port, a4.device_port, a4.log_file, a4.udid), (12222, 2222, "/tmp/usbmux.log", "UDID1"))

    def test_safe_log_survives_eio_and_broken_pipe_without_dropping_sockets(self) -> None:
        bad_out = _RaisingStream(OSError(errno.EIO, "Input/output error"))
        bad_err = _RaisingStream(BrokenPipeError(errno.EPIPE, "Broken pipe"))

        with mock.patch.object(sys, "stdout", bad_out), mock.patch.object(sys, "stderr", bad_err):
            self.mod.safe_log("first stdout line")
            self.mod.safe_log("second stdout line")
            self.assertEqual(bad_out.write_calls, 1)
            self.assertIs(sys.stdout, self.mod._NULL_STREAM)

            self.mod.safe_log("first stderr line", err=True)
            self.mod.safe_log("second stderr line", err=True)
            self.assertEqual(bad_err.write_calls, 1)
            self.assertIs(sys.stderr, self.mod._NULL_STREAM)

        # End-to-end handle_client bridge test with broken stdout/stderr streams
        client_peer, client_srv = socket.socketpair()
        remote_srv, remote_peer = socket.socketpair()
        bad_out2 = _RaisingStream(OSError(errno.EIO, "Input/output error"))
        bad_err2 = _RaisingStream(BrokenPipeError(errno.EPIPE, "Broken pipe"))
        try:
            with (
                mock.patch.object(sys, "stdout", bad_out2),
                mock.patch.object(sys, "stderr", bad_err2),
                mock.patch.object(self.mod, "list_usb_devices", return_value=[{"DeviceID": 1, "ProductID": 0x12AB}]),
                mock.patch.object(self.mod, "connect_device_port", return_value=remote_srv),
            ):
                t = threading.Thread(target=self.mod.handle_client, args=(client_srv, 2222, None), daemon=True)
                t.start()
                client_peer.settimeout(3.0)
                remote_peer.settimeout(3.0)
                client_peer.sendall(b"ping-over-eio")
                self.assertEqual(remote_peer.recv(64), b"ping-over-eio")
                remote_peer.sendall(b"pong-over-eio")
                self.assertEqual(client_peer.recv(64), b"pong-over-eio")
                client_peer.shutdown(socket.SHUT_WR)
                t.join(timeout=3.0)
                self.assertFalse(t.is_alive())
                self.assertEqual(bad_out2.write_calls, 1)
        finally:
            for s in (client_peer, client_srv, remote_srv, remote_peer):
                try:
                    s.close()
                except OSError:
                    pass

    def test_handle_client_closes_client_and_remote_on_pre_bridge_error(self) -> None:
        client_peer, client_srv = socket.socketpair()
        remote_srv, remote_peer = socket.socketpair()
        bad_out = _RaisingStream(OSError(errno.EIO, "Input/output error"))
        bad_err = _RaisingStream(OSError(errno.EIO, "Input/output error"))
        try:
            with (
                mock.patch.object(sys, "stdout", bad_out),
                mock.patch.object(sys, "stderr", bad_err),
                mock.patch.object(self.mod, "list_usb_devices", return_value=[{"DeviceID": 2, "ProductID": 0x12AB}]),
                mock.patch.object(self.mod, "connect_device_port", return_value=remote_srv),
                mock.patch.object(self.mod, "bridge", side_effect=RuntimeError("pre-bridge failure")),
            ):
                self.mod.handle_client(client_srv, 2222, None)
            self.assertEqual(client_srv.fileno(), -1)
            self.assertEqual(remote_srv.fileno(), -1)
        finally:
            for s in (client_peer, client_srv, remote_srv, remote_peer):
                try:
                    s.close()
                except OSError:
                    pass

    def test_install_signal_handlers_ignores_sigpipe_and_detached_sighup(self) -> None:
        installed: dict[int, object] = {}

        def fake_signal(sig: int, handler: object) -> None:
            installed[sig] = handler

        with (
            mock.patch.object(self.mod, "_is_live_tty", return_value=False),
            mock.patch.object(self.mod, "_is_detached", return_value=True),
            mock.patch("signal.signal", side_effect=fake_signal),
        ):
            self.mod.install_signal_handlers()
        self.assertEqual(installed.get(signal.SIGPIPE), signal.SIG_IGN)
        self.assertEqual(installed.get(signal.SIGHUP), signal.SIG_IGN)

    def test_safe_log_file_and_quiet_mode(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / "usbmux.log"
            bad_out = _RaisingStream(OSError(errno.EIO, "dead"))
            with mock.patch.object(sys, "stdout", bad_out):
                self.mod.configure_logging(quiet=False, log_file=str(log_path))
                self.mod.safe_log("line-one")
                self.mod.safe_log("line-two", err=True)
                self.assertEqual(bad_out.write_calls, 0)
            self.assertEqual(log_path.read_text(encoding="utf-8").splitlines(), ["line-one", "line-two"])

            with mock.patch.object(sys, "stdout", bad_out):
                self.mod.configure_logging(quiet=True, log_file=None)
                self.mod.safe_log("silenced")
                self.assertEqual(bad_out.write_calls, 0)


class TestUsbmuxConsoleRecovery(unittest.TestCase):
    def setUp(self) -> None:
        self.workspace_root = HERE.parents[2]
        self.bridge = device.DeviceBridge(self.workspace_root)
        self.bridge.ssh_port = 12222

    def test_verified_usbmux_cmdline_matching(self) -> None:
        good = [
            "/opt/local/Library/Frameworks/Python.framework/Versions/3.14/Resources/Python.app/Contents/MacOS/Python /Users/u/UniXNU/scripts/usbmux-forward.py 12222 2222",
            "python3 /tmp/usbmux-forward.py 12222 2222 --quiet",
            "python3 -u /tmp/usbmux-forward.py --log-file /tmp/a.log 12222 2222",
            "/tmp/usbmux-forward.py --quiet --udid ABC 12222",
        ]
        for cmd in good:
            with self.subTest(good=cmd):
                self.assertTrue(device.DeviceBridge._is_verified_usbmux_cmdline(cmd, 12222))

        bad = [
            "python3 /tmp/usbmux-forward.py 2222 2222",
            "grep usbmux-forward.py 12222",
            "python3 -c 'usbmux-forward.py 12222 2222'",
            "python3 /tmp/other.py usbmux-forward.py 12222 2222",
        ]
        for cmd in bad:
            with self.subTest(bad=cmd):
                self.assertFalse(device.DeviceBridge._is_verified_usbmux_cmdline(cmd, 12222))

    def test_usbmux_status_avoids_tcp_probe_when_managed_alive(self) -> None:
        fake_proc = mock.MagicMock()
        fake_proc.poll.return_value = None
        fake_proc.pid = 42424
        self.bridge._usbmux_proc = fake_proc
        with (
            mock.patch.object(self.bridge, "_listener_pids", return_value=[42424]) as mock_lsof,
            mock.patch.object(self.bridge, "_tcp_probe", side_effect=AssertionError("must not raw TCP probe")),
        ):
            st = self.bridge.usbmux_status()
            self.assertTrue(st["port_open"])
            self.assertTrue(st["managed_alive"])
            self.assertEqual(st["pid"], 42424)
            self.assertFalse(st["external"])
            self.assertTrue(self.bridge.ssh_port_open())
            mock_lsof.assert_called_with(pid=42424)

    def test_start_usbmux_uses_devnull_new_session_and_quiet(self) -> None:
        fake_proc = mock.MagicMock()
        fake_proc.poll.return_value = None
        fake_proc.pid = 51515
        with (
            mock.patch.object(
                self.bridge,
                "usbmux_status",
                side_effect=[
                    {"port": 12222, "port_open": False, "managed_alive": False, "pid": None, "external": False},
                    {"port": 12222, "port_open": True, "managed_alive": True, "pid": 51515, "external": False},
                ],
            ),
            mock.patch.object(self.bridge, "_listener_pids", return_value=[51515]),
            mock.patch("subprocess.Popen", return_value=fake_proc) as mock_popen,
        ):
            st = self.bridge.start_usbmux()
            self.assertTrue(st["port_open"])
            self.assertEqual(st["pid"], 51515)
            args, kwargs = mock_popen.call_args
            cmd = args[0]
            self.assertIn("--quiet", cmd)
            self.assertIn("12222", cmd)
            self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
            self.assertEqual(kwargs["stdout"], subprocess.DEVNULL)
            self.assertEqual(kwargs["stderr"], subprocess.DEVNULL)
            self.assertTrue(kwargs["start_new_session"])

    def test_stop_usbmux_force_external_targets_only_verified_same_uid_pid(self) -> None:
        uid = os.getuid()
        ps_out = "\n".join(
            [
                f"50001 {uid} /opt/local/bin/python3 /repo/UniXNU/scripts/usbmux-forward.py 12222 2222",
                f"50002 {uid + 1} /opt/local/bin/python3 /repo/UniXNU/scripts/usbmux-forward.py 12222 2222",
                f"50003 {uid} /opt/local/bin/python3 /repo/UniXNU/scripts/usbmux-forward.py 2222 2222",
                f"50004 {uid} grep usbmux-forward.py 12222",
            ]
        )
        killed: list[tuple[int, int]] = []

        def fake_kill(pid: int, sig: int) -> None:
            killed.append((pid, sig))
            if sig == 0:
                raise ProcessLookupError()

        with (
            mock.patch.object(self.bridge, "_run_quick", return_value=(0, ps_out, "")),
            mock.patch.object(self.bridge, "_listener_pids", return_value=[]),
            mock.patch("os.kill", side_effect=fake_kill),
        ):
            self.bridge.stop_usbmux(force_external=False)
            self.assertEqual(killed, [])
            self.bridge.stop_usbmux(force_external=True)
            self.assertEqual(killed[0], (50001, signal.SIGTERM))
            self.assertTrue(all(pid == 50001 for pid, _ in killed))

    def test_server_restart_usbmux_passes_force_external(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tok = "b" * 64
            app = server.ConsoleApp("127.0.0.1", 0, tok, Path(tmp))
            httpd = ThreadingHTTPServer(("127.0.0.1", 0), server.make_handler(app))
            port = httpd.server_address[1]
            t = threading.Thread(target=httpd.serve_forever, daemon=True)
            t.start()
            try:
                with (
                    mock.patch.object(app.device, "stop_usbmux", return_value={"port": 12222, "port_open": False, "managed_alive": False, "pid": None, "external": False}) as mock_stop,
                    mock.patch.object(app.device, "start_usbmux", return_value={"port": 12222, "port_open": True, "managed_alive": True, "pid": 61616, "external": False}) as mock_start,
                ):
                    req = urllib.request.Request(
                        f"http://127.0.0.1:{port}/api/action/usbmux",
                        data=json.dumps({"action": "restart"}).encode("utf-8"),
                        headers={"Content-Type": "application/json", "Authorization": f"Bearer {tok}"},
                        method="POST",
                    )
                    with urllib.request.urlopen(req, timeout=5) as r:
                        self.assertEqual(r.status, 200)
                        body = json.loads(r.read().decode("utf-8"))
                        self.assertTrue(body["ok"])
                        self.assertEqual(body["usbmux"]["pid"], 61616)
                    mock_stop.assert_called_once_with(force_external=True)
                    mock_start.assert_called_once_with()
            finally:
                httpd.shutdown()
                httpd.server_close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
