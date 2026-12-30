// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace lapis_camera {
// A build-pinned hardware description is not proof of current ownership.
// No boot arguments, registry properties or client-provided masks are trusted.
class BoardPolicy final {
    friend class BoardServices;
    // Display and receiver are acquired at run time. No safe baseline
    // for LDOI2/MM0 or bank ACL can be inferred from an idle controller.
    unsigned mm0=0, bank=~0u, missing=rails|bandwidth|phyDecode|bankAccess;
    unsigned phyError[11]{};
    BoardPolicy() = default;
public:
    enum : unsigned { rails=1, bandwidth=2, receiver=4, display=8,
                      phyDecode=16, bankAccess=32, all=63 };
    static BoardPolicy platform() { return BoardPolicy(); }
    unsigned blockers() const { return missing; }
    // CamX RAW10 mode words 22..25; camera.qcom.so scales by 200000000,
    // cam_csiphy_config_dev divides by the same factor. No combo mode.
    static constexpr uint8_t settle(unsigned i) { return i<2 ? 26 : i==2 ? 20 : 0; }
    static constexpr uint8_t lanes(unsigned i) { return i<2 ? 0xd5 : i==2 ? 0x81 : 0; }
    bool ready(bool capture=true) const {
        // A CCI identity read never arms a PHY or touches a context bank.
        if ((missing & (capture ? all : (rails|bandwidth|display|receiver))) || (mm0&0xd0000000u)!=0x40000000u ||
            ((mm0&0xfffffff) && !(mm0&0x20000000))) return false;
        unsigned known=0;
        for (unsigned mask:phyError) known|=mask;
        return !capture || (known!=0 && bank>=5 && bank<96);
    }
#if defined(LAPIS_CAMERA_TEST) && !defined(KERNEL) && !defined(__APPLE__)
    static BoardPolicy model(unsigned blocked=0, unsigned mask=2, unsigned vote=0x40000000, unsigned grantedBank=71) {
        BoardPolicy p;
        p.missing=blocked;
        p.mm0=vote;
        p.bank=grantedBank;
        p.phyError[0]=mask;
        return p;
    }
#endif
};
}
