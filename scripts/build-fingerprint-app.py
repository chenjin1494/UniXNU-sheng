#!/usr/bin/env python3
"""Build and sign the Mesa Touch ID daemon (sheng-biometricd) for macOS 27 or iPadOS 27; never deploy."""
from pathlib import Path
import argparse, hashlib, json, os, shutil, subprocess, sys

root = Path(__file__).resolve().parents[1]


def run(*args):
    subprocess.run(list(map(str, args)), check=True)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('target', nargs='?', default='macos27', choices=('macos27', 'ios27'))
    parser.add_argument('--pagesize', default=os.environ.get('UNIXNU_PAGE_SIZE', '16384'))
    args = parser.parse_args(argv)

    pagesize = str(args.pagesize)
    if pagesize not in ('4096', '16384'):
        raise SystemExit(f'UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}')

    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    source = Path(os.environ.get('SHENG_FINGERPRINT_SOURCE') or (root / 'drivers/NativeTouchID')).resolve()
    binary = out / 'sheng-biometricd'

    if args.target == 'ios27':
        sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
        clang = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--find', 'clang'], text=True).strip()
        run(
            clang, '-O2', '-fobjc-arc', '-Wall', '-Wextra', '-Werror',
            '-arch', 'arm64e', '-miphoneos-version-min=17.0',
            '-isysroot', sdk,
            '-I' + str(root / 'package'),
            '-I' + str(root / 'scripts'),
            '-I' + str(source),
            '-F' + str(source / 'stubs-ios'),
            '-framework', 'Foundation',
            '-framework', 'IOKit',
            '-framework', 'BiometricSupport',
            '-framework', 'BiometricKit',
            source / 'sheng_biometricd.m',
            source / 'sheng_fpc_bridge.c',
            '-o', binary,
        )
    else:
        run(
            'xcrun', 'clang', '-O2', '-fobjc-arc', '-Wall', '-Wextra', '-Werror',
            '-arch', 'arm64', '-mmacosx-version-min=13.0',
            '-I' + str(root / 'package'),
            '-I' + str(root / 'scripts'),
            '-I' + str(source),
            '-F' + str(source / 'stubs'),
            '-framework', 'Foundation',
            '-framework', 'IOKit',
            '-framework', 'BiometricSupport',
            '-framework', 'BiometricKit',
            '-framework', 'CoreGraphics',
            '-framework', 'AppKit',
            source / 'sheng_biometricd.m',
            source / 'sheng_fpc_bridge.c',
            '-o', binary,
        )

    shutil.copy2(source / 'README.md', out / 'README.md')
    run(
        'codesign', '--force', '--sign', '-', '--pagesize', pagesize,
        '--identifier', 'org.unixnu.sheng.fp.sheng-biometricd',
        binary,
    )
    run('codesign', '--verify', '--strict', binary)

    if args.target == 'ios27':
        # Stage runtime addon layout directly for build-boot-runtime.py:
        # fingerprint/sheng-biometricd + bin/biometrickitd (/usr/libexec/biometrickitd)
        # + daemons/org.unixnu.biometrickitd.mesa.plist.
        fp_dir = out / 'fingerprint'
        bin_dir = out / 'bin'
        daemons_dir = out / 'daemons'
        fp_dir.mkdir(exist_ok=True)
        bin_dir.mkdir(exist_ok=True)
        daemons_dir.mkdir(exist_ok=True)
        shutil.copy2(binary, fp_dir / 'sheng-biometricd')
        shutil.copy2(binary, bin_dir / 'biometrickitd')
        plist_src = source / 'org.unixnu.biometrickitd.mesa.plist'
        shutil.copy2(plist_src, daemons_dir / plist_src.name)
        report = {
            'target': args.target,
            'pagesize': int(pagesize),
            'directories': {
                'fingerprint': 'fingerprint',
                'bin': 'bin',
                'daemons': 'daemons',
            },
            'files': {
                'fingerprint/sheng-biometricd': sha256_file(fp_dir / 'sheng-biometricd'),
                'bin/biometrickitd': sha256_file(bin_dir / 'biometrickitd'),
                f'daemons/{plist_src.name}': sha256_file(daemons_dir / plist_src.name),
            },
        }
        (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')

    files = sorted(p for p in out.rglob('*') if p.is_file() and p.name != 'SHA256SUMS')
    (out / 'SHA256SUMS').write_text(
        ''.join(sha256_file(p) + '  ' + str(p.relative_to(out)) + '\n' for p in files)
    )
    print(out)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
