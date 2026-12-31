#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build stealth rootless JB userspace artifacts for sheng (iPadOS 27.3.1 / 24C101, 16 KiB pages).

Outputs under <rootless-jb>/out/:
  - UniXNUTweakLoader.dylib  (FAT arm64 + arm64e, --pagesize 16384)
  - jb-uicache               (arm64e, --pagesize 16384)
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"
OUT = ROOT / "out"

PAGESIZE = 16384
JB_ROOT = "/private/var/db/.sysdata.9c4e7a2b"

UICACHE_ENTITLEMENTS: dict[str, object] = {
    "platform-application": True,
    "com.apple.private.security.no-container": True,
    "com.apple.private.security.no-sandbox": True,
    "com.apple.private.mobileinstall.allowedSPI": [
        "Install",
        "InstallForLaunchServices",
        "InstallForInstallCoordination",
        "RegisterContentsForDiskImage",
        "UnregisterContentsForDiskImage",
        "Lookup",
        "Uninstall",
        "UninstallForLaunchServices",
        "CopyInstalledDeveloperAppsForLaunchServices",
        "UpdateSystemAppState",
    ],
    "com.apple.private.InstallCoordination.allowed": True,
    "com.apple.private.InstallCoordination.diskImageContentRegistration": True,
    "com.apple.private.InstallCoordination.DarwinupRootOperations": True,
    "com.apple.private.InstallCoordination.OSModuleOperations": True,
    "com.apple.private.coreservices.canmaplsdatabase": True,
    "com.apple.lsapplicationworkspace.rebuildappdatabases": True,
    "com.apple.private.appinstall.allowed": True,
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def codesign_and_hash(
    binary: Path,
    identifier: str,
    pagesize: int,
    entitlements: dict[str, object] | None = None,
) -> str:
    cmd = [
        "codesign", "--force", "--sign", "-",
        "--pagesize", str(pagesize),
        "--identifier", identifier,
    ]
    ent_path: Path | None = None
    try:
        if entitlements:
            fd_path = tempfile.NamedTemporaryFile(suffix=".plist", delete=False)
            fd_path.write(plistlib.dumps(entitlements, fmt=plistlib.FMT_XML))
            fd_path.close()
            ent_path = Path(fd_path.name)
            cmd.extend(["--entitlements", str(ent_path)])
        cmd.append(str(binary))
        subprocess.run(cmd, check=True)
        subprocess.run(["codesign", "--verify", "--strict", str(binary)], check=True)
    finally:
        if ent_path is not None:
            ent_path.unlink(missing_ok=True)
    detail = subprocess.run(
        ["codesign", "--display", "--verbose=4", str(binary)],
        check=True, capture_output=True, text=True,
    ).stderr
    m = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
    return m[1] if m else ""


def build_tweak_loader(sdk: str, pagesize: int) -> tuple[Path, str]:
    """Build FAT arm64 + arm64e dylib so both arm64e system apps and arm64 third-party apps load it."""
    out = OUT / "UniXNUTweakLoader.dylib"
    with tempfile.TemporaryDirectory() as td:
        slices = []
        for arch, triple in (("arm64", "arm64-apple-ios17.0"), ("arm64e", "arm64e-apple-ios27.0")):
            sl = Path(td) / f"UniXNUTweakLoader.{arch}.dylib"
            subprocess.run([
                "xcrun", "--sdk", "iphoneos", "clang",
                "-target", triple, "-isysroot", sdk,
                "-dynamiclib", "-fobjc-arc", "-Os",
                "-Wall", "-Wextra", "-Werror",
                "-I", str(SRC),
                "-install_name", f"{JB_ROOT}/usr/lib/UniXNUTweakLoader.dylib",
                "-Wl,-segalign,0x4000",
                "-framework", "Foundation",
                "-framework", "CoreFoundation",
                str(SRC / "UniXNUTweakLoader.m"),
                "-o", str(sl),
            ], check=True)
            slices.append(sl)
        subprocess.run(["lipo", "-create", *map(str, slices), "-output", str(out)], check=True)
    out.chmod(0o755)
    cdh = codesign_and_hash(out, "org.unixnu.tweakloader", pagesize)
    return out, cdh


def build_jb_uicache(sdk: str, pagesize: int) -> tuple[Path, str]:
    out = OUT / "jb-uicache"
    subprocess.run([
        "xcrun", "--sdk", "iphoneos", "clang",
        "-target", "arm64e-apple-ios27.0", "-isysroot", sdk,
        "-fobjc-arc", "-Os",
        "-Wall", "-Wextra",
        "-I", str(SRC),
        "-Wl,-segalign,0x4000",
        "-framework", "Foundation",
        str(SRC / "jb_uicache.m"),
        "-o", str(out),
    ], check=True)
    out.chmod(0o755)
    cdh = codesign_and_hash(out, "org.unixnu.jbuicache", pagesize, UICACHE_ENTITLEMENTS)
    return out, cdh


def build_c_tool(sdk: str, pagesize: int, src_name: str, out_name: str, ident: str,
                 entitlements: dict[str, object] | None = None) -> tuple[Path, str]:
    out = OUT / out_name
    subprocess.run([
        "xcrun", "--sdk", "iphoneos", "clang",
        "-target", "arm64e-apple-ios27.0", "-isysroot", sdk,
        "-Os", "-Wall", "-Wextra", "-Werror",
        "-I", str(SRC),
        "-Wl,-segalign,0x4000",
        str(SRC / src_name),
        "-o", str(out),
    ], check=True)
    out.chmod(0o755)
    cdh = codesign_and_hash(out, ident, pagesize, entitlements)
    return out, cdh


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--pagesize", type=int, default=PAGESIZE)
    args = ap.parse_args()

    OUT.mkdir(parents=True, exist_ok=True)
    sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True).strip()

    tool_ents: dict[str, object] = {
        "platform-application": True,
        "com.apple.private.security.no-container": True,
        "com.apple.private.security.no-sandbox": True,
    }
    loader, loader_cdh = build_tweak_loader(sdk, args.pagesize)
    uicache, uicache_cdh = build_jb_uicache(sdk, args.pagesize)
    jbinit, jbinit_cdh = build_c_tool(sdk, args.pagesize, "jbinit.c", "jbinit.sh", "org.unixnu.jbinit", tool_ents)
    jbctl, jbctl_cdh = build_c_tool(sdk, args.pagesize, "jbctl.c", "jbctl", "org.unixnu.jbctl", tool_ents)

    report = {
        "jb_root": JB_ROOT,
        "page_size": args.pagesize,
        "artifacts": {
            loader.name: {"size": loader.stat().st_size, "sha256": sha256_file(loader), "cdhash": loader_cdh},
            uicache.name: {"size": uicache.stat().st_size, "sha256": sha256_file(uicache), "cdhash": uicache_cdh},
            jbinit.name: {"size": jbinit.stat().st_size, "sha256": sha256_file(jbinit), "cdhash": jbinit_cdh},
            jbctl.name: {"size": jbctl.stat().st_size, "sha256": sha256_file(jbctl), "cdhash": jbctl_cdh},
        },
    }
    (OUT / "build-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
