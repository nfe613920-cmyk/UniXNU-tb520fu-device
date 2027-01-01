// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace lapis_camera {
// CRM owns PLL5, RCG and branch programming. Reserve also pins the
// shared TOP, CPAS and IFE2 GDSC. A failed start still requires stop.
// The grant must remain valid for cleanup, even after a clock fault.
struct Ife2Authority {
    virtual unsigned reserveIfe2() = 0;
    virtual bool startIfe2(unsigned lease,unsigned ifeHz,unsigned csidHz) = 0;
    virtual bool clocksLive(unsigned lease) const = 0;
    virtual bool stopIfe2(unsigned lease) = 0;
    virtual void releaseIfe2(unsigned lease) = 0;
protected:
    ~Ife2Authority() = default;
};

// Pin every voter across sampling, RPMh transactions and discharge.
// An APSS enable read cannot establish physical state.
enum class RailState { unknown, discharged, regulated, transitioning, fault };
struct RailSample {
    unsigned generation, sequence, ppid, consumers;
    bool allVotersPinned, foreignVote;
    RailState output;
    // Independent physical interval including measurement uncertainty, in uV.
    // Discharge still requires a qualified off indication from the provider.
    unsigned lowUv, highUv;
};
struct RailAuthority {
    virtual unsigned acquire(unsigned ppid, unsigned consumers) = 0;
    virtual bool sample(unsigned lease, bool waitForOn, RailSample &out) = 0;
    // Nonblocking check under TCS2. Must cover the whole transaction,
    // including rollback after a failed physical observation.
    virtual bool ownsVote(unsigned lease,unsigned address) const = 0;
    virtual void release(unsigned lease) = 0;
    bool physical(unsigned lease, bool enabled, unsigned &previous) {
        RailSample s{};
        if (!lease || !sample(lease,enabled,s) || s.generation!=lease ||
            s.sequence<=previous || s.ppid!=0x8c2 || s.consumers!=0x3f ||
            !s.allVotersPinned || s.foreignVote) return false;
        previous=s.sequence;
        if (s.lowUv>s.highUv) return false;
        if (!enabled) return s.output==RailState::discharged && s.highUv<880000;
        return s.output==RailState::regulated && s.lowUv>=880000 && s.highUv<=912000;
    }
protected:
    ~RailAuthority() = default;
};
}
