// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB520FU macOS 27.3 GopFramebuffer surface, IOAV, and vsync hooks.
// Adapted cleanly from UniXNU-tb710fu/package/GopDisplaySupport.cpp for upstream
// UniXNU/GopFramebuffer without board-specific backlight/CDC/A750 bloat.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSet.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/libkern.h>
#include <ptrauth.h>
#include <stdint.h>
#include <string.h>
#include "GopDisplayTraits.h"

namespace {
constexpr unsigned kLegacyHotPlugState = 0x2380;

/* 26C5035r prelinked IOAVFamily & IOMobileFramebufferLegacy fixture addresses. */
constexpr uintptr_t kIoavTimingMetaClassFixture    = 0xfffffe000cc1c3d8ull;
constexpr uintptr_t kIoavColorMetaClassFixture     = 0xfffffe000cc1c3b0ull;
constexpr uintptr_t kIoavTimingVtableFixture       = 0xfffffe00084fd1c0ull;
constexpr uintptr_t kIoavColorVtableFixture        = 0xfffffe00084fcec0ull;
constexpr uintptr_t kIoavColorFactoryFixture       = 0xfffffe000a7e80c0ull;
constexpr uintptr_t kIoavTimingInitWithDataSlot    = 0x170;
constexpr uint16_t  kIoavTimingInitWithDataDiv     = 0xf722;
constexpr uintptr_t kIoavTimingSetColorElementsSlot = 0x1a0;
constexpr uint16_t  kIoavTimingSetColorElementsDiv = 0x828c;
constexpr uint16_t  kMetaClassBaseDiversity        = 0xcda1;

constexpr uintptr_t kLegacySwapNotifyDispatchFixture = 0xfffffe000ac2e678ull;
constexpr uintptr_t kLegacyRefreshPropertiesFixture  = 0xfffffe000ac329d0ull;
constexpr uintptr_t kLegacySwapInfoDispatchFixture   = 0xfffffe000ac2e844ull;
constexpr uintptr_t kLegacyRelbufNotifyFixture       = 0xfffffe000ac2e780ull;
constexpr unsigned  kLegacyNotifyObjectOffset        = 0x2108;
constexpr unsigned  kLegacyRelbufClientsOffset       = 0x2098;

bool gIoavProbed;
bool gIoavReady;
uintptr_t gIoavSlide;

uintptr_t surfaceField(OSObject *surface, unsigned offset, unsigned width)
{
    uintptr_t value = 0;
    if (!surface) return 0;
    memcpy(&value, (const unsigned char *)surface + offset, width);
    return value;
}

const unsigned char *surfacePlaneEntry(OSObject *surface, uint32_t plane)
{
    if (!surface) return nullptr;
    const uint32_t planeCount = (uint32_t)surfaceField(surface, TB520FU_GOP_SURFACE_PLANES,
                                                       TB520FU_GOP_SURFACE_PLANES_WIDTH);
    if (plane >= planeCount) return nullptr;
    const uintptr_t planes = surfaceField(surface, 0x180u, 8u);
    const uint32_t allocCount = (uint32_t)surfaceField(surface, 0x188u, 4u);
    if (!planes || (planes >> 48) != 0xffffull || plane >= allocCount) return nullptr;
    return reinterpret_cast<const unsigned char *>(planes) + (size_t)plane * 56u;
}

const OSMetaClass *findMeta(const char *className)
{
    const OSSymbol *symbol = OSSymbol::withCString(className);
    if (!symbol) return nullptr;
    const OSMetaClass *meta = OSMetaClass::getMetaClassWithName(symbol);
    symbol->release();
    return meta;
}

bool canonicalVa(uintptr_t addr)
{
    return (addr >> 48) == 0xffffull && (addr & 1u) == 0;
}

bool textLooksLive(uintptr_t addr)
{
    if (!canonicalVa(addr) || (addr & 3u) != 0) return false;
    uint32_t word = 0;
    memcpy(&word, (const void *)addr, sizeof(word));
    return word == 0xd503245fu;
}

bool ioavPrepare(void)
{
    if (gIoavProbed) return gIoavReady;
    gIoavProbed = true;
    (void)OSKextLoadKextWithIdentifier("com.apple.iokit.IOAVFamily");
    const OSMetaClass *timing = findMeta("IOAVVideoTimingElement");
    const OSMetaClass *color = findMeta("IOAVVideoColorElement");
    if (!timing || !color) return false;
    uintptr_t ta = (uintptr_t)timing, ca = (uintptr_t)color;
    if (!canonicalVa(ta) || !canonicalVa(ca)) return false;
    uintptr_t ts = ta - kIoavTimingMetaClassFixture;
    uintptr_t cs = ca - kIoavColorMetaClassFixture;
    if (ts != cs || (ts & 0x3fffull) != 0 || ts > 0x100000000000ull) {
        printf("TB520FU GopDisplay: IOAV slide mismatch ts=%llx cs=%llx ta=%p\n",
               (unsigned long long)ts, (unsigned long long)cs, (void *)ta);
        return false;
    }
    gIoavSlide = ts;
    gIoavReady = true;
    printf("TB520FU GopDisplay: IOAV ready slide=%llx\n", (unsigned long long)gIoavSlide);
    return true;
}

uintptr_t ioavObjectVtable(OSObject *object)
{
    uintptr_t raw = 0;
    memcpy(&raw, (const void *)object, sizeof(raw));
    uintptr_t stripped = (uintptr_t)ptrauth_strip((void *)raw, ptrauth_key_cxx_vtable_pointer);
    if (!canonicalVa(stripped) || (stripped & 7u) != 0) return 0;
    uintptr_t vtable = (uintptr_t)ptrauth_auth_data((void *)raw, ptrauth_key_cxx_vtable_pointer,
                                                    ptrauth_blend_discriminator(object, kMetaClassBaseDiversity));
    return vtable == stripped ? vtable : 0;
}

template <typename Fn>
Fn ioavEntry(uintptr_t vtable, uintptr_t offset, uint16_t diversity)
{
    const volatile uint64_t *slot = (const volatile uint64_t *)(vtable + offset);
    uintptr_t signedEntry = (uintptr_t)slot[0];
    uintptr_t target = (uintptr_t)ptrauth_strip((void *)signedEntry, ptrauth_key_function_pointer);
    if (!canonicalVa(target) || (target & 3u) != 0) return nullptr;
    void *entry = ptrauth_auth_and_resign((void *)signedEntry, ptrauth_key_function_pointer,
                                          ptrauth_blend_discriminator((void *)(uintptr_t)slot, diversity),
                                          ptrauth_key_function_pointer, 0);
    if ((uintptr_t)ptrauth_strip(entry, ptrauth_key_function_pointer) != target) return nullptr;
    return (Fn)(uintptr_t)entry;
}

template <typename Fn>
Fn legacyFamilyFunction(uintptr_t fixtureAddress)
{
    if (!ioavPrepare()) return nullptr;
    uintptr_t address = fixtureAddress + gIoavSlide;
    if (!textLooksLive(address)) return nullptr;
    return reinterpret_cast<Fn>(
        ptrauth_sign_unauthenticated(reinterpret_cast<void *>(address),
                                     ptrauth_key_function_pointer, 0));
}
} // namespace

