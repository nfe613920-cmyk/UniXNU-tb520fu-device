// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Hardware.h"
#include "CaptureLease.h"

namespace lapis_camera {
// Issued by the trusted board service only. Pin all other voters' aggregate
// through release. Bank and level IRQ must be dedicated for the boot lifetime.
struct Grant {
    unsigned other[4]; // ARC indices (MXC, MMCX, MX), MM1. MM0 comes from RPMh.
    unsigned bank;
    uint8_t settle, lanes;
    bool exclusive, ldoi2Idle, ldoi3Ready, irqsQuiesced, dedicatedBank;
    bool probeOnly=false;
    unsigned mmAddress=0, ldoAddress=0, layout=0;
    RailAuthority *authority=nullptr;
    unsigned railLease=0, sampleSequence=0;
    unsigned slot0=~0u, slot1=~0u;
    Ife2Authority *crm=nullptr;
    unsigned fabricLease=0;
};

// Synchronous service callbacks, never called in interrupt context. Visible
// means presented on the active display and protected until dismiss, not queued.
// No user-supplied pointers, boot-arg grants or default-success fallbacks.
struct Services {
    void *cookie;
    bool (*reserve)(void *, unsigned slot, Grant &);
    void (*release)(void *);
    bool (*present)(void *, unsigned token, const uint32_t *argb, unsigned side);
    bool (*visible)(void *, unsigned token);
    void (*dismiss)(void *, unsigned token);
    bool (*receiverFault)(void *, unsigned slot);
};

class ServiceOwner final : public Owner {
    Machine &bus;
    const Services services;
    Grant grant{};
    unsigned token=0, slot=0, baseline=0;
    bool probe=false;
    bool armed=false, installed=false, failed=false, stopping=false, drained=false;
    uint32_t dot[16*16]{};
public:
    ServiceOwner(Machine &m, const Services &s) : bus(m), services(s) {}
    ServiceOwner(const ServiceOwner &)=delete;
    ServiceOwner &operator=(const ServiceOwner &)=delete;
    void setProbe(bool value) { if (!token) probe=value; }
    bool enter(const Profile &, uint8_t &, uint8_t &) final;
    bool resources(unsigned mm, unsigned ldo) final {
        return token && mm==grant.mmAddress && ldo==grant.ldoAddress;
    }
    Ife2Authority *ife2() const final { return token && !probe ? grant.crm : nullptr; }
    unsigned ife2Lease() const final { return token && !probe ? grant.fabricLease : 0; }
    unsigned grantedBank() const final { return token && !probe ? grant.bank : ~0u; }
    bool ownsRailVote(unsigned address) const final {
        return token && !probe && grant.authority && grant.railLease &&
               address==grant.ldoAddress && grant.authority->ownsVote(grant.railLease,address);
    }
    bool physicalRail(bool on) final {
        return token && !probe && grant.authority && grant.railLease &&
               grant.authority->physical(grant.railLease,on,grant.sampleSequence);
    }
    bool routes(unsigned first,unsigned second) const final {
        return token && !probe && first<128 && second<128 && first!=second &&
               first==grant.slot0 && second==grant.slot1;
    }
    bool geometry(unsigned id1) final {
        return token && !probe && id1 && id1==grant.layout;
    }
    bool aggregate(unsigned mm0, const uint32_t minimum[5], uint32_t active[5], uint32_t idle[5]) final;
    bool bankIrq(unsigned bank, bool install) final;
    bool fenceWriters() final;
    bool indicated() final;
    void receiverArmed() final { armed=true; }
    bool receiverError() final;
    void leave() final;
};
}
