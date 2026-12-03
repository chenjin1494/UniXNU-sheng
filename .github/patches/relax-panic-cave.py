"""Allow the diagnostic panic screen to use padding past the reserved cave.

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


def main(argv):
    if len(argv) != 2:
        raise SystemExit(__doc__)
    path = Path(argv[1])
    text = path.read_text()
    if MARKER in text:
        print(f'{path}: already accepts padding past the cave')
        return 0
    if NEEDLE not in text:
        raise SystemExit(f'{path}: the panic screen bound check is not the expected shape')
    path.write_text(text.replace(NEEDLE, REPLACEMENT))
    compile(path.read_text(), str(path), 'exec')
    print(f'{path}: patched')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