extern "C" {

__attribute__((noreturn)) void native_legacy_backend_guard(unsigned slot, void *object, void *returnAddress)
{
    panic("TB520FU GopDisplay: unowned IOMobileFramebufferLegacy slot %u entered (obj=%p caller=%p)",
          slot, object, returnAddress);
}

IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *surface)
{
    return (IOMemoryDescriptor *)surfaceField(surface, TB520FU_GOP_SURFACE_DESCRIPTOR,
                                              TB520FU_GOP_SURFACE_DESCRIPTOR_WIDTH);
}

uint64_t native_legacy_surface_width(OSObject *surface)
{
    return surfaceField(surface, TB520FU_GOP_SURFACE_WIDTH, TB520FU_GOP_SURFACE_WIDTH_WIDTH);
}

uint64_t native_legacy_surface_height(OSObject *surface)
{
    return surfaceField(surface, TB520FU_GOP_SURFACE_HEIGHT, TB520FU_GOP_SURFACE_HEIGHT_WIDTH);
}

uint64_t native_legacy_surface_stride(OSObject *surface)
{
    uint64_t stride = surfaceField(surface, TB520FU_GOP_SURFACE_STRIDE, TB520FU_GOP_SURFACE_STRIDE_WIDTH);
    if (const unsigned char *p0 = surfacePlaneEntry(surface, 0)) {
        uint64_t planeStride = 0;
        memcpy(&planeStride, p0 + 0x20u, sizeof(planeStride));
        if (planeStride > stride) stride = planeStride;
    }
    return stride;
}

