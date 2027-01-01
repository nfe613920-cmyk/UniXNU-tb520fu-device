"""Verify the TB520FU boot image against this build and its private inputs."""
import filecmp
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import tomllib
import zlib


def check(value, label):
    if not value:
        raise SystemExit(f'Verification failed: {label}')


def digest(data):
    return hashlib.sha256(data).hexdigest()


def verify(flavor, config):
    sys.path.insert(0, str(Path.cwd() / 'scripts'))
    from unixnu import ramdisk

    settings = tomllib.loads(config.read_text())['build']
    out = Path(os.environ['UNIXNU_OUT'])
    work = out / 'tb520fu/macos-27.3-26C5035r/tb520fu_macos'
    dev = flavor == 'dev'
    target = 'DEBUG' if dev else 'RELEASE'
    boot = json.loads((work / 'boot/boot.json').read_text())
    payload = json.loads((work / 'payload/payload.json').read_text())
    image = (work / 'boot/boot.img').read_bytes()
    sha = digest(image)
    check(sha == boot['image_sha256'], 'boot hash')
    check(image[:8] == b'ANDROID!' and struct.unpack_from('<I', image, 40)[0] == 4, 'boot v4')
    size, rd = struct.unpack_from('<II', image, 8)
    check(not rd, 'embedded payload')
    raw = zlib.decompress(image[4096:4096 + size], 31)
    fat = work / 'payload/payload.img'
    offset = raw.index(b'UNXNFAT1' + struct.pack('<Q', fat.stat().st_size))
    fd = out / f'uefi-sheng/Build/tb520fuPkg/{target}_CLANGPDB/FV/SILICIUM_UEFI.fd'
    check(raw[:offset].endswith(fd.read_bytes()), target + ' firmware')
    obj = work / 'tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    symbols = subprocess.check_output(['llvm-nm-18', '--defined-only',
                                       obj / 'mach.development.bcm2837.unstripped'])
    for marker in (b'_cdc_', b'_tb710fu_cdc_', b'_tb520fu_ssh_'):
        check((marker in symbols) == dev, marker.decode())
    for marker in (b'_native_tb520fu_gop_display_start', b'_tb710fu_a750_start',
                   b'_tb520fu_sensors_start', b'_tb520fu_otg_start', b'_native_boot_watchdog_policy_apply'):
        check(marker in symbols, marker.decode())
    with tempfile.TemporaryDirectory(dir=out) as temp:
        packed = Path(temp) / 'packed'
        decoded = Path(temp) / 'decoded'
        packed.write_bytes(raw[offset:])
        ramdisk.decode(packed, decoded, next((out / 'feeds').glob('mu_basecore-*')))
        check(filecmp.cmp(decoded, fat, shallow=False), 'decoded FAT')
        check(digest(decoded.read_bytes()) == payload['payload_sha256'], 'payload hash')

        def read(name):
            return subprocess.check_output(['mtype', '-i', decoded, '::/EFI/UniXNU/' + name])

        menu = tomllib.loads(read('unixnu.toml').decode())
        args = next(e['args'] for e in menu['entry'] if e['id'] == 'xnu')
        check(args == payload['kernel_args'], 'boot arguments')
        words = args.split()
        check([w for w in words if w.startswith('vsync=')] == ['vsync=120'], '120 Hz')
        check('adsp=2' in words and 'battery=1' in words, 'ADSP and battery')
        check(not any(w.startswith(('sensors=', 'tb520fu-gyro=')) for w in words), 'default sensors')
        for flag in ('tb710fu-cdc=1', 'debug=0x14e', 'serial=3'):
            prefix = flag.split('=')[0] + '='
            check([w for w in words if w.startswith(prefix)] == ([flag] if dev else []), prefix)
        check(all(arg in words for arg in settings['kernel_args']), 'local boot arguments')
        kernel = read('Payloads/kernel.macho')
        check(kernel == (work / 'kernel/kernel.macho').read_bytes(), 'kernel')
        if not dev:
            for name in (b'_tb520fu_cam_uvc_boot', b'_tb520fu_uvc_start',
                         b'_lapis_camera_hold_bank', b'_lapis_camera_ldoi3_mv'):
                check(name in symbols, name.decode())
            for name in (b'tb520fu_cam_yuy2', b'tb520fu_cam_snap', b'macroSharp='):
                check(name not in kernel, name.decode())
            check('Weather.app' not in args and 'cdc=' not in args, 'RELEASE boot policy')
            adt = read('Payloads/kernel.macho.adt')
            size = struct.pack('<32sIQ', b'darwinboot-memory-size', 8, 6 << 30)
            check(adt.count(size) == 1, '6 GiB ADT')
        for marker in (b'tb710fu-cdc', b'TB710FUCDC001', b'_tb520fu_ssh_', b'LapisTraceTypecReject'):
            check((marker in kernel) == dev, marker.decode())
        for name, key in [('kernel.macho.gpuaddon', 'gpu_addon'),
                          ('kernel.macho.trustcache', 'owner_trust_cache'),
                          ('scratch-data.img', 'data_ramdisk')]:
            data = read('Payloads/' + name)
            check(data == (config.parent / settings[key]).read_bytes(), key)
            if key == 'gpu_addon':
                check(data[:12] == b'NGPUADD2' + struct.pack('<I', 23)
                      and b'Adsp/sensors.pack' in data, '23 addons including sensors')
    dest = out / f'TB520FU-macOS27.3-{flavor}-{sha[:12]}.img'
    if dest.exists():
        check(dest.read_bytes() == image, 'archive collision')
    else:
        with dest.open('xb') as archive:
            archive.write(image)
    print(f'Verified {target}, 120 Hz, 23 addons, {flavor} symbols and payload')
    print(f'{sha}  {dest}')


if __name__ == '__main__':
    verify(sys.argv[1], Path(sys.argv[2]))
