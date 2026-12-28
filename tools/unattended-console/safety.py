# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hard-coded flashing and control safety gate for the sheng unattended console.

These checks cannot be bypassed by HTTP parameters:
- UniXNU/UEFI images may ONLY be flashed to `boot_b` when `current-slot == b`.
- `fastboot boot` is forbidden for UniXNU/UEFI images.
- Fastboot-boot-only Linux reader images (`*linux-log*.img`) may ONLY use `fastboot boot`
  and must NEVER be flashed to `boot_b`.
- `dtbo_b`, `slot_a`, and all `*_a` partitions are permanently forbidden.
"""
from __future__ import annotations

import hashlib
import re
import struct
from pathlib import Path

FORBIDDEN_TOKENS = (
    "slot_a",
    "dtbo_b",
    "dtbo_a",
    "boot_a",
    "vendor_boot_a",
    "vendor_boot_b",
    "super",
    "userdata",
    "erase",
    "format",
    "flashing",
    "set_active",
    "oem",
)

FORBIDDEN_PART_RE = re.compile(r"(?:^|[^a-z0-9])[a-z0-9_]+_a(?:$|[^a-z0-9])", re.I)


class SafetyError(ValueError):
    """Raised when an operation violates mandatory flashing or control policy."""


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_android_boot_header(path: Path) -> dict:
    with path.open("rb") as fh:
        hdr = fh.read(64)
    if len(hdr) < 48 or hdr[:8] != b"ANDROID!":
        raise SafetyError(f"{path.name}: not an Android boot image (missing ANDROID! magic)")
    kernel_size, ramdisk_size, os_version, header_size = struct.unpack_from("<IIII", hdr, 8)
    header_version = struct.unpack_from("<I", hdr, 40)[0]
    if header_version != 4:
        raise SafetyError(f"{path.name}: expected Android boot header v4, got v{header_version}")
    return {
        "header_version": header_version,
        "header_size": header_size,
        "kernel_size": kernel_size,
        "ramdisk_size": ramdisk_size,
        "os_version": os_version,
    }


def _is_within(path: Path, allowed_roots: list[Path]) -> bool:
    rp = path.resolve()
    for root in allowed_roots:
        try:
            rp.relative_to(root.resolve())
            return True
        except ValueError:
            continue
    return False


def validate_flash_boot_b(image_path: Path, allowed_roots: list[Path], current_slot: str | None) -> dict:
    if current_slot != "b":
        raise SafetyError(
            f"Refusing to flash boot_b while current-slot={current_slot!r} (must be 'b'; never touch slot_a)"
        )
    resolved = image_path.resolve()
    if not resolved.is_file():
        raise SafetyError(f"Image not found: {resolved}")
    if not _is_within(resolved, allowed_roots):
        raise SafetyError(f"Image path outside allowed directories: {resolved}")
    low = resolved.name.lower()
    if "linux-log" in low or "linux-ref" in low:
        raise SafetyError(
            f"Refusing to flash fastboot-boot-only Linux image {resolved.name} to boot_b"
        )
    if not low.endswith(".img"):
        raise SafetyError(f"Only .img files may be flashed to boot_b: {resolved.name}")
    info = parse_android_boot_header(resolved)
    info["path"] = str(resolved)
    info["size"] = resolved.stat().st_size
    info["sha256"] = sha256_file(resolved)
    return info


def validate_linux_reader(reader_path: Path, allowed_roots: list[Path]) -> dict:
    resolved = reader_path.resolve()
    if not resolved.is_file():
        raise SafetyError(f"Linux reader image not found: {resolved}")
    if not _is_within(resolved, allowed_roots):
        raise SafetyError(f"Reader path outside allowed directories: {resolved}")
    low = resolved.name.lower()
    if "linux-log" not in low:
        raise SafetyError(
            f"Only fastboot-boot-only *linux-log*.img images may use `fastboot boot`, got {resolved.name}"
        )
    info = parse_android_boot_header(resolved)
    info["path"] = str(resolved)
    info["size"] = resolved.stat().st_size
    info["sha256"] = sha256_file(resolved)
    return info


def build_safe_fastboot_flash_cmd(serial: str, image_path: Path, allowed_roots: list[Path], current_slot: str | None) -> tuple[list[str], dict]:
    if not serial or not re.fullmatch(r"[A-Za-z0-9._:-]+", serial):
        raise SafetyError(f"Invalid fastboot serial: {serial!r}")
    info = validate_flash_boot_b(image_path, allowed_roots, current_slot)
    cmd = ["fastboot", "-s", serial, "flash", "boot_b", str(info["path"])]
    assert_no_forbidden_fastboot_args(cmd)
    return cmd, info


def build_safe_fastboot_boot_reader_cmd(serial: str, reader_path: Path, allowed_roots: list[Path]) -> tuple[list[str], dict]:
    if not serial or not re.fullmatch(r"[A-Za-z0-9._:-]+", serial):
        raise SafetyError(f"Invalid fastboot serial: {serial!r}")
    info = validate_linux_reader(reader_path, allowed_roots)
    cmd = ["fastboot", "-s", serial, "boot", str(info["path"])]
    assert_no_forbidden_fastboot_args(cmd)
    return cmd, info


def assert_no_forbidden_fastboot_args(cmd: list[str]) -> None:
    if not cmd or cmd[0] != "fastboot":
        raise SafetyError(f"Expected fastboot command, got {cmd!r}")
    # Inspect flags/partition tokens (skip the resolved image filename at the end when checking *_a).
    action_tokens = cmd[1:-1] if len(cmd) >= 2 and cmd[-1].endswith(".img") else cmd[1:]
    joined = " ".join(action_tokens).lower()
    for tok in FORBIDDEN_TOKENS:
        if tok in joined:
            raise SafetyError(f"Forbidden fastboot token {tok!r} in command {cmd!r}")
    if FORBIDDEN_PART_RE.search(joined):
        raise SafetyError(f"Forbidden *_a partition reference in command {cmd!r}")
    if "boot" in action_tokens and "flash" not in action_tokens:
        # `fastboot boot` is ONLY permitted for *linux-log*.img
        target = cmd[-1].lower()
        if "linux-log" not in Path(target).name:
            raise SafetyError("`fastboot boot` is strictly forbidden for non-linux-log images")
    if "flash" in action_tokens:
        idx = action_tokens.index("flash")
        if idx + 1 >= len(action_tokens) or action_tokens[idx + 1] != "boot_b":
            raise SafetyError(f"`fastboot flash` is strictly restricted to boot_b, got {cmd!r}")


def validate_sysctl_write(entry: dict, raw_value: object) -> int:
    if entry.get("access") != "rw":
        raise SafetyError(f"sysctl {entry['name']} is read-only")
    try:
        if isinstance(raw_value, bool):
            raise ValueError("boolean not accepted")
        if isinstance(raw_value, str):
            val = int(raw_value.strip(), 0)
        elif isinstance(raw_value, int):
            val = raw_value
        else:
            raise ValueError("unsupported type")
    except ValueError as exc:
        raise SafetyError(f"Invalid integer value for {entry['name']}: {raw_value!r}") from exc

    allowed = entry.get("allowed_values")
    if allowed is not None:
        allowed_ints = [int(v, 0) if isinstance(v, str) else int(v) for v in allowed]
        if val not in allowed_ints:
            raise SafetyError(f"Value {val} not allowed for {entry['name']} (allowed: {allowed_ints})")
    if "min" in entry and val < int(entry["min"]):
        raise SafetyError(f"Value {val} below min {entry['min']} for {entry['name']}")
    if "max" in entry and val > int(entry["max"]):
        raise SafetyError(f"Value {val} above max {entry['max']} for {entry['name']}")
    return val


def sanitize_single_shell_cmd(cmd: str) -> str:
    text = cmd.strip()
    if not text:
        raise SafetyError("Empty command")
    if len(text) > 240:
        raise SafetyError("Command too long (max 240 chars)")
    if any(ch in text for ch in ("\n", "\r", "\x00", ";", "`", "$(")):
        raise SafetyError("Only a single simple unixnu-sh command is allowed (no newlines/chaining)")
    if "|" in text or "&&" in text or "||" in text:
        raise SafetyError("unixnu-sh does not support pipes or chaining; use the console filter box on the host")
    return text
