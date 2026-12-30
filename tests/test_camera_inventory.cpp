// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile the actual registration code with host-only IOService stand-ins.
// This checks lifecycle and published values, not IOKit ABI or matching.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <new>
enum Step { ok, alloc, initFail, attachFail, startFail, prop1, prop2, prop3, prop4, prop5 };
static Step failure;
static unsigned stops, detaches, published, released, props;
static constexpr bool kOSBooleanFalse=false;
struct IOService {
    virtual ~IOService() = default;
    bool init() { return failure!=initFail; }
    bool attach(IOService *) { return failure!=attachFail; }
    virtual bool start(IOService *) { return failure!=startFail; }
    void stop(IOService *) { ++stops; }
    void detach(IOService *) { ++detaches; }
    void release() { ++released; delete this; }
    void setName(const char *name) { assert(!strcmp(name,"TB520FUCamera")); }
    bool setProperty(const char *key,bool enabled) {
        assert(!strcmp(key,"CaptureEnabled") && !enabled);
        ++props;
        return failure!=prop1;
    }
    bool setProperty(const char *key,unsigned val,unsigned width) {
        assert(width==32);
        ++props;
        if (!strcmp(key,"ProbeBlockers")) {
            assert(val==2);
            return failure!=prop5;
        }
        if (!strcmp(key,"PolicyBlockers")) {
            assert(val==0x33);
            return failure!=prop2;
        }
        assert(!strcmp(key,"CameraSlots") && val==3);
        return failure!=prop3;
    }
    bool setProperty(const char *key,const char *val) {
        assert(!strcmp(key,"CameraState") && !strcmp(val,"offline"));
        ++props;
        return failure!=prop4;
    }
    void registerService() { assert(props==5 && !failure); ++published; }
};
#define OSDeclareDefaultStructors(cls)
#define OSDefineMetaClassAndStructors(cls, base)
#define OSTypeAlloc(cls) (failure==alloc ? nullptr : new cls)
#include "../package/Tb520fuCamera/CameraService.cpp"

int main()
{
    IOService provider;
    lapis_camera_register(nullptr);
    assert(!released && !published);
    for (unsigned n=ok;n<=prop5;++n) {
        failure=Step(n);
        stops=detaches=published=released=props=0;
        lapis_camera_register(&provider);
        assert(released==(n!=alloc) && published==(n==ok));
        assert(detaches==(n>=startFail) && stops==(n>=prop1));
    }
    puts("Offline inventory, null provider and nine registration failures passed");
}
