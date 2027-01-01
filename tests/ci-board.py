"""Validate tracked TB520FU build inputs without local firmware or secrets."""
import os
from pathlib import Path
import tomllib


def check(ok, message):
    if not ok:
        raise SystemExit(message)


def load(path):
    return tomllib.loads(Path(path).read_text(encoding='utf-8'))


board = load('board.toml')
load('feeds.toml')
load('unixnu.lock')
for branch, target in [('main', 'RELEASE'), ('dev', 'DEBUG')]:
    cfg = load(f'configs/unixnu.{branch}.toml.example')['build']
    check(cfg['target'] == target, f'Wrong {branch} target')
    check(not cfg['unique_chip_id'], 'Do not publish a private platform seed')

kernel = board['kernel']
config = (Path('configs') / kernel['defconfig']).read_text()
for item in kernel['archives'] + kernel['patch_series']:
    if not item.startswith('device:'):
        continue
    path = Path(item.removeprefix('device:'))
    check(path.is_file(), f'Missing {path}')
    if path.name == 'series':
        for line in path.read_text().splitlines():
            name = line.partition('#')[0].strip()
            if name:
                check((path.parent / name).is_file(), f'{path}: missing {name}')

args = board['payload']['kernel_args']
check([x for x in args if x.startswith('vsync=')] == ['vsync=120'], 'Expected 120 Hz')
target = os.environ['TB520FU_TARGET']
if target == 'main' or target.startswith('release/'):
    for path in ('package/Tb520fuUsbCdc', 'scripts/build-tb520fu-cdc-log.py',
                 'patches/xnu/0012-debug-usb-cdc-serial.patch'):
        check(not Path(path).exists(), f'Debug transport in release: {path}')
    check('cdc' not in (config + str(kernel['archives'])).lower(), 'CDC in release build')
    check(not any(x.startswith(('debug=', 'serial=')) or 'cdc=' in x for x in args),
          'Debug arguments in release')
