// SPDX-License-Identifier: BSD-2-Clause-Patent
// The stock profile keeps the amplifiers muted at startup. Release that mute after the DSP
// accepts playback data and the amplifier reports its clock and boost are ready.
//
// No IOAudioFamily: the service is an IOService plus an IOUserClient (Tb520fuAudioAbi.h), and the
// Board routing lives in Amplifiers.cpp.
#include "../LapisCameraLease.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
extern "C" IOLock *lapis_apps_smmu_lock(void);
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/libkern.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

#include "Tb520fuAudioService.h"

// [0] stage reached, [1] requested stage, [2] amps present, [3] amps loaded, [4] amp writes,
// [5] amp write errors | readback bad << 16, [6] GPR packets sent, [7] answers, [8] timeouts,
// [9] graph step, [10] last status, [11] I2C transfers ok, [12] I2C failures, [13] write completions,
// [14] read completions, [15] last error | flags << 16
extern "C" {
volatile int32_t native_tb520fu_audio_stats[16];
static volatile uint32_t lastReadyMask;
volatile uint32_t lapis_audio_active_mask;
char native_tb520fu_audio_text[TB520FU_AUDIO_TEXT_BYTES];
/* Slot order (see tb520fu_audio_report): 0 opens, 1 closes, 2 maps granted, 3 maps refused,
 * 4 GetStatus calls, 5 Start calls, 6 Stop calls, 7 CommitPlayback calls, 8 CommitPlayback
 * rejections, 9 SetVolume calls, 10 SetMute calls, 11 GetText calls, 12 unsupported selectors,
 * 13 shared->produced, 14 shared->consumed, 15 streamMask, 16 clientDied calls, 17 clients whose
 * start() attached to the device. */
volatile int32_t native_tb520fu_audio_client[20];
char native_tb520fu_audio_owner[32];
/* The plugin's counters, copied out of the shared header's reserved words by tickOnce so the
 * free-standing report can print them. Slot order matches the kTrace enum in the HAL:
 * 0 HasProperty, 1 GetPropertyDataSize, 2 GetPropertyData, 3 StartIO, 4 StopIO, 5 refused
 * queries, 6 the last refused selector, 7 reserved. */
volatile int32_t native_tb520fu_audio_hal[8];
vm_offset_t tb710fu_cdc_smmu_va(void) __attribute__((weak_import));
}

IOLock *gTextLock = nullptr;

void tb520fu_audio_note(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    if (gTextLock) IOLockLock(gTextLock);
    vsnprintf(native_tb520fu_audio_text, sizeof native_tb520fu_audio_text, format, args);
    if (gTextLock) IOLockUnlock(gTextLock);
    va_end(args);
}

/* ------------------------------ link callbacks ------------------------------- */

void Tb520fuAudioDevice::linkState(void *context, int up)
{
    Tb520fuAudioDevice *self = static_cast<Tb520fuAudioDevice *>(context);
    if (!up && __atomic_load_n(&self->linkUp, __ATOMIC_RELAXED))
        __atomic_add_fetch(&self->linkEpoch, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&self->linkUp, up ? 1u : 0u, __ATOMIC_RELEASE);
}

void Tb520fuAudioDevice::linkReceive(void *context, const uint8_t *data, uint32_t length)
{
    Tb520fuAudioDevice *self = static_cast<Tb520fuAudioDevice *>(context);
    if (!data || !length || length > kMessage) return;
    IOSimpleLockLock(self->ringLock);
    if (self->ringCount < kRing) {
        auto &slot = self->ring[(self->ringHead + self->ringCount) % kRing];
        memcpy(slot.data, data, length);
        slot.length = length;
        self->ringCount++;
    }
    IOSimpleLockUnlock(self->ringLock);
}

void Tb520fuAudioDevice::onTick(OSObject *owner, IOTimerEventSource *sender)
{
    Tb520fuAudioDevice *self = static_cast<Tb520fuAudioDevice *>(owner);
    if (!self) return;
    self->tickOnce();
    if (sender) sender->setTimeoutMS(kTickMs);
}

void Tb520fuAudioDevice::enablePlaybackAmps(uint64_t now)
{
    /* The amplifier only reports BSTS/CLKS/PLLS once the TDM bit clock is running, which happens
     * when the DSP's hardware endpoint actually starts streaming - later than the first write.
     * Keep polling for half a minute instead of giving up after one second; the earlier window
     * expired long before the clock appeared and left the parts muted for the whole session. */
    constexpr uint32_t kAttempts = 600;
    constexpr uint64_t kRetryUs = 50000u;
    if (!(streamMask & 1) || muted || graph.write_done == completedAtStart || ampEnableAttempts >= kAttempts || now < ampEnableAfterUs) return;
    ampEnableAfterUs = now + kRetryUs;
    ++ampEnableAttempts;
    bool pending = false;
    for (auto &part : amp) {
        if (!part.present || !part.pairs || part.pair_errors || part.output_enabled) continue;
        if (tb520fu_amp_enable(&part) == 0) {
            lapis_audio_active_mask |= 1u << part.channel;
            lastReadyMask = lapis_audio_active_mask;
            printf("TB520FU audio: channel %u output enabled SYSST=0x%04x\n", part.channel, part.status_word);
        } else {
            pending = true;
            if (ampEnableAttempts == kAttempts)
                printf("TB520FU audio: amp 0x%02x remains muted SYSST=0x%04x\n", part.address, part.status_word);
        }
    }
    if (!pending) ampEnableAttempts = kAttempts;
    else if (ampEnableAttempts == kAttempts) {
        streamMask = 0;
        silenceAmps();
    }
}