uint64_t native_legacy_surface_allocation(OSObject *surface)
{
    IOMemoryDescriptor *memory = native_legacy_surface_descriptor(surface);
    return memory ? (uint64_t)memory->getLength() : 0;
}

uint32_t native_legacy_surface_format(OSObject *surface)
{
    return (uint32_t)surfaceField(surface, TB520FU_GOP_SURFACE_FORMAT, TB520FU_GOP_SURFACE_FORMAT_WIDTH);
}

uint32_t native_legacy_surface_planes(OSObject *surface)
{
    return (uint32_t)surfaceField(surface, TB520FU_GOP_SURFACE_PLANES, TB520FU_GOP_SURFACE_PLANES_WIDTH);
}

/* 26C5035r IOSurface plane[n] accessors (56-byte entries at surface+0x180). */
uint64_t native_legacy_surface_plane_width(OSObject *surface, uint32_t plane)
{
    const unsigned char *p = surfacePlaneEntry(surface, plane);
    uint64_t v = 0;
    if (p) memcpy(&v, p + 0x00u, sizeof(v));
    return v;
}

uint64_t native_legacy_surface_plane_height(OSObject *surface, uint32_t plane)
{
    const unsigned char *p = surfacePlaneEntry(surface, plane);
    uint64_t v = 0;
    if (p) memcpy(&v, p + 0x08u, sizeof(v));
    return v;
}

uint64_t native_legacy_surface_plane_offset(OSObject *surface, uint32_t plane)
{
    const unsigned char *p = surfacePlaneEntry(surface, plane);
    uint64_t v = 0;
    if (p) memcpy(&v, p + 0x10u, sizeof(v));
    return v;
}

uint64_t native_legacy_surface_plane_stride(OSObject *surface, uint32_t plane)
{
    const unsigned char *p = surfacePlaneEntry(surface, plane);
    uint64_t v = 0;
    if (p) memcpy(&v, p + 0x20u, sizeof(v));
    return v;
}

uint64_t native_legacy_surface_plane_size(OSObject *surface, uint32_t plane)
{
    const unsigned char *p = surfacePlaneEntry(surface, plane);
    uint64_t v = 0;
    if (p) memcpy(&v, p + 0x28u, sizeof(v));
    return v;
}

uint64_t native_legacy_surface_plane_element(OSObject *surface, uint32_t plane)
{
    const unsigned char *p = surfacePlaneEntry(surface, plane);
    uint16_t v = 0;
    if (p) memcpy(&v, p + 0x30u, sizeof(v));
    return v;
}

OSObject *native_legacy_surface_copy_value(OSObject *, const char *, uint32_t *)
{
    return nullptr;
}

bool native_legacy_gop_mapping_observed(IOService *display, IOMemoryMap *mapping,
                                        uint32_t width, uint32_t height)
{
    return display && mapping && width && height &&
           mapping->getVirtualAddress() != 0 && mapping->getLength() != 0;
}

void native_legacy_registration_observed(IOService *display)
{
    if (display) printf("TB520FU GopDisplay: registered %s\n", display->getName());
}

