#!/usr/bin/env python3
"""Host ASan/UBSan tests and zero-FP compile check for QcomQshImu.h and ShengImu.c."""
import os
import platform
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
SOURCES = ['tests/qsh_imu_host.c', 'ShengImu.c', 'QcomQrtr.c']


def resolve_cc():
    """Return a working C compiler command list (handles sandboxed Xcode shim environments)."""
    env_cc = os.environ.get('CC')
    if env_cc:
        return [env_cc]
    probe = subprocess.run(['cc', '--version'], capture_output=True, text=True)
    if probe.returncode == 0:
        return ['cc']
    xcode_clang = Path('/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang')
    mac_sdk = Path('/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
    if xcode_clang.is_file():
        cmd = [str(xcode_clang)]
        if mac_sdk.is_dir():
            cmd += ['-isysroot', str(mac_sdk)]
        return cmd
    clt_clang = Path('/Library/Developer/CommandLineTools/usr/bin/clang')
    if clt_clang.is_file():
        return [str(clt_clang)]
    return ['cc']


CC = resolve_cc()
CC_VER = subprocess.run([*CC, '--version'], capture_output=True, text=True).stdout

with tempfile.TemporaryDirectory() as tmp:
    tmp_path = Path(tmp)
    # Verify ShengImu.c compiles cleanly under kernel C flags (-Oz -Wall -Wextra -Werror
    # -mgeneral-regs-only) to guarantee zero floating-point/NEON register emission.
    kern_cmd = [CC[0], '-std=c11', '-Oz', '-Wall', '-Wextra', '-Werror']
    if 'Apple clang' in CC_VER:
        kern_cmd += ['-target', 'arm64e-apple-ios27.0', '-mgeneral-regs-only']
    elif platform.machine().lower() in ('arm64', 'aarch64'):
        kern_cmd += ['-mgeneral-regs-only']
    kern_cmd += ['-I', str(PACKAGE), '-c', str(PACKAGE / 'ShengImu.c'), '-o', str(tmp_path / 'ShengImu.o')]
    subprocess.run(kern_cmd, check=True)

    exe = tmp_path / 'qsh-imu-host'
    subprocess.run([*CC, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), *[str(PACKAGE / s) for s in SOURCES], '-o', str(exe)], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()
print(out)
sys.exit(0 if out.startswith('PASS') else 1)
