// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only linked by the explicit development probe build. No boot-time MMIO.
#ifdef LAPIS_CAMERA_DIAGNOSTIC
#include <IOKit/IOLib.h>
#include <sys/errno.h>
#include "BoardServices.h"
#include "ProbeDiagnostic.h"

namespace {
using namespace lapis_camera;
using Diagnostic=ProbeDiagnostic<BoardCamera>;
alignas(Diagnostic) unsigned char storage[sizeof(Diagnostic)];
Diagnostic *instance;
unsigned busy;
}
void lapisProbeReady()
{
    // One instance for the boot lifetime, even after a cleanup failure.
    static unsigned initialized;
    if (!__atomic_exchange_n(&initialized,1,__ATOMIC_ACQ_REL)) {
        auto *d=new (storage) Diagnostic(BoardPolicy::platform());
        __atomic_store_n(&instance,d,__ATOMIC_RELEASE);
    }
}

extern "C" int lapis_probe_request(int command,char *out,size_t size)
{
    auto *d=__atomic_load_n(&instance,__ATOMIC_ACQUIRE);
    if (!d) return ENXIO;
    if (__atomic_exchange_n(&busy,1,__ATOMIC_ACQUIRE)) return EBUSY;
    int rc=0;
    if (out) {
        int n=snprintf(out,size,"missing=%#x checked=%u stage=%s slot=%u result=%u pending=%u stopped=%u votes=%#x chip=%#x module=%#x",
                       BoardServices::dependencies(),d->checked,d->camera.lastStage(),d->slot,
                       unsigned(d->result),unsigned(d->pending),unsigned(d->stopped),d->votes,unsigned(d->id.chip),unsigned(d->id.module));
        if (n<0 || size_t(n)>=size) rc=EOVERFLOW;
    } else if (!d->run(unsigned(command),command==99 ? 0 : BoardServices::dependencies())) rc=EIO;
    __atomic_store_n(&busy,0,__ATOMIC_RELEASE);
    return rc;
}
#endif