static volatile uint64_t gClientEntries;
static volatile uint64_t gSwapsAccepted;
static volatile uint64_t gSwapsRejected;
static volatile uint32_t gLastRejectReason;
static volatile uint64_t gRejectedSurfaces;
static volatile uint64_t gFrames;
static volatile uint64_t gTransfersOk;
static volatile uint64_t gTransfersErr;
static volatile uint64_t gRetirements;
static volatile uint64_t gVsyncSends;
static volatile uint64_t gSwapSubmits;
static volatile IOReturn gLastSwapSubmitStatus;
static volatile uint32_t gLastSwapReqState;
static volatile uint32_t gLastSwapPwrState;
static bool gSwapSubmitLogged;
static volatile uint64_t gVsyncObs[6];
static volatile unsigned gVsyncObsHz;
static volatile uint32_t gModeMask;
static bool gModeLogged[8];
static bool gClientLogged;
static bool gAcceptLogged;
static bool gRejectLogged;
static bool gSurfaceLogged;
static bool gTransferLogged;
static bool gRetireLogged;

extern volatile uint32_t native_legacy_swapstat[16];
extern volatile uint32_t native_legacy_formats[10];
extern volatile uint32_t native_legacy_direct[14];

void native_legacy_swap_stage(unsigned) {}
void native_legacy_client_enter(task_t task, uint32_t type)
{
    gClientEntries = gClientEntries + 1;
    if (!gClientLogged) {
        gClientLogged = true;
        printf("TB520FU GopDisplay: first user client type=%u task=%p\n",
               (unsigned)type, (void *)task);
    }
}
void native_legacy_client_observed(IOReturn status, IOUserClient *client)
{
    static bool logged = false;
    if (!logged) {
        logged = true;
        printf("TB520FU GopDisplay: user client status=%x client=%p\n",
               (unsigned)status, (void *)client);
    }
}
void native_legacy_swap_submit_observed(IOReturn status, uint32_t reqState, uint32_t pwrState)
{
    gSwapSubmits = gSwapSubmits + 1;
    gLastSwapSubmitStatus = status;
    gLastSwapReqState = reqState;
    gLastSwapPwrState = pwrState;
    if (!gSwapSubmitLogged) {
        gSwapSubmitLogged = true;
        printf("TB520FU GopDisplay: first swap_submit status=%x req=%u pwr=%u\n",
               (unsigned)status, (unsigned)reqState, (unsigned)pwrState);
    }
}
void native_legacy_state_observed(uint32_t skipReq, uint32_t req, uint32_t skipPwr, uint32_t pwr, int rc)
{
    static unsigned count = 0;
    if (count < 12) {
        ++count;
        printf("TB520FU GopDisplay: state[%u] skipR=%u req=%u skipP=%u pwr=%u rc=%d\n",
               count, (unsigned)skipReq, (unsigned)req, (unsigned)skipPwr, (unsigned)pwr, rc);
    }
}
void native_legacy_mode_observed(unsigned which, uint32_t a, uint32_t b, IOReturn status)
{
    if (which < 8) {
        gModeMask |= (1u << which);
        if (!gModeLogged[which]) {
            gModeLogged[which] = true;
            printf("TB520FU GopDisplay: mode[%u] args=%x/%x status=%x\n",
                   which, (unsigned)a, (unsigned)b, (unsigned)status);
        }
    }
}
void native_legacy_pm_observed(unsigned event, IOReturn status, unsigned long ordinal)
{
    static unsigned count = 0;
    if (count < 16) {
        ++count;
        printf("TB520FU GopDisplay: pm[%u] ev=%u st=%x ord=%lu\n",
               count, event, (unsigned)status, ordinal);
    }
}
void native_legacy_frame_observed(unsigned, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)
{
    gFrames = gFrames + 1;
}
void native_legacy_frame_colors_observed(const uint32_t *, const uint64_t *, uint64_t) {}
void native_legacy_swap_validation_observed(bool accepted, unsigned reason,
                                            const void *request, const void *surface)
{
    if (accepted) {
        gSwapsAccepted = gSwapsAccepted + 1;
        if (!gAcceptLogged) {
            gAcceptLogged = true;
            OSObject *obj = (OSObject *)const_cast<void *>(surface);
            printf("TB520FU GopDisplay: first swap accepted reason=%u %llux%llu fmt=%08x stride=%llu\n",
                   reason,
                   (unsigned long long)native_legacy_surface_width(obj),
                   (unsigned long long)native_legacy_surface_height(obj),
                   (unsigned)native_legacy_surface_format(obj),
                   (unsigned long long)native_legacy_surface_stride(obj));
        }
    } else {
        gSwapsRejected = gSwapsRejected + 1;
        gLastRejectReason = reason;
        if (!gRejectLogged) {
            gRejectLogged = true;
            OSObject *obj = (OSObject *)const_cast<void *>(surface);
            printf("TB520FU GopDisplay: first swap rejected reason=%u req=%p surf=%p %llux%llu fmt=%08x\n",
                   reason, request, surface,
                   (unsigned long long)native_legacy_surface_width(obj),
                   (unsigned long long)native_legacy_surface_height(obj),
                   (unsigned)native_legacy_surface_format(obj));
        }
    }
}
void native_legacy_surface_rejected(uint64_t w, uint64_t h, uint32_t fmt, uint32_t planes,
                                    uint64_t stride, uint64_t alloc, uint64_t len)
{
    gRejectedSurfaces = gRejectedSurfaces + 1;
    if (!gSurfaceLogged) {
        gSurfaceLogged = true;
        printf("TB520FU GopDisplay: first surface rejected %llux%llu fmt=%08x p=%u stride=%llu alloc=%llu len=%llu\n",
               (unsigned long long)w, (unsigned long long)h, (unsigned)fmt, (unsigned)planes,
               (unsigned long long)stride, (unsigned long long)alloc, (unsigned long long)len);
    }
}
bool native_legacy_prepare_scanout(void) { return true; }
void native_legacy_transfer_observed(IOReturn status, const void *, uint64_t bytes)
{
    if (status == kIOReturnSuccess) {
        gTransfersOk = gTransfersOk + 1;
        if (!gTransferLogged) {
            gTransferLogged = true;
            printf("TB520FU GopDisplay: first transfer ok bytes=%llu\n", (unsigned long long)bytes);
        }
    } else {
        gTransfersErr = gTransfersErr + 1;
    }
}
void native_legacy_copy_timing_observed(uint64_t, uint64_t) {}
void native_legacy_retirement_observed(IOService *)
{
    gRetirements = gRetirements + 1;
    if (!gRetireLogged) {
        gRetireLogged = true;
        printf("TB520FU GopDisplay: first retirement\n");
    }
}
bool native_legacy_gpu_offer(void *, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t, uint32_t) { return false; }
void native_legacy_gpu_fallback_observed(int) {}
void native_legacy_vsync_observed(unsigned event, unsigned hz)
{
    gVsyncObsHz = hz;
    if (event < 6) gVsyncObs[event] = gVsyncObs[event] + 1;
}

