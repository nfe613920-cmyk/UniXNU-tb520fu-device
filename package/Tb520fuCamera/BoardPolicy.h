// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace lapis_camera {
// A build-pinned hardware description is not proof of current ownership.
// No boot arguments, registry properties or client-provided masks are trusted.
class BoardPolicy final {
    friend class BoardServices;
    unsigned mm0=0, missing=all;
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
    bool ready() const {
        if (missing || (mm0&0xd0000000u)!=0x40000000u ||
            ((mm0&0xfffffff) && !(mm0&0x20000000))) return false;
        unsigned known=0;
        for (unsigned mask:phyError) known|=mask;
        return known!=0;
    }
#if defined(LAPIS_CAMERA_TEST) && !defined(KERNEL) && !defined(__APPLE__)
    static BoardPolicy model(unsigned blocked=0, unsigned mask=2, unsigned vote=0x40000000) {
        BoardPolicy p;
        p.missing=blocked;
        p.mm0=vote;
        p.phyError[0]=mask;
        return p;
    }
#endif
};
}
