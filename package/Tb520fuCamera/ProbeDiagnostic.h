// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stddef.h>
#include "BoardPolicy.h"
#include "Sensor.h"

namespace lapis_camera {
// Called under the diagnostic entry lock. A successful check is only a
// prerequisite. probe() takes an entirely new lease and revalidates it.
template<class Camera> struct ProbeDiagnostic {
    Camera camera;
    unsigned checked=0, attempted=0, slot=0, votes=0;
    Result result=Result::invalid;
    Identity id{};
    bool pending=false, stopped=false;
    explicit ProbeDiagnostic(const BoardPolicy &policy) : camera(policy) {}
    static void *operator new(size_t, void *p) noexcept { return p; }

    bool run(unsigned command, unsigned missing) {
        if (command==99 && pending) {
            pending=camera.close()!=Result::ok;
            votes=camera.voteChecks();
            return !pending; // preserve the original failure and withhold ID
        }
        if (pending || stopped) return false;
        unsigned prior=checked;
        checked=0;
        id={};
        votes=slot=0;
        result=Result::invalid;
        if (missing) return false;
        if (command>=1 && command<=3) {
            if ((attempted & (1u<<command)) || !camera.preflight(command-1)) return false;
            checked=command;
            return true;
        }
        if (command<11 || command>13 || prior!=command-10 ||
            (attempted & (1u<<prior))) return false;
        slot=prior;
        attempted|=1u<<slot;
        Identity verified{};
        result=camera.probe(slot-1,&verified);
        pending=result==Result::cleanup;
        votes=camera.voteChecks();
        if (result==Result::ok && (votes!=7 || verified.slot!=slot-1 || !verified.chip || !verified.module))
            result=Result::fault;
        if (result!=Result::ok) {
            stopped=true;
            return false;
        }
        id=verified;
        return true;
    }
};
}
