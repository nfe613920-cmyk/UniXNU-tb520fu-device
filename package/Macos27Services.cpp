// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB520FU macOS 27.3 platform services bootstrap:
// - Orderly PSCI SYSTEM_OFF / SYSTEM_RESET handler
// - IODeviceTree:/options IODTNVRAM restore + RAM NVRAM controller
// - Upstream AppleKeyStoreState (aks=1 aks-sls=3 aks-data-identity=2)
// - Upstream SoftwareAES (IOAESAccelerator)
// - Virtual en0 (IOTimeSyncFamily / clocksyncd for WindowServer)
// - GopFramebuffer display handoff (tb520fu-gop=1)
// Adapted cleanly from UniXNU-tb710fu/package/Macos27Services.cpp.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IONVRAM.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/nvram/IONVRAMController.h>
#include <libkern/libkern.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include "Tb520fuIdentity.h"
#include "Tb520fuKeyStoreExt.h"

extern "C" void tb520fu_fairplay_diag_register(void);

extern kmod_info_t g_kernel_kmod_info;
extern "C" void tb520fu_aks_meta_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern "C" void tb520fu_aes_meta_init(void) __asm__("__GLOBAL__sub_I_NativeAES.cpp");
extern "C" IOService *native_keyevents_allocate(void);
extern "C" IOService *native_aes_allocate(void);
extern "C" void tb520fu_ethernet_probe(void);
extern "C" void tb520fu_touch_start(void);
extern "C" void lapis_cpu_start(void);
extern "C" void tb520fu_keys_start(void);
extern "C" void tb520fu_audio_meta_init(void) __asm__("__GLOBAL__sub_I_Tb520fuAudioService.cpp");
extern "C" void tb520fu_audio_start(void);
#ifdef LAPIS_CAMERA_INVENTORY
extern "C" void lapis_camera_meta_init(void) __asm__("__GLOBAL__sub_I_CameraService.cpp");
extern "C" void lapis_camera_register(IOService *);
#endif
extern "C" void tb520fu_battery_meta_init(void) __asm__("__GLOBAL__sub_I_Tb520fuBattery.cpp");
extern "C" void tb520fu_battery_start(void);
extern "C" void tb710fu_adsp_probe(void);
extern "C" void lapis_adsp_run(void);
extern "C" void tb520fu_pogo_start(void);
extern "C" void tb520fu_wifi_start(void);
extern "C" void tb520fu_bluetooth_probe(void);
extern "C" void tb520fu_iris33_start(void) __attribute__((weak_import));
extern "C" void tb520fu_sensors_start(void) __attribute__((weak_import));
extern "C" void tb520fu_otg_meta_init(void) __asm__("__GLOBAL__sub_I_Tb520fuOtg.cpp") __attribute__((weak_import));
extern "C" void tb520fu_otg_start(void) __attribute__((weak_import));
extern "C" void tb710fu_a750_prepare_firmware(void);
extern "C" void native_tb520fu_gop_display_start(void);
#if defined(XNU_TB520FU_CDC) && XNU_TB520FU_CDC
extern "C" int tb710fu_cdc_owns_display(void);
#endif
extern "C" volatile uint32_t native_aes_kat_status;
extern "C" volatile uint32_t native_aes_registered;
extern "C" volatile uint32_t native_aes_interface_status;

class Tb520fuRamNVRAMController : public IONVRAMController
{
    OSDeclareDefaultStructors(Tb520fuRamNVRAMController);

    uint8_t *fBuf = nullptr;
    size_t fSize = 0;

public:
    bool initWithBuffer(const void *initialData, size_t initialLen, size_t bankSize)
    {
        if (!IONVRAMController::init() || bankSize == 0) {
            return false;
        }
        fBuf = static_cast<uint8_t *>(IOMallocData(bankSize));
        if (!fBuf) {
            return false;
        }
        memset(fBuf, 0, bankSize);
        if (initialData && initialLen) {
            const size_t n = initialLen < bankSize ? initialLen : bankSize;
            memcpy(fBuf, initialData, n);
        }
        (void)tb520fu_identity_seed_chrp(fBuf, bankSize);
        fSize = bankSize;
        return true;
    }

