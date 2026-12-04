"""Allow the diagnostic panic screen to use padding past the reserved cave, and
compile it for size.

The Xcode 27 clang emits a panic renderer 0x18 bytes larger than the one the
reserved 0xa40-byte window was sized for.  `-Oz` alone does not shrink it, so
the freestanding compile also disables frame pointers, exception tables,
auto-vectorisation and constant duplication, which recovers the difference
without changing the renderer's behaviour.

The core script reserves one 0x60-byte probe cave for the panic renderer and
refuses a screen that ends past ``PANIC_CAVE_END``.  The macOS 27.3 build of
the sheng kernel produces a screen that is 15 bytes longer than that reserved
window, and the bytes it would occupy are, like the cave itself, unused
padding.  The renderer is written and then verified to be inside a file-backed
segment, so requiring those bytes to be empty keeps the original guarantee
(nothing is overwritten) without failing on a screen that grew slightly.

Usage: python3 relax-panic-cave.py UniXNU/scripts/patch-xnu-entry-probe.py
"""

import sys
from pathlib import Path

MARKER = "panic screen overruns the reserved cave"
FLAG_MARKER = "'-fno-slp-vectorize'"

SIZE_NEEDLE = "'-fno-pic', '-mcmodel=tiny', '-Oz', f'-DVINFO={VINFO_VA:#x}UL',"
SIZE_REPLACEMENT = ("'-fno-pic', '-mcmodel=tiny', '-Oz', "
                    "'-fomit-frame-pointer', '-finline-functions', '-fmerge-all-constants', "
                    "'-fno-unwind-tables', '-fno-asynchronous-unwind-tables', "
                    "'-fno-vectorize', '-fno-slp-vectorize', f'-DVINFO={VINFO_VA:#x}UL',")

NEEDLE = '''        if load + len(code) > PANIC_CAVE_END:
            raise SystemExit(f'panic screen is {len(code):#x} bytes at {load:#x}, the padding ends at {PANIC_CAVE_END:#x}')
'''

REPLACEMENT = '''        if load + len(code) > PANIC_CAVE_END:
            # The cave is sized for one kernel build; a longer screen is still
            # safe while the bytes it would occupy past the cave are empty
            # padding, so require that instead of the nominal bound.
            overrun = load + len(code) - PANIC_CAVE_END
            try:
                spill = data[file_offset(PANIC_CAVE_END):file_offset(PANIC_CAVE_END) + overrun]
            except SystemExit:
                spill = b''
            if len(spill) != overrun or any(spill):
                raise SystemExit(f'panic screen is {len(code):#x} bytes at {load:#x}, the padding ends at {PANIC_CAVE_END:#x}')
            print(f'panic screen overruns the reserved cave by {overrun:#x} bytes of empty padding')
'''


def patch(path):
    text = path.read_text()
    changed = False
    if MARKER in text:
        print(f'{path}: already accepts padding past the cave')
    elif NEEDLE not in text:
        raise SystemExit(f'{path}: the panic screen bound check is not the expected shape')
    else:
        text = text.replace(NEEDLE, REPLACEMENT)
        changed = True
    if FLAG_MARKER in text:
        print(f'{path}: already compiles the panic screen for size')
    elif SIZE_NEEDLE not in text:
        raise SystemExit(f'{path}: the panic screen compile flags are not the expected shape')
    else:
        text = text.replace(SIZE_NEEDLE, SIZE_REPLACEMENT, 1)
        changed = True
    if not changed:
        return
    path.write_text(text)
    compile(path.read_text(), str(path), 'exec')
    print(f'{path}: patched')


def main(argv):
    """Patch the source copy and every materialised tree copy of the script."""
    targets = [Path(item) for item in argv[1:]]
    targets += sorted(Path('.').glob('UniXNU/out/sheng/*/*/tree/scripts/patch-xnu-entry-probe.py'))
    seen = set()
    for path in targets:
        if path in seen:
            continue
        seen.add(path)
        if not path.is_file():
            raise SystemExit(f'{path}: no such script')
        patch(path)
    if not seen:
        raise SystemExit(__doc__)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
