#!/usr/bin/env python3
"""Build libTb520fuSourceStorage.a and root-policies.bin for arm64e macOS 27.3.

Adapted cleanly from UniXNU/scripts/build-sheng-source-storage.py and
UniXNU-tb710fu/scripts/build-tb710fu-source-storage.py + build-tb710fu-ufs-adapter.py.
Uses upstream ShengUfs@d9cdb02c (tree/refer/ShengUfsPort), RamBlock,
VirtioMmioBlock, VerifiedRoot, and IOStorageFamily@7edb88fb.
"""
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shlex
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import uuid

SHENG_UFS_PIN = 'd9cdb02ce0f9a601224612cbbc791dc71c101801'
STORAGE_PIN = '7edb88fbae296fb7c8ce2f64e115e116e566d51c'
UFS_PATCHES = (
    'patches/ufs/0001-sm8650-ufshc-and-partition-override.patch',
    'patches/ufs/0002-guard-lapis-display-bank.patch',
)
PROD_UFS_PATCHES = UFS_PATCHES + (
    'patches/ufs/0003-single-os-slot-success.patch',
)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def defer_constructor(obj, late, init_sym):
    """Rename __mod_init_func -> __mod_deferred and externalize init_sym in place."""
    data = bytearray(obj.read_bytes())
    if struct.unpack_from('<I', data)[0] != 0xfeedfacf:
        raise SystemExit(f'{obj}: not a 64-bit Mach-O object')
    count = struct.unpack_from('<I', data, 16)[0]
    symtab, renamed, offset = None, 0, 32
    for _ in range(count):
        command, size = struct.unpack_from('<II', data, offset)
        if command == 0x19:
            sections = struct.unpack_from('<I', data, offset + 64)[0]
            for index in range(sections):
                sec = offset + 72 + index * 80
                if data[sec:sec + 16].rstrip(b'\0') == b'__mod_init_func':
                    data[sec:sec + 16] = b'__mod_deferred\0\0'
                    flags = struct.unpack_from('<I', data, sec + 64)[0]
                    struct.pack_into('<I', data, sec + 64, flags & ~0xff)
                    renamed += 1
        elif command == 0x2:
            symtab = struct.unpack_from('<IIII', data, offset + 8)
        offset += size
    if not renamed:
        raise SystemExit(f'{obj}: expected __mod_init_func section missing')
    if symtab is None:
        raise SystemExit(f'{obj}: no LC_SYMTAB')
    symoff, nsyms, stroff, _ = symtab
    external = 0
    for index in range(nsyms):
        entry = symoff + index * 16
        string, n_type = struct.unpack_from('<IB', data, entry)
        name = bytes(data[stroff + string:]).split(b'\0', 1)[0]
        if name == init_sym.encode():
            struct.pack_into('<B', data, entry + 4, n_type | 0x01)
            external += 1
    if not external:
        raise SystemExit(f'{obj}: deferred constructor symbol {init_sym} not found')
    late.write_bytes(bytes(data))


def require_no_eager_constructors(data, label):
    count = struct.unpack_from('<I', data, 16)[0]
    offset = 32
    for _ in range(count):
        command, size = struct.unpack_from('<II', data, offset)
        if command == 0x19:
            sections = struct.unpack_from('<I', data, offset + 64)[0]
            for index in range(sections):
                sec = offset + 72 + index * 80
                if data[sec:sec + 16].rstrip(b'\0') == b'__mod_init_func':
                    raise SystemExit(f'{label}: eager __mod_init_func constructor remains')
        offset += size


