#!/usr/bin/env bash
# Run one timed image, capture UEFI USB log (optional), retrieve its Linux log and confirm the final fastboot state.
# Usage: [SERIAL=<serial>] [BOOT_MODE=flash-boot-b|boot] [UEFI_LOG=1|0] [COLLECT_LOG=1|0] [NO_REPACK=0|1]
#        [READER=<reader.img>] [AUTORESET_SECONDS=180] [ADDON=<runtime.bin>] [CORE=<checkout>]
#        [EXTRA_KERNEL_ARGS="icon-cb=1:4"] [USERDATA=<full.sparse>] [OUT=<directory>]
#        run-sheng-unattended.sh IMAGE [wait_seconds=600]
# Safety: BOOT_MODE=flash-boot-b (default) flashes UniXNU/UEFI images strictly to boot_b (never dtbo_b or *_a)
#         and never uses `fastboot boot` for them. Fastboot-boot-only Linux reader images use `fastboot boot` only.
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
exec python3 - "$ROOT" "$@" <<'PY'
import os
import json
from pathlib import Path
import re
import secrets
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import tomllib

root = Path(sys.argv[1])
if len(sys.argv) not in (3, 4):
    sys.exit('usage: run-sheng-unattended.sh IMAGE [wait_seconds=600]')
image = Path(sys.argv[2]).resolve()
limit = int(sys.argv[3]) if len(sys.argv) == 4 else 600
serial = os.environ.get('SERIAL')
boot_mode = os.environ.get('BOOT_MODE', 'flash-boot-b')
if boot_mode not in ('flash-boot-b', 'boot'):
    sys.exit(f'BOOT_MODE must be flash-boot-b or boot (got {boot_mode})')
collect_log = os.environ.get('COLLECT_LOG', '1') != '0'
uefi_log_enabled = os.environ.get('UEFI_LOG', '1' if boot_mode == 'flash-boot-b' else '0') != '0'
no_repack = os.environ.get('NO_REPACK', '0') != '0'
default_reader = root / 'out/sheng/boot/sheng-linux-log.img'
reader = Path(os.environ.get('READER', default_reader)).resolve()
output = Path(os.environ.get('OUT', root / 'build/sheng-logs')).resolve()
userdata = Path(os.environ['USERDATA']).resolve() if os.environ.get('USERDATA') else None
if not image.is_file() or limit <= 0:
    sys.exit('require existing test image and a positive timeout')
if collect_log and not reader.is_file():
    sys.exit(f'require existing fastboot-boot-only reader image ({reader}), or set COLLECT_LOG=0')
if userdata is not None and not userdata.is_file():
    sys.exit('USERDATA must name the full-partition sparse image')
maximum = tomllib.loads((root / 'board.toml').read_text())['bootimg']['image']['ramdisk_max_bytes']
candidates = (image, reader) if collect_log else (image,)
for candidate in candidates:
    with candidate.open('rb') as source:
        header = source.read(48)
    if len(header) < 48 or header[:8] != b'ANDROID!':
        sys.exit(f'{candidate}: require an Android boot image')
    if struct.unpack_from('<I', header, 40)[0] != 4:
        sys.exit(f'{candidate}: sheng unattended tests require boot header v4')
    if struct.unpack_from('<I', header, 16)[0] > maximum:
        sys.exit(f'{candidate}: encoded ramdisk exceeds the {maximum}-byte sheng limit')
if sys.platform == 'darwin':
    subprocess.Popen(['/usr/bin/caffeinate', '-is', '-w', str(os.getpid())])

def devices():
    result = subprocess.run(['fastboot', 'devices'], capture_output=True, text=True, check=True, timeout=10)
    return [line.split()[0] for line in result.stdout.splitlines() if line.split()]

if not serial:
    found = devices()
    if len(found) != 1:
        sys.exit('set SERIAL when exactly one fastboot device is not present')
    serial = found[0]

def wait_fastboot(seconds, observe=None):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if observe is not None:
            observe()
        if serial in devices():
            try:
                result = subprocess.run(['fastboot', '-s', serial, 'getvar', 'product'],
                                        capture_output=True, text=True, timeout=5)
                if result.returncode == 0 and re.search(r'^product:\s*sheng\s*$', result.stdout + result.stderr, re.M):
                    return
            except subprocess.TimeoutExpired:
                pass
        time.sleep(2)
    raise SystemExit(f'{serial}: fastboot did not appear within {seconds}s; evidence retained in {output}')

