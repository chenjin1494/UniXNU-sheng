#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host ASan/UBSan checks for package/KvmCore.h and root-only KVM sysctl wiring in BootDiagExport.c."""
from __future__ import annotations

import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package"


def main() -> int:
    export = (PACKAGE / "BootDiagExport.c").read_text(encoding="utf-8")
    for name in ("unixnu_fb_frame", "unixnu_input_touch", "unixnu_input_button"):
        if name not in export:
            raise SystemExit(f"FAIL: BootDiagExport.c missing {name}")
    # Verify none of the three KVM sysctls expose CTLFLAG_ANYBODY and all check uid == 0.
    kvm_section = export.split("Phase 5: Root-only kernel KVM", 1)[1]
    code_only = "\n".join(line.split("//", 1)[0] for line in kvm_section.splitlines())
    if "CTLFLAG_ANYBODY" in code_only:
        raise SystemExit("FAIL: KVM sysctls must NOT set CTLFLAG_ANYBODY")
    if code_only.count("kauth_cred_getuid(kauth_cred_get()) != 0") < 3:
        raise SystemExit("FAIL: all 3 KVM sysctls must enforce uid == 0")

    with tempfile.TemporaryDirectory(prefix="sheng-kvm-test-") as tmp:
        bin_path = pathlib.Path(tmp) / "kvm_core_host"
        subprocess.run(
            [
                "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined",
                str(PACKAGE / "tests" / "kvm_core_host.c"),
                "-o", str(bin_path),
            ],
            check=True,
        )
        subprocess.run([str(bin_path)], check=True)
        # Also verify clean compilation as C++17 (TouchProbe.cpp compatibility).
        subprocess.run(
            [
                "c++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                "-x", "c++", "-fsyntax-only",
                str(PACKAGE / "KvmCore.h"),
            ],
            check=True,
        )
    print("PASS: check-kvm-host OK (C11 ASan/UBSan + C++17 + root-only sysctl audit)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