/* Vote for the secondary interface's internal bit clock before opening the speaker graph. */
void Tb520fuAudioDevice::requestSpeakerClock()
{
    uint8_t packet[kMessage];
    /* One bclk per slot bit: rate x slots x slot_width, from the same TDM frame the endpoint runs. */
    const uint32_t slots = graphConfig.tdm.slots ? graphConfig.tdm.slots : options.speakerChannels;
    const uint32_t slotBits = graphConfig.tdm.slot_bits ? graphConfig.tdm.slot_bits : options.speakerBits;
    const uint32_t hz = options.rate * slots * slotBits;
    const uint32_t clock = graphConfig.tdm.use_tdm ? TB520FU_AR_CLK_SEC_TDM_IBIT : TB520FU_AR_CLK_SEC_I2S_IBIT;
    const uint32_t bytes = tb520fu_ar_prm_clock(packet, sizeof packet, &graph.gpr, 0, clock, hz);
    if (!bytes) {
        tb520fu_audio_note("prm: bclk request did not encode\n");
        return;
    }
    /* The builder wrote token 0; give it a real one so a completion can be told apart. */
    const uint32_t token = graph.gpr.next_token + 1u;
    graph.gpr.next_token = token;
    packet[16] = (uint8_t)token;
    packet[17] = (uint8_t)(token >> 8);
    packet[18] = (uint8_t)(token >> 16);
    packet[19] = (uint8_t)(token >> 24);
    graph.gpr.sent++;
    const int rc = pushPacket(packet, bytes);
    printf("TB520FU audio: prm bclk request clock=0x%x hz=%u token=%u rc=%d\n", clock, hz, token, rc);
    if (!rc) speakerClockToken = token;
}

static void micDelayUs(uint32_t us)
{
    if (us >= 2000u) IOSleep(us / 1000u);
    else IODelay(us);
}

void Tb520fuAudioDevice::requestMicClocks()
{
    if (micClockSent || !options.enableCapture) return;
    uint8_t packet[kMessage];
    const uint32_t votes[2] = {TB520FU_AR_HW_MACRO, TB520FU_AR_HW_DCODEC};
    for (unsigned i = 0; i < 2u; ++i) {
        const uint32_t token = graph.gpr.next_token + 1u;
        const uint32_t bytes = tb520fu_ar_prm_vote(packet, sizeof packet, &graph.gpr, token, votes[i], 1);
        if (bytes) {
            graph.gpr.next_token = token;
            graph.gpr.sent++;
            if (!pushPacket(packet, bytes)) micClockTokens[i] = token;
        }
    }
    const uint32_t token = graph.gpr.next_token + 1u;
    const uint32_t bytes = tb520fu_ar_prm_clock(packet, sizeof packet, &graph.gpr, token,
                                                TB520FU_AR_CLK_TX_CORE_MCLK, 19200000u);
    if (bytes) {
        graph.gpr.next_token = token;
        graph.gpr.sent++;
        if (!pushPacket(packet, bytes)) micClockTokens[2] = token;
    }
    micClockSent = 1u;
    printf("TB520FU audio: requested TX_CORE_MCLK + MACRO/DCODEC PRM votes tokens=(%u,%u,%u)\n",
           micClockTokens[0], micClockTokens[1], micClockTokens[2]);
}

void Tb520fuAudioDevice::initMicHardware()
{
    if (micHwInitDone || !options.enableCapture) return;
    micHwInitDone = 1u;
    IOMemoryDescriptor *dTlmm = IOMemoryDescriptor::withPhysicalAddress(TB520FU_TLMM_BASE, TB520FU_TLMM_SIZE, kIODirectionInOut);
    IOMemoryDescriptor *dLpi = IOMemoryDescriptor::withPhysicalAddress(TB520FU_LPASS_TLMM_BASE, TB520FU_LPASS_TLMM_SIZE, kIODirectionInOut);
    IOMemoryDescriptor *dVa = IOMemoryDescriptor::withPhysicalAddress(TB520FU_LPASS_VAMACRO_BASE, TB520FU_LPASS_VAMACRO_SIZE, kIODirectionInOut);
    IOMemoryDescriptor *dTx = IOMemoryDescriptor::withPhysicalAddress(TB520FU_LPASS_TXMACRO_BASE, TB520FU_LPASS_TXMACRO_SIZE, kIODirectionInOut);
    IOMemoryDescriptor *dSwr = IOMemoryDescriptor::withPhysicalAddress(TB520FU_SWR2_BASE, TB520FU_SWR2_SIZE, kIODirectionInOut);
    IOMemoryMap *mTlmm = dTlmm ? dTlmm->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    IOMemoryMap *mLpi = dLpi ? dLpi->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    IOMemoryMap *mVa = dVa ? dVa->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    IOMemoryMap *mTx = dTx ? dTx->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    IOMemoryMap *mSwr = dSwr ? dSwr->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (dTlmm) dTlmm->release();
    if (dLpi) dLpi->release();
    if (dVa) dVa->release();
    if (dTx) dTx->release();
    if (dSwr) dSwr->release();
    Tb520fuMicHwStatus st = {};
    int rc = -1;
    if (mTlmm && mLpi && mVa && mTx && mSwr) {
        rc = tb520fu_mic_hw_init((uintptr_t)mTlmm->getVirtualAddress(),
                                 (uintptr_t)mLpi->getVirtualAddress(),
                                 (uintptr_t)mVa->getVirtualAddress(),
                                 (uintptr_t)mTx->getVirtualAddress(),
                                 (uintptr_t)mSwr->getVirtualAddress(),
                                 options.micCh2,
                                 &micDelayUs, &st);
    }
    micHwOk = (rc == 0) ? 1u : 0u;
    printf("TB520FU audio: mic hw init rc=%d stage=%u ch2=AMIC%u va=(0x%x,0x%x,0x%x) tx=(0x%x,0x%x,0x%x,0x%x) swr_ver=0x%x st=0x%x link=0x%x mcp=0x%x slv=0x%x dev=%u chip=0x%04x var=%u\n",
           rc, st.stage, st.ch2_amic, st.va_clk, st.va_top, st.va_swr,
           st.tx_mclk, st.tx_fs, st.tx_swr, st.tx_freq,
           st.swr_version, st.swr_status, st.link_status,
           st.mcp_status, st.slave_status, st.slave_dev, st.chip_id, st.variant);
    if (mSwr) mSwr->release();
    if (mTx) mTx->release();
    if (mVa) mVa->release();
    if (mLpi) mLpi->release();
    if (mTlmm) mTlmm->release();
}

