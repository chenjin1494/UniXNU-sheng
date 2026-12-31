#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build and run ASan/UBSan host unit tests for sheng_orient_math.h."""
from __future__ import annotations

import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TEST_SRC = ROOT / "tests" / "orient_math_host.c"


def _resolve_host_clang() -> list[str]:
    xcode_clang = Path(
        "/Applications/Xcode.app/Contents/Developer/Toolchains/"
        "XcodeDefault.xctoolchain/usr/bin/clang"
    )
    xcode_sdk = Path(
        "/Applications/Xcode.app/Contents/Developer/Platforms/"
        "MacOSX.platform/Developer/SDKs/MacOSX.sdk"
    )
    if xcode_clang.is_file() and xcode_sdk.is_dir():
        return [str(xcode_clang), "-isysroot", str(xcode_sdk)]
    return ["cc"]


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="sheng-orient-math-") as td:
        bin_path = Path(td) / "orient_math_host"
        subprocess.run([
            *_resolve_host_clang(),
            "-std=c11",
            "-O2",
            "-g",
            "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            str(TEST_SRC),
            "-o", str(bin_path),
        ], check=True)
        subprocess.run([str(bin_path)], check=True)


if __name__ == "__main__":
    main()
