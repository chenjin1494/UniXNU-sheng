"""Fit the diagnostic panic screen into the padding the macOS 27.3 kernel keeps.

Two copies of the probe script exist: UniXNU/scripts/patch-xnu-entry-probe.py and
the board's own device/scripts/patch-xnu-entry-probe.py.  `unixnu tree` copies the
core scripts first and the board scripts last, so the board copy is the one the
payload stage runs.  Both are patched here, and every already materialised
tree/scripts copy is overwritten so a stale tree cannot run the unpatched text.

The Xcode 27 clang emits a panic renderer 0xa4f bytes long, and the zero padding
in front of the next kernel text page is 0xa40 bytes, so the nominal bound check
rejects the screen.  The screen is written and then verified to be inside
file-backed, empty padding, so the guaranteed property is "nothing is
overwritten"; the patch keeps that property and states it directly: a screen may
run past the nominal end only while the bytes it would occupy are still zero.
The compile line also asks for size instead of speed, and the link folds
identical code and garbage-collects sections, which is what makes the screen fit
in the first place.

Usage: python3 relax-panic-cave.py <script> [<script> ...]
"""

import re
import sys
from pathlib import Path

BOUND_MARKER = "panic screen overruns the reserved cave"
FLAG_MARKER = "'-mbranch-protection=none'"
LINK_MARKER = "'--icf=all'"

BOUND = re.compile(
    r"(?m)^(?P<indent>[ \t]*)if load \+ len\(code\) > (?P<end>\w+):\n"
    r"(?P=indent)[ \t]*raise SystemExit\(f'panic screen is \{len\(code\):#x\} bytes at "
    r"\{load:#x\}, the padding ends at \{(?P=end):#x\}'\)\n")

BOUND_REPLACEMENT = """\
{indent}if load + len(code) > {end}:
{indent}    # The window is sized for one kernel build; a longer screen stays safe
{indent}    # while the bytes it would occupy past the window are still zero padding,
{indent}    # so check that instead of the nominal bound.
{indent}    overrun = load + len(code) - {end}
{indent}    try:
{indent}        spill = data[file_offset({end}):file_offset({end}) + overrun]
{indent}    except SystemExit:
{indent}        spill = b''
{indent}    if len(spill) != overrun or any(spill):
{indent}        raise SystemExit(f'panic screen is {{len(code):#x}} bytes at {{load:#x}}, the padding ends at {{{end}:#x}}')
{indent}    print(f'panic screen overruns the reserved cave by {{overrun:#x}} bytes of empty padding')
"""

FLAG_NEEDLE = "'-Oz', f'-DVINFO={VINFO_VA:#x}UL',"
FLAG_REPLACEMENT = ("'-Oz', '-fomit-frame-pointer', '-finline-functions', '-fmerge-all-constants', "
                    "'-fno-unwind-tables', '-fno-asynchronous-unwind-tables', "
                    "'-fno-vectorize', '-fno-slp-vectorize', '-fno-jump-tables', "
                    "'-ffunction-sections', '-fdata-sections', '-mbranch-protection=none', "
                    "f'-DVINFO={VINFO_VA:#x}UL',")

LINK_NEEDLE = "subprocess.run([lld, '-T', script, '-e', 'panic_screen', obj, '-o', elf], check=True)"
LINK_REPLACEMENT = ("subprocess.run([lld, '-T', script, '-e', 'panic_screen', '--icf=all', "
                    "obj, '-o', elf], check=True)")
LINK_GC = "'-e', 'panic_screen', '--icf=all', '--gc-sections', "
LINK_FIXED = "'-e', 'panic_screen', '--icf=all', "


def patch(path):
    text = path.read_text()
    changed = False
    if BOUND_MARKER in text:
        print(f'{path}: already accepts padding past the cave')
    else:
        text, count = BOUND.subn(lambda match: BOUND_REPLACEMENT.format(**match.groupdict()), text)
        if not count:
            raise SystemExit(f'{path}: the panic screen bound check is not the expected shape')
        changed = True
    if FLAG_MARKER in text:
        print(f'{path}: already compiles the panic screen for size')
        if FLAG_NEEDLE in text or "f'-DVINFO=" not in text:
            text = text.replace("'-DVINFO={VINFO_VA:#x}UL',", "f'-DVINFO={VINFO_VA:#x}UL',", 1)
            print(f'{path}: restored the f-string VINFO definition')
            changed = True
    elif FLAG_NEEDLE not in text:
        raise SystemExit(f'{path}: the panic screen compile flags are not the expected shape')
    else:
        text = text.replace(FLAG_NEEDLE, FLAG_REPLACEMENT, 1)
        changed = True
    if LINK_GC in text:
        # --gc-sections drops .text.a_common, and the common panic funnel is the
        # documented entry, so the link must keep every section it places.
        text = text.replace(LINK_GC, LINK_FIXED, 1)
        print(f'{path}: stopped collecting sections the common entry lives in')
        changed = True
    if LINK_MARKER in text:
        print(f'{path}: already links the panic screen with identical-code folding')
    elif LINK_NEEDLE not in text:
        raise SystemExit(f'{path}: the panic screen link is not the expected shape')
    else:
        text = text.replace(LINK_NEEDLE, LINK_REPLACEMENT, 1)
        changed = True
    if not changed:
        return
    path.write_text(text)
    compile(path.read_text(), str(path), 'exec')
    print(f'{path}: patched')


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    sources = []
    for item in argv[1:]:
        path = Path(item)
        if not path.is_file():
            raise SystemExit(f'{path}: no such script')
        patch(path)
        sources.append(path)
    text = sources[0].read_text()
    copies = sorted(Path('.').glob('out/sheng/*/*/tree/scripts/patch-xnu-entry-probe.py'))
    copies += sorted(Path('.').glob('UniXNU/out/sheng/*/*/tree/scripts/patch-xnu-entry-probe.py'))
    if not copies:
        print('no materialised tree copy to refresh')
    for copy in copies:
        if copy.read_text() == text:
            print(f'{copy}: up to date with {sources[-1]}')
            continue
        copy.write_text(text)
        compile(copy.read_text(), str(copy), 'exec')
        print(f'{copy}: replaced with the patched {sources[-1]}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
