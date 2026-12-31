// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only linked by the explicit development probe build. No boot-time MMIO.
#ifdef LAPIS_CAMERA_DIAGNOSTIC
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLocks.h>
#include <sys/errno.h>
#include <string.h>
#include "BoardServices.h"
#include "ProbeDiagnostic.h"

extern "C" IOLock *lapis_apps_smmu_lock(void);

namespace {
using namespace lapis_camera;
using Diagnostic=ProbeDiagnostic<BoardCamera>;
alignas(Diagnostic) unsigned char storage[sizeof(Diagnostic)];
alignas(BoardCamera) unsigned char capStorage[sizeof(BoardCamera)];
Diagnostic *instance;
BoardCamera *capInstance;
unsigned busy;

unsigned capFailStep, capFailVal, capFailAux;
unsigned capSlot, capBytes, capBank, capLdoAddr, capS0, capS1;
Result capResult = Result::invalid;
bool capPending;
const void *capRaw;

struct DiagRailAuthority final : RailAuthority {
    unsigned gen = 0, seq = 0, activeLease = 0, ldoAddr = 0;
    unsigned acquire(unsigned ppid, unsigned consumers) override {
        if (activeLease || ppid != 0x8c2 || consumers != 0x3f) return 0;
        activeLease = ++gen;
        return activeLease;
    }
    bool sample(unsigned lease, bool waitForOn, RailSample &out) override {
        if (!lease || lease != activeLease) return false;
        IOSleep(waitForOn ? 2 : 5);
        out = {lease, ++seq, 0x8c2, 0x3f, true, false,
               waitForOn ? RailState::regulated : RailState::discharged,
               waitForOn ? 880000u : 0u, waitForOn ? 880000u : 0u};
        return true;
    }
    bool ownsVote(unsigned lease, unsigned address) const override {
        return lease && lease == activeLease && address == ldoAddr;
    }
    void release(unsigned lease) override {
        if (lease && lease == activeLease) activeLease = 0;
    }
};
DiagRailAuthority diagRail;

static bool initCaptureCamera()
{
    if (capInstance) return true;
    // 1. Read-only lookup of ldoi2 from cmd-db (0x81c60000, 128 KiB).
    constexpr unsigned dbBase = 0x81c60000u, dbBytes = 0x20000u;
    auto *dbDev = IODeviceMemory::withRange(dbBase, dbBytes);
    if (!dbDev) { capFailStep = 450; return false; }
    auto *dbMap = dbDev->map(kIOMapAnywhere | kIOMapInhibitCache);
    dbDev->release();
    if (!dbMap) { capFailStep = 451; return false; }
    auto *dbCopy = static_cast<uint8_t *>(IOMallocData(dbBytes));
    QcomRpmhResource res{};
    bool ldoOk = false;
    if (dbCopy) {
        auto *src = reinterpret_cast<volatile uint32_t *>(dbMap->getVirtualAddress());
        for (unsigned i = 0; i < dbBytes; i += 4) {
            uint32_t w = src[i / 4];
            __asm__ volatile("dsb sy" ::: "memory");
            memcpy(dbCopy + i, &w, 4);
        }
        ldoOk = qcom_cmd_db_find(dbCopy, dbBytes, "ldoi2", &res) == 0 &&
                ((res.address >> 16) == 4);
        IOFreeData(dbCopy, dbBytes);
    }
    dbMap->release();
    if (!ldoOk) { capFailStep = 452; capFailVal = res.address; return false; }

    // 2. Read-only discovery of a free APSS Apps SMMU bank + SMR slots for {0x800, 0x820}.
    auto *smmuLock = lapis_apps_smmu_lock();
    if (!smmuLock) { capFailStep = 453; return false; }
    auto *smDev = IODeviceMemory::withRange(SM8550_APPS_SMMU_BASE, SM8550_APPS_SMMU_SIZE);
    if (!smDev) { capFailStep = 454; return false; }
    auto *smMap = smDev->map(kIOMapAnywhere | kIOMapInhibitCache);
    smDev->release();
    if (!smMap) { capFailStep = 455; return false; }
    struct RoSmmu { volatile uint8_t *base; } ro{reinterpret_cast<volatile uint8_t *>(smMap->getVirtualAddress())};
    const sm8550_apps_smmu_io io{
        &ro,
        [](void *c, uint32_t off) -> uint32_t {
            uint32_t v = *reinterpret_cast<volatile uint32_t *>(static_cast<RoSmmu *>(c)->base + off);
            __asm__ volatile("dsb sy" ::: "memory");
            return v;
        },
        [](void *, uint32_t, uint32_t) { __builtin_trap(); }
    };
    const uint16_t sids[2] = {0x800u, 0x820u};
    sm8550_apps_smmu_domain dom{};
    IOLockLock(smmuLock);
    int rc = sm8550_apps_smmu_pick(&io, sids, 2, &dom);
    IOLockUnlock(smmuLock);
    smMap->release();
    if (rc != 0 || dom.id1 != LapisSmmu::id1 || !LapisSmmu::candidate(dom.bank) || dom.count != 2) {
        capFailStep = 456;
        capFailVal = unsigned(rc);
        capFailAux = dom.bank;
        return false;
    }

    diagRail.ldoAddr = res.address;
    capLdoAddr = res.address;
    capBank = dom.bank;
    capS0 = dom.slots[0];
    capS1 = dom.slots[1];
    BoardPolicy policy = BoardPolicy::diagnostic(diagRail, res.address, dom.bank, dom.slots[0], dom.slots[1]);
    if (!policy.ready(true)) {
        capFailStep = 457;
        capFailVal = policy.blockers(true);
        return false;
    }
    capInstance = new (capStorage) BoardCamera(policy);
    return true;
}
}

