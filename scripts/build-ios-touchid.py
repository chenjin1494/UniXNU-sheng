#!/usr/bin/env python3
"""Build the minimal iPadOS Touch ID BiometricKit plugin (libBKDM1.dylib) and LaunchDaemon plist."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def run(*cmd: object) -> None:
    subprocess.run([str(x) for x in cmd], check=True)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("target", nargs="?", default="ios27")
    parser.add_argument("--pagesize", default=os.environ.get("UNIXNU_PAGE_SIZE", "16384"))
    args = parser.parse_args(argv)

    if args.target != "ios27":
        raise SystemExit(f"Unsupported iOS Touch ID target: {args.target!r} (expected 'ios27')")
    pagesize = str(args.pagesize)
    if pagesize not in ("4096", "16384"):
        raise SystemExit(f"UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}")

    out = args.output.resolve()
    lib_dir = out / "lib"
    daemons_dir = out / "daemons"
    lib_dir.mkdir(parents=True, exist_ok=True)
    daemons_dir.mkdir(parents=True, exist_ok=True)

    fp_dir = ROOT / "scripts/fp"
    dylib = lib_dir / "libBKDM1.dylib"
    plist_src = fp_dir / "org.unixnu.biometrickitd.mesa.plist"
    plist_dst = daemons_dir / plist_src.name

    sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True).strip()
    clang = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--find", "clang"], text=True).strip()

    run(
        clang,
        "-dynamiclib",
        "-O2",
        "-fobjc-arc",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-deprecated-declarations",
        "-arch", "arm64e",
        "-miphoneos-version-min=17.0",
        "-isysroot", sdk,
        "-install_name", "/usr/lib/libBKDM1.dylib",
        "-I", ROOT / "package",
        "-I", ROOT / "scripts",
        "-I", fp_dir,
        "-F", fp_dir / "ios-stubs",
        "-framework", "Foundation",
        "-framework", "IOKit",
        "-framework", "BiometricSupport",
        "-framework", "BiometricKit",
        fp_dir / "sheng_bkdm1.m",
        fp_dir / "sheng_fpc_bridge.c",
        "-o", dylib,
    )
    run(
        "codesign", "--force", "--sign", "-",
        "--pagesize", pagesize,
        "--identifier", "org.unixnu.sheng.touchid.bkdm1",
        dylib,
    )
    run("codesign", "--verify", "--strict", dylib)
    shutil.copy2(plist_src, plist_dst)

    report = {
        "target": args.target,
        "pagesize": int(pagesize),
        "directories": {
            "lib": "lib",
            "daemons": "daemons",
        },
        "files": {
            "lib/libBKDM1.dylib": sha256_file(dylib),
            f"daemons/{plist_dst.name}": sha256_file(plist_dst),
        },
    }
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
