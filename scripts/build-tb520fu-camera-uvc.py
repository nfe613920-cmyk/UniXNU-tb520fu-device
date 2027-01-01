#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build TB520FU Virtual UVC 1.1 + Streaming Camera objects with strict PAC vtable verification.

Generates OriginalUsbUvcABI.h from scripts/usb-uvc-26C5035r.json, compiles:
  - Tb520fuVirtualUvc.cpp (verifies all 385 HC + 343 Port PAC vtable slots, defers ctor)
  - Tb520fuStream.cpp
  - Tb520fuUvcSysctl.c
  - uvc-bindings.S & uvc-addresses.S (.original stubs relocated by XnuPrelink)
Relocates __TEXT,__const/__cstring/__literal* into __DATA_CONST (0 bytes __PRELINK_TEXT growth).
"""
import json
import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys

TARGET = 'arm64e-apple-ios27.0'

_HC_IOSVC_DECLS = [
    "void free() override;",
    "bool init(OSDictionary *properties = nullptr) override;",
    "IOReturn setProperties(OSObject *properties) override;",
    "bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;",
    "void systemWillShutdown(IOOptionBits specifier) override;",
    "void registerService(IOOptionBits options = 0) override;",
    "bool start(IOService *provider) override;",
    "void stop(IOService *provider) override;",
    "bool open(IOService *forClient, IOOptionBits options = 0, void *arg = nullptr) override;",
    "void close(IOService *forClient, IOOptionBits options = 0) override;",
    "bool handleOpen(IOService *forClient, IOOptionBits options, void *arg) override;",
    "void handleClose(IOService *forClient, IOOptionBits options) override;",
    "bool handleIsOpen(const IOService *forClient) const override;",
    "bool terminate(IOOptionBits options = 0) override;",
    "bool matchPropertyTable(OSDictionary *table, SInt32 *score) override;",
    "bool attach(IOService *provider) override;",
    "IOWorkLoop *getWorkLoop() const override;",
    "IOReturn message(UInt32 type, IOService *provider, void *argument = nullptr) override;",
    "void PMstop() override;",
    "IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;",
    "unsigned long maxCapabilityForDomainState(IOPMPowerFlags domainState) override;",
    "unsigned long initialPowerStateForDomainState(IOPMPowerFlags domainState) override;",
    "IOReturn powerStateWillChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;",
    "IOReturn powerStateDidChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;",
]

_PORT_IOSVC_DECLS = [
    "void free() override;",
    "bool init(OSDictionary *properties = nullptr) override;",
    "IOReturn setProperties(OSObject *properties) override;",
    "bool init(IORegistryEntry *from, const IORegistryPlane *inPlane) override;",
    "bool willTerminate(IOService *provider, IOOptionBits options) override;",
    "bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;",
    "void systemWillShutdown(IOOptionBits specifier) override;",
    "void registerService(IOOptionBits options = 0) override;",
    "bool start(IOService *provider) override;",
    "void stop(IOService *provider) override;",
    "bool open(IOService *forClient, IOOptionBits options = 0, void *arg = nullptr) override;",
    "void close(IOService *forClient, IOOptionBits options = 0) override;",
    "bool handleOpen(IOService *forClient, IOOptionBits options, void *arg) override;",
    "void handleClose(IOService *forClient, IOOptionBits options) override;",
    "bool handleIsOpen(const IOService *forClient) const override;",
    "IOWorkLoop *getWorkLoop() const override;",
    "IOReturn message(UInt32 type, IOService *provider, void *argument = nullptr) override;",
    "IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;",
    "unsigned long maxCapabilityForDomainState(IOPMPowerFlags domainState) override;",
    "unsigned long initialPowerStateForDomainState(IOPMPowerFlags domainState) override;",
    "IOReturn powerStateWillChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;",
    "IOReturn powerStateDidChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;",
]


def require(cond, msg):
    if not cond:
        raise SystemExit(f'TB520FU Camera UVC ABI check failed: {msg}')


def discriminator(name):
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask
    key = bytes([0xB5, 0xD4, 0xC9, 0xEB, 0x79, 0x10, 0x4A, 0x79, 0x6F, 0xEC, 0x8B, 0x1B, 0x42, 0x87, 0x81, 0xD4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736F6D6570736575 ^ k0, 0x646F72616E646F6D ^ k1, 0x6C7967656E657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = (len(data) << 56) & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xFF; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xFFFF + 1


def object_layout(data):
    require(struct.unpack_from('<I', data)[0] == 0xfeedfacf, 'not a 64-bit Mach-O object')
    ncmds = struct.unpack_from('<I', data, 16)[0]
    sections, symtab, off = [], None, 32
    for _ in range(ncmds):
        cmd, sz = struct.unpack_from('<II', data, off)
        if cmd == 0x19:
            nsects = struct.unpack_from('<I', data, off + 64)[0]
            for i in range(nsects):
                s = off + 72 + i * 80
                sect = data[s:s + 16].rstrip(b'\0').decode()
                seg = data[s + 16:s + 32].rstrip(b'\0').decode()
                addr, size, foff, _, reloff, nreloc = struct.unpack_from('<QQIIII', data, s + 32)
                sections.append({'sect': sect, 'seg': seg, 'addr': addr, 'size': size,
                                 'foff': foff, 'reloff': reloff, 'nreloc': nreloc})
        elif cmd == 0x2:
            symtab = struct.unpack_from('<IIII', data, off + 8)
        off += sz
    require(symtab is not None, 'object missing LC_SYMTAB')
    symoff, nsyms, stroff, _ = symtab
    symbols = []
    for i in range(nsyms):
        e = symoff + i * 16
        strx, n_type, n_sect, n_desc, n_value = struct.unpack_from('<IBBHQ', data, e)
        name = data[stroff + strx:].split(b'\0', 1)[0].decode()
        symbols.append((name, n_type, n_sect, n_value))
    return sections, symbols


def object_vtable(data, sections, symbols, vt_name, count):
    vt_sym = [s for s in symbols if s[0] == vt_name and (s[1] & 0x0e) == 0x0e]
    require(len(vt_sym) == 1, f'expected unique definition of {vt_name}')
    _, _, sect_ord, vt_val = vt_sym[0]
    sec = sections[sect_ord - 1]
    base_off = vt_val - sec['addr'] + 16
    relocs = {}
    for i in range(sec['nreloc']):
        r_addr, r_word = struct.unpack_from('<iI', data, sec['reloff'] + i * 8)
        r_sym = r_word & 0x00ffffff
        r_ext = (r_word >> 27) & 1
        r_type = (r_word >> 28) & 0xf
        if r_ext and r_type == 11:  # ARM64_RELOC_AUTHENTICATED_POINTER
            relocs[r_addr] = symbols[r_sym][0]
    entries = []
    for i in range(count):
        slot_off = base_off + i * 8
        sym = relocs.get(slot_off)
        word = struct.unpack_from('<Q', data, sec['foff'] + slot_off)[0]
        entries.append((sym, word) if sym is not None else None)
    return entries


def emit_class_header(abi_cls, iosvc_decls):
    cls = abi_cls['class']
    base_slots = abi_cls['base_slots']
    slots = abi_cls['slots']
    methods = {int(k): v for k, v in abi_cls['methods'].items()}
    macros = {int(k): v for k, v in abi_cls.get('macros', {}).items()}
    lines = []
    for slot, macro in sorted(macros.items()):
        lines.append(f'#define {macro} {methods[slot]["name"]}')
    lines.append(f'class {cls} : public IOService {{')
    lines.append(f'    OSDeclareAbstractStructors({cls})')
    lines.append(f'    unsigned char originalPrivate[{abi_cls["instance_size"]} - sizeof(IOService)];')
    lines.append('public:')
    for decl in iosvc_decls:
        lines.append(f'    {decl}')
    for i in range(base_slots, len(slots)):
        m = methods[i]
        qual = ' const' if m.get('const') else ''
        lines.append(f'    virtual {m["returns"]} {m["name"]}({m["parameters"]}){qual};')
    lines.append('};')
    lines.append(f'static_assert(sizeof({cls}) == {abi_cls["instance_size"]}, "{cls} instance size");')
    return '\n'.join(lines) + '\n'


def build_uvc_objects(dev: Path, tree: Path, out: Path, cpp_rec: dict, bsd_rec: dict, includes: list) -> list:
    fixture = json.loads((dev / 'scripts/usb-uvc-26C5035r.json').read_text())
    legacy = json.loads((dev / 'scripts/legacy-display-26C5035r.json').read_text())
    require(fixture['kernelcache_sha256'] == legacy['kernelcache_sha256'],
            'usb-uvc-26C5035r.json kernelcache_sha256 mismatch vs legacy-display-26C5035r.json')
    slide = int(fixture['collection_slide'], 16)

    otg = runpy.run_path(str(dev / 'scripts/build-tb520fu-otg.py'))
    gop = runpy.run_path(str(dev / 'scripts/build-tb520fu-gop-display.py'))

    # 1. Emit verified IOUSBHostFamily ABI header
    header = (
        '// Generated from scripts/usb-uvc-26C5035r.json; opaque IOUSBHostFamily ABI only.\n'
        '#pragma once\n'
        '#include <IOKit/IOService.h>\n'
        '#include <IOKit/IOMemoryDescriptor.h>\n'
        '#include <stdint.h>\n\n'
        + emit_class_header(fixture['controller'], _HC_IOSVC_DECLS)
        + '\n'
        + emit_class_header(fixture['port'], _PORT_IOSVC_DECLS)
        + '''
extern "C" {
void *uvc_req_get_pipe(const void *req) __asm__("__ZNK17AppleUSBIORequest7getPipeEv");
IOService *uvc_req_get_device(const void *req) __asm__("__ZNK17AppleUSBIORequest9getDeviceEv");
void uvc_req_complete(void *req) __asm__("__ZN17AppleUSBIORequest8completeEv");
IOMemoryDescriptor *uvc_req_get_buffer(const void *req) __asm__("__ZNK17AppleUSBIORequest9getBufferEv");
uint32_t uvc_req_get_io_length(const void *req) __asm__("__ZNK17AppleUSBIORequest11getIOLengthEv");
const void *uvc_req_get_setup(const void *req) __asm__("__ZNK17AppleUSBIORequest10getRequestEv");
void uvc_req_set_status(void *req, IOReturn status) __asm__("__ZN17AppleUSBIORequest9setStatusEi");
void uvc_req_set_bytes_transferred(void *req, uint32_t bytes) __asm__("__ZN17AppleUSBIORequest19setBytesTransferredEj");
void uvc_req_set_timestamp(void *req, uint64_t ts) __asm__("__ZN17AppleUSBIORequest12setTimeStampEy");
uint16_t uvc_dev_get_address(const IOService *dev) __asm__("__ZNK15IOUSBHostDevice10getAddressEv");
void *uvc_pipe_create(const void *epDesc, const void *cfgDesc, AppleUSBHostController *hc,
                      IOService *dev, IOService *iface, uint8_t speed, uint16_t addr)
    __asm__("__ZN13IOUSBHostPipe24withDescriptorsAndOwnersEPKN11StandardUSB18EndpointDescriptorEPKNS0_23ConfigurationDescriptorEP22AppleUSBHostControllerP15IOUSBHostDeviceP18IOUSBHostInterfaceht");
const void *uvc_pipe_get_ep_desc(void *pipe, uint32_t options)
    __asm__("__ZN13IOUSBHostPipe21getEndpointDescriptorENS_29tGetEndpointDescriptorOptionsE");
IOReturn uvc_port_reset(IOService *port, uint32_t delayMs, uint32_t reason)
    __asm__("__ZN16AppleUSBHostPort5resetEjNS_37AppleUSBHostPortTerminateDeviceReasonE");
}
'''
    )
    (out / 'OriginalUsbUvcABI.h').write_text(header)

    pkg = dev / 'package/Tb520fuCamera'
    macos_hdr = tree / 'build/tb520fu-gop-display/macos-target.h'
    uvc_includes = [out, pkg, *includes]

    # 2. Compile Tb520fuVirtualUvc.cpp and strictly verify every PAC vtable slot
    uvc_obj = out / 'Tb520fuVirtualUvc.o'
    uvc_cmd = gop['compile_command'](
        cpp_rec, pkg / 'Tb520fuVirtualUvc.cpp', uvc_obj, uvc_includes,
        ['-include', str(macos_hdr), '-Wno-overloaded-virtual', '-Wno-suggest-override',
         '-Wno-suggest-destructor-override', '-Wno-unused-const-variable',
         '-Wno-missing-designated-field-initializers']
    )
    subprocess.run(uvc_cmd, cwd=cpp_rec['directory'], check=True)

    raw = uvc_obj.read_bytes()
    sections, symbols = object_layout(raw)
    bindings = {sym: int(va_s, 16) + slide for sym, va_s in fixture['helpers'].items()}
    data_syms = set()

    for key, sub_vt, sub_prefixes in (
        ('controller', '__ZTV27Tb520fuVirtualUvcController',
         ('__ZN27Tb520fuVirtualUvcController', '__ZNK27Tb520fuVirtualUvcController')),
        ('port', '__ZTV21Tb520fuVirtualUvcPort',
         ('__ZN21Tb520fuVirtualUvcPort', '__ZNK21Tb520fuVirtualUvcPort')),
    ):
        c = fixture[key]
        base_cls = c['class']
        base_tag = f'{len(base_cls)}{base_cls}'
        base_slots = c['base_slots']
        slots = [(int(t, 16), int(d, 16)) for t, d in c['slots']]
        pure = set(c['pure_slots'])

        for sym, va_s in c['bindings'].items():
            bindings[sym] = int(va_s, 16) + slide
            if sym.endswith('10gMetaClassE') or sym.startswith('__ZTV'):
                data_syms.add(sym)

        entries = object_vtable(raw, sections, symbols, sub_vt, len(slots))
        require(all(entries), f'{sub_vt}: missing entries in {len(slots)}-slot vtable')
        for i, (name, word) in enumerate(entries):
            require(
                (word >> 63) and ((word >> 48) & 1) and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xFFFF) == slots[i][1],
                f'{sub_vt} slot {i} ({name}) PAC diversity mismatch: want {slots[i][1]:#x}',
            )
            if base_tag in name:
                require(i not in pure, f'{sub_vt} slot {i} ({name}) must override pure virtual slot')
                require(bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide,
                        f'{name}: inconsistent original target address')
            elif not name.startswith(sub_prefixes):
                require(i < base_slots, f'{sub_vt} slot {i} ({name}) must be inherited from IOService')

        override_by_sym = {orig_sym: slots[idx][0] + slide for idx, orig_sym in c['ioservice_overrides']}
        for idx, _ in c['ioservice_overrides']:
            if idx in (0, 1, 7):
                continue
            name = entries[idx][0]
            require(base_tag in name or name.startswith(sub_prefixes),
                    f'{sub_vt} slot {idx} ({name}) must reach {base_cls} override')

        slot_by_div = {d: i for i, (_, d) in enumerate(slots)}
        undef_base = {n for n, nt, _, _ in symbols if (nt & 0x0e) == 0 and base_tag in n}
        for name in sorted(undef_base - set(bindings)):
            if name in override_by_sym:
                bindings[name] = override_by_sym[name]
                continue
            slot = slot_by_div.get(discriminator(name[1:]))
            require(slot is not None and slot not in pure, f'{name}: unresolved {base_cls} concrete slot')
            bindings[name] = slots[slot][0] + slide

    # 3. Emit BTI/B adapter stubs + .original collection addresses (XnuPrelink relocate_original_stubs)
    asm_text = '.section __TEXT_EXEC,__text,regular,pure_instructions\n.p2align 2\n'
    asm_addr = ''
    for name, va in sorted(bindings.items()):
        if name in data_syms:
            asm_addr += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            asm_addr += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            asm_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (out / 'uvc-bindings.S').write_text(asm_text)
    (out / 'uvc-addresses.S').write_text(asm_addr)

    clang_bin = cpp_rec['arguments'][0]
    asm_objs = []
    for stem in ('uvc-bindings', 'uvc-addresses'):
        o = out / f'{stem}.o'
        subprocess.run([clang_bin, '-target', TARGET, '-mllvm', '-arm64e-kernel-abi',
                        '-mkernel', '-c', str(out / f'{stem}.S'), '-o', str(o)], check=True)
        asm_objs.append(o)

    # 4. Compile Tb520fuStream.cpp and Tb520fuUvcSysctl.c
    stream_obj = out / 'Tb520fuStream.o'
    stream_cmd = gop['compile_command'](
        cpp_rec, pkg / 'Tb520fuStream.cpp', stream_obj, uvc_includes,
        ['-include', str(macos_hdr), '-Wno-missing-designated-field-initializers',
         '-Wno-unused-const-variable']
    )
    subprocess.run(stream_cmd, cwd=cpp_rec['directory'], check=True)

    sysctl_obj = out / 'Tb520fuUvcSysctl.o'
    sysctl_cmd = gop['compile_command'](
        bsd_rec, pkg / 'Tb520fuUvcSysctl.c', sysctl_obj,
        [*uvc_includes, tree / '.cache/xnu-work/bsd'], []
    )
    subprocess.run(sysctl_cmd, cwd=bsd_rec['directory'], check=True)

    print(f'TB520FU Virtual UVC PAC check passed: {len(fixture["controller"]["slots"])} HC + '
          f'{len(fixture["port"]["slots"])} Port slots verified, {len(bindings)} bindings emitted')
    return [uvc_obj, stream_obj, sysctl_obj, *asm_objs]


def main():
    dev = Path(__file__).resolve().parents[1]
    tree = Path.cwd()
    out = tree / 'build/tb520fu-camera'
    out.mkdir(parents=True, exist_ok=True)
    records = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    cpp = json.loads((records / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
    bsd = json.loads((records / 'bsd/DEVELOPMENT/bsd_init.o.json').read_text().strip().rstrip(','))
    gop = runpy.run_path(str(dev / 'scripts/build-tb520fu-gop-display.py'))
    otg = runpy.run_path(str(dev / 'scripts/build-tb520fu-otg.py'))
    tables = runpy.run_path(str(dev / 'scripts/lapis-camera.py'))
    require(os.getenv('TB520FU_CAMERA_DIR') and os.getenv('TB520FU_LIVE_DTB'),
            'Set TB520FU_CAMERA_DIR and TB520FU_LIVE_DTB to the matching CamX modules and live DTB')
    (out / 'LapisTables.inc').write_text(tables['generate'](
        Path(os.environ['TB520FU_CAMERA_DIR']), Path(os.environ['TB520FU_LIVE_DTB'])))
    includes = [out, tree / 'kits/ArmSmmu4K', dev / 'package', tree / 'build/storage-abi/include',
                tree / '.cache/xnu-work/osfmk', tree / '.cache/xnu-work/libkern']
    flags = ['-include', str(tree / 'build/tb520fu-gop-display/macos-target.h'), '-DLAPIS_CAMERA_UVC']
    objects = []
    for name in ('CameraService', 'Sensor', 'Controller', 'BoardIo', 'Hardware', 'FrameDomain',
                 'XnuMachine', 'ServiceOwner', 'BoardServices', 'Session'):
        src = dev / 'package/Tb520fuCamera' / (name + '.cpp')
        obj = out / (name + '.o')
        subprocess.run(gop['compile_command'](cpp, src, obj, includes, flags), cwd=cpp['directory'], check=True)
        objects.append(obj)
    objects.extend(build_uvc_objects(dev, tree, out, cpp, bsd, includes))
    for i, obj in enumerate(objects):
        if obj.stem in ('CameraService', 'Tb520fuVirtualUvc'):
            late = obj.with_suffix('.late.o')
            otg['defer_constructor'](obj, late, '__GLOBAL__sub_I_' + obj.stem + '.cpp')
            objects[i] = obj = late
        otg['relocate_text_rodata'](obj)

    archive = out / 'libTb520fuCamera.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'libtool', '-static', '-o', archive, *objects], check=True)
    digest = otg['sha'](archive)
    stamp = records / '.tb520fu-camera-link-input'
    if not stamp.exists() or stamp.read_text() != digest:
        (records / 'mach.development.bcm2837.unstripped.noctf').unlink(missing_ok=True)
        stamp.write_text(digest)
    print(f'== wrote {archive} ({len(objects)} objects, {digest[:12]})')


if __name__ == '__main__':
    main()
