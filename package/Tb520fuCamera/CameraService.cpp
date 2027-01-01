// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include "BoardServices.h"
#ifdef LAPIS_CAMERA_UVC
extern "C" void tb520fu_cam_uvc_boot(void);
#endif

// Inventory only. Do not publish a video interface or touch camera hardware
// until the owner can prove exclusive leases and the PHY fault semantics.
class Tb520fuCameraService final : public IOService {
    OSDeclareDefaultStructors(Tb520fuCameraService)
public:
    bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(Tb520fuCameraService, IOService)

bool Tb520fuCameraService::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    auto policy=lapis_camera::BoardPolicy::platform();
    setName("TB520FUCamera");
    if (!setProperty("CaptureEnabled",kOSBooleanFalse) ||
        !setProperty("ProbeBlockers",policy.blockers(false),32) ||
        !setProperty("PolicyBlockers",policy.blockers(),32) ||
        !setProperty("CameraSlots",3,32) ||
        !setProperty("CameraState","offline")) {
        IOService::stop(provider);
        return false;
    }
    registerService();
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    extern void lapisProbeReady();
    lapisProbeReady();
#endif
#ifdef LAPIS_CAMERA_UVC
    tb520fu_cam_uvc_boot();
#endif
    return true;
}

extern "C" void lapis_camera_register(IOService *provider)
{
    if (!provider) return;
    auto *service=OSTypeAlloc(Tb520fuCameraService);
    if (!service) return;
    bool attached=service->init() && service->attach(provider);
    if (!attached || !service->start(provider)) {
        if (attached) service->detach(provider);
        printf("TB520FU camera: inventory registration failed\n");
    }
    service->release();
}