def stage_ufs(upstream_repo, stage, patches):
    local_vars = subprocess.check_output(['git', 'rev-parse', '--local-env-vars'], text=True).split()
    env = {k: v for k, v in os.environ.items() if k not in local_vars}
    env['GIT_NO_REPLACE_OBJECTS'] = '1'
    git = ['git', '-c', 'core.autocrlf=false', '-c', 'core.eol=lf']
    archive = subprocess.check_output([*git, '-C', str(upstream_repo), 'archive', SHENG_UFS_PIN], env=env)
    stage.mkdir(parents=True, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
        tar.extractall(stage, filter='data')
    env['GIT_CEILING_DIRECTORIES'] = str(stage.parent)
    for patch in patches:
        subprocess.run([*git, 'apply', '--check', str(patch)], cwd=stage, env=env, check=True)
        subprocess.run([*git, 'apply', str(patch)], cwd=stage, env=env, check=True)


def clean_host_env():
    """Remove Darwin CLT shims from PATH so Linux host g++/clang++ runs cleanly."""
    env = dict(os.environ)
    env['PATH'] = os.pathsep.join(
        p for p in env.get('PATH', '').split(os.pathsep)
        if 'CommandLineTools' not in p and 'unixnu-linux' not in p and 'llvm-arm64e' not in p
    )
    return env


def run_ufs_host_tests(stage, out_dir):
    host_env = clean_host_env()
    compiler = shlex.split(os.environ.get('HOST_CXX', 'c++'))
    results = []
    for name in ('SmmuTakeover', 'RootCommands', 'WriteBooster'):
        src = stage / 'tests' / f'{name}.cpp'
        exe = stage / f'{name}-host-test'
        cmd = [*compiler, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
               '-Wno-unused-parameter', '-Wno-unused-function', '-Wno-unused-variable',
               str(src), '-o', str(exe)]
        res = subprocess.run(cmd, env=host_env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out_dir / f'{name}-host-compile.log').write_text(res.stdout)
        if res.returncode:
            raise SystemExit(f'{name} host compile failed:\n{res.stdout[-4000:]}')
        run = subprocess.run([str(exe)], env=host_env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out_dir / f'{name}-host-test.log').write_text(run.stdout)
        if run.returncode:
            raise SystemExit(f'{name} host test failed ({run.returncode}):\n{run.stdout[-4000:]}')
        results.append({'test': name, 'passed': True})
    return results


def build_policy_bundle(device, build_id, out_dir):
    os_profile_env = os.environ.get('UNIXNU_OS_PROFILE', '')
    os_profile = Path(os_profile_env).parent.name if os_profile_env else ''
    candidates = [device / 'scripts/policies' / p for p in (os_profile, build_id) if p]
    policies_dir = next((c for c in candidates if (c / 'OS/trusted-key.bin').is_file()), None)
    if policies_dir is None:
        raise SystemExit(f'No policy directory found in {[str(c) for c in candidates]}')
    names = ('OS', 'SystemOS', 'App')
    key = (policies_dir / names[0] / 'trusted-key.bin').read_bytes()
    if (len(key) != 395 or key[:8] != b'VROOTKEY' or not key[8] & 0x80 or
            not key[391] & 1 or key[392:] != bytes((1, 0, 1))):
        raise SystemExit('Invalid 395-byte RSA-3072 VROOTKEY anchor')
    key_digest = hashlib.sha256(key).hexdigest()
    expected = {
        'OS': (os.environ['UNIXNU_ROOT_OS_SHA256'], os.environ['UNIXNU_ROOT_OS_UUID'].upper()),
        'SystemOS': (os.environ['UNIXNU_ROOT_SYSTEMOS_SHA256'], os.environ['UNIXNU_ROOT_SYSTEMOS_UUID'].upper()),
        'App': (os.environ['UNIXNU_ROOT_APP_SHA256'], os.environ['UNIXNU_ROOT_APP_UUID'].upper()),
    }
    manifests, records = [], {}
    for name in names:
        d = policies_dir / name
        hdr_path = d / 'manifest.header.bin'
        data = hdr_path.read_bytes()
        verified = json.loads((d / 'verification.json').read_text())
        want_sha, want_uuid = expected[name]
        if len(data) != 544:
            raise SystemExit(f'{hdr_path}: expected 544-byte signed header')
        image_bytes, block_count = struct.unpack_from('<QQ', data, 24)
        generation = struct.unpack_from('<Q', data, 152)[0]
        if (data[:8] != b'VROOT01\0' or struct.unpack_from('<4I', data, 8) != (1, 160, 4096, 0) or
                not image_bytes or block_count != (image_bytes + 4095) // 4096 or generation < 1 or
                image_bytes != verified['image_bytes'] or block_count != verified['blocks_verified'] or
                str(uuid.UUID(bytes=data[40:56])).upper() != want_uuid or
                data[56:88].hex() != want_sha or data[120:152].hex() != key_digest or
                (d / 'trusted-key.bin').read_bytes() != key or
                not verified['real_c_signature_and_block_verification'] or
                verified['image_sha256'] != want_sha or verified['volume_uuid'] != want_uuid or
                verified['trusted_key_sha256'] != key_digest):
            raise SystemExit(f'{name}: policy header or verification.json mismatch against OS profile')
        manifests.append(data)
        records[name] = {'header_sha256': sha(hdr_path), 'image_sha256': want_sha,
                         'volume_uuid': want_uuid, 'image_bytes': image_bytes, 'block_count': block_count}
    cursor = 32 + 16 * len(manifests)
    table = bytearray()
    for data in manifests:
        table += struct.pack('<QQ', cursor, len(data))
        cursor += len(data)
    bundle = struct.pack('<8sQQQ', b'VROOTB01', 1, len(manifests), cursor) + table + b''.join(manifests)
    bundle_path = out_dir / 'root-policies.bin'
    bundle_path.write_bytes(bundle)
    anchor = out_dir / 'RootAnchor.c'
    anchor.write_text('#include <stdint.h>\nconst uint8_t verified_root_key[395] = {' +
                      ','.join(str(b) for b in key) + '};\n')
    return anchor, {'bundle_sha256': sha(bundle_path), 'bundle_bytes': len(bundle),
                    'trusted_key_sha256': key_digest, 'policies': records}


def compile_command(record, source, output, include_dirs, flags):
    arguments = record['arguments']
    cmd, i, replaced = [], 0, False
    while i < len(arguments):
        val = arguments[i]
        if val == record['file']:
            cmd.append(str(source))
            replaced = True
        elif val == '-o':
            cmd.extend(['-o', str(output)])
            i += 1
        elif val in ('-MF', '-MT', '-MQ', '-MJ'):
            i += 1
        elif val in ('-MD', '-MMD', '-MP'):
            pass
        elif val == '-Xclang' and i + 1 < len(arguments) and arguments[i + 1].startswith('-W'):
            i += 1
        elif not val.startswith('-W'):
            cmd.append(val)
        i += 1
    if not replaced:
        raise SystemExit('XNU compile record missing source file argument')
    for inc in include_dirs:
        cmd.extend(['-I', str(inc)])
    cmd += flags + ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-Wno-c99-designator', '-Wno-reorder-init-list',
                    '-Wno-deprecated-enum-enum-conversion',
                    '-Wno-unused-private-field', '-Wno-missing-field-initializers',
                    '-Wno-language-extension-token', '-Wno-gnu-anonymous-struct',
                    '-Wno-nested-anon-types', '-Wno-gnu-zero-variadic-macro-arguments']
    return cmd


