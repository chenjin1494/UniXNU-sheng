#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Deploy Procursus bootstrap + ElleKit + Sileo into stealth root /private/var/db/.sysdata.9c4e7a2b.

Zero /var/jb or /private/var/jb directory or symlink is created on disk.
Relies on the kernel namei() prefix redirect in sheng-rootless-jb.patch (jb=1) so upstream
Procursus/dpkg/apt/Sileo/ElleKit binaries run unmodified while physically living under the
stealth root (and hidden app staging dir /private/var/containers/Bundle/Application/.sysdata-apps).
All absolute /var/jb symlinks inside bootstrap are rewritten to the stealth root at deploy time.

Usage:
  python3 bootstrap.py --downloads /path/to/downloads --port 12222
  python3 bootstrap.py --downloads /path/to/downloads --dry-run
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "out"
TWEAK_LOADER = OUT / "UniXNUTweakLoader.dylib"
JB_UICACHE = OUT / "jb-uicache"
JB_INIT = OUT / "jbinit.sh"
JB_CTL = OUT / "jbctl"

JB_ROOT = "/private/var/db/.sysdata.9c4e7a2b"
JB_APPS_STAGE = "/private/var/containers/Bundle/Application/.sysdata-apps"

PROCURSUS_SOURCES = """Types: deb
URIs: https://apt.procurs.us/
Suites: iphoneos-arm64/1800
Components: main
"""

SILEO_SOURCES = """Types: deb
URIs: https://ellekit.space/
Suites: ./
Components:
Trusted: yes

Types: deb
URIs: https://havoc.app/
Suites: ./
Components:

Types: deb
URIs: https://repo.chariz.com/
Suites: ./
Components:
"""


def host_env() -> dict[str, str]:
    return dict(os.environ, PATH="/opt/local/bin:/opt/homebrew/bin:/usr/local/bin:" + os.environ.get("PATH", ""))


def ssh_base(host: str, port: int, key: str | None) -> list[str]:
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
        print(f"SSH FAILED (rc={r.returncode}): {remote_cmd}", file=sys.stderr)
        if r.stdout:
            print("STDOUT:", r.stdout.decode(errors="replace"), file=sys.stderr)
        if r.stderr:
            print("STDERR:", r.stderr.decode(errors="replace"), file=sys.stderr)
        raise SystemExit(r.returncode)
    return r


def bootstrap_device_tar(base: list[str], bootstrap_zst: Path) -> str:
    """Upload Procursus tar and its /var/jb dylib dependencies directly into stealth root."""
    r = ssh_run(base, f"{JB_ROOT}/usr/bin/tar --version", check=False)
    if r.returncode == 0:
        return f"{JB_ROOT}/usr/bin/tar"

    print("Bootstrapping stealth tar + runtime libs from Procursus archive...")
    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        subprocess.run(
            ["tar", "--zstd", "-xf", str(bootstrap_zst), "-C", td,
             "./var/jb/usr/bin/tar", "./var/jb/usr/lib"],
            env=host_env(), check=True,
        )
        tar_bin = td_path / "var/jb/usr/bin/tar"
        seen: set[str] = set()
        queue = [("/var/jb/usr/bin/tar", tar_bin)]
        uploads: list[tuple[str, Path]] = []
        while queue:
            dev_p, host_p = queue.pop(0)
            if dev_p in seen:
                continue
            seen.add(dev_p)
            uploads.append((dev_p, host_p))
            deps = subprocess.check_output(["otool", "-L", str(host_p)], text=True)
            for line in deps.splitlines()[1:]:
                dep = line.strip().split(" ", 1)[0]
                if dep.startswith("@rpath/"):
                    dep = "/var/jb/usr/lib/" + dep[len("@rpath/"):]
                if dep.startswith("/var/jb/") and dep not in seen:
                    cand = td_path / dep.lstrip("/")
                    if cand.exists():
                        queue.append((dep, cand.resolve()))
        ssh_run(base, f"mkdir {JB_ROOT} {JB_ROOT}/usr {JB_ROOT}/usr/bin {JB_ROOT}/usr/lib && chmod 755 {JB_ROOT} {JB_ROOT}/usr {JB_ROOT}/usr/bin {JB_ROOT}/usr/lib")
        for dev_p, host_p in uploads:
            rel = dev_p.removeprefix("/var/jb/")
            target = f"{JB_ROOT}/{rel}"
            print(f"  uploading {rel} ({host_p.stat().st_size} B)")
            ssh_run(base, f"cat > {shlex.quote(target)} && chmod 755 {shlex.quote(target)}", stdin_data=host_p.read_bytes())
    return f"{JB_ROOT}/usr/bin/tar"