    void free() override
    {
        if (fBuf) {
            IOFreeData(fBuf, fSize);
            fBuf = nullptr;
            fSize = 0;
        }
        IONVRAMController::free();
    }

    IOReturn select(uint32_t bank) override
    {
        return bank == 0 ? kIOReturnSuccess : kIOReturnBadArgument;
    }

    IOReturn eraseBank() override
    {
        if (!fBuf) return kIOReturnNotReady;
        memset(fBuf, 0, fSize);
        return kIOReturnSuccess;
    }

    void sync() override {}

    IOReturn read(IOByteCount offset, UInt8 *buffer, IOByteCount length) override
    {
        if (!fBuf || !buffer || offset > fSize || length > fSize - offset) {
            return kIOReturnBadArgument;
        }
        memcpy(buffer, fBuf + offset, length);
        return kIOReturnSuccess;
    }

    IOReturn write(IOByteCount offset, UInt8 *buffer, IOByteCount length) override
    {
        if (!fBuf || !buffer || offset > fSize || length > fSize - offset) {
            return kIOReturnBadArgument;
        }
        memcpy(fBuf + offset, buffer, length);
        return kIOReturnSuccess;
    }
};

OSDefineMetaClassAndStructors(Tb520fuRamNVRAMController, IONVRAMController);

namespace {
uint32_t gServicesStarted = 0;
const OSMetaClass *gAesParent = nullptr;

void installRamNvram(IOService *resources)
{
    IORegistryEntry *dtRoot = IORegistryEntry::fromPath("/", gIODTPlane);
    IORegistryEntry *dtOptions = IORegistryEntry::fromPath("/options", gIODTPlane);
    OSDictionary *nvramMatch = IOService::serviceMatching("IODTNVRAM");
    IOService *nvramSvc = nvramMatch ? IOService::waitForMatchingService(nvramMatch, 1000000000ULL) : nullptr;
    if (nvramMatch) nvramMatch->release();
    IODTNVRAM *nvram = OSDynamicCast(IODTNVRAM, nvramSvc);

    if (dtRoot && nvram) {
        if (dtOptions && dtOptions != nvram) {
            dtOptions->detachFromParent(dtRoot, gIODTPlane);
        }
        if (!nvram->inPlane(gIODTPlane)) {
            nvram->attachToParent(dtRoot, gIODTPlane);
            nvram->setName("options", gIODTPlane);
        }
    }

    if (nvram && resources) {
        size_t bankSize = 8192;
        const void *proxyBytes = nullptr;
        size_t proxyLen = 0;
        IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
        if (chosen) {
            if (OSData *sz = OSDynamicCast(OSData, chosen->getProperty("nvram-bank-size"))) {
                if (sz->getLength() == sizeof(uint32_t)) {
                    uint32_t v = 0;
                    memcpy(&v, sz->getBytesNoCopy(), sizeof(v));
                    if (v >= 4096 && v <= 1048576) bankSize = v;
                }
            }
            if (OSData *px = OSDynamicCast(OSData, chosen->getProperty("nvram-proxy-data"))) {
                proxyBytes = px->getBytesNoCopy();
                proxyLen = px->getLength();
            }
        }
        Tb520fuRamNVRAMController *ctrl = new Tb520fuRamNVRAMController;
        if (ctrl && ctrl->initWithBuffer(proxyBytes, proxyLen, bankSize)) {
            ctrl->setName("Tb520fuRamNVRAMController");
            if (ctrl->attach(resources) && ctrl->start(resources)) {
                ctrl->registerService();
            }
        }
        if (ctrl) ctrl->release();
        if (chosen) chosen->release();
        tb520fu_identity_seed_nvram_object(nvram);
    }

    if (nvramSvc) nvramSvc->release();
    if (dtOptions) dtOptions->release();
    if (dtRoot) dtRoot->release();
}

int boardHaltRestart(unsigned int type)
{
    if (type != kPEHaltCPU && type != kPERestartCPU) return -1;
    const bool shuttingDown = type == kPEHaltCPU;
    printf("TB520FU Platform: PSCI %s\n", shuttingDown ? "SYSTEM_OFF" : "SYSTEM_RESET");
    register uint64_t x0 __asm__("x0") = shuttingDown ? 0x84000008u : 0x84000009u;
    register uint64_t x1 __asm__("x1") = 0;
    register uint64_t x2 __asm__("x2") = 0;
    register uint64_t x3 __asm__("x3") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
        : : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14",
            "x15", "x16", "x17", "memory");
    return static_cast<int32_t>(x0);
}