def current_slot():
    result = subprocess.run(['fastboot', '-s', serial, 'getvar', 'current-slot'],
                            capture_output=True, text=True, check=True, timeout=10)
    selected = re.search(r'^current-slot:\s*([ab])\s*$', result.stdout + result.stderr, re.M)
    if selected is None:
        raise SystemExit(f'{serial}: fastboot did not report an A/B slot')
    return selected[1]

def boot_target_image(path):
    slot = current_slot()
    if boot_mode == 'flash-boot-b':
        if slot != 'b':
            raise SystemExit(f'{serial}: refusing flash boot_b while current-slot={slot} (expected b; never touch slot_a)')
        subprocess.run(['fastboot', '-s', serial, 'flash', 'boot_b', str(path)], check=True, timeout=120)
        subprocess.run(['fastboot', '-s', serial, 'reboot'], check=True, timeout=30)
        return True
    # Legacy RAM-boot mode (explicit BOOT_MODE=boot only).
    subprocess.run(['fastboot', '-s', serial, 'set_active', slot], check=True, timeout=15)
    try:
        subprocess.run(['fastboot', '-s', serial, 'boot', str(path)], check=True, timeout=120)
    except subprocess.TimeoutExpired:
        print(f'{serial}: boot acknowledgement timed out; waiting for the image return timer', flush=True)
        return False
    return True

def boot_reader_linux(path):
    # Fastboot-boot-only Linux reader image: NEVER flash to boot_b.
    try:
        subprocess.run(['fastboot', '-s', serial, 'boot', str(path)], check=True, timeout=120)
    except subprocess.TimeoutExpired:
        print(f'{serial}: reader boot acknowledgement timed out; waiting for reader return timer', flush=True)
        return False
    return True

output.mkdir(parents=True, exist_ok=True)
previous_tags = {line[4:] for path in output.glob('*/header.txt')
                 for line in path.read_text(errors='replace').splitlines() if line.startswith('tag=')}
tag = 's' + secrets.token_hex(3)[:5]
while tag in previous_tags:
    tag = 's' + secrets.token_hex(3)[:5]
tagged_directory = tempfile.TemporaryDirectory(prefix='sheng-timed-boot-')
tagged = image if no_repack else (Path(tagged_directory.name) / image.name)
(output / 'boot-attempt.json').write_text(json.dumps(dict(
    image=image.name, reader=reader.name if collect_log else None,
    boot_mode=boot_mode, uefi_log=uefi_log_enabled, expected_tag=tag), indent=2) + '\n')
if not no_repack:
    repack = [sys.executable, str(root / 'scripts/repack-sheng-boot.py'), str(image), str(tagged),
              '--kernel-arg', 'build-tag=' + tag]
    if os.environ.get('CORE'):
        repack += ['--core', str(Path(os.environ['CORE']).resolve())]
    if os.environ.get('AUTORESET_SECONDS'):
        seconds = int(os.environ['AUTORESET_SECONDS'])
        if seconds < 60 or seconds + 120 > limit:
            sys.exit('AUTORESET_SECONDS must be at least 60 and leave 120 seconds within the host wait')
        repack += ['--kernel-arg', f'autoreset={seconds}', '--kernel-arg', 'diag=1', '--kernel-arg', f'diag-export={seconds - 30}']
    if os.environ.get('ADDON'):
        addon = Path(os.environ['ADDON']).resolve()
        with addon.open('rb') as source:
            if source.read(8) != b'NGPUADD2':
                sys.exit('ADDON must name a runtime addon')
        repack += ['--payload-file', str(addon) + '=EFI/UniXNU/Payloads/kernel.macho.gpuaddon']
    for value in shlex.split(os.environ.get('EXTRA_KERNEL_ARGS', '')):
        if value.split('=', 1)[0] in ('autoreset', 'diag-export', 'build-tag'):
            sys.exit('EXTRA_KERNEL_ARGS uses diagnostics; the runner owns deadlines and the boot tag')
        repack += ['--kernel-arg', value]
    subprocess.run(repack, check=True)
wait_fastboot(30)
if userdata is not None:
    def variable(name):
        result = subprocess.run(['fastboot', '-s', serial, 'getvar', name],
                                capture_output=True, text=True, check=True, timeout=15)
        match = re.search(r'^' + re.escape(name) + r':\s*(\S+)', result.stdout + result.stderr, re.M)
        if not match:
            raise SystemExit('fastboot did not report ' + name)
        return match[1]
    if variable('product') != 'sheng':
        sys.exit('USERDATA requires the sheng product')
    partition = int(variable('partition-size:userdata'), 0)
    with userdata.open('rb') as source:
        header = source.read(28)
    if len(header) != 28:
        sys.exit('USERDATA has no Android sparse header')
    magic, major, _, _, _, block, blocks, _, _ = struct.unpack('<I4H4I', header)
    if magic != 0xed26ff3a or major != 1 or block * blocks != partition:
        sys.exit('USERDATA must cover the complete reported userdata partition')
    print(f'{serial}: writing the complete {partition}-byte userdata partition', flush=True)
    subprocess.run(['fastboot', '-s', serial, 'flash', 'userdata', str(userdata)], check=True, timeout=3600)
