#!/usr/bin/env python3
"""Build libTb520fuMacos27Services.a for arm64e macOS 27.3.

Compiles upstream AppleKeyStoreState and SoftwareAES (with deferred IOKit
metaclass constructors and dynamic IOAESAccelerator parent binding), plus
AppleKeyStoreHooks.cpp, Tb520fuEthernet.cpp, BootWatchdogPolicy.c, and
Macos27Services.cpp, Tianma NT36532 touch, SPMI physical keys and Pogo input.
"""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def defer_constructor(obj, late, init_sym):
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


def compile_command(record, source, output, includes, extra):
    arguments = record['arguments']
    command = [arguments[0]]
    for inc in includes:
        command.extend(['-I', str(inc)])
    index = 1
    replaced = False
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
            replaced = True
        elif value == '-o':
            command.extend(['-o', str(output)])
            index += 1
        elif value in ('-MF', '-MT', '-MQ', '-MJ'):
            index += 1
        elif value in ('-MD', '-MMD', '-MP'):
            pass
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    if not replaced:
        raise SystemExit(f'Compile record missing source argument for {source.name}')
    command += ['-Wall', '-Wextra', '-Wno-unused-parameter', '-mgeneral-regs-only']
    if source.suffix != '.c':
        command += ['-Wno-c99-designator', '-Wno-reorder-init-list',
                    '-Wno-deprecated-enum-enum-conversion', '-Wno-unnecessary-virtual-specifier']
    command += list(extra)
    return command