void installBoardHaltRestart()
{
    DTEntry node = nullptr;
    const void *method = nullptr;
    unsigned size = 0;
    if (PE_halt_restart || SecureDTLookupEntry(nullptr, "/psci", &node) != kSuccess || !node ||
        SecureDTGetProperty(node, "method", &method, &size) != kSuccess ||
        !method || size != sizeof("smc") || memcmp(method, "smc", sizeof("smc")) != 0) {
        return;
    }
    PE_halt_restart = boardHaltRestart;
}

/* Lift SM8650 4-domain CPU EPSS (0x17d91000..0x17d94000) + L3 (0x17d90000) out of
 * the 480/499 MHz boot floor so all 8 cores (2+3+2+1) boot at full non-turbo OPP.
 * Hardware addresses verified against HA2437CC live.dts & upstream Tb710fuCpuFreq.cpp. */
void liftSm8650EpssBootFloor()
{
    unsigned enabled = 1u;
    if (PE_parse_boot_argn("tb520fu-epss-boost", &enabled, sizeof(enabled)) && enabled == 0u) {
        return;
    }
    static constexpr uint64_t kDomBase[4] = {0x17d91000ULL, 0x17d92000ULL, 0x17d93000ULL, 0x17d94000ULL};
    static constexpr unsigned kDomSlots[4] = {2u, 2u, 1u, 3u};
    uint32_t preMHz[4] = {}, votedMHz[4] = {};
    uint32_t l3MHz = 0u;

    auto rd32 = [](uintptr_t base, uint32_t reg) -> uint32_t {
        return *reinterpret_cast<volatile uint32_t *>(base + reg);
    };
    auto wr32 = [](uintptr_t base, uint32_t reg, uint32_t v) {
        *reinterpret_cast<volatile uint32_t *>(base + reg) = v;
    };
    auto lutKHz = [](uint32_t row) -> uint32_t {
        const uint32_t src = row >> 30;
        const uint32_t lval = row & 0xffu;
        return src ? (19200u * lval) : 300000u;
    };

    for (unsigned d = 0u; d < 4u; ++d) {
        IODeviceMemory *mem = IODeviceMemory::withRange(kDomBase[d], 0x1000u);
        IOMemoryMap *map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (mem) mem->release();
        if (!map) continue;
        const uintptr_t va = static_cast<uintptr_t>(map->getVirtualAddress());
        if (va && (rd32(va, 0x0u) & 1u)) {
            preMHz[d] = ((rd32(va, 0x20u) & 0xffu) * 19200u) / 1000u;
            const uint32_t dcvsCtrl = rd32(va, 0xb0u);
            const bool filterTurbo = (kDomSlots[d] > 1u);
            uint32_t prev = 0u, bestKHz = 0u;
            unsigned bestIdx = 0u;
            for (unsigned i = 0u; i < 40u; ++i) {
                const uint32_t row = rd32(va, 0x100u + i * 4u);
                const uint32_t khz = lutKHz(row);
                if (!khz || (i > 0u && khz == prev)) break;
                prev = khz;
                if (filterTurbo && ((row >> 16) & 7u) == 1u) continue;
                if (khz >= bestKHz) { bestKHz = khz; bestIdx = i; }
            }
            if (preMHz[d] >= 1500u) {
                votedMHz[d] = preMHz[d];
            } else if (bestKHz) {
                wr32(va, 0x320u, bestIdx);
                if (dcvsCtrl & 1u) {
                    for (unsigned c = 1u; c < kDomSlots[d]; ++c) wr32(va, 0x320u + c * 4u, bestIdx);
                }
                __asm__ volatile("dsb sy" ::: "memory");
                votedMHz[d] = bestKHz / 1000u;
            }
        }
        map->release();
    }

    if (IODeviceMemory *mem = IODeviceMemory::withRange(0x17d90000ULL, 0x1000u)) {
        if (IOMemoryMap *map = mem->map(kIOMapAnywhere | kIOMapInhibitCache)) {
            const uintptr_t va = static_cast<uintptr_t>(map->getVirtualAddress());
            if (va && (rd32(va, 0x0u) & 1u)) {
                uint32_t prev = 0u, bestKHz = 0u;
                unsigned bestIdx = 0u;
                for (unsigned i = 0u; i < 40u; ++i) {
                    const uint32_t row = rd32(va, 0x100u + i * 4u);
                    const uint32_t khz = lutKHz(row);
                    if (!khz || (i > 0u && khz == prev)) break;
                    prev = khz;
                    if (khz >= bestKHz) { bestKHz = khz; bestIdx = i; }
                }
                if (bestKHz) {
                    wr32(va, 0x90u, bestIdx);
                    __asm__ volatile("dsb sy" ::: "memory");
                    l3MHz = bestKHz / 1000u;
                }
            }
            map->release();
        }
        mem->release();
    }
    printf("TB520FU Services: EPSS boot boost d0=%u->%u d1=%u->%u d2=%u->%u d3=%u->%u L3=%u MHz\n",
           preMHz[0], votedMHz[0], preMHz[1], votedMHz[1],
           preMHz[2], votedMHz[2], preMHz[3], votedMHz[3], l3MHz);
}
} // namespace