void Tb520fuAudioDevice::pumpCaptureReads(uint64_t now)
{
    if (!options.enableCapture || !graph.handle || !playbackMap || !sharedHeader) return;
    if (!(streamMask & 2u)) return;
    for (uint32_t n = 0; n < TB520FU_AUDIO_CHUNKS; ++n) {
        uint32_t dmaOffset = 0;
        if (tb520fu_graph_period(&graph, 1, &dmaOffset)) break;
        if (tb520fu_graph_read(&graph, dmaOffset, TB520FU_AUDIO_CHUNK_BYTES, now) != 0) break;
    }
}

bool Tb520fuAudioDevice::bringUpGraph()
{
    if (!link) return false;
    graphConfig.gpr_src_domain = options.gprSrc;
    graphConfig.gpr_dst_domain = options.gprDst;
    graphConfig.speaker.rate = (uint16_t)options.rate;
    graphConfig.speaker.bits = (uint16_t)options.speakerBits;
    graphConfig.speaker.channels = (uint16_t)options.speakerChannels;
    graphConfig.capture.rate = (uint16_t)options.rate;
    graphConfig.capture.bits = (uint16_t)options.captureBits;
    graphConfig.capture.channels = (uint16_t)options.captureChannels;
    graphConfig.tdm.lpaif = 0;
    graphConfig.tdm.interface = options.tdmInterface;
    graphConfig.tdm.sd_line = options.tdmSd;
    graphConfig.tdm.ws_source = options.tdmWs;
    // The working board topology uses slots 0..5 of an eight-slot DSP_B frame.
    graphConfig.tdm.slots = options.tdmParam ? 8u : options.speakerChannels;
    graphConfig.tdm.slot_bits = options.tdmParam ? 32u : options.speakerBits;
    graphConfig.tdm.channels = options.speakerChannels;
    graphConfig.tdm.use_tdm = (int)options.tdmParam;
    graphConfig.mic.lpaif = 1;
    graphConfig.mic.codec_dma_index = 4;   // TX_CODEC_DMA_TX_3
    graphConfig.mic.channel_mask = options.captureChannels > 1 ? 0x3u : 0x1u;
    graphConfig.open_capture = options.enableCapture;
    graphConfig.map_buffer = playbackMap != nullptr;
    graphConfig.buffer_address = sharedDspAddress;
    graphConfig.buffer_bytes = playbackMap ? static_cast<uint32_t>(playbackMap->getLength()) : 0;
    const Tb520fuAudioPort port = {&Tb520fuAudioDevice::portSend, this};
    tb520fu_graph_init(&graph, &port, &graphConfig);
    tb520fu_audio_note("graph armed spk=%uch@%u/%ubit %s intf=%u slots=%u width=%u cap=%uch gpr=%u->%u\n",
                       options.speakerChannels, options.rate, options.speakerBits, options.tdmParam ? "TDM" : "I2S",
                       options.tdmInterface, graphConfig.tdm.slots, graphConfig.tdm.slot_bits,
                       options.enableCapture ? options.captureChannels : 0, options.gprSrc, options.gprDst);
    stage = Tb520fuAudioGraphOpen;
    return true;
}

/*
 * Qualcomm firmware can reject S2CR.TYPE=BYPASS. Share an existing VA64
 * Stage-1 identity bank, following the storage/CDC pass-through sequence.
 * The CDC route lives for the boot once its takeover completes. Audio owns
 * only its own stream entries and never changes the bank's registers.
 */
