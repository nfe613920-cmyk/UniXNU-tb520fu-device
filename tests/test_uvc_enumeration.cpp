// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/Tb520fuCamera/UvcEnumeration.h"
#include <cassert>
#include <cstdio>

struct Bus {
    unsigned ms = 0, last = ~0u, mask = 7, failed = 0, suspended = 0;
    unsigned holds = 0, releases = 0, live = 0, drop[3]{}, delay[3]{}, calls[3]{};
    unsigned wake[3]{}, due[3]{}, readyAt[3]{};
    bool present(unsigned i) const { return mask & (1u << i); }
    bool hold(unsigned i) {
        assert(present(i));
        if (failed & (1u << i)) return false;
        holds |= 1u << i;
        return true;
    }
    bool awake(unsigned i) const {
        return !(suspended & (1u << i)) && ms >= wake[i];
    }
    bool creating(unsigned i) const { return due[i] && ms >= due[i] && ms < readyAt[i]; }
    bool attached(unsigned i) const { return readyAt[i] && ms >= readyAt[i]; }
    void reset(unsigned i) {
        assert(present(i) && awake(i) && ms >= wake[i] + 10);
        assert(ms != last && !attached(i) && !creating(i));
        last = ms;
        if (++calls[i] > drop[i]) {
            due[i] = ms + 5;
            readyAt[i] = due[i] + delay[i];
        }
    }
    void activate(unsigned i) {
        assert(present(i) && !releases);
        if (attached(i)) live |= 1u << i;
    }
    void release(unsigned i) {
        assert((holds & (1u << i)) && !(releases & (1u << i)));
        releases |= 1u << i;
    }
    void sleep(unsigned n) { ms += n; }
    void run() {
        lapis_uvc::enumerate(*this, 3);
        assert(ms <= 2080 && releases == holds);
        for (unsigned n : calls) assert(n <= 4);
    }
};

int main() {
    unsigned cases = 0;
    for (unsigned mask=0; mask<8; ++mask)
        for (unsigned lost=0; lost<64; ++lost)
            for (unsigned slow=0; slow<3; ++slow) {
                Bus b;
                b.mask=mask;
                b.wake[slow]=300;
                b.delay[slow]=400;
                for (unsigned i=0; i<3; ++i) b.drop[i]=(lost>>(2*i))&3;
                b.run();
                assert(b.live==mask);
                for (unsigned i=0; i<3; ++i) assert(b.calls[i]==(b.present(i)?b.drop[i]+1:0));
                ++cases;
            }
    Bus idle;
    idle.suspended=1; idle.failed=1; idle.run();
    assert(idle.live==6 && idle.calls[0]==0 && idle.releases==6);
    Bus missing;
    missing.drop[0]=5; missing.run();
    assert(missing.live==6 && missing.calls[0]==4);
    Bus preexisting;
    preexisting.readyAt[0]=1; preexisting.run();
    assert(preexisting.live==7 && !preexisting.calls[0]);
    std::printf("PASS %u UVC schedules plus suspend, timeout and pre-attached child\n", cases);
}