def main():
    device = Path(os.environ['UNIXNU_DEVICE']).resolve()
    tree = Path(os.environ.get('UNIXNU_TREE', Path.cwd())).resolve()
    build_id = os.environ.get('UNIXNU_IPSW_BUILD')
    if not build_id:
        raise SystemExit('UNIXNU_IPSW_BUILD is not set; run through unixnu build kernel')
    if os.environ.get('UNIXNU_XNU_ARCH', 'arm64e') != 'arm64e':
        raise SystemExit('TB520FU SourceStorage requires arm64e')

    headers = load_helper('prepare_storage_headers', tree / 'scripts/prepare-storage-headers.py')
    target = load_helper('kernel_target', tree / 'scripts/kernel_target.py')

    out_dir = tree / 'build/tb520fu-source-storage'
    out_dir.mkdir(parents=True, exist_ok=True)
    archive = out_dir / 'libTb520fuSourceStorage.a'
    archive.unlink(missing_ok=True)

    storage_repo = (tree / 'refer/IOStorageFamily').resolve()
    ufs_repo = (tree / 'refer/ShengUfsPort').resolve()
    verified_root = (tree / 'kits/VerifiedRoot').resolve()
    virtio_block = (tree / 'drivers/VirtioMmioBlock').resolve()
    ram_block = (tree / 'drivers/RamBlock').resolve()

    header_report = headers.prepare(storage_repo, STORAGE_PIN, out_dir / 'headers')
    anchor, policy_report = build_policy_bundle(device, build_id, out_dir)

    original = (storage_repo / 'IOBlockStorageDevice.cpp').read_text()
    macro = 'OSDefineMetaClassAndAbstractStructors(IOBlockStorageDevice,IOService)'
    if original.count(macro) != 1:
        raise SystemExit('Pinned IOBlockStorageDevice registration macro changed')
    base = out_dir / 'IOBlockStorageDevice.cpp'
    base.write_text(original.replace(macro, '''
extern "C" const OSMetaClass *native_source_storage_parent(void);
OSDefineMetaClassWithInit(IOBlockStorageDevice, IOService, )
IOBlockStorageDevice::MetaClass::MetaClass()
    : OSMetaClass("UniXNUBlockStorageDevice", native_source_storage_parent(), sizeof(IOBlockStorageDevice)) {}
OSDefineAbstractStructors(IOBlockStorageDevice, IOService)
OSDefineOperatorMethods(IOBlockStorageDevice)
'''))

    records_dir = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    cpp_rec = json.loads((records_dir / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
    c_rec = json.loads((records_dir / 'osfmk/DEVELOPMENT/startup.o.json').read_text().strip().rstrip(','))

    osx = out_dir / 'macos-target.h'
    osx.write_text('#include <TargetConditionals.h>\n#undef TARGET_OS_OSX\n#define TARGET_OS_OSX 1\n')

    includes = [device / 'package', out_dir, out_dir / 'headers/include',
                verified_root / 'include', virtio_block, tree / '.cache/xnu-work/osfmk']
    flags = ['-DNATIVE_UFS_SOURCE_API=1', '-DNATIVE_VERIFIED_BLOCK=1',
             '-DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1', '-DNATIVE_VERIFIED_POLICY_HANDOFF=1',
             '-include', str(osx)]

    patches = [device / rel for rel in PROD_UFS_PATCHES]
    objects = []
    with tempfile.TemporaryDirectory(prefix='tb520fu-ufs-stage-') as tmp:
        stage = Path(tmp) / 'ShengUfs'
        stage_ufs(ufs_repo, stage, patches)
        host_tests = run_ufs_host_tests(stage, out_dir)

        sources = [
            base,
            stage / 'NativeUfs.cpp',
            ram_block / 'NativeRamBlock.cpp',
            device / 'package/SourceStorage.cpp',
            device / 'package/SourceRootPolicies.cpp',
            device / 'package/SourceRootBinding.cpp',
            verified_root / 'src/verified_root.c',
            verified_root / 'adapters/xnu_crypto.c',
            anchor,
        ]
        for src in sources:
            rec = c_rec if src.suffix == '.c' else cpp_rec
            obj = out_dir / (src.stem + '.o')
            cmd = compile_command(rec, src, obj, includes, flags)
            if src == base:
                cmd.append('-Wno-error')
            res = subprocess.run(cmd, cwd=rec['directory'], text=True,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            (out_dir / f'{src.stem}.log').write_text(res.stdout)
            if res.returncode:
                raise SystemExit(f'Compile failed for {src.name}:\n{res.stdout[-6000:]}')
            raw_obj = obj.read_bytes()
            target.check_object(raw_obj, src.name)
            if src.name in ('IOBlockStorageDevice.cpp', 'NativeUfs.cpp', 'NativeRamBlock.cpp'):
                late = obj.with_suffix('.late.o')
                defer_constructor(obj, late, f'__GLOBAL__sub_I_{src.name}')
                require_no_eager_constructors(late.read_bytes(), late.name)
                obj = late
            objects.append(obj)

    subprocess.run(['xcrun', 'libtool', '-static', '-o', str(archive), *[str(o) for o in objects]], check=True)
    report = {
        'archive': str(archive),
        'archive_sha256': sha(archive),
        'headers': header_report,
        'policies': policy_report,
        'host_tests': host_tests,
        'target': target.TRIPLE,
    }
    (out_dir / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'== wrote {archive} ({archive.stat().st_size} bytes, host tests PASS)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
