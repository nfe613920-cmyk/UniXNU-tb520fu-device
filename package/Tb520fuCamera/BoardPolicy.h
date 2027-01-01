// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include "CaptureLease.h"
#include "LapisSmmu.h"

namespace lapis_camera {
// A build-pinned hardware description is not proof of current ownership.
// No boot arguments, registry properties or client-provided masks are trusted.
class BoardPolicy final {
    friend class BoardServices;
    BoardPolicy() = default;
#if defined(LAPIS_CAMERA_TEST) && !defined(KERNEL) && !defined(__APPLE__)
public:
#endif
    // MM0 is sampled inside the TCS2 critical section, never supplied
    // by policy. The remaining capture credentials require a trusted owner.
    struct {
        unsigned address;
        RailAuthority *authority;
    } ldo{};
    struct {
        unsigned id1, context, sid0, sid1;
        bool apssContextRW, ttbr0RW64, ttbr1RW64;
        // A stage-1 context grant alone does not cover global routing.
        bool globalRead, bankConfigRW, routeRW;
        unsigned slot0, slot1;
    } acl{};
    bool full=true;
    Ife2Authority *crm=nullptr;
    unsigned bank=~0u, unavailable=0;
    unsigned phyError[11]{}, phyBenign[11]{};
    bool phyVerified=false;
    bool bankAllowed() const {
        return acl.id1==LapisSmmu::id1 && LapisSmmu::candidate(bank) &&
               acl.context==0x15000000+LapisSmmu::offset(bank) &&
               acl.sid0==0x800 && acl.sid1==0x820 && acl.apssContextRW &&
               acl.ttbr0RW64 && acl.ttbr1RW64 && acl.globalRead && acl.bankConfigRW &&
               acl.routeRW && acl.slot0<LapisSmmu::slots && acl.slot1<LapisSmmu::slots && acl.slot0!=acl.slot1;
    }
    bool decoderReady() const {
        unsigned known=0;
        for (unsigned i=0;i<11;++i) {
            if ((phyError[i]&phyBenign[i]) || ((phyError[i]|phyBenign[i])&~phyEnable(i))) return false;
            known |= phyError[i];
        }
        return phyVerified && known;
    }
public:
    enum : unsigned { rails=1, bandwidth=2, receiver=4, display=8,
                      phyDecode=16, bankAccess=32, all=63 };
    static BoardPolicy platform() { return BoardPolicy(); }
    unsigned blockers(bool capture=true) const {
        unsigned missing=unavailable;
        if (!capture) return missing&(bandwidth|receiver|display);
        if ((ldo.address>>16)!=4 || !ldo.authority) missing|=rails;
        if (full && !crm) missing|=receiver;
        if (!bankAllowed()) missing|=bankAccess;
        if (!decoderReady()) missing|=phyDecode;
        return missing;
    }
    // CamX RAW10 mode words 22..25; camera.qcom.so scales by 200000000,
    // cam_csiphy_config_dev divides by the same factor. No combo mode.
    // IRQ enables, not error masks. No production decoder without evidence.
    static constexpr unsigned phyEnable(unsigned i) {
        return i==2 ? 0xfb : i==4 ? 0x7f : i==7 ? 0xef : i<11 ? 0xff : 0;
    }
    static constexpr uint8_t settle(unsigned i) { return i<2 ? 26 : i==2 ? 20 : 0; }
    static constexpr uint8_t lanes(unsigned i) { return i<2 ? 0xd5 : i==2 ? 0x81 : 0; }
    bool ready(bool capture=true) const {
        return !blockers(capture);
    }
#ifdef LAPIS_CAMERA_DIAGNOSTIC
    // Isolated development diagnostic policy only (IFE-Lite0, live-discovered
    // Apps SMMU bank + SMR slots, diagnostic LDOI2 lease). Never compiled into
    // release builds; BoardPolicy::platform() stays locked.
    static BoardPolicy diagnostic(RailAuthority &authority, unsigned ldoAddr,
                                  unsigned grantedBank, unsigned s0, unsigned s1) {
        BoardPolicy p;
        p.full=false;
        p.ldo={ldoAddr,&authority};
        p.acl={LapisSmmu::id1,0x15000000+LapisSmmu::offset(grantedBank),
               0x800,0x820,true,true,true,true,true,true,s0,s1};
        p.bank=grantedBank;
        p.phyVerified=true;
        p.phyError[10]=0x80u;
        for (unsigned i=0;i<11;++i)
            p.phyBenign[i]=phyEnable(i) & ~p.phyError[i];
        return p;
    }
#endif
#if defined(LAPIS_CAMERA_TEST) && !defined(KERNEL) && !defined(__APPLE__)
    static BoardPolicy model(RailAuthority &authority, unsigned blocked=0, unsigned mask=2, unsigned grantedBank=62) {
        BoardPolicy p;
        p.full=false;
        p.unavailable=blocked;
        p.ldo={0x400a0,&authority};
        p.acl={LapisSmmu::id1,0x15000000+LapisSmmu::offset(grantedBank),0x800,0x820,true,true,true,true,true,true,16,17};
        p.phyVerified=true;
        p.bank=grantedBank;
        p.phyError[0]=mask;
        return p;
    }
#endif
};
}