void lapis_dpu_report(void);
void tb520fu_gop_display_report(void)
{
    lapis_dpu_report();
    printf("TB520FU GopDisplay: disp clients=%llu sub=%llu(st=%x r=%u p=%u) acc=%llu rej=%llu(r=%u) surf_rej=%llu "
           "frames=%llu xfer=%llu/%llu retire=%llu vsync=%llu ioav=%u modes=%02x "
           "vobs=%u:%llu/%llu/%llu/%llu/%llu\n",
           (unsigned long long)gClientEntries, (unsigned long long)gSwapSubmits,
           (unsigned)gLastSwapSubmitStatus, (unsigned)gLastSwapReqState, (unsigned)gLastSwapPwrState,
           (unsigned long long)gSwapsAccepted,
           (unsigned long long)gSwapsRejected, (unsigned)gLastRejectReason,
           (unsigned long long)gRejectedSurfaces, (unsigned long long)gFrames,
           (unsigned long long)gTransfersOk, (unsigned long long)gTransfersErr,
           (unsigned long long)gRetirements, (unsigned long long)gVsyncSends,
           gIoavReady ? 1u : 0u, (unsigned)gModeMask, (unsigned)gVsyncObsHz,
           (unsigned long long)gVsyncObs[0], (unsigned long long)gVsyncObs[1],
           (unsigned long long)gVsyncObs[2], (unsigned long long)gVsyncObs[3],
           (unsigned long long)gVsyncObs[4]);
    printf("TB520FU GopDisplay: swap val=%u kick=%u inflight=%u fence=%u copy=%u blank=%u retire=%u "
           "fmt(bgra=%u abgr=%u half=%u ref=%u last=%08x cpu8=%u cpu16=%u) gpuwait=%u\n",
           native_legacy_swapstat[0], native_legacy_swapstat[1], native_legacy_swapstat[2],
           native_legacy_swapstat[6], native_legacy_swapstat[7], native_legacy_swapstat[8],
           native_legacy_swapstat[11],
           native_legacy_formats[0], native_legacy_formats[1], native_legacy_formats[2],
           native_legacy_formats[3], native_legacy_formats[4],
           native_legacy_formats[8], native_legacy_formats[9],
           native_legacy_direct[9]);
}

