#!/usr/bin/env python3
"""Enable firmware debug output and the Advanced Logger QR exporter.

The board firmware is a DEBUG_CLANGPDB build, but sheng.dsc leaves
PcdDebugPrintErrorLevel at the MdePkg default, so almost every DEBUG() line
is dropped before it reaches the frame buffer log. This raises the level and
adds UniXNUPkg/Driver/AdvancedLogDxe, which is what the Tools menu plugin
needs to page the Advanced Logger buffer out as QR codes.

Usage: python3 .github/patches/verbose-log.py [UFEFI_ROOT]
"""

from pathlib import Path
import sys

root = Path(sys.argv[1] if len(sys.argv) > 1 else "uefi-sheng")
dsc = root / "Platforms/Xiaomi/shengPkg/sheng.dsc"
fdf = root / "Platforms/Xiaomi/shengPkg/sheng.fdf"

PCDS = (
    '  gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0x2F\n'
    '  gEfiMdePkgTokenSpaceGuid.PcdDebugPrintErrorLevel|0xFFFFFFFF\n'
    '  gUniXNUPkgTokenSpaceGuid.PcdUniXNUDeviceModel|"sheng"\n'
)

COMPONENT = "  UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf\n"

LIBS = (
    "  AdvancedLoggerAccessLib|AdvLoggerPkg/Library/AdvancedLoggerAccessLib/AdvancedLoggerAccessLib.inf\n"
    "  QrEncoderLib|MsGraphicsPkg/Library/QrEncoderLib/QrEncoderLib.inf\n"
)

FDF_INF = "INF UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf\n"

MARK_PCD = "PcdDebugPrintErrorLevel|0xFFFFFFFF"
MARK_COMPONENT = "UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf"
MARK_LIB = "AdvancedLoggerAccessLib|"


def insert_before(text, marker, block, where):
    index = text.find(marker)
    if index < 0:
        raise SystemExit(f"{where}: marker {marker!r} not found")
    return text[:index] + block + text[index:]


def main():
    if not dsc.is_file():
        raise SystemExit(f"{dsc}: not found")

    text = dsc.read_text()
    changed = False

    if MARK_PCD not in text:
        text = insert_before(text, "[LibraryClasses]", PCDS, str(dsc))
        changed = True

    if MARK_COMPONENT not in text:
        last = text.rfind("\n[LibraryClasses]")
        if last < 0:
            raise SystemExit(f"{dsc}: second [LibraryClasses] not found")
        text = text[:last] + "\n" + COMPONENT + text[last:]
        changed = True

    if MARK_LIB not in text:
        text = text.rstrip("\n") + "\n" + LIBS
        changed = True

    if changed:
        dsc.write_text(text)
        print(f"{dsc}: patched")
    else:
        print(f"{dsc}: already patched")

    text = fdf.read_text()
    if MARK_COMPONENT not in text:
        text = insert_before(
            text,
            "INF QcomPkg/Drivers/IortDtDxe/IortDtDxe.inf\n",
            FDF_INF,
            str(fdf),
        )
        fdf.write_text(text)
        print(f"{fdf}: patched")
    else:
        print(f"{fdf}: already patched")


if __name__ == "__main__":
    main()
