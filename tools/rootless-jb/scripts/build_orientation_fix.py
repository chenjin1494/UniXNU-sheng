#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build (and optionally deploy) ShengOrientationFix.dylib + Filter plist for UniXNUTweakLoader.dylib."""
from __future__ import annotations

import argparse
import json
import os
import plistlib
import select
import shlex
import socket
import struct
import subprocess
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src" / "ShengOrientationFix.m"
OUT_DIR = ROOT / "build"
PAGESIZE = 16384
BUNDLE_ID = "org.unixnu.sheng.orientationfix"
JB_ROOT = "/private/var/db/.sysdata.9c4e7a2b"
REMOTE_TWEAK_DIR = f"{JB_ROOT}/usr/lib/TweakInject"
REMOTE_JBCTL = f"{JB_ROOT}/usr/local/bin/jbctl"
CONSOLE_URL = "http://127.0.0.1:8787/api/status"
CONSOLE_TOKEN_PATH = Path.home() / ".config" / "unixnu-console" / "token"
USBMUXD_PATH = "/var/run/usbmuxd"


def _usbmux_send_plist(sock: socket.socket, payload: dict, tag: int) -> None:
    body = plistlib.dumps(payload, fmt=plistlib.FMT_XML)
    sock.sendall(struct.pack("<IIII", 16 + len(body), 1, 8, tag) + body)


def _usbmux_recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("usbmuxd closed connection")
        buf.extend(chunk)
    return bytes(buf)


def _usbmux_recv_plist(sock: socket.socket) -> tuple[dict, int]:
    length, _ver, _msg, tag = struct.unpack("<IIII", _usbmux_recv_exact(sock, 16))
    return plistlib.loads(_usbmux_recv_exact(sock, length - 16)), tag


def run_usbmux_stdio_proxy(device_port: int = 2222) -> None:
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.connect(USBMUXD_PATH)
        _usbmux_send_plist(s, {
            "MessageType": "ListDevices",
            "ClientVersionString": "sheng-orientation-fix",
            "ProgName": "sheng-orientation-fix",
        }, 1)
        resp, _ = _usbmux_recv_plist(s)
    devs = [
        e["Properties"]
        for e in resp.get("DeviceList", [])
        if e.get("Properties", {}).get("ConnectionType", "USB") == "USB"
    ]
    if not devs:
        raise SystemExit("No USB iOS/iPadOS device found via /var/run/usbmuxd")

    remote = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        remote.connect(USBMUXD_PATH)
        _usbmux_send_plist(remote, {
            "MessageType": "Connect",
            "ClientVersionString": "sheng-orientation-fix",
            "ProgName": "sheng-orientation-fix",
            "DeviceID": int(devs[0]["DeviceID"]),
            "PortNumber": socket.htons(int(device_port)),
        }, 2)
        res, _ = _usbmux_recv_plist(remote)
        if res.get("MessageType") != "Result" or res.get("Number") != 0:
            raise SystemExit(f"usbmuxd Connect refused: {res}")

        in_fd = sys.stdin.fileno()
        out_fd = sys.stdout.fileno()
        r_fd = remote.fileno()
        while True:
            readable, _, _ = select.select([in_fd, r_fd], [], [], 30.0)
            if in_fd in readable:
                data = os.read(in_fd, 65536)
                if not data:
                    break
                remote.sendall(data)
            if r_fd in readable:
                data = remote.recv(65536)
                if not data:
                    break
                os.write(out_fd, data)
    finally:
        remote.close()