template <typename Read, typename Write>
static const char *configureAudioSmmu(Read rd, Write wr)
{
    constexpr uint32_t kValid = 1u << 31;
    constexpr uint32_t kDwc3Sid = 0x40u;
    constexpr uint32_t kSids[] = {0x1001u, 0x1081u, 0x1061u};
    constexpr unsigned kStreams = sizeof(kSids) / sizeof(kSids[0]);
    constexpr unsigned kUfsReservedBanks = 8;
    constexpr unsigned kSmmuBytes = 0x100000u;
    const uint32_t scr0 = rd(0x000u);
    if (scr0 & 1u) return nullptr; // CLIENTPD: traffic already passes through.
    const uint32_t idr0 = rd(0x020u);
    const uint32_t idr1 = rd(0x024u);
    const uint32_t idr2 = rd(0x028u);
    const unsigned groups = idr0 & 0xffu;
    const unsigned banks = idr1 & 0xffu;
    const unsigned pages = 1u << (((idr1 >> 28) & 7u) + 1u);
    if ((scr0 & 8u) || !(idr0 & (1u << 27)) || !(idr0 & (1u << 30)) || !(idr2 & (1u << 12)) ||
        (idr1 & (1u << 31)) || groups < 2 || groups > 128 || !banks || banks > 128 ||
        pages > 128 || (pages + banks) * 4096u > kSmmuBytes) {
        return "unsupported APPS SMMU geometry";
    }
    for (unsigned shift = 0; shift <= 8; shift += 4)
        if (((idr2 >> shift) & 0xfu) > 5u) return "unsupported APPS SMMU address width";

    auto identityBank = [&](uint32_t s2cr) {
        const unsigned bank = s2cr & 0xffu;
        if ((s2cr & 0x30000u) || !bank || bank >= banks || banks - bank <= kUfsReservedBanks)
            return false;
        // Inspect GR1 first so only a nominated identity context page is read.
        return rd(0x1000u + 4u * bank) == 0x10000u && rd(0x1800u + 4u * bank) == 1u &&
               rd((pages + bank) * 4096u) == 0u;
    };
    struct Route {
        unsigned slot;
        uint32_t smr, s2cr;
    };
    Route matches[kStreams] = {};
    Route freeSlots[kStreams] = {};
    bool bankUsed[128] = {};
    unsigned freeCount = 0;
    unsigned sharedBank = 0;
    unsigned cdcMatches = 0;
    for (unsigned g = groups; g-- > 0;) {
        const uint32_t smr = rd(0x800u + 4u * g);
        if (!(smr & kValid)) {
            // Storage takes its group from the top. CDC and Wi-Fi allocate from the bottom.
            if (g + 1u < groups && freeCount < kStreams)
                freeSlots[freeCount++] = {g, smr, rd(0xc00u + 4u * g)};
            continue;
        }
        const uint32_t s2cr = rd(0xc00u + 4u * g);
        if (((s2cr >> 16) & 3u) == 0u && (s2cr & 0xffu) < 128u) {
            bankUsed[s2cr & 0xffu] = true;
        }
        const uint32_t mask = (smr >> 16) & 0x7fffu;
        if (((smr ^ kDwc3Sid) & 0xffffu & ~mask) == 0u) {
            if (++cdcMatches == 1u && mask == 0u && identityBank(s2cr))
                sharedBank = s2cr & 0xffu;
            else
                sharedBank = 0;
        }
        for (unsigned i = 0; i < kStreams; ++i) {
            if (((smr ^ kSids[i]) & 0xffffu & ~mask) != 0u) continue;
            if (matches[i].smr) return "overlapping ADSP stream entries";
            if ((s2cr & 0x30000u) != 0x10000u && !identityBank(s2cr))
                return "ADSP stream has a non-identity route";
            matches[i] = {g, smr, s2cr};
        }
    }

    unsigned needed = 0;
    for (const Route &match : matches)
        if (!match.smr) ++needed;
    if (!needed) return nullptr;
    if (needed > freeCount) return "no free ADSP stream groups";
    if (!sharedBank) {
        // Fallback when USB CDC reused an existing firmware route or is disabled:
        // claim an unused APSS-accessible disabled VA64 Stage-1 context bank.
        const unsigned startBank = banks > kUfsReservedBanks + 1u ? banks - kUfsReservedBanks - 1u : banks - 2u;
        for (unsigned bank = startBank; bank >= 1u; --bank) {
            if (lapis_camera_owns(bank)) continue;
            if (bankUsed[bank]) continue;
            const unsigned cbOff = (pages + bank) * 4096u;
            const unsigned cbarOff = 0x1000u + 4u * bank;
            const unsigned cba2rOff = 0x1800u + 4u * bank;
            const uint32_t savedSctlr = rd(cbOff);
            if (savedSctlr & 1u) continue; // Never disable a live translating bank.
            const uint32_t savedCbar = rd(cbarOff);
            const uint32_t savedCba2r = rd(cba2rOff);
            wr(cbOff, 0u);
            if (rd(cbOff) != 0u) {
                wr(cbOff, savedSctlr);
                continue;
            }
            wr(cba2rOff, 1u);
            wr(cbarOff, 0x10000u);
            if (rd(cba2rOff) != 1u || rd(cbarOff) != 0x10000u || rd(cbOff) != 0u) {
                wr(cbOff, 0u);
                wr(cba2rOff, savedCba2r);
                wr(cbarOff, savedCbar);
                wr(cbOff, savedSctlr);
                continue;
            }
            sharedBank = bank;
            printf("TB520FU audio: allocated ADSP identity context bank %u (cdcMatches=%u)\n",
                   sharedBank, cdcMatches);
            break;
        }
    }
    if (!sharedBank) return "no free VA64 identity context for ADSP";

    unsigned applied = 0;
    uint32_t newSmrs[kStreams] = {};
    const char *error = nullptr;
    for (unsigned i = 0; i < kStreams; ++i) {
        if (matches[i].smr) continue;
        const Route &route = freeSlots[applied];
        const unsigned smrOff = 0x800u + 4u * route.slot;
        const unsigned s2crOff = 0xc00u + 4u * route.slot;
        if (rd(smrOff) != route.smr || rd(s2crOff) != route.s2cr) {
            error = "ADSP stream group changed before setup";
            break;
        }
        const uint32_t smr = kValid | kSids[i];
        newSmrs[applied++] = smr;
        wr(s2crOff, sharedBank);
        if (rd(s2crOff) != sharedBank) {
            error = "ADSP stream context readback";
            break;
        }
        wr(smrOff, smr);
        if (rd(smrOff) != smr || rd(s2crOff) != sharedBank) {
            error = "ADSP stream mapping readback";
            break;
        }
    }
    if (error) {
        while (applied) {
            --applied;
            const Route &route = freeSlots[applied];
            const unsigned smrOff = 0x800u + 4u * route.slot;
            const unsigned s2crOff = 0xc00u + 4u * route.slot;
            if (rd(smrOff) == newSmrs[applied]) wr(smrOff, route.smr);
            if (rd(smrOff) == route.smr && rd(s2crOff) != route.s2cr) wr(s2crOff, route.s2cr);
        }
    }
    return error;
}