void native_legacy_vsync_notify(void *display, uint64_t timestamp, uint64_t continuousTime, uint64_t interval)
{
    gVsyncSends = gVsyncSends + 1;
    typedef void (*Fn)(void *, uint64_t, uint64_t, uint64_t);
    if (Fn send = display ? legacyFamilyFunction<Fn>(kLegacySwapNotifyDispatchFixture) : nullptr) {
        send(display, timestamp, continuousTime, interval);
    }
}

bool native_legacy_set_refresh_properties(void *display)
{
    typedef bool (*Fn)(void *);
    Fn publish = display ? legacyFamilyFunction<Fn>(kLegacyRefreshPropertiesFixture) : nullptr;
    return publish ? publish(display) : false;
}

void native_legacy_swap_info_dispatch(void *display, void *blob)
{
    typedef void (*Fn)(void *, void *);
    Fn dispatch = (display && blob) ? legacyFamilyFunction<Fn>(kLegacySwapInfoDispatchFixture) : nullptr;
    if (!dispatch) return;
    uintptr_t notification = 0;
    memcpy(&notification, (const unsigned char *)display + kLegacyNotifyObjectOffset, sizeof(notification));
    if (notification) dispatch(display, blob);
}

IOReturn native_legacy_relbufinfo_notify_dispatch(void *display, uint32_t swapID, uint64_t time1, uint64_t time2)
{
    typedef IOReturn (*RelbufFn)(void *, uint32_t, uint64_t, uint64_t);
    RelbufFn relbuf = (display && swapID) ? legacyFamilyFunction<RelbufFn>(kLegacyRelbufNotifyFixture) : nullptr;
    if (!relbuf) return kIOReturnNotReady;
    uintptr_t relbufClients = 0;
    memcpy(&relbufClients, (const unsigned char *)display + kLegacyRelbufClientsOffset, sizeof(relbufClients));
    if (!relbufClients) return kIOReturnNotReady;
    return relbuf(display, swapID, time1, time2);
}

void native_legacy_hotplug_notify(void *display, uint64_t state)
{
    if (display) {
        uint32_t value = (uint32_t)state;
        memcpy((unsigned char *)display + kLegacyHotPlugState, &value, sizeof(value));
    }
}

OSObject *native_legacy_ioav_timing(const void *data, uint32_t standardType, uint32_t timingStandard)
{
    if (!data || !ioavPrepare()) return nullptr;
    OSObject *timing = OSMetaClass::allocClassWithName("IOAVVideoTimingElement");
    if (!timing) return nullptr;
    uintptr_t vtable = ioavObjectVtable(timing);
    if (vtable != kIoavTimingVtableFixture + 16 + gIoavSlide) {
        timing->release();
        return nullptr;
    }
    typedef bool (*Fn)(void *, const void *, uint32_t, uint32_t);
    Fn initWithData = ioavEntry<Fn>(vtable, kIoavTimingInitWithDataSlot, kIoavTimingInitWithDataDiv);
    if (!initWithData || !initWithData(timing, data, standardType, timingStandard)) {
        timing->release();
        return nullptr;
    }
    return timing;
}

