// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "XnuMachine.h"
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/thread.h>

extern "C" {
IOLock *lapis_apps_smmu_lock(void);
IOLock *lapis_rpmh_tcs2_lock(void);
uint32_t tb710fu_rpmh_irq_update(uintptr_t, uint32_t, uint32_t);
}

namespace lapis_camera {
namespace {
constexpr unsigned dbBase=0x81c60000, dbBytes=0x20000;
void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
}
bool XnuMachine::open(unsigned a, unsigned n)
{
    if (count>=sizeof(windows)/sizeof(*windows)) return false;
    auto *dev=IODeviceMemory::withRange(a,n);
    if (!dev) return false;
    auto *mapping=dev->map(kIOMapAnywhere|kIOMapInhibitCache);
    dev->release();
    if (!mapping) return false;
    auto *ptr=reinterpret_cast<volatile uint8_t *>(mapping->getVirtualAddress());
    if (!ptr || mapping->getLength()<n) { mapping->release(); return false; }
    windows[count++]={a,n,ptr,mapping};
    return true;
}
void XnuMachine::close()
{
    contextOffset=0;
    bankIndex=~0u;
    if (db) { IOFreeData(db,dbBytes); db=nullptr; }
    while (count) windows[--count].map->release();
}
volatile uint8_t *XnuMachine::at(unsigned a, unsigned n)
{
    if (a&(n-1)) return nullptr;
    for (unsigned i=0;i<count;++i) {
        auto &w=windows[i];
        if (n<=w.bytes && a-w.base<=w.bytes-n) return w.ptr+(a-w.base);
    }
    return nullptr;
}
unsigned XnuMachine::get(unsigned a)
{
    auto *ptr=at(a,4);
    if (!ptr) return ~0u;
    unsigned v=*reinterpret_cast<volatile unsigned *>(ptr);
    barrier();
    return v;
}
void XnuMachine::put(unsigned a, unsigned v)
{
    auto *ptr=at(a,4);
    if (!ptr) return;
    *reinterpret_cast<volatile unsigned *>(ptr)=v;
    barrier();
}
void XnuMachine::delay(unsigned us)
{
    if (us>=1000) IOSleep(us/1000);
    if (us%1000) IODelay(us%1000);
}
bool XnuMachine::lock(Shared s)
{
    auto *l=s==Shared::smmu ? lapis_apps_smmu_lock() : lapis_rpmh_tcs2_lock();
    if (!l) return false;
    IOLockLock(l);
    locks[unsigned(s)]=l;
    return true;
}
void XnuMachine::unlock(Shared s)
{
    auto &l=locks[unsigned(s)];
    auto *held=static_cast<IOLock *>(l);
    l=nullptr;
    IOLockUnlock(held);
}
unsigned XnuMachine::irq(unsigned mask, unsigned value)
{
    auto *ptr=at(0x17a20d00,4);
    return ptr ? tb710fu_rpmh_irq_update(reinterpret_cast<uintptr_t>(ptr),mask,value) : ~0u;
}
bool XnuMachine::lookup(const char *name, QcomRpmhResource &res)
{
    if (!db) {
        db=static_cast<uint8_t *>(IOMallocData(dbBytes));
        if (!db) return false;
        for (unsigned i=0;i<dbBytes;i+=4) {
            unsigned v=get(dbBase+i);
            memcpy(db+i,&v,4);
        }
    }
    return qcom_cmd_db_find(db,dbBytes,name,&res)==0;
}

bool XnuMachine::allocate(Memory &out, unsigned bytes, unsigned bits)
{
    // A complete XNU page per allocation; never expose allocator neighbours.
    // Page tables (16 KiB = 1 XNU page) stay physically contiguous; multi-MiB
    // frame buffers use non-contiguous pages mapped contiguously via SMMU 4K.
    unsigned size=(bytes+16383)&~16383u;
    uint64_t limit=1ull<<bits;
    IOOptionBits opts=IOOptionBits(kIODirectionInOut);
    if (size<=16384) opts|=IOOptionBits(kIOMemoryPhysicallyContiguous);
    auto *desc=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        opts,size,(limit-1)&~16383ull);
    if (!desc) return false;
    if (desc->prepare()!=kIOReturnSuccess) { desc->release(); return false; }
    IOByteCount len=0;
    auto pa=desc->getPhysicalSegment(0,&len,kIOMemoryMapperNone);
    auto *va=desc->getBytesNoCopy();
    if (!pa || (pa&16383) || !va || (uintptr_t(va)&16383) ||
        len<16384 || (size<=16384 && (pa>limit-size || len<size))) {
        desc->complete();
        desc->release();
        return false;
    }
    bzero(va,size);
    out={va,pa,size,desc};
    return true;
}
bool XnuMachine::segment(const Memory &mem, unsigned offset, uint64_t &pa, unsigned &len)
{
    auto *desc=static_cast<IOBufferMemoryDescriptor *>(mem.handle);
    if (!desc || offset>=mem.bytes) return false;
    IOByteCount segLen=0;
    auto addr=desc->getPhysicalSegment(offset,&segLen,kIOMemoryMapperNone);
    if (!addr || !segLen || (addr&4095) || (segLen&4095)) return false;
    pa=addr;
    unsigned rem=mem.bytes-offset;
    len=segLen>rem ? rem : unsigned(segLen);
    return true;
}
void XnuMachine::freeMemory(Memory &mem)
{
    auto *desc=static_cast<IOBufferMemoryDescriptor *>(mem.handle);
    bzero(mem.va,mem.bytes);
    sync(mem,false);
    desc->complete();
    desc->release();
    mem={};
}
void XnuMachine::sync(Memory &mem, bool forCpu)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    unsigned line=4u<<((ctr>>16)&15);
    barrier();
    for (uintptr_t a=uintptr_t(mem.va), end=a+mem.bytes; a<end; a+=line) {
        if (forCpu) __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
        else __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    }
    barrier();
}