def relocate_bootstrap_tar(bootstrap_zst: Path, out_tar: Path) -> None:
    """Repack bootstrap tar with ./var/jb symlinks rewritten to stealth root (keeps file bytes intact)."""
    import tarfile
    print(f"Relocating symlinks inside {bootstrap_zst.name} -> {JB_ROOT}...")
    zstd = subprocess.Popen(["zstd", "-dc", str(bootstrap_zst)], stdout=subprocess.PIPE, env=host_env())
    assert zstd.stdout is not None
    rewritten = 0
    with tarfile.open(fileobj=zstd.stdout, mode="r|") as tin, tarfile.open(out_tar, mode="w") as tout:
        for member in tin:
            if member.issym():
                if member.linkname == "/var/jb":
                    member.linkname = JB_ROOT
                    rewritten += 1
                elif member.linkname.startswith("/var/jb/"):
                    member.linkname = JB_ROOT + member.linkname[len("/var/jb"):]
                    rewritten += 1
                elif member.linkname == "/private/var/jb":
                    member.linkname = JB_ROOT
                    rewritten += 1
                elif member.linkname.startswith("/private/var/jb/"):
                    member.linkname = JB_ROOT + member.linkname[len("/private/var/jb"):]
                    rewritten += 1
            fobj = tin.extractfile(member) if member.isfile() else None
            tout.addfile(member, fobj)
    rc = zstd.wait()
    if rc != 0:
        raise SystemExit(f"zstd -dc failed (rc={rc})")
    print(f"  rewrote {rewritten} symlink target(s); staged {out_tar} ({out_tar.stat().st_size} B)")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--downloads", type=Path, required=True, help="Dir containing bootstrap-iphoneos-arm64.tar.zst, ellekit_*.deb, org.coolstar.sileo_*.deb")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=12222)
    ap.add_argument("--key", default=None)
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    dl = args.downloads.resolve()
    bootstrap_zst = dl / "bootstrap-iphoneos-arm64.tar.zst"
    ellekit_debs = sorted(dl.glob("ellekit_*_iphoneos-arm64.deb"))
    sileo_debs = sorted(dl.glob("org.coolstar.sileo_*_iphoneos-arm64.deb"))
    if not bootstrap_zst.is_file() or not ellekit_debs or not sileo_debs:
        raise SystemExit(f"Missing required archives in {dl}")
    ellekit_deb = ellekit_debs[-1]
    sileo_deb = sileo_debs[-1]
    for req in (TWEAK_LOADER, JB_UICACHE, JB_INIT, JB_CTL):
        if not req.is_file():
            raise SystemExit(f"Missing built artifact: {req} (run scripts/build.py first)")

    if args.dry_run:
        print(f"DRY-RUN: would extract {bootstrap_zst.name} -> {JB_ROOT} (with symlink relocation),")
        print(f"         install {ellekit_deb.name} + {sileo_deb.name}, stage Sileo.app -> {JB_APPS_STAGE},")
        print("         register via jb-uicache --register-disk, and keep /var/jb absent on disk.")
        return

    base = ssh_base(args.host, args.port, args.key)
    r = ssh_run(base, "id; sysctl kern.osversion; ls /var/jb 2>&1 || echo NO_VAR_JB", check=False)
    print(r.stdout.decode(errors="replace").strip())

    tar_bin = bootstrap_device_tar(base, bootstrap_zst)
    print("Using device tar:", tar_bin)

    with tempfile.TemporaryDirectory() as td:
        reloc_tar = Path(td) / "bootstrap-reloc.tar"
        relocate_bootstrap_tar(bootstrap_zst, reloc_tar)
        print(f"Streaming relocated bootstrap into {JB_ROOT}...")
        with reloc_tar.open("rb") as f:
            ssh_p = subprocess.Popen(
                base + [f"{tar_bin} --strip-components=3 -xpf - -C {JB_ROOT}"],
                stdin=f,
            )
            rc = ssh_p.wait()
            if rc != 0:
                raise SystemExit(f"Bootstrap extraction failed (rc={rc})")

    # Upload our stealth native binaries + APT sources + debs
    ssh_run(base, f"mkdir {JB_ROOT}/etc/apt {JB_ROOT}/etc/apt/sources.list.d {JB_ROOT}/var/root {JB_ROOT}/var/root/debs {JB_ROOT}/usr/local {JB_ROOT}/usr/local/bin {JB_ROOT}/usr/libexec {JB_ROOT}/usr/lib/TweakInject {JB_ROOT}/Library/MobileSubstrate {JB_ROOT}/Applications")
    for src, dst, mode in (
        (TWEAK_LOADER, f"{JB_ROOT}/usr/lib/UniXNUTweakLoader.dylib", "755"),
        (JB_UICACHE, f"{JB_ROOT}/usr/local/bin/jb-uicache", "755"),
        (JB_INIT, f"{JB_ROOT}/usr/libexec/jbinit.sh", "755"),
        (JB_CTL, f"{JB_ROOT}/usr/local/bin/jbctl", "755"),
        (ellekit_deb, f"{JB_ROOT}/var/root/debs/{ellekit_deb.name}", "644"),
        (sileo_deb, f"{JB_ROOT}/var/root/debs/{sileo_deb.name}", "644"),
    ):
        print(f"Uploading {src.name} -> {dst} ({src.stat().st_size} B)")
        ssh_run(base, f"cat > {shlex.quote(dst)} && chmod {mode} {shlex.quote(dst)}", stdin_data=src.read_bytes())

    ssh_run(base, f"cat > {JB_ROOT}/etc/apt/sources.list.d/procursus.sources && chmod 644 {JB_ROOT}/etc/apt/sources.list.d/procursus.sources", stdin_data=PROCURSUS_SOURCES.encode())
    ssh_run(base, f"cat > {JB_ROOT}/etc/apt/sources.list.d/sileo.sources && chmod 644 {JB_ROOT}/etc/apt/sources.list.d/sileo.sources", stdin_data=SILEO_SOURCES.encode())

    setup_sh = f"""set -e
umask 022
JB="{JB_ROOT}"
JBAPPS="{JB_APPS_STAGE}"
export PATH="$JB/usr/local/bin:$JB/usr/bin:$JB/bin:$JB/usr/sbin:$JB/sbin:/usr/libexec:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"
chmod 755 "$JB" "$JB/bin" "$JB/usr" "$JB/usr/bin" "$JB/usr/lib" "$JB/Applications" "$JB/Library" 2>/dev/null || true
if [ -x "$JB/prep_bootstrap.sh" ]; then
    "$JB/bin/sh" "$JB/prep_bootstrap.sh" || true
fi
# Ensure virtual 'firmware' package exists (Procursus `firmware` tool checks //var/jb/var/lib/dpkg/status).
if ! grep -q "^Package: firmware$" "$JB/Library/dpkg/status"; then
    cat >> "$JB/Library/dpkg/status" <<'ST'

Package: firmware
Status: install ok installed
Priority: required
Section: System
Installed-Size: 0
Maintainer: Procursus Team <support@procurs.us>
Architecture: iphoneos-arm64
Version: 27.3.1
Description: almost impressive apple frameworks
Name: iOS Firmware

ST
fi
"$JB/usr/bin/dpkg" --configure -a || true
# Unpack ellekit first and disable its launchd-hooking postinst/loader (our kernel injects UniXNUTweakLoader.dylib safely).
"$JB/usr/bin/dpkg" --unpack "$JB/var/root/debs/{ellekit_deb.name}"
if [ -f "$JB/Library/dpkg/info/ellekit.postinst" ]; then
    printf '#!/var/jb/bin/sh\nexit 0\n' > "$JB/Library/dpkg/info/ellekit.postinst"
    chmod 755 "$JB/Library/dpkg/info/ellekit.postinst"
fi
if [ -f "$JB/usr/libexec/ellekit/loader" ]; then
    chmod 644 "$JB/usr/libexec/ellekit/loader"
fi
"$JB/usr/bin/dpkg" --unpack "$JB/var/root/debs/{sileo_deb.name}"
"$JB/usr/bin/dpkg" --configure -a
chown 0:0 "$JB/Applications/Sileo.app/giveMeRoot"
chmod 4755 "$JB/Applications/Sileo.app/giveMeRoot"
# Keep MobileSubstrate DynamicLibraries pointed at TweakInject inside stealth root
rm -f "$JB/Library/MobileSubstrate/DynamicLibraries"
ln -s "$JB/usr/lib/TweakInject" "$JB/Library/MobileSubstrate/DynamicLibraries"
# Stage Sileo.app into hidden .sysdata-apps container dir for InstallCoordination
rm -rf "$JBAPPS/Applications/Sileo.app"
mkdir -p "$JBAPPS/Applications"
cp -a "$JB/Applications/Sileo.app" "$JBAPPS/Applications/"
chmod -R a+rX "$JBAPPS/Applications/Sileo.app"
chown -R _installd:_installd "$JBAPPS/Applications/Sileo.app"
rm -f "$JBAPPS/Applications/Sileo.app/giveMeRoot"
ln -s "$JB/Applications/Sileo.app/giveMeRoot" "$JBAPPS/Applications/Sileo.app/giveMeRoot"
"$JB/usr/local/bin/jb-uicache" --register-disk "$JBAPPS"
"$JB/usr/libexec/jbinit.sh"
echo "=== verify ==="
ls -la "$JB/Applications/Sileo.app/giveMeRoot" "$JB/usr/lib/libellekit.dylib" "$JB/usr/lib/UniXNUTweakLoader.dylib"
"$JB/usr/bin/dpkg" -l ellekit org.coolstar.sileo
"""
    print("Running prep_bootstrap.sh, dpkg -i (ElleKit + Sileo), staging .sysdata-apps, registering Sileo...")
    r = ssh_run(base, f"{JB_ROOT}/bin/sh", stdin_data=setup_sh.encode())
    print(r.stdout.decode(errors="replace"))
    if r.stderr:
        print(r.stderr.decode(errors="replace"), file=sys.stderr)
    print("Stealth Procursus + ElleKit + Sileo bootstrap COMPLETE!")


if __name__ == "__main__":
    main()