void native_legacy_ioav_timing_colors(OSObject *timing, OSArray *colors)
{
    if (!timing || !colors) return;
    uintptr_t vtable = ioavObjectVtable(timing);
    typedef void (*Fn)(void *, OSArray *);
    if (Fn setColors = vtable ? ioavEntry<Fn>(vtable, kIoavTimingSetColorElementsSlot, kIoavTimingSetColorElementsDiv) : nullptr) {
        setColors(timing, colors);
    }
}

OSObject *native_legacy_ioav_color(uint32_t standardType, uint32_t depth, uint32_t encoding,
                                   uint32_t range, uint32_t eotf, uint32_t colorimetry, bool wide,
                                   const OSDictionary *primaries, const OSDictionary *gamma,
                                   const OSDictionary *matrix, const OSSet *capabilities)
{
    if (!ioavPrepare()) return nullptr;
    uintptr_t address = kIoavColorFactoryFixture + gIoavSlide;
    if (!textLooksLive(address)) return nullptr;
    typedef OSObject *(*Fn)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, bool,
                            const OSDictionary *, const OSDictionary *, const OSDictionary *, const OSSet *);
    Fn withCapabilities = reinterpret_cast<Fn>(
        ptrauth_sign_unauthenticated(reinterpret_cast<void *>(address), ptrauth_key_function_pointer, 0));
    OSObject *color = withCapabilities(standardType, depth, encoding, range, eotf, colorimetry, wide,
                                       primaries, gamma, matrix, capabilities);
    if (!color || ioavObjectVtable(color) != kIoavColorVtableFixture + 16 + gIoavSlide) {
        if (color) color->release();
        return nullptr;
    }
    return color;
}

/* Strong static-kernel defaults for optional weak_import hooks in NativeLegacyDisplay.cpp
 * and Adreno740 so arm64e ld64 emits zero DYLD_CHAINED_IMPORTs.
 * All native_adreno_* display/fence hooks are now provided by libTb520fuA750.a. */
void sheng_gpu_note_display_wait(void) {}
bool native_dpu_ubwc_ready(void) { return false; }
void native_dpu_set_scanout_slot(unsigned, uint64_t) {}
bool native_dpu_retain_ubwc_companion(uint64_t, IOMemoryDescriptor **, uint64_t *, uint32_t *, uint32_t *, uint32_t *) { return false; }
bool native_dpu_query_ubwc_surface(uint64_t, uint32_t *, uint32_t *, uint32_t *, uint32_t *) { return false; }
bool native_dpu_ubwc_companion_matches(uint64_t, const IOMemoryDescriptor *, bool) { return false; }
IOReturn qcom_dsi_backlight_set_level(int32_t) { return kIOReturnUnsupported; }
IOReturn sheng_backlight_set_level(int32_t) { return kIOReturnUnsupported; }
IOReturn qcom_dsi_backlight_set_nits(int32_t) { return kIOReturnUnsupported; }
void sheng_display_standby_notify(bool) {}
#if TB520FU_GOP_STANDBY_STATUS
// Lapis has no separate display clock-gating provider. Refuse MMIO during
// system sleep and let the upstream work loop retry after wake.
extern volatile uint32_t sheng_system_sleeping;
bool sheng_display_standby_mmio_ready(void)
{
    return __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) == 0;
}
bool sheng_display_standby_wait_awake(void) { return sheng_display_standby_mmio_ready(); }
// The board uses direct scanout, without NativeGOPPresenter offers.
bool native_gop_gpu_withdraw(IOService *, void *) { return false; }
#else
void sheng_display_standby_wait_awake(void) {}
#endif
}