extern "C" void lapis_cam_cap_fail(unsigned step, unsigned val, unsigned aux)
{
    if (!capFailStep) {
        capFailStep = step;
        capFailVal = val;
        capFailAux = aux;
    }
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
        ReceiverReport rep{};
        const char *capStage = "idle";
        if (capInstance) {
            rep = capInstance->errors();
            capStage = capInstance->lastStage();
        }
        int n=snprintf(out,size,
            "missing=%#x checked=%u stage=%s slot=%u result=%u pending=%u stopped=%u votes=%#x chip=%#x module=%#x "
            "cap_stage=%s cap_slot=%u cap_res=%u cap_pend=%u frame=%u bank=%u s=%u,%u ldo=%#x "
            "cap_diag=%u:%#x:%#x rx=%#x rdi=%#x bus=%#x top=%#x phy=%#x,%#x,%#x",
            BoardServices::dependencies(),d->checked,d->camera.lastStage(),d->slot,
            unsigned(d->result),unsigned(d->pending),unsigned(d->stopped),d->votes,
            unsigned(d->id.chip),unsigned(d->id.module),
            capStage,capSlot,unsigned(capResult),unsigned(capPending),capBytes,
            capBank,capS0,capS1,capLdoAddr,
            capFailStep,capFailVal,capFailAux,
            rep.rx,rep.rdi,rep.busStatus,rep.top,rep.phy[0],rep.phy[1],rep.phy[2]);
        if (n<0 || size_t(n)>=size) rc=EOVERFLOW;
    } else if (command == 98 || command == 97) {
        if (capInstance) {
            Result r = capInstance->close();
            capPending = (r != Result::ok);
            if (!capPending) { capRaw = nullptr; capBytes = 0; capSlot = 0; }
            else rc = EIO;
        }
    } else if (command >= 21 && command <= 23) {
        capFailStep = capFailVal = capFailAux = 0;
        if (capPending || d->pending) {
            rc = EBUSY;
        } else if (BoardServices::dependencies()) {
            rc = EIO;
        } else if (!initCaptureCamera()) {
            capResult = Result::invalid;
            rc = EIO;
        } else {
            if (capRaw) {
                if (capInstance->close() != Result::ok) { capPending = true; rc = EIO; }
                else { capRaw = nullptr; capBytes = 0; capSlot = 0; }
            }
            if (!rc) {
                unsigned s = unsigned(command - 21);
                const void *raw = nullptr;
                capSlot = s + 1;
                capResult = capInstance->capture(s, raw);
                capPending = (capResult == Result::cleanup);
                if (capResult == Result::ok && raw) {
                    capRaw = raw;
                    capBytes = Raw10::mode(s).bytes();
                } else {
                    capRaw = nullptr;
                    capBytes = 0;
                    rc = EIO;
                }
            }
        }
    } else {
        if (!d->run(unsigned(command),command==99 ? 0 : BoardServices::dependencies())) rc=EIO;
    }
    __atomic_store_n(&busy,0,__ATOMIC_RELEASE);
    return rc;
}

extern "C" int lapis_probe_copy_frame(void *ctx, int (*out)(void *, const void *, size_t))
{
    if (!out) return EINVAL;
    if (__atomic_exchange_n(&busy,1,__ATOMIC_ACQUIRE)) return EBUSY;
    int rc = ENOENT;
    if (capRaw && capBytes && !capPending) {
        rc = out(ctx, capRaw, capBytes);
    }
    __atomic_store_n(&busy,0,__ATOMIC_RELEASE);
    return rc;
}
#endif