def _resolve_iphoneos_toolchain() -> tuple[str, str]:
    fallback_clang = Path(
        "/Applications/Xcode.app/Contents/Developer/Toolchains/"
        "XcodeDefault.xctoolchain/usr/bin/clang"
    )
    fallback_sdk = Path(
        "/Applications/Xcode.app/Contents/Developer/Platforms/"
        "iPhoneOS.platform/Developer/SDKs/iPhoneOS.sdk"
    )
    try:
        sdk = subprocess.check_output(
            ["xcrun", "--sdk", "iphoneos", "--show-sdk-path"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        clang = subprocess.check_output(
            ["xcrun", "--sdk", "iphoneos", "--find", "clang"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        if sdk and clang:
            return clang, sdk
    except subprocess.CalledProcessError:
        pass
    if fallback_clang.is_file() and fallback_sdk.is_dir():
        return str(fallback_clang), str(fallback_sdk)
    raise SystemExit("Unable to locate iphoneos clang / SDK via xcrun or Xcode.app")


def build_artifacts(out_dir: Path, pagesize: int) -> tuple[Path, Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    dylib = out_dir / "ShengOrientationFix.dylib"
    plist = out_dir / "ShengOrientationFix.plist"

    clang, sdk = _resolve_iphoneos_toolchain()
    subprocess.run([
        clang,
        "-arch", "arm64e",
        "-miphoneos-version-min=17.0",
        "-isysroot", sdk,
        "-dynamiclib", "-fobjc-arc", "-O2",
        "-Wall", "-Wextra",
        "-Wl,-segalign,0x4000",
        "-Wl,-install_name,@rpath/ShengOrientationFix.dylib",
        "-framework", "Foundation",
        str(SRC), "-o", str(dylib),
    ], check=True)
    subprocess.run([
        "codesign", "--force", "--sign", "-",
        "--identifier", BUNDLE_ID,
        "--pagesize", str(pagesize),
        str(dylib),
    ], check=True)
    subprocess.run(["codesign", "--verify", "--strict", str(dylib)], check=True)

    plist.write_bytes(plistlib.dumps(
        {"Filter": {"Bundles": ["com.apple.springboard"]}},
        fmt=plistlib.FMT_XML,
    ))
    print(f"Built {dylib} ({dylib.stat().st_size} B) and {plist}")
    return dylib, plist


def check_console_idle() -> None:
    if not CONSOLE_TOKEN_PATH.is_file():
        return
    token = CONSOLE_TOKEN_PATH.read_text(encoding="utf-8").strip()
    req = urllib.request.Request(
        CONSOLE_URL,
        headers={"Authorization": f"Bearer {token}"},
    )
    try:
        with urllib.request.urlopen(req, timeout=3) as resp:
            status = json.loads(resp.read().decode("utf-8"))
    except Exception:
        return
    active = status.get("active_job")
    if active is not None:
        raise SystemExit(f"Console reports active_job={active!r}; refusing to deploy/respring while busy.")


def ssh_base(host: str, port: int, key: str | None, use_usbmux: bool) -> list[str]:
    cmd = ["ssh"]
    if key:
        cmd.extend(["-i", key, "-o", "IdentitiesOnly=yes"])
    cmd.extend([
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "LogLevel=ERROR",
        "-o", "ConnectTimeout=10",
    ])
    if use_usbmux:
        proxy = f"{shlex.quote(sys.executable)} {shlex.quote(str(Path(__file__).resolve()))} --usbmux-stdio-proxy"
        cmd.extend(["-o", f"ProxyCommand={proxy}", "root@usbmux"])
    else:
        cmd.extend(["-p", str(port), f"root@{host}"])
    return cmd


def ssh_run(base: list[str], remote_cmd: str, stdin_data: bytes | None = None) -> subprocess.CompletedProcess:
    r = subprocess.run(base + [remote_cmd], input=stdin_data, capture_output=True, check=False)
    if r.returncode != 0:
        print(f"SSH failed (rc={r.returncode}): {remote_cmd}", file=sys.stderr)
        if r.stderr:
            print(r.stderr.decode(errors="replace"), file=sys.stderr)
        raise SystemExit(r.returncode)
    return r


def deploy_artifacts(
    dylib: Path,
    plist: Path,
    host: str,
    port: int,
    key: str | None,
    use_usbmux: bool,
    respring: bool,
    tweak_dir: str,
) -> None:
    base = ssh_base(host, port, key, use_usbmux)
    qdir = shlex.quote(tweak_dir)
    ssh_run(base, f"mkdir {qdir}")

    for local_path, mode in ((dylib, "755"), (plist, "644")):
        dst = f"{tweak_dir}/{local_path.name}"
        tmp = f"{dst}.tmp"
        qdst = shlex.quote(dst)
        qtmp = shlex.quote(tmp)
        print(f"Uploading {local_path.name} -> {dst} ({local_path.stat().st_size} B)")
        ssh_run(
            base,
            f"cat > {qtmp} && chmod {mode} {qtmp} && mv {qtmp} {qdst}",
            stdin_data=local_path.read_bytes(),
        )

    if respring:
        print("Respringing SpringBoard via jbctl...")
        r = ssh_run(base, f"{shlex.quote(REMOTE_JBCTL)} respring")
        if r.stdout:
            print(r.stdout.decode(errors="replace").strip())


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out-dir", type=Path, default=OUT_DIR)
    ap.add_argument("--pagesize", type=int, default=PAGESIZE)
    ap.add_argument("--deploy", action="store_true", help="Deploy built artifacts to device TweakInject")
    ap.add_argument("--respring", action="store_true", help="Respring SpringBoard after --deploy")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=12222)
    ap.add_argument("--key", default=None)
    ap.add_argument("--usbmux", action="store_true", help="Connect directly via /var/run/usbmuxd stdio proxy")
    ap.add_argument("--usbmux-stdio-proxy", action="store_true", help=argparse.SUPPRESS)
    ap.add_argument("--tweak-dir", default=REMOTE_TWEAK_DIR)
    ap.add_argument("--skip-console-check", action="store_true")
    args = ap.parse_args()

    if args.usbmux_stdio_proxy:
        run_usbmux_stdio_proxy(2222)
        return

    dylib, plist = build_artifacts(args.out_dir, args.pagesize)
    if args.deploy:
        if not args.skip_console_check:
            check_console_idle()
        deploy_artifacts(
            dylib, plist,
            host=args.host,
            port=args.port,
            key=args.key,
            use_usbmux=args.usbmux,
            respring=args.respring,
            tweak_dir=args.tweak_dir,
        )


if __name__ == "__main__":
    main()
