#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Stage and deploy stealth rootless JB runtime (/private/var/db/.sysdata.9c4e7a2b) over USB SSH.

Does NOT create /var/jb or /private/var/jb anywhere on disk.
Uses native arm64e Mach-O binaries (jbinit.sh, jbctl, jb-uicache) and FAT arm64+arm64e
UniXNUTweakLoader.dylib, compatible with stripped iPadOS 27.3.1 (unixnu-sh, no /bin/sh).

Usage:
  python3 deploy.py --stage-only             # Build local runtime overlay tar only
  python3 deploy.py --dry-run                # Show plan without touching device
  python3 deploy.py --port 12222             # Deploy loader, jb-uicache, jbinit.sh, jbctl
  python3 deploy.py --port 12222 --probe     # Also run jb-uicache --probe on live device
"""
from __future__ import annotations

import argparse
import hashlib
import io
from pathlib import Path
import shlex
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "out"
TWEAK_LOADER = OUT / "UniXNUTweakLoader.dylib"
JB_UICACHE = OUT / "jb-uicache"
JB_INIT = OUT / "jbinit.sh"
JB_CTL = OUT / "jbctl"
OVERLAY_TAR = OUT / "jb-overlay.tar"

JB_ROOT = "/private/var/db/.sysdata.9c4e7a2b"

JB_DIRS = (
    "",
    "Applications",
    "Library",
    "Library/LaunchDaemons",
    "Library/MobileSubstrate",
    "etc",
    "etc/rc.d",
    "usr",
    "usr/lib",
    "usr/lib/TweakInject",
    "usr/libexec",
    "usr/local",
    "usr/local/bin",
    "var",
    "var/log",
    "var/mobile",
    "var/root",
)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def add_dir(tf: tarfile.TarFile, arcname: str, mode: int = 0o755) -> None:
    ti = tarfile.TarInfo(name=arcname)
    ti.type = tarfile.DIRTYPE
    ti.mode = mode
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "wheel"
    ti.mtime = 1735689600
    tf.addfile(ti)


def add_bytes(tf: tarfile.TarFile, arcname: str, data: bytes, mode: int) -> None:
    ti = tarfile.TarInfo(name=arcname)
    ti.size = len(data)
    ti.mode = mode
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "wheel"
    ti.mtime = 1735689600
    tf.addfile(ti, io.BytesIO(data))


def build_overlay() -> Path:
    for req in (TWEAK_LOADER, JB_UICACHE, JB_INIT, JB_CTL):
        if not req.is_file():
            raise SystemExit(f"Missing required artifact: {req} (run scripts/build.py first)")
    OUT.mkdir(parents=True, exist_ok=True)
    tmp = OVERLAY_TAR.with_suffix(".tar.tmp")
    with tarfile.open(tmp, "w") as tf:
        for d in JB_DIRS:
            add_dir(tf, "." if not d else d)
        add_bytes(tf, "usr/lib/UniXNUTweakLoader.dylib", TWEAK_LOADER.read_bytes(), 0o755)
        add_bytes(tf, "usr/local/bin/jb-uicache", JB_UICACHE.read_bytes(), 0o755)
        add_bytes(tf, "usr/libexec/jbinit.sh", JB_INIT.read_bytes(), 0o755)
        add_bytes(tf, "usr/local/bin/jbctl", JB_CTL.read_bytes(), 0o755)
    tmp.replace(OVERLAY_TAR)
    print(f"Staged {OVERLAY_TAR} ({OVERLAY_TAR.stat().st_size} B, sha256={sha256_file(OVERLAY_TAR)})")
    return OVERLAY_TAR


def ssh_base(port: int, host: str, key: str | None) -> list[str]:
    cmd = ["ssh"]
    if key:
        cmd.extend(["-i", key, "-o", "IdentitiesOnly=yes"])
    cmd.extend([
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "LogLevel=ERROR",
        "-o", "ConnectTimeout=10",
        "-p", str(port),
        f"root@{host}",
    ])
    return cmd


def ssh_run(base: list[str], remote_cmd: str, stdin_data: bytes | None = None, check: bool = True) -> subprocess.CompletedProcess:
    r = subprocess.run(base + [remote_cmd], input=stdin_data, capture_output=True, check=False)
    if check and r.returncode != 0:
        print(f"SSH failed (rc={r.returncode}): {remote_cmd}", file=sys.stderr)
        if r.stderr:
            print(r.stderr.decode(errors="replace"), file=sys.stderr)
        raise SystemExit(r.returncode)
    return r


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--stage-only", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=12222)
    ap.add_argument("--key", default=None)
    ap.add_argument("--probe", action="store_true")
    args = ap.parse_args()

    build_overlay()
    if args.stage_only:
        return
    if args.dry_run:
        print(f"DRY-RUN: would upload stealth JB runtime to {JB_ROOT} on root@{args.host}:{args.port}")
        print("         (no /var/jb directory or symlink will be created)")
        return

    base = ssh_base(args.port, args.host, args.key)
    qroot = shlex.quote(JB_ROOT)
    # unixnu-sh mkdir ignores EEXIST and accepts multiple paths (no [ -d ] required).
    full_dirs = [JB_ROOT if not d else f"{JB_ROOT}/{d}" for d in JB_DIRS]
    ssh_run(base, "mkdir " + " ".join(shlex.quote(d) for d in full_dirs) + f" && chmod 755 {qroot}")

    uploads = (
        (TWEAK_LOADER, f"{JB_ROOT}/usr/lib/UniXNUTweakLoader.dylib"),
        (JB_UICACHE, f"{JB_ROOT}/usr/local/bin/jb-uicache"),
        (JB_INIT, f"{JB_ROOT}/usr/libexec/jbinit.sh"),
        (JB_CTL, f"{JB_ROOT}/usr/local/bin/jbctl"),
    )
    for src, dst in uploads:
        print(f"Uploading {src.name} -> {dst} ({src.stat().st_size} B)")
        ssh_run(base, f"cat > {shlex.quote(dst)} && chmod 755 {shlex.quote(dst)}", stdin_data=src.read_bytes())

    ssh_run(base, f"{qroot}/usr/libexec/jbinit.sh")
    if args.probe:
        r = ssh_run(base, f"{qroot}/usr/local/bin/jb-uicache --probe", check=False)
        print(r.stdout.decode(errors="replace"))
        if r.stderr:
            print(r.stderr.decode(errors="replace"), file=sys.stderr)

    print(f"Stealth rootless JB runtime deployed to {JB_ROOT} (no /var/jb created).")


if __name__ == "__main__":
    main()