extern "C" const OSMetaClass *native_tb520fu_aes_parent(void)
{
    if (!gAesParent) {
        panic("TB520FU Services: IOAESAccelerator parent not resolved before NativeAES metaclass init");
    }
    return gAesParent;
}

extern "C" void native_tb520fu_services_start(void)
{
    if (__atomic_exchange_n(&gServicesStarted, 1u, __ATOMIC_ACQ_REL)) return;

    installBoardHaltRestart();
    liftSm8650EpssBootFloor();

    OSReturn aesLoad = OSKextLoadKextWithIdentifier("com.apple.iokit.IOCryptoAcceleratorFamily");
    const OSSymbol *aesName = OSSymbol::withCString("IOAESAccelerator");
    const OSMetaClass *aesMeta = aesName ? OSMetaClass::getMetaClassWithName(aesName) : nullptr;
    if (aesName) aesName->release();
    uint32_t aesSize = aesMeta ? aesMeta->getClassSize() : 0u;
    bool aesParentOk = (aesMeta != nullptr && aesSize == 0x120u);
    if (aesParentOk) gAesParent = aesMeta;
    printf("TB520FU Services: IOAESAccelerator load=%x size=0x%x\n", aesLoad, aesSize);

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        printf("TB520FU Services: preModLoad failed\n");
        return;
    }
    tb520fu_aks_meta_init();
    tb520fu_audio_meta_init();
#ifdef LAPIS_CAMERA_INVENTORY
    lapis_camera_meta_init();