static const char *setupAudioSmmu()
{
    constexpr uint64_t kSmmuBase = 0x15000000ULL;
    constexpr uint32_t kSmmuBytes = 0x100000u;
    IOMemoryMap *map = nullptr;
    uintptr_t va = tb710fu_cdc_smmu_va ? tb710fu_cdc_smmu_va() : 0;
    if (!va) {
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(kSmmuBase, kSmmuBytes, kIODirectionInOut);
        map = desc ? desc->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (desc) desc->release();
        if (!map) return "APPS SMMU map failed";
        va = (uintptr_t)map->getVirtualAddress();
    }
    auto rd = [va](uint32_t off) -> uint32_t {
        uint32_t value;
        __asm__ volatile("ldr %w0, [%1]\n\tdsb sy" : "=r"(value) : "r"(va + off) : "memory");
        return value;
    };
    auto wr = [va](uint32_t off, uint32_t value) {
        __asm__ volatile("str %w0, [%1]\n\tdsb sy" :: "r"(value), "r"(va + off) : "memory");
    };
    IOLock *lock = lapis_apps_smmu_lock();
    if (lock) IOLockLock(lock);
    const char *error = !lock ? "APPS SMMU lock unavailable" :
                        va ? configureAudioSmmu(rd, wr) : "APPS SMMU map has no address";
    if (lock) IOLockUnlock(lock);
    if (map) map->release();
    return error;
}