camera = Path(os.environ['CAMERA_FRAME']).resolve() if os.environ.get('CAMERA_FRAME') else None
camera_times = sorted(set(int(value) for value in os.environ.get('CAMERA_KEEP_SECONDS', '120 150 175').split())) if camera else []
if any(value <= 0 or value >= limit for value in camera_times):
    sys.exit('CAMERA_KEEP_SECONDS must fall within the test wait')
started = time.monotonic()
started_wall = time.time()
def capture_camera():
    while camera_times and time.monotonic() - started >= camera_times[0]:
        second = camera_times.pop(0)
        destination = output / f'{tag}-camera-{second}s.jpg'
        try:
            if camera.stat().st_mtime >= started_wall:
                shutil.copyfile(camera, destination)
                print(f'{serial}: retained camera frame {destination.name}', flush=True)
            else:
                print(f'{serial}: camera frame at {second}s is stale', flush=True)
        except OSError as error:
            print(f'{serial}: camera frame at {second}s unavailable: {error}', flush=True)
uefi_log_path = output / f'{tag}-uefi.log'
uefi_log_proc = None
if uefi_log_enabled:
    uefi_script = (Path(os.environ['CORE']).resolve() if os.environ.get('CORE') else root.parent / 'UniXNU') / 'scripts/uefi-usb-log.py'
    if uefi_script.is_file():
        uefi_log_proc = subprocess.Popen(
            [sys.executable, str(uefi_script), '--wait', '0', '--follow', '-o', str(uefi_log_path)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        print(f'{serial}: capturing UEFI USB log to {uefi_log_path}', flush=True)
    else:
        print(f'{serial}: uefi-usb-log.py not found at {uefi_script}; skipping UEFI USB capture', flush=True)
try:
    acknowledged = boot_target_image(tagged)
    time.sleep(2)
    wait_fastboot(limit, capture_camera if camera else None)
finally:
    if uefi_log_proc is not None:
        uefi_log_proc.terminate()
        try:
            uefi_log_proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            uefi_log_proc.kill()
test_seconds = time.monotonic() - started
print(f'{serial}: test image returned after {test_seconds:.3f}s', flush=True)
result = 0
reader_acknowledged = False
reader_seconds = 0.0
header_fresh = False
checkpoint_fresh = False
fresh = False
if collect_log:
    print(f'{serial}: collecting Linux BootLog via fastboot boot {reader.name}', flush=True)
    reader_started = time.monotonic()
    reader_acknowledged = boot_reader_linux(reader)
    command = [sys.executable, str(root / 'scripts/read-sheng-log.py'), '--wait', '120', '--out', str(output), '--expected-tag', tag]
    if os.environ.get('PORT'):
        command += ['--port', os.environ['PORT']]
    try:
        result = subprocess.run(command, timeout=270).returncode
    except subprocess.TimeoutExpired:
        result = 124
        print('log retrieval exceeded 270s; waiting for the reader return timer', flush=True)
    wait_fastboot(330)
    reader_seconds = round(time.monotonic() - reader_started, 3)
    header_fresh = any(('tag=' + tag) in path.read_text(errors='replace').splitlines() for path in output.glob('*/header.txt'))
    checkpoint_fresh = any(('tag=' + tag) in path.read_text(errors='replace').splitlines() for path in output.glob('*/startup-checkpoint.txt'))
    fresh = header_fresh or checkpoint_fresh
    if result == 0 and not fresh:
        result = 3
        print(f'{serial}: the capture does not carry test tag {tag}; this boot is unqualified', flush=True)
(output / 'cycle.json').write_text(json.dumps(dict(
    image=image.name, reader=reader.name if collect_log else None,
    boot_mode=boot_mode, uefi_log=str(uefi_log_path) if uefi_log_proc is not None else None,
    boot_acknowledged=acknowledged,
    expected_tag=tag, fresh_log=fresh, header_fresh=header_fresh, checkpoint_fresh=checkpoint_fresh,
    test_seconds=round(test_seconds, 3), reader_acknowledged=reader_acknowledged,
    reader_seconds=reader_seconds,
    reader_exit=result, final_fastboot=True), indent=2) + '\n')
print(f'{serial}: returned to fastboot; log reader exit={result}', flush=True)
tagged_directory.cleanup()
sys.exit(result)
PY