#endif
    tb520fu_battery_meta_init();
    if (tb520fu_otg_meta_init) tb520fu_otg_meta_init();
    if (aesParentOk) tb520fu_aes_meta_init();
    OSReturn status = OSMetaClass::postModLoad(handle);
    if (status != kOSReturnSuccess) {
        printf("TB520FU Services: postModLoad failed %x\n", status);
        return;
    }

    OSDictionary *matching = IOService::serviceMatching("IOResources");
    IOService *resources = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    if (matching) matching->release();
    if (!resources) {
        printf("TB520FU Services: IOResources unavailable\n");
        return;
    }

#ifdef LAPIS_CAMERA_INVENTORY
    lapis_camera_register(resources);
#endif
    tb520fu_identity_init();
    tb520fu_aks_ext_init();
    tb520fu_fairplay_diag_register();
    installRamNvram(resources);

    if (IOService *aks = native_keyevents_allocate()) {
        const char *step = !aks->init() ? "init" : !aks->attach(resources) ? "attach" :
                           !aks->start(resources) ? "start" : nullptr;
        if (step == nullptr) {
            aks->setProperty("NativeSandboxGrantProcess",
                             "contextstored,ContextStoreAgen,linkd,securityd,securityd_system,"
                             "trustd,airportd,bluetoothd,wifip2pd,audiomxd,pboard,LockScreen,"
                             "gamecontrollerd,appstored,storeaccountd,storedownloadd,appstoreagent,"
                             "akd,accountsd,appleaccountd,amsaccountsd,amsengagementd,commerce,"
                             "nsurlsessiond,App Store,System Settings,AppleIDSettings,"
                             "FamilySettings,FollowUpSettingsExtension,cloudd,fairplayd,"
                             "fairplaydeviceidentityd,adid,apsd,identityservicesd,applekeystored,"
                             "coreauthd,ctkd,keybagd,cdpd,followupd,itunescloudd,familycircled,"
                             "sharingd,installd,secd,loginwindow,WindowServer");
        }
        printf("TB520FU Services: AppleKeyStore %s\n", step ? step : "started");
    }

    if (aesParentOk) {
        if (IOService *aes = native_aes_allocate()) {
            const char *step = !aes->init() ? "init" : !aes->attach(resources) ? "attach" :
                               !aes->start(resources) ? "start" : nullptr;
            printf("TB520FU Services: SoftwareAES %s kat=%u reg=%u iface=%u\n",
                   step ? step : "started",
                   native_aes_kat_status, native_aes_registered, native_aes_interface_status);
        }
    }

    /* Extract GPU and touch firmware from NGPUADD2 synchronously before kern_exec frees GpuAddon. */
    tb710fu_a750_prepare_firmware();
    tb520fu_touch_start();
    tb520fu_keys_start();
    lapis_cpu_start();
    tb520fu_pogo_start();
    tb520fu_wifi_start(); // Finish TCS1 rail votes before starting ADSP.
    tb520fu_bluetooth_probe();
    // Register ADSP GLINK clients before the DSP sends its one-shot GLINK OPENs.
    uint32_t battery = 0, adsp = 0;
    PE_parse_boot_argn("battery", &battery, sizeof battery);
    PE_parse_boot_argn("adsp", &adsp, sizeof adsp);
    if (adsp >= 2) {
        tb710fu_adsp_probe();
        if (battery) tb520fu_battery_start();
        if (tb520fu_sensors_start) tb520fu_sensors_start();
    }
    tb520fu_audio_start();
    if (adsp >= 2) lapis_adsp_run(); // Also poll when audio is disabled.

    tb520fu_ethernet_probe();
    if (tb520fu_iris33_start) tb520fu_iris33_start();
    if (tb520fu_otg_start) tb520fu_otg_start();
#if defined(XNU_TB520FU_CDC) && XNU_TB520FU_CDC
    if (tb710fu_cdc_owns_display()) {
        printf("TB520FU Services: A750/GopDisplay deferred to USB CDC-ACM worker\n");
    } else {
        native_tb520fu_gop_display_start();
    }
#else
    native_tb520fu_gop_display_start();
#endif

    resources->release();
}