def main():
    device = Path(os.environ['UNIXNU_DEVICE']).resolve()
    tree = Path.cwd().resolve()
    target = load_helper('kernel_target', tree / 'scripts/kernel_target.py')

    aks_dir = (tree / 'drivers/AppleKeyStoreState').resolve()
    aes_dir = (tree / 'drivers/SoftwareAES').resolve()

    out_dir = tree / 'build/tb520fu-macos27-services'
    out_dir.mkdir(parents=True, exist_ok=True)
    archive = out_dir / 'libTb520fuMacos27Services.a'
    archive.unlink(missing_ok=True)

    records = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    cpp_rec = json.loads((records / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
    bsd_rec = json.loads((records / 'bsd/DEVELOPMENT/bsd_init.o.json').read_text().strip().rstrip(','))

    osx = out_dir / 'macos-target.h'
    osx.write_text('#include <TargetConditionals.h>\n#undef TARGET_OS_OSX\n#define TARGET_OS_OSX 1\n')

    # Generate build-local OriginalAESABI.h & NativeAES.cpp bound dynamically to the
    # live 26C5035r IOAESAccelerator metaclass (0x120) without emitting duplicate symbols.
    orig_abi = (aes_dir / 'OriginalAESABI.h').read_text()
    abi_text = orig_abi.replace(
        'class IOCryptoAccelerator : public IOService {',
        'class __attribute__((visibility("hidden"))) IOCryptoAccelerator : public IOService {',
        1,
    ).replace(
        'class IOAESAccelerator : public IOCryptoAccelerator {',
        'class __attribute__((visibility("hidden"))) IOAESAccelerator : public IOCryptoAccelerator {',
        1,
    ).replace(
        'OSDeclareDefaultStructors(IOCryptoAccelerator)',
        'protected:\n  IOCryptoAccelerator(const OSMetaClass *meta) : IOService(meta) {}\n  ~IOCryptoAccelerator() override = default;',
        1,
    ).replace(
        'OSDeclareDefaultStructors(IOAESAccelerator)',
        'protected:\n  IOAESAccelerator(const OSMetaClass *meta) : IOCryptoAccelerator(meta) { memset(originalFields, 0, sizeof(originalFields)); }\n  ~IOAESAccelerator() override = default;',
        1,
    )
    for decl in (
        'bool start(IOService *) override;',
        'IOWorkLoop *getWorkLoop() const override;',
        'IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) override;',
        'virtual const char *getAlgorithmName();',
        'const char *getAlgorithmName() override;',
        'virtual IOReturn performAES(void *, void *, task_t, unsigned long long, IOAESIV *,\n                             IOAESOperation, IOAESKeyData *, IOAESCompletion, void *);',
        'virtual IOReturn performAES(IOMemoryDescriptor *, IOMemoryDescriptor *, unsigned long long,\n                             IOAESIV *, IOAESOperation, IOAESKeyData *, unsigned long long,\n                             unsigned long long, IOAESCompletion, void *);',
        'virtual bool isKeySupported(unsigned);',
        'virtual unsigned getSupportedOptions();',
        'virtual IOReturn performAESQuantum(IOAESAcceleratorCommand *);',
        'virtual void completeAESQuantum(IOAESAcceleratorCommand *);',
        'virtual IOReturn performImmediateAES(IOAESAcceleratorCommand *);',
        'virtual void disableHardwareKey(unsigned);',
        'virtual void createSpecialKeys();',
        'virtual IOReturn _queueLocked(IOAESAcceleratorCommand *);',
        'virtual void _startCommand();',
        'virtual void _completeAES(IOAESAcceleratorCommand *);',
    ):
        if decl not in abi_text:
            raise SystemExit(f'OriginalAESABI.h changed; missing: {decl}')
        abi_text = abi_text.replace(decl, decl[:-1] + ' = 0;')
    (out_dir / 'OriginalAESABI.h').write_text(abi_text)

    orig_aes = (aes_dir / 'NativeAES.cpp').read_text()
    anchor_methods = ('  IOReturn performAES(IOMemoryDescriptor *, IOMemoryDescriptor *, unsigned long long,\n'
                      '                     IOAESIV *, IOAESOperation, IOAESKeyData *, unsigned long long,\n'
                      '                     unsigned long long, IOAESCompletion, void *) override;')
    if orig_aes.count(anchor_methods) != 1:
        raise SystemExit('NativeAES.cpp class declaration changed')
    hw_overrides = anchor_methods + '''
  IOReturn performAESQuantum(IOAESAcceleratorCommand *) override { return kIOReturnUnsupported; }
  void completeAESQuantum(IOAESAcceleratorCommand *) override {}
  IOReturn performImmediateAES(IOAESAcceleratorCommand *) override { return kIOReturnUnsupported; }
  void disableHardwareKey(unsigned) override {}
  void createSpecialKeys() override {}
  IOReturn _queueLocked(IOAESAcceleratorCommand *) override { return kIOReturnUnsupported; }
  void _startCommand() override {}
  void _completeAES(IOAESAcceleratorCommand *) override {}'''
    macro_aes = 'OSDefineMetaClassAndStructors(NativeAES, IOAESAccelerator)'
    if orig_aes.count(macro_aes) != 1:
        raise SystemExit('NativeAES.cpp metaclass macro changed')
    aes_binding = '''extern "C" const OSMetaClass *native_tb520fu_aes_parent(void);
NativeAES::MetaClass NativeAES::gMetaClass;
const OSMetaClass * const NativeAES::metaClass = &NativeAES::gMetaClass;
const OSMetaClass * const NativeAES::superClass = &IOService::gMetaClass;
NativeAES::NativeAES(const OSMetaClass *meta) : IOAESAccelerator(meta) {}
NativeAES::~NativeAES() {}
const OSMetaClass *NativeAES::getMetaClass() const { return &gMetaClass; }
NativeAES::MetaClass::MetaClass()
    : OSMetaClass("NativeAES", native_tb520fu_aes_parent(), sizeof(NativeAES)) {}
OSDefineBasicStructors(NativeAES, IOAESAccelerator)
OSDefineOperatorMethods(NativeAES)
extern "C" IOService *native_aes_allocate(void) { return OSTypeAlloc(NativeAES); }'''
    gen_aes = out_dir / 'NativeAES.cpp'
    aes_text = orig_aes.replace(anchor_methods, hw_overrides, 1).replace(macro_aes, aes_binding, 1)
    # Add FairPlayIOKit local UID1-derived selector 0x89d (matching 26C5035r FairPlayIOKit
    # and onepluspad-2pro-macos@2418cbc1) and keep getSupportedOptions() == 1U so FairPlay
    # does not select unsupported extended hardware selectors 0xc1c/0xc1e.
    aes_patches = [
        (
            'volatile uint32_t native_aes_fairplay_89c_uses = 0;',
            'volatile uint32_t native_aes_fairplay_89c_uses = 0;\n'
            'volatile uint32_t native_aes_fairplay_89d_uses = 0;',
        ),
        (
            '  kFairPlayStreamingKeySelector = 0x89c,\n  kNonceEntangleSelector = 0x8a4,',
            '  kFairPlayStreamingKeySelector = 0x89c,\n'
            '  kFairPlayAuxKeySelector = 0x89d,\n'
            '  kNonceEntangleSelector = 0x8a4,',
        ),
        (
            'static const char kFairPlayStreamingKeyLabel[] = "UniXNU software AES key 0x89c";',
            'static const char kFairPlayStreamingKeyLabel[] = "UniXNU software AES key 0x89c";\n'
            'static const char kFairPlayAuxKeyLabel[] = "UniXNU software AES key 0x89d";',
        ),
        (
            '      if (selector == kFairPlayLocalKeySelector || selector == kFairPlayStreamingKeySelector ||\n'
            '          selector == kNonceEntangleSelector) {',
            '      if (selector == kFairPlayLocalKeySelector || selector == kFairPlayStreamingKeySelector ||\n'
            '          selector == kFairPlayAuxKeySelector || selector == kNonceEntangleSelector) {',
        ),
        (
            '  unsigned getSupportedOptions() override { return 5U; }',
            '  unsigned getSupportedOptions() override { return 1U; }',
        ),
        (
            '  } else if (rawSel == kFairPlayStreamingKeySelector && (key->bits == 128U || key->bits == 256U) &&\n'
            '             derivedDeviceKey(kFairPlayStreamingKeyLabel, sizeof(kFairPlayStreamingKeyLabel), key->bits, &derived)) {\n'
            '    __atomic_fetch_add(&native_aes_fairplay_89c_uses, 1, __ATOMIC_RELAXED);\n'
            '    key = &derived;\n',
            '  } else if (rawSel == kFairPlayStreamingKeySelector && (key->bits == 128U || key->bits == 256U) &&\n'
            '             derivedDeviceKey(kFairPlayStreamingKeyLabel, sizeof(kFairPlayStreamingKeyLabel), key->bits, &derived)) {\n'
            '    __atomic_fetch_add(&native_aes_fairplay_89c_uses, 1, __ATOMIC_RELAXED);\n'
            '    key = &derived;\n'
            '  } else if (rawSel == kFairPlayAuxKeySelector && (key->bits == 128U || key->bits == 256U) &&\n'
            '             derivedDeviceKey(kFairPlayAuxKeyLabel, sizeof(kFairPlayAuxKeyLabel), key->bits, &derived)) {\n'
            '    __atomic_fetch_add(&native_aes_fairplay_89d_uses, 1, __ATOMIC_RELAXED);\n'
            '    key = &derived;\n',
        ),
    ]
    for old, new in aes_patches:
        if aes_text.count(old) != 1:
            raise SystemExit(f'NativeAES.cpp anchor changed: {old!r}')
        aes_text = aes_text.replace(old, new, 1)
    gen_aes.write_text(aes_text)

    # Generate build-local NativeKeyStoreEvents.cpp with minimal delegation hook to
    # Tb520fuKeyStoreExt.cpp (never modifying the pinned upstream submodule).
    orig_aks = (aks_dir / 'NativeKeyStoreEvents.cpp').read_text()
    aks_patches = [
        (
            'extern "C" void native_aks_opened(void);',
            'extern "C" void native_aks_opened(void);\n'
            'extern "C" void tb520fu_aks_client_init(void *task, void *security, uint32_t *caps_out, uint32_t *uid_out);\n'
            'extern "C" bool tb520fu_aks_external_method(uint32_t selector, IOExternalMethodArguments *args,\n'
            '                                            uint32_t caps, uint32_t uid, int32_t *rc_out);',
        ),
        (
            'class AppleKeyStoreUserClient final : public IOUserClient {\n'
            '    OSDeclareDefaultStructors(AppleKeyStoreUserClient)\n'
            'public:',
            'class AppleKeyStoreUserClient final : public IOUserClient {\n'
            '    OSDeclareDefaultStructors(AppleKeyStoreUserClient)\n'
            'public:\n'
            '    uint32_t fCaps = 0;\n'
            '    uint32_t fUid = 0;',
        ),
        (
            '        IOReturn rc = kAksUnsupported;\n'
            '        if (!args) rc = kAksError;\n'
            '        else switch (selector) {',
            '        IOReturn rc = kAksUnsupported;\n'
            '        int32_t extRc = 0;\n'
            '        if (!args) rc = kAksError;\n'
            '        else if (tb520fu_aks_external_method(selector, args, fCaps, fUid, &extRc)) {\n'
            '            rc = static_cast<IOReturn>(extRc);\n'
            '        } else switch (selector) {',
        ),
        (
            '        AppleKeyStoreUserClient *client = new AppleKeyStoreUserClient;\n'
            '        if (!client) return kIOReturnNoMemory;',
            '        AppleKeyStoreUserClient *client = new AppleKeyStoreUserClient;\n'
            '        if (!client) return kIOReturnNoMemory;\n'
            '        tb520fu_aks_client_init(task, security, &client->fCaps, &client->fUid);',
        ),
    ]
    aks_text = orig_aks
    for old, new in aks_patches:
        if aks_text.count(old) != 1:
            raise SystemExit(f'NativeKeyStoreEvents.cpp anchor changed: {old!r}')
        aks_text = aks_text.replace(old, new, 1)
    gen_aks = out_dir / 'NativeKeyStoreEvents.cpp'
    gen_aks.write_text(aks_text)

    # Generate Tb520fuEthernetSlots.h from the verified 26C5035r IONetworkingFamily fixture.
    eth_abi = json.loads((device / 'scripts/net-ether-26C5035r.json').read_text())
    eth_slots = eth_abi['slots']
    eth_bindings = eth_abi['bindings']
    eth_divs = ', '.join(f'{int(d, 16):#06x}' for _, d in eth_slots)
    (out_dir / 'Tb520fuEthernetSlots.h').write_text(
        '#pragma once\n'
        '#include <stdint.h>\n'
        f'#define TB520FU_ETH_METACLASS_VA {int(eth_bindings["__ZN20IOEthernetController10gMetaClassE"], 16):#x}ULL\n'
        f'#define TB520FU_ETH_VTABLE_VA {int(eth_abi["vtable"], 16):#x}ULL\n'
        f'#define TB520FU_ETH_C2_VA {int(eth_bindings["__ZN20IOEthernetControllerC2EPK11OSMetaClass"], 16):#x}ULL\n'
        f'#define TB520FU_ETH_INSTANCE_SIZE {int(eth_abi["instance_size"], 16):#x}U\n'
        f'#define TB520FU_ETH_SLOT_COUNT {len(eth_slots)}U\n'
        f'static const uint16_t tb520fu_eth_slot_diversity[{len(eth_slots)}] = {{ {eth_divs} }};\n'
    )

    # Same 26C5035r fixture as UniXNU-tb710fu@4c507c1.
    abi, slots, output = eth_abi, eth_slots, out_dir
    iface_slots = abi['interface_slots']
    bindings = abi['bindings']
    diversities = ', '.join(f'{int(d, 16):#06x}' for _, d in slots)
    iface_diversities = ', '.join(f'{int(d, 16):#06x}' for _, d in iface_slots)
    path = output / 'Tb520fuWifiSlots.h'
    path.write_text(
        '#pragma once\n'
        '#include <stdint.h>\n'
        f'#define TB520FU_WIFI_METACLASS_VA {int(bindings["__ZN20IOEthernetController10gMetaClassE"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_VTABLE_VA {int(abi["vtable"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_C2_VA {int(bindings["__ZN20IOEthernetControllerC2EPK11OSMetaClass"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_INSTANCE_SIZE {int(abi["instance_size"], 16):#x}U\n'
        f'#define TB520FU_WIFI_SLOT_COUNT {len(slots)}U\n'
        f'static const uint16_t tb520fu_wifi_slot_diversity[{len(slots)}] = {{ {diversities} }};\n'
        f'#define TB520FU_WIFI_IFACE_METACLASS_VA {int(bindings["__ZN19IOEthernetInterface10gMetaClassE"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_IFACE_VTABLE_VA {int(abi["interface_vtable"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_IFACE_C2_VA {int(bindings["__ZN19IOEthernetInterfaceC2EPK11OSMetaClass"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_IFACE_INSTANCE_SIZE {int(abi["interface_instance_size"], 16):#x}U\n'
        f'#define TB520FU_WIFI_IFACE_SLOT_COUNT {len(iface_slots)}U\n'
        f'static const uint16_t tb520fu_wifi_iface_slot_diversity[{len(iface_slots)}] = {{ {iface_diversities} }};\n'
        f'#define TB520FU_WIFI_SET_SUBTYPE_VA {int(bindings["__ZN18IONetworkInterface19setInterfaceSubTypeEj"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_MED_CREATE_VA {int(bindings["__ZN15IONetworkMedium6mediumEjyjjPKc"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_MED_ADD_VA {int(bindings["__ZN15IONetworkMedium9addMediumEP12OSDictionaryPKS_"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_PUB_MED_VA {int(bindings["__ZN19IONetworkController23publishMediumDictionaryEPK12OSDictionary"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_SET_SEL_MED_VA {int(bindings["__ZN19IONetworkController17setSelectedMediumEPK15IONetworkMedium"], 16):#x}ULL\n'
        f'#define TB520FU_WIFI_SET_CUR_MED_VA {int(bindings["__ZN19IONetworkController16setCurrentMediumEPK15IONetworkMedium"], 16):#x}ULL\n'
    )

    includes = [out_dir, tree / 'drivers/ArmCpu', aks_dir, aes_dir, tree / 'build/storage-abi/include',
                tree / '.cache/xnu-work/osfmk', tree / '.cache/xnu-work/libkern',
                tree / '.cache/xnu-work/bsd']
    base_flags = ['-include', str(osx)]
    sources = [
        (device / 'package/Tb520fuKeys.cpp', base_flags, cpp_rec),
        (device / 'package/Tb520fuPower/CpuFreq.cpp', base_flags, cpp_rec),
        (device / 'package/Tb520fuPogo/Pogo.cpp', base_flags, cpp_rec),
        (device / 'package/Tb520fuTouch/TouchProtocol.c', base_flags, bsd_rec),
        (device / 'package/Tb520fuTouch/Touch.cpp', base_flags + [
            '-I', str((tree / 'components.toml').resolve().parent / 'drivers/Adreno740')], cpp_rec),
        (gen_aks, base_flags, cpp_rec),
        (gen_aes, base_flags + ['-DNATIVE_AES_DARWIN26=1'], cpp_rec),
        (device / 'package/AppleKeyStoreHooks.cpp', base_flags, cpp_rec),
        (device / 'package/Tb520fuKeyStoreExt.cpp', base_flags, cpp_rec),
        (device / 'package/Tb520fuIdentity.cpp', base_flags, cpp_rec),
        (device / 'package/Tb520fuFairPlayDiag.c', base_flags, bsd_rec),
        (device / 'package/Tb520fuEthernet.cpp', base_flags, cpp_rec),
        (device / 'package/Macos27Services.cpp', [*base_flags, '-DLAPIS_CAMERA_INVENTORY'], cpp_rec),
        (device / 'package/BootWatchdogPolicy.c', base_flags, bsd_rec),
    ]
    sources.append((device / 'package/Tb520fuPower/Tb520fuBattery.cpp', base_flags, cpp_rec))
    sources.append((device / 'package/Tb520fuPower/Tb520fuSmc.cpp', base_flags, cpp_rec))
    sources.append((device / 'package/Tb520fuWifi/WifiMhi.c', base_flags, bsd_rec))
    sources.append((device / 'package/Tb520fuWifi/WifiQrtr.c', base_flags, bsd_rec))
    sources.append((device / 'package/Tb520fuWifi/WifiNet.c', base_flags, bsd_rec))
    for unit in ('Tb520fuWifiNet.cpp', 'Apple80211.cpp'):
        sources.append((device / 'package/Tb520fuWifi' / unit, base_flags, cpp_rec))
    sources.append((device / 'package/Tb520fuWifi/Wifi.cpp', base_flags, cpp_rec))
    # Owner firmware stays in the local kernel build. No additional Data paths.
    bt = device / 'package/Tb520fuBluetooth'
    firmware = Path(os.environ.get('TB520FU_BT_FW',
                    device.parents[1] / 'inputs/tb520fu/firmware/vendor/bt_firmware/image'))
    # SteamOS-ARM-Port-TB520FU external-and-mods/tb520fu/firmware-manifest.json
    with (out_dir / 'LapisBtFirmware.h').open('w', encoding='ascii') as header:
        for symbol, name, digest in (
            ('lapisPatch', 'hmtbtfw20.tlv', 'b4e7f61e7dd090e56811860a7781ff3b0ce8e87cc0480feaab34bf4f614308c5'),
            ('lapisNvm', 'hmtnv20_Lapis.bin', 'a004babc6c9cc23c4a23e596d1d20f2e982aee0415275c8f710f1a3ca2c66a78'),
        ):
            blob = (firmware / name).read_bytes()
            if hashlib.sha256(blob).hexdigest() != digest:
                raise SystemExit(f'Unexpected lapis Bluetooth firmware: {name}')
            print(f'static const uint8_t {symbol}[] = {{', file=header)
            for pos in range(0, len(blob), 32):
                print(','.join(map(str, blob[pos:pos+32])) + ',', file=header)
            print('};', file=header)
    for unit in ('Clock', 'Geni', 'Hci', 'Power', 'Qca'):
        sources.append((bt / f'Tb520fuBluetooth{unit}.c', base_flags, bsd_rec))
    sources.append((bt / 'Tb520fuBtTty.c', base_flags, bsd_rec))
    sources.append((bt / 'Tb520fuBluetooth.cpp', base_flags, cpp_rec))
    audio = device / 'package/Tb520fuAudio'
    includes += [audio, device / 'package/Tb520fuA750']
    for name in ('QcomSmem.c', 'QcomSmp2p.c', 'QcomGlink.c', 'QcomQmp.c', 'QcomMdt.c',
                 'Adsp.cpp', 'RpmhIrq.cpp', 'Amplifiers.cpp',
                 'Tb520fuAcf.c', 'Tb520fuAw88461.c', 'Tb520fuAudioEngine.c', 'Tb520fuAudioGain.c',
                 'Tb520fuAudioReach.c', 'Tb520fuGpr.c', 'Tb520fuMicHw.c',
                 'Tb520fuAudio.cpp', 'Tb520fuAudioService.cpp'):
        sources.append((audio / name, base_flags, cpp_rec if name.endswith('.cpp') else bsd_rec))
    objects = []
    for src, extra, rec in sources:
        obj = out_dir / (src.stem + '.o')
        cmd = compile_command(rec, src, obj, includes, extra)
        res = subprocess.run(cmd, cwd=rec['directory'], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out_dir / f'{src.stem}.log').write_text(res.stdout)
        if res.returncode:
            raise SystemExit(f'Compile failed for {src.name}:\n{res.stdout[-6000:]}')
        target.check_object(obj.read_bytes(), src.name)
        if src.name in ('NativeKeyStoreEvents.cpp', 'NativeAES.cpp', 'Tb520fuAudioService.cpp', 'Tb520fuBattery.cpp', 'Tb520fuSmc.cpp', 'Tb520fuWifiNet.cpp'):
            late = obj.with_suffix('.late.o')
            defer_constructor(obj, late, '__GLOBAL__sub_I_' + src.name)
            target.check_object(late.read_bytes(), src.name + ' deferred')
            obj = late
        objects.append(obj)

    subprocess.run(['xcrun', 'libtool', '-static', '-o', str(archive), *[str(o) for o in objects]], check=True)
    digest = sha(archive)
    (out_dir / 'report.json').write_text(json.dumps({
        'archive': str(archive),
        'archive_sha256': digest,
        'objects_sha256': {o.name: sha(o) for o in objects},
    }, indent=2) + '\n')

    # Invalidate link target when archive changes
    link_target = records / 'mach.development.bcm2837.unstripped.noctf'
    stamp = records / '.tb520fu-macos27-services-link-input.json'
    stamp_text = json.dumps({'archive_sha256': digest}, indent=2) + '\n'
    if not stamp.is_file() or stamp.read_text() != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode='w', dir=records, prefix=stamp.name + '.', delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
    print(f'== wrote {archive} ({archive.stat().st_size} bytes, {digest[:12]})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
