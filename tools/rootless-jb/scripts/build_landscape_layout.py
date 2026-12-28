#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build ShengLandscapeLayout.dylib + Filter plist for UniXNUTweakLoader.dylib."""
from __future__ import annotations

import argparse
import plistlib
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src" / "ShengLandscapeLayout.m"
OUT_DIR = ROOT / "build"
PAGESIZE = 16384


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", type=Path, default=OUT_DIR)
    ap.add_argument("--pagesize", type=int, default=PAGESIZE)
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    dylib = args.out_dir / "ShengLandscapeLayout.dylib"
    plist = args.out_dir / "ShengLandscapeLayout.plist"

    sdk = subprocess.check_output(
        ["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True
    ).strip()
    subprocess.run([
        "xcrun", "--sdk", "iphoneos", "clang",
        "-arch", "arm64e",
        "-miphoneos-version-min=17.0",
        "-isysroot", sdk,
        "-dynamiclib", "-fobjc-arc", "-O2",
        "-framework", "Foundation",
        "-framework", "UIKit",
        "-framework", "CoreGraphics",
        str(SRC), "-o", str(dylib),
    ], check=True)
    subprocess.run([
        "codesign", "--force", "--sign", "-",
        "--identifier", "org.unixnu.sheng.landscapelayout",
        "--pagesize", str(args.pagesize),
        str(dylib),
    ], check=True)
    subprocess.run(["codesign", "--verify", "--strict", str(dylib)], check=True)

    plist.write_bytes(plistlib.dumps(
        {"Filter": {"Bundles": ["com.apple.springboard"]}},
        fmt=plistlib.FMT_XML,
    ))
    print(f"Built {dylib} ({dylib.stat().st_size} B) and {plist}")


if __name__ == "__main__":
    main()
