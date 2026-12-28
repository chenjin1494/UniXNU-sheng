#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify that tools/unattended-console/features.toml stays in sync with BootDiagExport.c and scripts."""
from __future__ import annotations

import pathlib
import re
import sys
import tomllib

ROOT = pathlib.Path(__file__).resolve().parents[1]
DIAG_C = ROOT / "package" / "BootDiagExport.c"
FEATURES = ROOT / "tools" / "unattended-console" / "features.toml"

RW_CONFIRM_KEYWORDS = (
    "reboot",
    "aspm",
    "sleep",
    "standby",
    "bias",
    "park",
    "psci",
    "ufs_",
    "dp_ctrl",
    "ubwc",
    "diag_request",
    "input_touch",
    "input_button",
)


def parse_source_sysctls(path: pathlib.Path) -> set[str]:
    text = path.read_text(encoding="utf-8")
    found: set[str] = set()
    for m in re.finditer(r"SYSCTL_(?:PROC|INT|UINT)\(\s*_([a-z0-9]+)\s*,\s*OID_AUTO\s*,\s*([a-zA-Z0-9_]+)\s*,", text):
        found.add(f"{m.group(1)}.{m.group(2)}")
    return found


def main() -> int:
    if not DIAG_C.is_file():
        print(f"FAIL: missing {DIAG_C}", file=sys.stderr)
        return 1
    if not FEATURES.is_file():
        print(f"FAIL: missing {FEATURES}", file=sys.stderr)
        return 1

    data = tomllib.loads(FEATURES.read_text(encoding="utf-8"))
    source_sysctls = parse_source_sysctls(DIAG_C)
    entries = data.get("sysctl", [])
    reg_names: list[str] = [e["name"] for e in entries]

    errors: list[str] = []
    if len(reg_names) != len(set(reg_names)):
        seen: set[str] = set()
        for n in reg_names:
            if n in seen:
                errors.append(f"Duplicate sysctl in features.toml: {n}")
            seen.add(n)

    reg_set = set(reg_names)
    missing = sorted(source_sysctls - reg_set)
    stale = sorted(reg_set - source_sysctls)
    if missing:
        errors.append(f"Sysctls in BootDiagExport.c missing from features.toml: {missing}")
    if stale:
        errors.append(f"Sysctls in features.toml not found in BootDiagExport.c: {stale}")

    for e in entries:
        if e.get("access") == "rw" and any(k in e["name"] for k in RW_CONFIRM_KEYWORDS) and not e.get("confirm"):
            errors.append(f"High-impact rw sysctl must set confirm = true: {e['name']}")

    for section in ("test", "build"):
        for item in data.get(section, []):
            script = item.get("script")
            if script and not (ROOT / script).exists():
                errors.append(f"Missing path referenced by [[{section}]] {item.get('id')}: {script}")

    if errors:
        for err in errors:
            print("FAIL:", err, file=sys.stderr)
        return 1

    print(
        f"PASS: console sync OK ({len(source_sysctls)} sysctls, "
        f"{len(data.get('test', []))} tests, {len(data.get('build', []))} builds, "
        f"{len(data.get('shell_preset', []))} presets)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
