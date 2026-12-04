#!/usr/bin/env python3
"""Make the rust-pac-rewrite call report why it failed.

  loud-subprocess.py [TREE_OR_SCRIPTS_DIR ...]

The plugin build calls scripts/rust-pac-rewrite.py with check=True, so a
non-zero exit surfaces as a bare CalledProcessError and the script's own
message is lost in the runner log. This rewrites that call to capture stdout
and stderr and print them before the build aborts.

It patches the arguments it is given plus every materialised tree copy, and
exits 0 when everything it found was already patched.
"""
import sys
from pathlib import Path

ORIGINAL = """    subprocess.run([sys.executable, ROOT / 'scripts/rust-pac-rewrite.py', exe, OUT / 'NativeAdrenoMetal.map', 'libadreno_metal_bridge_pac.a'],
                   check=True)
"""

REPLACEMENT = """    _pac = subprocess.run([sys.executable, ROOT / 'scripts/rust-pac-rewrite.py', exe, OUT / 'NativeAdrenoMetal.map', 'libadreno_metal_bridge_pac.a'],
                          capture_output=True, text=True)
    if _pac.returncode:
        sys.stderr.write(_pac.stdout or '')
        sys.stderr.write(_pac.stderr or '')
        sys.stderr.write('rust-pac-rewrite failed: %s\\n' % _pac.returncode)
        sys.exit(_pac.returncode)
"""

MARKER = 'rust-pac-rewrite failed:'


def patch(path):
    text = path.read_text()
    if MARKER in text:
        return 'already patched'
    if ORIGINAL not in text:
        raise SystemExit('%s does not hold the expected subprocess call' % path)
    path.write_text(text.replace(ORIGINAL, REPLACEMENT, 1))
    return 'patched'


def main(argv):
    targets = []
    for raw in argv:
        path = Path(raw)
        if path.is_dir():
            direct = path / 'build-adreno-metal-plugin.py'
            nested = path / 'scripts/build-adreno-metal-plugin.py'
            path = direct if direct.is_file() else nested
        if path.is_file():
            targets.append(path)
    for tree in sorted(Path('.').glob('UniXNU/out/sheng/*/*/tree')) + sorted(Path('.').glob('tree')):
        candidate = tree / 'scripts/build-adreno-metal-plugin.py'
        if candidate.is_file():
            targets.append(candidate)
    seen, results = set(), []
    for path in targets:
        key = path.resolve()
        if key in seen:
            continue
        seen.add(key)
        results.append('%s: %s' % (path, patch(path)))
    if not results:
        raise SystemExit('no build-adreno-metal-plugin.py found')
    for line in results:
        print('UniXNU-sheng build-adreno-metal-plugin.py: %s' % line)


if __name__ == '__main__':
    main(sys.argv[1:])