bool Tb520fuAudioDevice::mapBuffer()
{
    const uint32_t bytes = TB520FU_AUDIO_SHARED_HEADER + 2u * TB520FU_AUDIO_SHARED_BYTES;
    const uint32_t mappedBytes = (bytes + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
    const uint32_t playbackBytes = TB520FU_GRAPH_DATA_DEPTH * TB520FU_AUDIO_CHUNK_BYTES;
    const uint32_t playbackMappedBytes = (playbackBytes + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
    const uint32_t reservedBytes = mappedBytes + playbackMappedBytes;
    // AudioReach takes a 32-bit address tagged with the stream index in bits [35:32].
    // Keep the write-combined buffer in the low-DRAM reservation in board.toml.
    constexpr uint64_t kBufferStart = 0xd0000000ULL;
    constexpr uint64_t kBufferEnd = kBufferStart + 0x10000u;
    uint64_t pa = kBufferStart;
    if (reservedBytes > kBufferEnd - kBufferStart || (pa & (PAGE_SIZE - 1u)) ||
        pa < kBufferStart || pa > kBufferEnd - reservedBytes) {
        tb520fu_audio_note("buffer: invalid low-DRAM pa 0x%llx\n", pa);
        lastError = Tb520fuAudioErrorBuffer;
        return false;
    }
    IOMemoryDescriptor *buf = IOMemoryDescriptor::withPhysicalAddress(
        (IOPhysicalAddress)pa, (IOByteCount)mappedBytes, kIODirectionOutIn);
    if (!buf) {
        tb520fu_audio_note("buffer: low-DRAM descriptor failed at 0x%llx\n", pa);
        lastError = Tb520fuAudioErrorBuffer;
        return false;
    }
    IOMemoryMap *map = buf->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    void *address = map ? reinterpret_cast<void *>(map->getVirtualAddress()) : nullptr;
    if (!map || !address) {
        tb520fu_audio_note("buffer: low-DRAM map failed at 0x%llx\n", pa);
        lastError = Tb520fuAudioErrorBuffer;
        if (map) map->release();
        buf->release();
        return false;
    }
    // Keep HAL staging separate from periods that the DSP still owns.
    const uint64_t playbackPa = pa + mappedBytes;
    IOMemoryDescriptor *playback = IOMemoryDescriptor::withPhysicalAddress(
        (IOPhysicalAddress)playbackPa, (IOByteCount)playbackMappedBytes, kIODirectionOutIn);
    IOMemoryMap *dma = playback ? playback->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (playback) playback->release();
    if (!dma || !dma->getVirtualAddress()) {
        tb520fu_audio_note("buffer: playback DMA map failed at 0x%llx\n", playbackPa);
        lastError = Tb520fuAudioErrorBuffer;
        if (dma) dma->release();
        map->release();
        buf->release();
        return false;
    }

    printf("TB520FU audio: configuring ADSP stream routes\n");
    const char *routeError = setupAudioSmmu();
    if (routeError) {
        tb520fu_audio_note("buffer: %s\n", routeError);
        printf("TB520FU audio: %s\n", routeError);
        lastError = Tb520fuAudioErrorBuffer;
        dma->release();
        map->release();
        buf->release();
        return false;
    }
    tb520fu_audio_clear_dma(static_cast<volatile uint32_t *>(address), mappedBytes / sizeof(uint32_t));
    shared = buf;
    sharedMap = map;
    playbackMap = dma;
    sharedBytes = bytes;
    sharedPhysical = playbackPa;
    sharedDspAddress = playbackPa | (1ULL << 32); /* stream index 1 (0x1001 & 0xf) */
    sharedHeader = static_cast<Tb520fuAudioSharedHeader *>(address);
    sharedHeader->magic = TB520FU_AUDIO_ABI_MAGIC;
    sharedHeader->version = TB520FU_AUDIO_ABI_VERSION;
    sharedHeader->bytes = bytes;
    sharedHeader->chunk_bytes = TB520FU_AUDIO_CHUNK_BYTES;
    sharedHeader->chunks = TB520FU_AUDIO_CHUNKS;
    printf("TB520FU audio: low-DRAM playback %u bytes (%u mapped) pa=0x%llx dsp=0x%llx\n",
           playbackBytes, playbackMappedBytes, sharedPhysical, sharedDspAddress);
    tb520fu_audio_note("buffer %u bytes pa=0x%llx dsp=0x%llx\n",
                       playbackBytes, sharedPhysical, sharedDspAddress);
    return true;
}

bool Tb520fuAudioDevice::startGraph(bool allowStreaming)
{
    if (options.stage >= Tb520fuAudioStreaming) {
        if (allowStreaming) {
            (void)mapBuffer(); // Keep the graph available when DMA cannot be established.
        } else {
            lastError = Tb520fuAudioErrorTimeout;
            printf("TB520FU audio: DSP DMA setup deferred, starting graph-only audio\n");
        }
    }
    if (!bringUpGraph()) return false;
    native_tb520fu_audio_stats[0] = (int32_t)stage;
    native_tb520fu_audio_stats[15] = (int32_t)lastError;
    setProperty("tb520fu-audio-stage", (unsigned long long)stage, 32);
    tick->setTimeoutMS(kTickMs);
    return true;
}

/* ---------------------------------- run loop --------------------------------- */

int Tb520fuAudioDevice::portSend(void *context, const uint8_t *packet, uint32_t bytes)
{
    Tb520fuAudioDevice *self = static_cast<Tb520fuAudioDevice *>(context);
    return self ? self->pushPacket(packet, bytes) : -1;
}

uint64_t Tb520fuAudioDevice::nowUs()
{
    uint64_t nanoseconds = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);
    return nanoseconds / 1000u;
}

bool Tb520fuAudioDevice::linkReady()
{
    return link && __atomic_load_n(&linkUp, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&linkEpoch, __ATOMIC_ACQUIRE) == graphLinkEpoch;
}

int Tb520fuAudioDevice::pushPacket(const uint8_t *packet, uint32_t bytes)
{
    if (!linkReady()) return -1;
    return tb710fu_power_link_send(link, packet, bytes) ? -1 : 0;
}

void Tb520fuAudioDevice::serviceRing()
{
    for (;;) {
        uint32_t length = 0;
        uint8_t packet[kMessage];
        IOSimpleLockLock(ringLock);
        if (!ringCount) { IOSimpleLockUnlock(ringLock); return; }
        auto &slot = ring[ringHead];
        length = slot.length;
        memcpy(packet, slot.data, length);
        ringHead = (ringHead + 1) % kRing;
        ringCount--;
        IOSimpleLockUnlock(ringLock);
        Tb520fuArAnswer answer;
        const int kind = tb520fu_ar_parse(packet, length, &answer);
        if (speakerClockToken && answer.token == speakerClockToken && answer.src_port == TB520FU_GPR_PORT_PRM &&
            ((kind == Tb520fuArPrmDone && answer.opcode == TB520FU_AR_OP_PRM_REQUEST_DONE) ||
             (kind == Tb520fuArBasicResult && answer.result_opcode == TB520FU_AR_OP_PRM_REQUEST))) {
            printf("TB520FU audio: prm bclk response opcode=0x%x status=0x%x\n", answer.opcode, answer.status);
            continue;
        }
        bool micPrmMatched = false;
        for (unsigned mi = 0; mi < 3u; ++mi) {
            if (micClockTokens[mi] && answer.token == micClockTokens[mi] && answer.src_port == TB520FU_GPR_PORT_PRM) {
                printf("TB520FU audio: prm mic[%u] response kind=%d opcode=0x%x status=0x%x\n",
                       mi, kind, answer.opcode, answer.status);
                const bool response = (kind == Tb520fuArPrmDone && answer.opcode == TB520FU_AR_OP_PRM_REQUEST_DONE) ||
                    (kind == Tb520fuArBasicResult && answer.result_opcode == TB520FU_AR_OP_PRM_REQUEST);
                if (response && !answer.status) micClockReady |= 1u << mi;
                micPrmMatched = true;
                break;
            }
        }
        if (micPrmMatched) continue;
        const uint32_t activeStep = graph.step;
        const uint32_t prevReadDone = graph.read_done;
        if (tb520fu_graph_packet(&graph, packet, length) < 0) {
            lastError = Tb520fuAudioErrorGraph;
            native_tb520fu_audio_stats[9] = (int32_t)graph.step;
            native_tb520fu_audio_stats[10] = (int32_t)graph.last_status;
            printf("TB520FU audio: graph refused step %u status 0x%x\n", activeStep, graph.last_status);
            tb520fu_audio_note("graph stopped at step %u status 0x%x\n", graph.step, graph.last_status);
        } else {
            if (graph.read_done != prevReadDone && !graph.discard_completed && (streamMask & 2u) &&
                playbackMap && sharedHeader && answer.address >= sharedDspAddress) {
                const uint64_t dmaOff = answer.address - sharedDspAddress;
                if (dmaOff >= TB520FU_AUDIO_SHARED_BYTES && dmaOff < 2u * TB520FU_AUDIO_SHARED_BYTES &&
                    dmaOff % TB520FU_AUDIO_CHUNK_BYTES == 0 &&
                    dmaOff + TB520FU_AUDIO_CHUNK_BYTES <= playbackMap->getLength()) {
                    const uintptr_t srcVa = playbackMap->getVirtualAddress() + (uintptr_t)dmaOff;
                    uint64_t ctr = 0;
                    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
                    const uintptr_t line = 4u << ((ctr >> 16) & 15u);
                    for (uintptr_t at = srcVa & ~(line - 1u); at < srcVa + TB520FU_AUDIO_CHUNK_BYTES; at += line)
                        __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
                    __asm__ volatile("dsb sy" ::: "memory");
                    const int rc = tb520fu_capture_publish(sharedHeader,
                        reinterpret_cast<const volatile uint8_t *>(srcVa), answer.offset, answer.data_bytes,
                        options.captureChannels, options.captureBits);
                    if (rc) ++captureDrops;
                }
            }
            native_tb520fu_audio_stats[9] = (int32_t)graph.step;
            native_tb520fu_audio_stats[10] = (int32_t)graph.last_status;
        }
    }
}

void Tb520fuAudioDevice::tickOnce()
{
    const uint64_t now = nowUs();
    IOLockLock(stateLock);
    native_tb520fu_audio_stats[1] = (int32_t)options.stage;
    if (link) {
        const uint32_t epoch = __atomic_load_n(&linkEpoch, __ATOMIC_ACQUIRE);
        if (!graph.gpr.sent) {
            graphLinkEpoch = epoch;
        } else if (epoch != graphLinkEpoch && graph.step != Tb520fuGraphFailed) {
            // The old DSP mapping may no longer exist. Keep its host buffer reserved.
            graph.waiting = 0;
            graph.step = Tb520fuGraphFailed;
            graph.last_error = Tb520fuAudioErrorLink;
            graph.failures++;
        }
        // Start command deadlines only when the remote GLINK channel can answer.
        uint64_t tickNow = now;
        if (graph.step != Tb520fuGraphFailed && linkReady()) {
            if (graphConfig.tdm.interface == 1u && graphConfig.tdm.ws_source == 1u &&
                !speakerClockToken && graph.step != Tb520fuGraphSpfProbe)
                requestSpeakerClock();
            if (options.enableCapture && !micClockSent && graph.step != Tb520fuGraphSpfProbe)
                requestMicClocks();
            serviceRing();
            (void)tb520fu_graph_timeout(&graph, tickNow);
            bool holdForMicHw = false;
            if (options.enableCapture && graph.step == Tb520fuGraphMicPrepare && !graph.waiting && !micHwInitDone) {
                if (micClockReady == 7u) {
                    initMicHardware();
                    tickNow = nowUs();
                } else {
                    holdForMicHw = true;
                }
            }
            if (!holdForMicHw)
                (void)tb520fu_graph_pump(&graph, tickNow);
        }
        if (graph.step == Tb520fuGraphFailed) {
            silenceAmps();
            lastError = graph.last_error ? graph.last_error : Tb520fuAudioErrorGraph;
            native_tb520fu_audio_stats[15] = (int32_t)lastError;
            static uint32_t reportedStep = 0xffffffffu;
            if (reportedStep != graph.step) {
                reportedStep = graph.step;
                printf("TB520FU audio: graph failed err=0x%x status=0x%x timeouts=%u rx=%u foreign=%u\n",
                       lastError, graph.last_status, graph.timeouts, graph.gpr.received, graph.foreign);
                if (graph.data_completion)
                    printf("TB520FU audio: outstanding PCM result=%d token=%u addr=0x%llx handle=0x%x bytes=%u\n",
                           graph.data_completion, graph.token, (unsigned long long)graph.data_address,
                           graph.handle, graph.data_bytes);
                tb520fu_audio_note("graph failed status=0x%x timeouts=%u\n", graph.last_status, graph.timeouts);
            }
        }
        native_tb520fu_audio_stats[6] = (int32_t)graph.gpr.sent;
        native_tb520fu_audio_stats[7] = (int32_t)graph.answers;
        native_tb520fu_audio_stats[8] = (int32_t)graph.timeouts;
        native_tb520fu_audio_stats[9] = (int32_t)graph.step;
        native_tb520fu_audio_stats[10] = (int32_t)graph.last_status;
        native_tb520fu_audio_stats[13] = (int32_t)graph.write_done;
        native_tb520fu_audio_stats[14] = (int32_t)graph.read_done;
        if (graph.step == Tb520fuGraphRunning)
            stage = graph.config.map_buffer ? Tb520fuAudioStreaming : Tb520fuAudioGraphOpen;
        if (stage == Tb520fuAudioStreaming && graph.step == Tb520fuGraphRunning) {
            enablePlaybackAmps(tickNow);
            if (options.enableCapture && !micHwInitDone && micClockReady == 7u) {
                initMicHardware();
                tickNow = nowUs();
            }
            pumpCaptureReads(tickNow);
        }
    }
    /* Sampled outside the link branch so a dropped GLINK channel cannot hide the ring's state. */
    native_tb520fu_audio_client[13] = sharedHeader ? (int32_t)sharedHeader->produced : -1;
    native_tb520fu_audio_client[14] = sharedHeader ? (int32_t)sharedHeader->consumed : -1;
    native_tb520fu_audio_client[15] = (int32_t)streamMask;
    for (unsigned i = 0; i < 8u; ++i)
        native_tb520fu_audio_hal[i] = sharedHeader ? (int32_t)sharedHeader->reserved[i] : -1;
    IOLockUnlock(stateLock);
    native_tb520fu_audio_stats[0] = (int32_t)stage;
}

/* ------------------------------------ setup ---------------------------------- */

void tb520fu_audio_parse_options(Tb520fuAudioBootOptions *o)
{
    if (!o) return;
    memset(o, 0, sizeof *o);
    uint32_t value = 0;
    o->rate = 48000;
    o->speakerBits = 32;
    o->speakerChannels = 6;
    o->captureBits = 16;
    o->captureChannels = 2;
    o->micCh2 = TB520FU_MIC_DEFAULT_CH2;
    o->tdmInterface = 1;         // secondary: SECONDARY_TDM_RX_0
    o->tdmSd = 1;                // I2S_SD0 (1-based in AudioReach)
    o->tdmWs = 1;                // internal
    o->tdmParam = 1;
    o->gprDst = TB520FU_GPR_DOMAIN_ADSP;
    o->gprSrc = TB520FU_GPR_DOMAIN_APPS;
    if (!PE_parse_boot_argn("audio", &value, sizeof value)) return;   // default off
    o->stage = value > Tb520fuAudioStreaming ? Tb520fuAudioStreaming : value;
    uint32_t mic = 1u;
    (void)PE_parse_boot_argn("audio-mic", &mic, sizeof mic);
    o->enableCapture = (o->stage >= Tb520fuAudioGraphOpen && mic != 0u) ? 1u : 0u;
    uint32_t ch2 = TB520FU_MIC_DEFAULT_CH2;
    if (PE_parse_boot_argn("mic-ch2", &ch2, sizeof ch2) && ch2 >= 1u && ch2 <= 5u) {
        o->micCh2 = ch2;
    }
}

extern "C" void tb520fu_audio_report(void)
{
    printf("TB520FU audio: last-ready=%02x active=%02x\n", lastReadyMask, lapis_audio_active_mask);
    printf("TB520FU audio: stage=%d/%d amps=%d/%d wr=%d err=%x gpr=%d/%d/%d step=%d st=%x i2c=%d/%d playback-done=%d read-done=%d text=%s\n",
           native_tb520fu_audio_stats[0], native_tb520fu_audio_stats[1],
           native_tb520fu_audio_stats[2], native_tb520fu_audio_stats[3],
           native_tb520fu_audio_stats[4], (unsigned)native_tb520fu_audio_stats[5],
           native_tb520fu_audio_stats[6], native_tb520fu_audio_stats[7], native_tb520fu_audio_stats[8],
           native_tb520fu_audio_stats[9], (unsigned)native_tb520fu_audio_stats[10],
           native_tb520fu_audio_stats[11], native_tb520fu_audio_stats[12],
           native_tb520fu_audio_stats[13], native_tb520fu_audio_stats[14],
           native_tb520fu_audio_text);
    /* What user space asked for. open/close/map-refused locate a HAL that never attached;
     * start/commit locate one that attached but was never driven; produced/consumed show whether
     * the ring moved at all. */
    printf("TB520FU audio-client: open=%d close=%d died=%d attached=%d map=%d/%d status=%d start=%d stop=%d "
           "commit=%d/%d fetch=%d/%d volume=%d mute=%d text=%d unsup=%d produced=%d consumed=%d streams=%d owner=%s\n",
           native_tb520fu_audio_client[0], native_tb520fu_audio_client[1],
           native_tb520fu_audio_client[16], native_tb520fu_audio_client[17],
           native_tb520fu_audio_client[2], native_tb520fu_audio_client[3],
           native_tb520fu_audio_client[4], native_tb520fu_audio_client[5],
           native_tb520fu_audio_client[6], native_tb520fu_audio_client[7],
           native_tb520fu_audio_client[8], native_tb520fu_audio_client[18],
           native_tb520fu_audio_client[19], native_tb520fu_audio_client[9],
           native_tb520fu_audio_client[10], native_tb520fu_audio_client[11],
           native_tb520fu_audio_client[12], native_tb520fu_audio_client[13],
           native_tb520fu_audio_client[14], native_tb520fu_audio_client[15],
           native_tb520fu_audio_owner);
    /* The plugin's view of CoreAudio, sampled from the reserved words of the shared header by
     * tickOnce. An all-zero row means the bundle never reached a property query; a refused count
     * with a selector names the query that made CoreAudio drop the device. */
    printf("TB520FU audio-hal: has=%d size=%d data=%d startio=%d stopio=%d refused=%d last=0x%x\n",
           native_tb520fu_audio_hal[0], native_tb520fu_audio_hal[1],
           native_tb520fu_audio_hal[2], native_tb520fu_audio_hal[3],
           native_tb520fu_audio_hal[4], native_tb520fu_audio_hal[5],
           (unsigned)native_tb520fu_audio_hal[6]);
}

extern "C" void tb710fu_adsp_probe(void);
extern "C" void lapis_adsp_run(void);

bool Tb520fuAudioDevice::setup()
{
    IOLock *lock = IOLockAlloc();
    if (!lock) return false;
    stateLock = lock;
    stage = Tb520fuAudioOff;
    tb520fu_audio_parse_options(&options);
    native_tb520fu_audio_stats[1] = (int32_t)options.stage;
    if (!options.stage) {
        printf("TB520FU audio: not requested (add audio=1..4)\n");
        return false;
    }

    ringLock = IOSimpleLockAlloc();
    loop = IOWorkLoop::workLoop();
    tick = IOTimerEventSource::timerEventSource(this, &Tb520fuAudioDevice::onTick);
    if (!ringLock || !loop || !tick || loop->addEventSource(tick) != kIOReturnSuccess) return false;
    if (!bringUpAmps()) return false;
    if (options.stage >= Tb520fuAudioGraphOpen) {
        tb710fu_adsp_probe();
        const Tb710fuPowerLinkClient client = {&Tb520fuAudioDevice::linkState, &Tb520fuAudioDevice::linkReceive};
        link = tb710fu_power_link_acquire(kChannel, kMessage, 4, &client, this);
        if (!link) return false;
        lapis_adsp_run();
    }
    if (options.stage == Tb520fuAudioGraphOpen && !startGraph(false)) return false;
    native_tb520fu_audio_stats[0] = (int32_t)stage;
    {
        // Is IOAudioFamily in this kernel? A name lookup, not a symbol: this archive stays free of
        // the family's link symbols either way, and a HAL plugin can read the answer from status.
        const OSSymbol *name = OSSymbol::withCString("IOAudioDevice");
        if (name) {
            ioAudioFamily = OSMetaClass::getMetaClassWithName(name) != nullptr;
            name->release();
        }
        printf("TB520FU audio: IOAudioFamily device class %s; serving through IOService + IOUserClient\n",
               ioAudioFamily ? "present" : "absent");
    }
    OSNumber *magic = OSNumber::withNumber((unsigned long long)TB520FU_AUDIO_ABI_MAGIC, 32);
    if (magic) { setProperty(TB520FU_AUDIO_PROPERTY, magic); magic->release(); }
    OSNumber *stageNumber = OSNumber::withNumber((unsigned long long)stage, 32);
    if (stageNumber) { setProperty("tb520fu-audio-stage", stageNumber); stageNumber->release(); }
    OSString *format = OSString::withCString(options.enableCapture
        ? "speaker TDM secondary; diagnostic TX3 capture graph"
        : "speaker TDM secondary");
    if (format) { setProperty("tb520fu-audio-format", format); format->release(); }
    tb520fu_audio_note("stage %u up\n", stage);
    return true;
}
