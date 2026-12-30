#!/usr/bin/env python3
"""Host-only Touch ID policy/bio checks and sheng-biometricd build verification (macOS 27 + iPadOS 27)."""
from pathlib import Path
import json, plistlib, subprocess, sys, tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'policy'
    subprocess.run([
        'clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
        '-fsanitize=address,undefined',
        str(root / 'package/tests/fingerprint_policy_host.c'), '-o', str(exe),
    ], check=True)
    subprocess.run([str(exe)], check=True)
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'bio'
    subprocess.run([
        'clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
        '-fsanitize=address,undefined', '-I' + str(root / 'package'),
        str(root / 'package/tests/fingerprint_bio_host.c'), '-o', str(exe),
    ], check=True)
    subprocess.run([str(exe)], check=True)
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp) / 'out-macos'
    subprocess.run([sys.executable, str(root / 'scripts/build-fingerprint-app.py'), str(out)], check=True)
    assert (out / 'sheng-biometricd').is_file()
    assert (out / 'SHA256SUMS').is_file()
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp) / 'out-ios'
    subprocess.run([
        sys.executable, str(root / 'scripts/build-fingerprint-app.py'),
        str(out), 'ios27', '--pagesize', '16384',
    ], check=True)
    bin_path = out / 'bin/biometrickitd'
    fp_path = out / 'fingerprint/sheng-biometricd'
    plist_path = out / 'daemons/org.unixnu.biometrickitd.mesa.plist'
    assert bin_path.is_file() and fp_path.is_file() and plist_path.is_file()
    report = json.loads((out / 'report.json').read_text())
    assert report['target'] == 'ios27' and report['pagesize'] == 16384
    assert report['directories'] == {'fingerprint': 'fingerprint', 'bin': 'bin', 'daemons': 'daemons'}
    plist = plistlib.loads(plist_path.read_bytes())
    assert plist['ProgramArguments'] == ['/usr/libexec/biometrickitd']
    assert plist['MachServices'].get('com.apple.biometrickitd') is True
    otool = subprocess.check_output(['otool', '-L', str(bin_path)], text=True)
    assert '/System/Library/PrivateFrameworks/BiometricKit.framework/BiometricKit' in otool
    assert '/System/Library/PrivateFrameworks/BiometricSupport.framework/BiometricSupport' in otool
    assert 'AppKit' not in otool and 'CoreGraphics' not in otool
print('PASS NativeTouchID policy/bio host checks and macOS + iPadOS sheng-biometricd builds')