ArmSmmu4KIo XnuMachine::registers(unsigned context,unsigned bank)
{
    bankIndex=bank;
    contextOffset=LapisSmmu::candidate(bank) && context==LapisSmmu::offset(bank) ? context : 0;
    constexpr unsigned base=SM8550_APPS_SMMU_BASE, size=SM8550_APPS_SMMU_SIZE;
    return {this,size,
        [](void *c,size_t off,uint32_t *v) {
            auto *self=static_cast<XnuMachine *>(c);
            if (!cameraBankWord(self->contextOffset,self->bankIndex,off,false)) return 1;
            *v=self->get(base+unsigned(off));
            return 0;
        },
        [](void *c,size_t off,uint64_t *v) {
            if (!cameraTtbr(static_cast<XnuMachine *>(c)->contextOffset,off)) return 1;
            auto *ptr=static_cast<XnuMachine *>(c)->at(base+unsigned(off),8);
            if (!ptr) return 1;
            *v=*reinterpret_cast<volatile uint64_t *>(ptr);
            barrier();
            return 0;
        },
        [](void *c,size_t off,uint32_t v) {
            auto *self=static_cast<XnuMachine *>(c);
            if (!cameraBankWord(self->contextOffset,self->bankIndex,off,true)) return 1;
            if (!cameraStageWord(self->bankIndex,off,v)) return 1;
            self->put(base+unsigned(off),v);
            return 0;
        },
        [](void *c,size_t off,uint64_t v) {
            if (!cameraTtbr(static_cast<XnuMachine *>(c)->contextOffset,off)) return 1;
            auto *ptr=static_cast<XnuMachine *>(c)->at(base+unsigned(off),8);
            if (!ptr) return 1;
            *reinterpret_cast<volatile uint64_t *>(ptr)=v;
            barrier();
            return 0;
        },
        [](void *) { barrier(); return 0; }};
}
}
