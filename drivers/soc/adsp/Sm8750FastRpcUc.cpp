// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <Sm8750SmmuLock.h>
#include "CdspStage1.h"
#include "ErhaiCdspBoard.h"
#include "FastRpcAbi.h"
#include "FastRpcArbiter.h"
#include "FastRpcDspQueue.h"
#include "FastRpcInitMem.h"
#include "FastRpcWire.h"

extern "C" bool sm8750_cdsp_snapshot(uint32_t *state, uint64_t *generation, bool *handed,
                                     bool *versionAgreed, bool *channelUp);
extern "C" bool sm8750_cdsp_request_on_demand(void);
extern "C" uint64_t sm8750_adsp_now_ms(void);
extern "C" int sm8750_cdsp_assign_mem(uint64_t phys, uint64_t size, bool toCdsp);
extern "C" int sm8750_cdsp_glink_send(const void *data, uint32_t bytes);
extern "C" void sm8750_cdsp_glink_register_rx(void (*cb)(uint64_t generation, const uint8_t *data, uint32_t bytes));
extern "C" int sm8750_cdsp_power_control(uint32_t sessionId, uint32_t req, uint32_t perfLevel,
                                         uint32_t latencyUs, uint32_t *outActiveLevel,
                                         uint32_t *outVoteCount, uint32_t *outIdleSuspended,
                                         uint32_t *outStateFlags);
extern "C" void sm8750_cdsp_power_release_session(uint32_t sessionId);
extern "C" bool sm8750_cdsp_power_begin_invoke(void);
extern "C" void sm8750_cdsp_power_end_invoke(void);
extern "C" void sm8750_cdsp_register_ssr_cb(void (*onFault)(uint64_t faultGen),
                                            void (*onRebuilt)(uint64_t newGen));
extern "C" int sm8750_cdsp_trigger_ssr(uint64_t *outNewGen, uint32_t *outRestarts,
                                       uint32_t *outOnline, uint32_t *outPhase);
extern "C" boolean_t pmap_valid_address(uint64_t);

namespace {

constexpr uint64_t kAppsSmmuPhys = 0x15000000ULL;
constexpr uint32_t kAppsSmmuSize = 0x100000u;
constexpr uint32_t kCdspSmmuTag = 0x43445350u; // "CDSP"
constexpr uint32_t kIovaBase = 0x20000000u;
constexpr uint32_t kIovaWindowBytes = 256u * 1024u * 1024u; // 256 MiB (1 L1 + 1 L2 + 128 L3 = 130 pages)
constexpr uint32_t kTablePages = 130u;
constexpr uint32_t kMaxMappings = 64u;
constexpr uint32_t kMaxMapBytes = 128u * 1024u * 1024u;
constexpr uint32_t kMaxSidsPerCb = 16u;
constexpr uint32_t kPageBytes = 4096u;
constexpr uint32_t kMaxRpcWaiters = 64u;
constexpr uint32_t kDefaultRpcTimeoutMs = 5000u;
constexpr uint32_t kMaxRpcTimeoutMs = 10000u;
constexpr uint32_t kAsyncMaxInflight = 14u;
constexpr uint32_t kAsyncCompletionCap = 32u;

IOLock *gArbiterLock = nullptr;
fastrpc::MultiSessionArbiter *gArbiter = nullptr;
uint32_t gNextSessionId = 1u;

struct RpcWaiter {
    bool active = false;
    bool done = false;
    bool isAsync = false;
    bool aborted = false;
    uint32_t ownerSessionId = 0;
    void *wakeAddr = nullptr;
    uint64_t ctx = 0;
    uint64_t generation = 0;
    int32_t dspRet = 0;
    uint64_t doneUs = 0;
};

uint64_t nowUs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ull;
}

IOLock *gRpcLock = nullptr;
RpcWaiter gWaiters[kMaxRpcWaiters]{};
uint64_t gRpcSerial = 1u;

void ensureGlobalsInit() {
    if (!gArbiterLock) gArbiterLock = IOLockAlloc();
    if (!gRpcLock) gRpcLock = IOLockAlloc();
    if (!gArbiter && gArbiterLock) {
        IOLockLock(gArbiterLock);
        if (!gArbiter) gArbiter = new fastrpc::MultiSessionArbiter();
        IOLockUnlock(gArbiterLock);
    }
}

void cdspFastRpcRxDispatch(uint64_t generation, const uint8_t *data, uint32_t bytes) {
    uint64_t ctx = 0;
    int32_t retval = 0;
    if (!frpc_response(data, bytes, &ctx, &retval)) {
        IOLog("Sm8750FastRpc: rx short packet len=%u\n", bytes);
        return;
    }
    if (ctx == FRPC_DSP_PD_NOTIFY_CTX) {
        IOLog("Sm8750FastRpc: rx PD notify len=%u ret=%d\n", bytes, retval);
        return;
    }
    if (!gRpcLock) return;
    bool matched = false;
    IOLockLock(gRpcLock);
    for (uint32_t i = 0; i < kMaxRpcWaiters; ++i) {
        if (gWaiters[i].active && !gWaiters[i].done && gWaiters[i].ctx == ctx && gWaiters[i].generation == generation) {
            gWaiters[i].dspRet = retval;
            gWaiters[i].doneUs = nowUs();
            __atomic_store_n(&gWaiters[i].done, true, __ATOMIC_RELEASE);
            void *target = gWaiters[i].isAsync ? gWaiters[i].wakeAddr : static_cast<void *>(&gWaiters[i]);
            if (target) IOLockWakeup(gRpcLock, target, false);
            matched = true;
            break;
        }
    }
    IOLockUnlock(gRpcLock);
    if (!matched) {
        IOLog("Sm8750FastRpc: rx unmatched len=%u ctx=%#llx ret=%d\n", bytes, (unsigned long long)ctx, retval);
    }
}

void cdspOnSsrFault(uint64_t faultGen) {
    if (!gRpcLock) return;
    uint32_t aborted = 0u;
    const uint64_t tNow = nowUs();
    IOLockLock(gRpcLock);
    for (uint32_t i = 0; i < kMaxRpcWaiters; ++i) {
        if (gWaiters[i].active && !gWaiters[i].done && gWaiters[i].generation <= faultGen) {
            gWaiters[i].aborted = true;
            gWaiters[i].dspRet = -ESHUTDOWN;
            gWaiters[i].doneUs = tNow;
            __atomic_store_n(&gWaiters[i].done, true, __ATOMIC_RELEASE);
            void *target = gWaiters[i].isAsync ? gWaiters[i].wakeAddr : static_cast<void *>(&gWaiters[i]);
            if (target) IOLockWakeup(gRpcLock, target, false);
            ++aborted;
        }
    }
    IOLockUnlock(gRpcLock);
    IOLog("Sm8750FastRpc: SSR fault gen=%llu aborted %u in-flight RPC(s)\n",
          (unsigned long long)faultGen, aborted);
}

void metaZero(uint8_t *p, uint32_t n) { bzero(p, n); }
void metaPut32(uint8_t *p, uint32_t v) { frpc_put(p, v, 4); }
void metaPut64(uint8_t *p, uint64_t v) { frpc_put(p, v, 8); }
constexpr FrpcWriter kMetaWriter = {metaZero, metaPut32, metaPut64};

void cleanCacheRange(const void *ptr, size_t bytes) {
    uint64_t ctr = 0;
    asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4u) << ((ctr >> 16) & 15u);
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + bytes;
    for (uintptr_t at = start; at < end; at += line) {
        asm volatile("dc cvac, %0" :: "r"(at) : "memory");
    }
    asm volatile("dsb sy" ::: "memory");
}

[[maybe_unused]] void cleanInvalidateCacheRange(const void *ptr, size_t bytes) {
    uint64_t ctr = 0;
    asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4u) << ((ctr >> 16) & 15u);
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + bytes;
    for (uintptr_t at = start; at < end; at += line) {
        asm volatile("dc civac, %0" :: "r"(at) : "memory");
    }
    asm volatile("dsb sy" ::: "memory");
}

struct CdspSmmuBackend {
    struct SmrSave {
        uint32_t slot = 0;
        uint32_t oldSmr = 0;
        uint32_t oldS2cr = 0;
        uint32_t desired = 0;
    };
    struct PinEntry {
        uint64_t pa = 0;
        uint32_t refs = 0;
    };

    IOMemoryMap *mmuMap = nullptr;
    uintptr_t mmuBase = 0;
    uint64_t *tableVa = nullptr;
    uint32_t tablePages = 0;
    uint32_t hwBanks = 0;
    uint32_t hwBank = 0;
    uint32_t cbOffset = 0;
    uint32_t nMatches = 0;
    uint32_t nWritten = 0;
    SmrSave matches[kMaxSidsPerCb]{};
    bool bankBound = false;
    PinEntry *pins = nullptr;
    uint32_t pinCap = 0;
    uint32_t pinUnique = 0;
    uint64_t totalPins = 0;

    uint32_t rd(uint32_t off) const {
        uint32_t value = 0;
        asm volatile("ldr %w0, [%1]" : "=r"(value) : "r"(mmuBase + off) : "memory");
        return value;
    }
    void wr(uint32_t off, uint32_t val) const {
        asm volatile("str %w0, [%1]\n dsb sy" :: "r"(val), "r"(mmuBase + off) : "memory");
    }

    bool openMmio(uint32_t &idr2Out) {
        if (mmuMap && mmuBase) {
            idr2Out = rd(sm8750wifi::iova::kIdr2);
            return true;
        }
        IODeviceMemory *memory = IODeviceMemory::withRange(kAppsSmmuPhys, kAppsSmmuSize);
        mmuMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        mmuBase = mmuMap ? mmuMap->getVirtualAddress() : 0;
        if (!mmuBase) {
            if (mmuMap) {
                mmuMap->release();
                mmuMap = nullptr;
            }
            return false;
        }
        idr2Out = rd(sm8750wifi::iova::kIdr2);
        return true;
    }

    void closeMmio() {
        if (mmuMap) {
            mmuMap->release();
            mmuMap = nullptr;
            mmuBase = 0;
        }
        if (pins) {
            IOFreeData(pins, pinCap * sizeof(PinEntry));
            pins = nullptr;
            pinCap = 0;
            pinUnique = 0;
            totalPins = 0;
        }
    }

    bool globalSyncLocked() const {
        using namespace sm8750wifi::iova;
        wr(kTlbiAllNsNh, ~0u);
        wr(kTlbGSync, ~0u);
        const uint64_t deadline = sm8750_adsp_now_ms() + 100u;
        while (rd(kTlbGStatus) & 1u) {
            if (sm8750_adsp_now_ms() >= deadline) return false;
        }
        return true;
    }

    bool rollbackLocked() {
        using namespace sm8750wifi::iova;
        if (bankBound) {
            for (uint32_t i = nWritten; i > 0; --i) {
                const SmrSave &m = matches[i - 1u];
                const uint32_t restoreSmr = (m.oldSmr >> 31) ? m.oldSmr : (m.oldSmr & ~0x80000000u);
                wr(smrOffset(m.slot), restoreSmr);
                if (rd(smrOffset(m.slot)) != restoreSmr) return false;
                // Free SMR slots on QHEE-trapped Apps SMMU hold illegal S2CR baselines
                // (e.g. 0x0300006e: type=0, bank=110 >= banks, or type=3 reserved).
                // Only restore S2CR for previously valid SMRs whose saved S2CR is legal.
                if ((m.oldSmr >> 31) != 0u && cdsp::s2crRestorable(m.oldS2cr, hwBanks)) {
                    wr(s2crOffset(m.slot), m.oldS2cr);
                    if (rd(s2crOffset(m.slot)) != m.oldS2cr) return false;
                }
            }
            if (!globalSyncLocked()) return false;
            wr(cbOffset + kCbSctlr, 0u);
            if (rd(cbOffset + kCbSctlr) & kSctlrM) return false;
            wr(cbOffset + kCbTtbr0Lo, 0u);
            wr(cbOffset + kCbTtbr0Hi, 0u);
            bankBound = false;
        }
        nWritten = 0;
        return true;
    }

    bool verify(unsigned cb, const cdsp::Stream *streams, uint64_t tablePa, unsigned pages) {
        using namespace sm8750wifi::iova;
        if (!mmuBase || !tableVa || !streams || bankBound) return false;
        uint32_t sids[kMaxSidsPerCb]{};
        uint32_t sidCount = 0;
        for (const auto &s : cdsp::streams) {
            if (s.context != cb) continue;
            if (s.ambiguous || sidCount >= kMaxSidsPerCb) return false;
            sids[sidCount++] = s.sid;
        }
        if (!sidCount) return false;

        tablePages = pages;
        cleanCacheRange(tableVa, static_cast<size_t>(pages) * kPageBytes);

        Sm8750AppsSmmuGuard guard(kCdspSmmuTag);
        if (!guard.held) return false;

        const uint32_t id0 = rd(kIdr0), id1 = rd(kIdr1), id2 = rd(kIdr2);
        const uint32_t groups = id0 & 255u, banks = id1 & 255u, numPages = 2u << ((id1 >> 28) & 7u);
        const uint32_t oas = idr2Oas(id2);
        if (!(id0 & kIdr0S1ts) || !(id2 & kIdr2Ptfs4k) || (id1 >> 31) || !groups || banks < 2u ||
            banks > 128u || (numPages + banks) * kPageBytes > kAppsSmmuSize || oas != 1u) {
            return false;
        }
        hwBanks = banks;

        bool used[128]{};
        bool covered[kMaxSidsPerCb]{};
        uint32_t freeSlots[kMaxSidsPerCb]{};
        uint32_t nFree = 0;
        nMatches = 0;
        nWritten = 0;

        for (uint32_t i = 0; i < groups; ++i) {
            const uint32_t smr = rd(smrOffset(i)), s2cr = rd(s2crOffset(i));
            if (!(smr >> 31)) {
                if (nFree < sidCount) freeSlots[nFree++] = i;
                continue;
            }
            const uint32_t type = (s2cr >> 16) & 3u, assigned = s2cr & 255u, mask = (smr >> 16) & 0x7fffu;
            if (type == 0u && assigned < banks) used[assigned] = true;
            uint32_t hit = 0;
            for (uint32_t j = 0; j < sidCount; ++j) {
                if ((sids[j] ^ smr) & 0x7fffu & ~mask) continue;
                if (covered[j]) return false;
                covered[j] = true;
                ++hit;
            }
            if (!hit) continue;
            if (hit != (1u << __builtin_popcount(mask)) || nMatches >= kMaxSidsPerCb ||
                (type == 0u && (assigned >= banks || (rd((numPages + assigned) * kPageBytes) & kSctlrM)))) {
                return false;
            }
            matches[nMatches++] = {i, smr, s2cr, smr};
        }
        for (uint32_t i = 0; i < sidCount; ++i) {
            if (covered[i]) continue;
            if (!nFree || nMatches >= kMaxSidsPerCb) return false;
            const uint32_t slot = freeSlots[--nFree];
            matches[nMatches++] = {slot, rd(smrOffset(slot)), rd(s2crOffset(slot)), 0x80000000u | sids[i]};
        }

        const uint32_t firstS1 = (id1 >> 16) & 255u;
        bool foundBank = false;
        for (uint32_t b = banks - 1u; b-- > firstS1;) {
            if (used[b] || (rd((numPages + b) * kPageBytes) & kSctlrM)) continue;
            hwBank = b;
            cbOffset = (numPages + b) * kPageBytes;
            foundBank = true;
            break;
        }
        if (!foundBank) return false;

        bankBound = true;
        wr(cba2rOffset(hwBank), 1u);
        wr(cbarOffset(hwBank), kCbarStage1);
        wr(cbOffset + kCbTcr2, tcr2Window(oas));
        wr(cbOffset + kCbTcr, kTcrCoherent);
        wr(cbOffset + kCbTtbr0Lo, static_cast<uint32_t>(tablePa));
        wr(cbOffset + kCbTtbr0Hi, ttbr0Hi(tablePa, hwBank));
        wr(cbOffset + kCbTtbr1Lo, 0u);
        wr(cbOffset + kCbTtbr1Lo + 4u, 0u);
        wr(cbOffset + kCbContextIdr, 0u);
        wr(cbOffset + kCbMair0, kMair0Coherent);
        wr(cbOffset + kCbMair1, 0u);
        wr(cbOffset + kCbTlbiAll, ~0u);
        wr(cbOffset + kCbTlbSync, ~0u);
        const uint64_t deadline = sm8750_adsp_now_ms() + 100u;
        while (rd(cbOffset + kCbTlbStatus) & 1u) {
            if (sm8750_adsp_now_ms() >= deadline) {
                (void)rollbackLocked();
                return false;
            }
        }
        if (const uint32_t fsr = rd(cbOffset + kCbFsr) & kFsrFaults) wr(cbOffset + kCbFsr, fsr);
        wr(cbOffset + kCbSctlr, kSctlrWindow);
        if ((rd(cbOffset + kCbSctlr) & kSctlrRequired) != kSctlrRequired ||
            rd(cba2rOffset(hwBank)) != 1u || rd(cbarOffset(hwBank)) != kCbarStage1 ||
            rd(cbOffset + kCbTtbr0Lo) != static_cast<uint32_t>(tablePa) ||
            rd(cbOffset + kCbTtbr0Hi) != ttbr0Hi(tablePa, hwBank) ||
            (rd(cbOffset + kCbTcr2) & 7u) != oas || rd(cbOffset + kCbTcr) != kTcrCoherent ||
            rd(cbOffset + kCbMair0) != kMair0Coherent) {
            (void)rollbackLocked();
            return false;
        }
        for (uint32_t i = 0; i < nMatches; ++i) {
            const SmrSave &m = matches[i];
            if (rd(smrOffset(m.slot)) != m.oldSmr || rd(s2crOffset(m.slot)) != m.oldS2cr) {
                (void)rollbackLocked();
                return false;
            }
            ++nWritten;
            wr(s2crOffset(m.slot), hwBank);
            if (m.oldSmr != m.desired) wr(smrOffset(m.slot), m.desired);
            if ((rd(s2crOffset(m.slot)) & 0x300ffu) != hwBank || rd(smrOffset(m.slot)) != m.desired) {
                (void)rollbackLocked();
                return false;
            }
        }
        if (!globalSyncLocked()) {
            (void)rollbackLocked();
            return false;
        }
        IOLog("Sm8750FastRpc: bound compute-cb %u -> Apps SMMU bank %u (%u SMRs, table PA %#llx)\n",
              cb, hwBank, nMatches, (unsigned long long)tablePa);
        return true;
    }

    static uint32_t hashPa(uint64_t pa, uint32_t mask) {
        return static_cast<uint32_t>(((pa >> 12) * 0x9e3779b97f4a7c15ull) >> 32) & mask;
    }

    bool growPinTable(uint32_t newCap) {
        if (newCap > 131072u) return false;
        auto *next = static_cast<PinEntry *>(IOMallocZeroData(newCap * sizeof(PinEntry)));
        if (!next) return false;
        const uint32_t mask = newCap - 1u;
        for (uint32_t i = 0; i < pinCap; ++i) {
            if (!pins[i].refs) continue;
            uint32_t idx = hashPa(pins[i].pa, mask);
            while (next[idx].refs) idx = (idx + 1u) & mask;
            next[idx] = pins[i];
        }
        if (pins) IOFreeData(pins, pinCap * sizeof(PinEntry));
        pins = next;
        pinCap = newCap;
        return true;
    }

    bool pin(uint64_t pa) {
        if ((pa & (kPageBytes - 1u)) || pa < 0x80000000ull || pa >= (1ull << 36) ||
            !pmap_valid_address(pa)) return false;
        if (pinCap) {
            const uint32_t mask = pinCap - 1u;
            uint32_t idx = hashPa(pa, mask);
            while (pins[idx].refs) {
                if (pins[idx].pa == pa) {
                    ++pins[idx].refs;
                    ++totalPins;
                    return true;
                }
                idx = (idx + 1u) & mask;
            }
            if ((pinUnique + 1u) * 10u < pinCap * 7u) {
                pins[idx] = {pa, 1u};
                ++pinUnique;
                ++totalPins;
                return true;
            }
        }
        const uint32_t newCap = pinCap ? pinCap * 2u : 1024u;
        if (!growPinTable(newCap)) return false;
        const uint32_t mask = pinCap - 1u;
        uint32_t idx = hashPa(pa, mask);
        while (pins[idx].refs) idx = (idx + 1u) & mask;
        pins[idx] = {pa, 1u};
        ++pinUnique;
        ++totalPins;
        return true;
    }

    void unpin(uint64_t pa) {
        if (!pinCap || !pins) return;
        const uint32_t mask = pinCap - 1u;
        uint32_t idx = hashPa(pa, mask);
        while (pins[idx].refs) {
            if (pins[idx].pa == pa) {
                --pins[idx].refs;
                if (totalPins) --totalPins;
                if (!pins[idx].refs) {
                    if (pinUnique) --pinUnique;
                    uint32_t hole = idx;
                    uint32_t cur = (hole + 1u) & mask;
                    while (pins[cur].refs) {
                        const uint32_t ideal = hashPa(pins[cur].pa, mask);
                        if (((hole - ideal) & mask) < ((cur - ideal) & mask)) {
                            pins[hole] = pins[cur];
                            hole = cur;
                        }
                        cur = (cur + 1u) & mask;
                    }
                    pins[hole] = {0u, 0u};
                }
                return;
            }
            idx = (idx + 1u) & mask;
        }
    }

    bool sync(unsigned, uint64_t start, uint64_t length) {
        using namespace sm8750wifi::iova;
        if (!mmuBase || !bankBound || !tableVa || !length) return false;
        const uint64_t firstIdx = (start - kIovaBase) >> 12;
        const uint64_t pageCount = length >> 12;
        const uint64_t l3Offset = (1u + 1u) * 512u;
        if (firstIdx + pageCount <= (kTablePages - 2u) * 512u) {
            cleanCacheRange(&tableVa[l3Offset + firstIdx], static_cast<size_t>(pageCount) * sizeof(uint64_t));
        } else {
            cleanCacheRange(tableVa, static_cast<size_t>(tablePages) * kPageBytes);
        }
        wr(cbOffset + kCbTlbiAll, ~0u);
        wr(cbOffset + kCbTlbSync, ~0u);
        const uint64_t deadline = sm8750_adsp_now_ms() + 100u;
        while (rd(cbOffset + kCbTlbStatus) & 1u) {
            if (sm8750_adsp_now_ms() >= deadline) return false;
        }
        return true;
    }

    bool detached(unsigned cb) {
        if (!bankBound) return true;
        Sm8750AppsSmmuGuard guard(kCdspSmmuTag);
        if (!guard.held) return false;
        const bool ok = rollbackLocked();
        if (ok) {
            IOLog("Sm8750FastRpc: detached compute-cb %u (SMMU bank %u, remaining pins %llu)\n",
                  cb, hwBank, (unsigned long long)totalPins);
        }
        return ok;
    }
};

struct LiveMapping {
    bool active = false;
    uint32_t mapId = 0;
    uint32_t flags = 0;
    uint32_t pageOffset = 0;
    uint32_t busyCount = 0;
    uint64_t length = 0;
    uint64_t alignedBytes = 0;
    IOMemoryDescriptor *desc = nullptr;
    cdsp::Stage1<CdspSmmuBackend, kMaxMappings>::Mapping smmu{};
};

} // namespace

class Sm8750FastRpc : public IOService {
    OSDeclareDefaultStructors(Sm8750FastRpc);
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        ensureGlobalsInit();
        sm8750_cdsp_glink_register_rx(cdspFastRpcRxDispatch);
        sm8750_cdsp_register_ssr_cb(cdspOnSsrFault, nullptr);
        setProperty("IOUserClientClass", "Sm8750FastRpcUserClient");
        setProperty("CdspVerified", ERHAI_CDSP_VERIFIED ? kOSBooleanTrue : kOSBooleanFalse);
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(Sm8750FastRpc, IOService)

extern "C" void erhai_fastrpc_publish(IOService *provider) {
    if (!ERHAI_CDSP_VERIFIED || !provider) return;
    auto *svc = OSTypeAlloc(Sm8750FastRpc);
    if (!svc) return;
    if (svc->init() && svc->attach(provider)) {
        if (!svc->start(provider)) svc->detach(provider);
    }
    svc->release();
}

// IOKit UserClient for SM8750 Hexagon CDSP FastRPC.
// Remains fail-closed while ERHAI_CDSP_VERIFIED is zero so unverified builds
// never expose live CDSP hardware paths to userspace.
class Sm8750FastRpcUserClient : public IOUserClient {
    OSDeclareDefaultStructors(Sm8750FastRpcUserClient);
    IOLock *fLock = nullptr;
    task_t fTask = TASK_NULL;
    bool fEntitled = false;
    bool fDead = false;
    bool fAttached = false;
    uint32_t fSessionId = 0;
    uint32_t fComputeCb = 0;
    uint32_t fClientId = 0;
    uint32_t fPd = FrpcPdUser;
    uint64_t fAttachGen = 0;
    uint32_t fNextMapId = 1u;
    uint32_t fActiveMappings = 0;
    uint32_t fActiveInvokes = 0;
    uint64_t fMappedBytes = 0;

    CdspSmmuBackend *fSmmuBackend = nullptr;
    cdsp::Stage1<CdspSmmuBackend, kMaxMappings> *fStage1 = nullptr;
    IOBufferMemoryDescriptor *fTableDesc = nullptr;
    IOBufferMemoryDescriptor *fCtrlDesc = nullptr;
    uint8_t *fCtrlPage = nullptr;
    cdsp::Stage1<CdspSmmuBackend, kMaxMappings>::Mapping fCtrlMap{};
    fastrpc::MetaSlotPool fMetaSlots{};
    IOBufferMemoryDescriptor *fInitMemDesc = nullptr;
    cdsp::Stage1<CdspSmmuBackend, kMaxMappings>::Mapping fInitMemMap{};
    uint64_t fInitMemPa = 0;
    uint32_t fInitMemBytes = 0;
    bool fInitMemAssigned = false;
    LiveMapping fMaps[kMaxMappings]{};

    struct AsyncJobRes {
        bool active = false;
        uint64_t ticket = 0;
        uint64_t wireCtx = 0;
        uint64_t deadlineUs = 0;
        uint32_t metaSlot = 0;
        uint32_t argCount = 0;
        int argSlots[SM8750_FASTRPC_MAX_ARGS]{};
    };
    fastrpc::DspQueue<kAsyncMaxInflight, kAsyncCompletionCap> fDspQueue{};
    AsyncJobRes fAsyncRes[kAsyncMaxInflight]{};
    bool fAsyncReady = false;
    uint32_t fAsyncWakeTag = 0;

    bool ensureSmmuLocked() {
        if (fStage1) return true;
        if (!fComputeCb) return false;
        auto *backend = new CdspSmmuBackend();
        if (!backend) return false;
        uint32_t idr2 = 0;
        if (!backend->openMmio(idr2)) {
            delete backend;
            return false;
        }
        auto *tableDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
            kTablePages * kPageBytes, 0x0000000ffffff000ULL);
        if (!tableDesc || tableDesc->prepare() != kIOReturnSuccess) {
            if (tableDesc) tableDesc->release();
            backend->closeMmio();
            delete backend;
            return false;
        }
        IOByteCount segLen = 0;
        const uint64_t tablePa = tableDesc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        auto *tableVa = static_cast<uint64_t *>(tableDesc->getBytesNoCopy());
        auto *stage1 = new cdsp::Stage1<CdspSmmuBackend, kMaxMappings>(*backend);
        backend->tableVa = tableVa;
        const bool ok = stage1 && tableVa && tablePa && segLen >= kTablePages * kPageBytes &&
                        stage1->prepare(fComputeCb, idr2, kIovaBase, kIovaWindowBytes,
                                        tableVa, tablePa, kTablePages);
        if (!ok) {
            if (stage1) {
                (void)stage1->detach();
                delete stage1;
            }
            tableDesc->complete();
            tableDesc->release();
            backend->closeMmio();
            delete backend;
            IOLog("Sm8750FastRpc: Stage1 prepare failed for cb %u (idr2=%#x pa=%#llx seg=%llu)\n",
                  fComputeCb, idr2, (unsigned long long)tablePa, (unsigned long long)segLen);
            return false;
        }
        fSmmuBackend = backend;
        fTableDesc = tableDesc;
        fStage1 = stage1;
        return true;
    }

    bool ensureCtrlPageLocked() {
        if (fCtrlDesc && fCtrlPage) return true;
        if (!ensureSmmuLocked()) return false;
        const uint32_t totalBytes = fastrpc::kCtrlMetaPages * kPageBytes;
        auto *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
            totalBytes, 0x0000000ffffff000ULL);
        if (!desc || desc->prepare() != kIOReturnSuccess) {
            if (desc) desc->release();
            return false;
        }
        IOByteCount segLen = 0;
        const uint64_t pa = desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        auto *va = static_cast<uint8_t *>(desc->getBytesNoCopy());
        uint64_t pages[fastrpc::kCtrlMetaPages]{};
        for (uint32_t p = 0; p < fastrpc::kCtrlMetaPages; ++p) {
            pages[p] = pa + static_cast<uint64_t>(p) * kPageBytes;
        }
        cdsp::Stage1<CdspSmmuBackend, kMaxMappings>::Mapping mapping{};
        if (!va || !pa || segLen < totalBytes || !fStage1->map(pages, fastrpc::kCtrlMetaPages, mapping)) {
            desc->complete();
            desc->release();
            return false;
        }
        bzero(va, totalBytes);
        fCtrlDesc = desc;
        fCtrlPage = va;
        fCtrlMap = mapping;
        fMetaSlots.reset();
        return true;
    }

    bool allocInitMemLocked(uint32_t shellBytes, uint32_t requestedBytes, uint32_t attrs) {
        if (fInitMemDesc) return true;
        if (!ensureSmmuLocked()) return false;
        const uint32_t bytes = fastrpc::calcInitMemBytes(shellBytes, requestedBytes, attrs);
        const uint32_t pageCount = bytes / kPageBytes;
        // 1 MiB-aligned physically contiguous DMA buffer (36-bit PA) for CDSP UserPD init_mem.
        auto *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
            bytes, 0x0000000ffff00000ULL);
        if (!desc || desc->prepare() != kIOReturnSuccess) {
            IOLog("Sm8750FastRpc: allocInitMem contiguous alloc failed bytes=%u\n", bytes);
            if (desc) desc->release();
            return false;
        }
        IOByteCount segLen = 0;
        const uint64_t pa = desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        if (!fastrpc::isContiguousInitMemValid(pa, static_cast<uint64_t>(segLen), bytes)) {
            IOLog("Sm8750FastRpc: allocInitMem invalid contiguous range pa=%#llx segLen=%llu bytes=%u\n",
                  (unsigned long long)pa, (unsigned long long)segLen, bytes);
            desc->complete();
            desc->release();
            return false;
        }
        auto *pages = static_cast<uint64_t *>(IOMallocData(pageCount * sizeof(uint64_t)));
        if (!pages) {
            desc->complete();
            desc->release();
            return false;
        }
        for (uint32_t p = 0; p < pageCount; ++p) {
            pages[p] = pa + static_cast<uint64_t>(p) * kPageBytes;
        }
        cdsp::Stage1<CdspSmmuBackend, kMaxMappings>::Mapping mapping{};
        const bool mapped = fStage1->map(pages, pageCount, mapping, fastrpc::kInitMemAlignBytes, /*executable=*/true);
        IOFreeData(pages, pageCount * sizeof(uint64_t));
        if (!mapped) {
            IOLog("Sm8750FastRpc: allocInitMem Stage1 map failed bytes=%u pa=%#llx\n",
                  bytes, (unsigned long long)pa);
            desc->complete();
            desc->release();
            return false;
        }
        // Zero and clean CPU caches before handing init_mem IOVA to CDSP.
        // OPD2413 CDSP fastrpc DT node declares `qcom,non-secure-domain` with no `qcom,vmids`
        // (Apps SMMU Stage-1 governs compute-cb access; QHEE rejects MP_ASSIGN(HLOS->CDSP RWX)
        // on HLOS DRAM with x0=-2, x1=0x56), matching Linux drivers/misc/fastrpc.c.
        void *va = desc->getBytesNoCopy();
        bzero(va, bytes);
        cleanCacheRange(va, bytes);
        IOLog("Sm8750FastRpc: allocInitMem ready pa=%#llx iova=%#x bytes=%u (contiguous 1MiB-aligned RWX)\n",
              (unsigned long long)pa, mapping.iova, bytes);
        fInitMemDesc = desc;
        fInitMemMap = mapping;
        fInitMemPa = pa;
        fInitMemBytes = bytes;
        fInitMemAssigned = false;
        return true;
    }

    void releaseInitMemLocked(bool smmuDetached) {
        if (!fInitMemDesc) return;
        if (!smmuDetached && fStage1 && fInitMemMap.generation) {
            (void)fStage1->unmap(fInitMemMap);
        }
        fInitMemMap = {};
        if (fInitMemAssigned) {
            const int rc = sm8750_cdsp_assign_mem(fInitMemPa, fInitMemBytes, /*toCdsp=*/false);
            if (rc != 0) {
                // Hypervisor refused to return pages to HLOS: leak descriptor intentionally
                // so XNU VM never reclaims CDSP-owned physical pages (prevents EL2 SError).
                IOLog("Sm8750FastRpc: CRITICAL MP_ASSIGN(CDSP->HLOS) failed rc=%d pa=%#llx bytes=%u; quarantining init_mem\n",
                      rc, (unsigned long long)fInitMemPa, fInitMemBytes);
                fInitMemDesc = nullptr;
                fInitMemPa = 0;
                fInitMemBytes = 0;
                fInitMemAssigned = false;
                return;
            }
            fInitMemAssigned = false;
        }
        fInitMemDesc->complete();
        fInitMemDesc->release();
        fInitMemDesc = nullptr;
        fInitMemPa = 0;
        fInitMemBytes = 0;
    }

    IOReturn sendAndWaitRpcLocked(uint32_t pid, uint32_t tid, uint32_t pd, uint32_t handle, uint32_t sc,
                                  uint32_t metaIova, uint32_t metaSize, uint32_t timeoutMs,
                                  int32_t &outDspRet) {
        uint64_t gen = 0;
        if (!sm8750_cdsp_snapshot(nullptr, &gen, nullptr, nullptr, nullptr) || !gen) {
            return kIOReturnNotReady;
        }
        if (!gRpcLock) return kIOReturnNotReady;
        if (timeoutMs < 100u) timeoutMs = 100u;
        if (timeoutMs > kMaxRpcTimeoutMs) timeoutMs = kMaxRpcTimeoutMs;

        int wIdx = -1;
        uint64_t ctx = 0;
        IOLockLock(gRpcLock);
        for (uint32_t i = 0; i < kMaxRpcWaiters; ++i) {
            if (!gWaiters[i].active) {
                wIdx = static_cast<int>(i);
                const uint64_t seq = gRpcSerial++;
                ctx = (seq << 12) | ((static_cast<uint64_t>(i) + 1u) << 4) | (pd & 0xfu);
                gWaiters[i] = {true, false, false, false, fSessionId, nullptr, ctx, gen, 0, 0};
                break;
            }
        }
        IOLockUnlock(gRpcLock);
        if (wIdx < 0) return kIOReturnNoResources;

        FrpcInvoke msg{pid, tid, ctx, handle, sc, (static_cast<uint64_t>(fComputeCb) << 32) | metaIova, metaSize};
        uint8_t wire[FrpcInvokeBytes]{};
        if (!frpc_encode(wire, sizeof(wire), &msg)) {
            IOLockLock(gRpcLock);
            gWaiters[wIdx] = {};
            IOLockUnlock(gRpcLock);
            return kIOReturnBadArgument;
        }

        const int sendRc = sm8750_cdsp_glink_send(wire, sizeof(wire));
        if (sendRc != 0) {
            IOLockLock(gRpcLock);
            gWaiters[wIdx] = {};
            IOLockUnlock(gRpcLock);
            return kIOReturnNotReady;
        }

        ++fActiveInvokes;
        // Release session lock while waiting for CDSP GLINK reply so teardown/info doesn't deadlock.
        IOLockUnlock(fLock);

        /* Bounded short spin (350 us) avoids XNU IOLockSleepDeadline wakeup jitter on fast CDSP RPCs. */
        const uint64_t spinStart = nowUs();
        while (!__atomic_load_n(&gWaiters[wIdx].done, __ATOMIC_ACQUIRE)) {
            if (nowUs() - spinStart >= 350u) break;
            __asm__ volatile("yield" ::: "memory");
        }

        AbsoluteTime deadline = 0;
        clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);
        IOLockLock(gRpcLock);
        while (!gWaiters[wIdx].done) {
            if (IOLockSleepDeadline(gRpcLock, &gWaiters[wIdx], deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
                break;
            }
        }
        const bool completed = gWaiters[wIdx].done;
        const bool aborted = gWaiters[wIdx].aborted;
        const int32_t ret = gWaiters[wIdx].dspRet;
        gWaiters[wIdx] = {};
        IOLockUnlock(gRpcLock);

        IOLockLock(fLock);
        if (fActiveInvokes) --fActiveInvokes;
        if (aborted) return kIOReturnAborted;
        if (!completed) return kIOReturnTimeout;
        outDspRet = ret;
        return kIOReturnSuccess;
    }

    void sendInitReleaseLocked() {
        if (!fAttached || !fClientId || !fCtrlPage || !fCtrlMap.iova) return;
        const uint32_t off = kPageBytes - 4u;
        const FrpcScatteredArg arg{fCtrlMap.iova + off, 4u};
        if (!frpc_metadata_scattered(fCtrlPage, off, &kMetaWriter, fComputeCb, &arg, 1u)) return;
        frpc_put(fCtrlPage + off, fClientId, 4u);
        cleanCacheRange(fCtrlPage, kPageBytes);
        int32_t dspRet = 0;
        const IOReturn kr = sendAndWaitRpcLocked(0u, fClientId, fPd, FrpcInitHandle,
                                                 FRPC_SCALARS(FrpcRmidInitRelease, 1u, 0u),
                                                 fCtrlMap.iova, kPageBytes, 1000u, dspRet);
        IOLog("Sm8750FastRpc: INIT_RELEASE client=%#x kr=%#x dspRet=%d\n", fClientId, kr, dspRet);
        fAttached = false;
        fClientId = 0;
    }

    void releaseAsyncResLocked(uint32_t idx) {
        if (idx >= kAsyncMaxInflight || !fAsyncRes[idx].active) return;
        if (fAsyncRes[idx].metaSlot) fMetaSlots.release(fAsyncRes[idx].metaSlot);
        for (uint32_t i = 0; i < fAsyncRes[idx].argCount; ++i) {
            const int slot = fAsyncRes[idx].argSlots[i];
            if (slot >= 0 && slot < static_cast<int>(kMaxMappings) && fMaps[slot].busyCount) {
                --fMaps[slot].busyCount;
            }
        }
        if (fActiveInvokes) --fActiveInvokes;
        sm8750_cdsp_power_end_invoke();
        fAsyncRes[idx] = {};
    }

    void clearAsyncWaiterLocked(uint64_t wireCtx) {
        if (!gRpcLock || !wireCtx) return;
        IOLockLock(gRpcLock);
        for (uint32_t i = 0; i < kMaxRpcWaiters; ++i) {
            if (gWaiters[i].active && gWaiters[i].isAsync && gWaiters[i].ownerSessionId == fSessionId && gWaiters[i].ctx == wireCtx) {
                gWaiters[i] = {};
                break;
            }
        }
        IOLockUnlock(gRpcLock);
    }

    void drainAllAsyncLocked(uint32_t status) {
        if (gRpcLock && fSessionId) {
            IOLockLock(gRpcLock);
            for (uint32_t i = 0; i < kMaxRpcWaiters; ++i) {
                if (gWaiters[i].active && gWaiters[i].isAsync && gWaiters[i].ownerSessionId == fSessionId) {
                    gWaiters[i] = {};
                }
            }
            IOLockWakeup(gRpcLock, &fAsyncWakeTag, false);
            IOLockUnlock(gRpcLock);
        }
        if (fAsyncReady) (void)fDspQueue.disconnect(nowUs(), status);
        for (uint32_t i = 0; i < kAsyncMaxInflight; ++i) {
            if (fAsyncRes[i].active) releaseAsyncResLocked(i);
        }
    }

    void harvestAsyncLocked(uint64_t nowUsVal) {
        if (!fAsyncReady) return;
        struct DoneWire { uint64_t gen; uint64_t ctx; int32_t ret; uint64_t doneUs; bool aborted; };
        DoneWire done[kAsyncMaxInflight]{};
        uint32_t nDone = 0;
        if (gRpcLock && fSessionId) {
            IOLockLock(gRpcLock);
            for (uint32_t i = 0; i < kMaxRpcWaiters && nDone < kAsyncMaxInflight; ++i) {
                if (gWaiters[i].active && gWaiters[i].isAsync && gWaiters[i].ownerSessionId == fSessionId && gWaiters[i].done) {
                    done[nDone++] = {gWaiters[i].generation, gWaiters[i].ctx, gWaiters[i].dspRet, gWaiters[i].doneUs, gWaiters[i].aborted};
                    gWaiters[i] = {};
                }
            }
            IOLockUnlock(gRpcLock);
        }
        for (uint32_t k = 0; k < nDone; ++k) {
            if (done[k].aborted) {
                drainAllAsyncLocked(Sm8750FastRpcAsyncSsrAborted);
                return;
            }
            (void)fDspQueue.completeWire(done[k].gen, done[k].ctx, done[k].ret, done[k].doneUs);
            for (uint32_t r = 0; r < kAsyncMaxInflight; ++r) {
                if (fAsyncRes[r].active && fAsyncRes[r].wireCtx == done[k].ctx) {
                    releaseAsyncResLocked(r);
                    break;
                }
            }
        }
        for (uint32_t r = 0; r < kAsyncMaxInflight; ++r) {
            if (fAsyncRes[r].active && fAsyncRes[r].deadlineUs && nowUsVal >= fAsyncRes[r].deadlineUs) {
                clearAsyncWaiterLocked(fAsyncRes[r].wireCtx);
                releaseAsyncResLocked(r);
            }
        }
        (void)fDspQueue.tickTimeouts(nowUsVal);
    }

    void teardownAllLocked() {
        drainAllAsyncLocked(Sm8750FastRpcAsyncDisconnected);
        if (fAttached) sendInitReleaseLocked();
        if (fStage1 && fActiveInvokes == 0u) {
            for (uint32_t i = 0; i < kMaxMappings; ++i) {
                if (fMaps[i].active && fMaps[i].smmu.generation) {
                    (void)fStage1->unmap(fMaps[i].smmu);
                    fMaps[i].smmu = {};
                }
            }
            if (fInitMemMap.generation) {
                (void)fStage1->unmap(fInitMemMap);
                fInitMemMap = {};
            }
            if (fCtrlMap.generation) {
                (void)fStage1->unmap(fCtrlMap);
                fCtrlMap = {};
            }
        }
        const bool detached = !fStage1 || fStage1->detach();
        for (uint32_t i = 0; i < kMaxMappings; ++i) {
            if (!fMaps[i].active) continue;
            if (detached && fMaps[i].desc) {
                fMaps[i].desc->complete();
                fMaps[i].desc->release();
            }
            fMaps[i] = {};
        }
        fActiveMappings = 0;
        fMappedBytes = 0;
        if (detached) {
            releaseInitMemLocked(/*smmuDetached=*/true);
            if (fCtrlDesc) {
                fCtrlDesc->complete();
                fCtrlDesc->release();
                fCtrlDesc = nullptr;
                fCtrlPage = nullptr;
                fCtrlMap = {};
                fMetaSlots.reset();
            }
            delete fStage1;
            fStage1 = nullptr;
            if (fTableDesc) {
                fTableDesc->complete();
                fTableDesc->release();
                fTableDesc = nullptr;
            }
            if (fSmmuBackend) {
                fSmmuBackend->closeMmio();
                delete fSmmuBackend;
                fSmmuBackend = nullptr;
            }
        } else {
            IOLog("Sm8750FastRpc: SMMU detach failed for cb %u, keeping tables/buffers pinned\n", fComputeCb);
        }
        if (fSessionId) {
            sm8750_cdsp_power_release_session(fSessionId);
        }
        if (detached && fSessionId && gArbiter && gArbiterLock) {
            IOLockLock(gArbiterLock);
            (void)gArbiter->releaseSession(fSessionId);
            IOLockUnlock(gArbiterLock);
            fSessionId = 0;
            fComputeCb = 0;
        }
    }

    IOReturn handleMemMapLocked(const Sm8750FastRpcMemMapIn &in, Sm8750FastRpcMemMapOut &out) {
        if (!in.userVa || !in.length || in.length > kMaxMapBytes ||
            !in.flags || (in.flags & ~SM8750_FASTRPC_MAP_VALID_MASK) != 0u) {
            return kIOReturnBadArgument;
        }
        if (in.userVa > UINT64_MAX - in.length) return kIOReturnBadArgument;
        const uint64_t alignedStart = in.userVa & ~static_cast<uint64_t>(kPageBytes - 1u);
        const uint64_t endRaw = in.userVa + in.length;
        if (endRaw > UINT64_MAX - (kPageBytes - 1u)) return kIOReturnBadArgument;
        const uint64_t alignedEnd = (endRaw + (kPageBytes - 1u)) & ~static_cast<uint64_t>(kPageBytes - 1u);
        const uint64_t alignedBytes = alignedEnd - alignedStart;
        const uint64_t pageCount64 = alignedBytes / kPageBytes;
        if (!pageCount64 || pageCount64 > kIovaWindowBytes / kPageBytes) return kIOReturnBadArgument;
        const uint32_t pageCount = static_cast<uint32_t>(pageCount64);

        int slot = -1;
        for (uint32_t i = 0; i < kMaxMappings; ++i) {
            if (!fMaps[i].active) {
                slot = static_cast<int>(i);
                break;
            }
        }
        if (slot < 0) return kIOReturnNoResources;
        if (!ensureSmmuLocked()) return kIOReturnNoResources;

        const IODirection dir = (in.flags & SM8750_FASTRPC_MAP_WRITE) ? kIODirectionInOut : kIODirectionOut;
        auto *desc = IOMemoryDescriptor::withAddressRange(
            static_cast<mach_vm_address_t>(alignedStart), static_cast<mach_vm_size_t>(alignedBytes), dir, fTask);
        if (!desc) return kIOReturnNoMemory;
        if (desc->prepare(dir) != kIOReturnSuccess) {
            desc->release();
            return kIOReturnVMError;
        }

        auto *pages = static_cast<uint64_t *>(IOMallocData(pageCount * sizeof(uint64_t)));
        if (!pages) {
            desc->complete();
            desc->release();
            return kIOReturnNoMemory;
        }

        bool pagesOk = true;
        uint64_t badPa = 0;
        uint32_t badPage = 0;
        for (uint32_t p = 0; pagesOk && p < pageCount;) {
            IOByteCount segLen = 0;
            const uint64_t pa = desc->getPhysicalSegment(static_cast<IOByteCount>(p) * kPageBytes,
                                                         &segLen, kIOMemoryMapperNone);
            if (!pa || segLen < kPageBytes || (pa & (kPageBytes - 1u))) {
                pagesOk = false;
                badPa = pa;
                badPage = p;
                break;
            }
            uint32_t run = static_cast<uint32_t>(segLen / kPageBytes);
            if (run > pageCount - p) run = pageCount - p;
            for (uint32_t k = 0; k < run; ++k) {
                pages[p + k] = pa + static_cast<uint64_t>(k) * kPageBytes;
            }
            p += run;
        }

        cdsp::Stage1<CdspSmmuBackend, kMaxMappings>::Mapping mapping{};
        const bool execMap = (in.flags & SM8750_FASTRPC_MAP_EXEC_SHELL) != 0u;
        const bool mapped = pagesOk && fStage1->map(pages, pageCount, mapping, kPageBytes, execMap);
        IOFreeData(pages, pageCount * sizeof(uint64_t));
        if (!mapped) {
            IOLog("Sm8750FastRpc: handleMemMap failed len=%llu pages=%u pagesOk=%u badPage=%u badPa=%#llx\n",
                  (unsigned long long)in.length, pageCount, pagesOk ? 1u : 0u,
                  badPage, (unsigned long long)badPa);
            desc->complete();
            desc->release();
            return kIOReturnNoMemory;
        }

        uint32_t mapId = fNextMapId++;
        if (!mapId) mapId = fNextMapId++;
        fMaps[slot].active = true;
        fMaps[slot].mapId = mapId;
        fMaps[slot].flags = in.flags;
        fMaps[slot].pageOffset = static_cast<uint32_t>(in.userVa & (kPageBytes - 1u));
        fMaps[slot].busyCount = 0;
        fMaps[slot].length = in.length;
        fMaps[slot].alignedBytes = alignedBytes;
        fMaps[slot].desc = desc;
        fMaps[slot].smmu = mapping;
        ++fActiveMappings;
        fMappedBytes += alignedBytes;

        bzero(&out, sizeof(out));
        out.mapId = mapId;
        out.iova32 = mapping.iova;
        out.dspAddr64 = (static_cast<uint64_t>(fComputeCb) << 32) | mapping.iova;
        out.alignedBytes = alignedBytes;
        return kIOReturnSuccess;
    }

    IOReturn handleMemUnmapLocked(const Sm8750FastRpcMemUnmapIn &in) {
        if (!in.mapId) return kIOReturnBadArgument;
        harvestAsyncLocked(nowUs());
        for (uint32_t i = 0; i < kMaxMappings; ++i) {
            if (!fMaps[i].active || fMaps[i].mapId != in.mapId) continue;
            if (fMaps[i].busyCount) return kIOReturnBusy;
            if (!fStage1 || !fStage1->unmap(fMaps[i].smmu)) return kIOReturnError;
            if (fMaps[i].desc) {
                fMaps[i].desc->complete();
                fMaps[i].desc->release();
            }
            if (fActiveMappings) --fActiveMappings;
            if (fMappedBytes >= fMaps[i].alignedBytes) fMappedBytes -= fMaps[i].alignedBytes;
            else fMappedBytes = 0;
            fMaps[i] = {};
            return kIOReturnSuccess;
        }
        return kIOReturnNotFound;
    }

    IOReturn handleInitAttachLocked(const Sm8750FastRpcInitAttachIn &in, Sm8750FastRpcInitAttachOut &out) {
        if (in.domain != Sm8750FastRpcDomainCompute) return kIOReturnBadArgument;
        if (fAttached) return kIOReturnExclusiveAccess;
        if (!ensureCtrlPageLocked()) return kIOReturnNoMemory;

        uint64_t gen = 0;
        if (!sm8750_cdsp_snapshot(nullptr, &gen, nullptr, nullptr, nullptr) || !gen) return kIOReturnNotReady;

        const uint32_t clientId = (fSessionId << 8) | 1u;
        const uint32_t off = 0x400u;
        const FrpcScatteredArg arg{fCtrlMap.iova + off, 4u};
        if (!frpc_metadata_scattered(fCtrlPage, off, &kMetaWriter, fComputeCb, &arg, 1u)) {
            return kIOReturnBadArgument;
        }
        frpc_put(fCtrlPage + off, clientId, 4u);
        cleanCacheRange(fCtrlPage, kPageBytes);

        int32_t dspRet = 0;
        const IOReturn kr = sendAndWaitRpcLocked(0u, clientId, FrpcPdRoot, FrpcInitHandle,
                                                 FRPC_SCALARS(FrpcRmidInitAttach, 1u, 0u),
                                                 fCtrlMap.iova, kPageBytes, kDefaultRpcTimeoutMs, dspRet);
        IOLog("Sm8750FastRpc: INIT_ATTACH cb=%u client=%#x kr=%#x dspRet=%d\n", fComputeCb, clientId, kr, dspRet);
        if (kr != kIOReturnSuccess) return kr;
        if (dspRet == 0) {
            fAttached = true;
            fClientId = clientId;
            fPd = FrpcPdRoot;
            fAttachGen = gen;
        }
        bzero(&out, sizeof(out));
        out.clientId = clientId;
        out.computeCb = fComputeCb;
        out.dspRet = dspRet;
        return kIOReturnSuccess;
    }

    IOReturn handleInitCreateUnsignedLocked(const Sm8750FastRpcInitCreateUnsignedIn &in,
                                            Sm8750FastRpcInitCreateUnsignedOut &out) {
        if (in.domain != Sm8750FastRpcDomainCompute || !in.shellMapId || !in.shellBytes) {
            return kIOReturnBadArgument;
        }
        if (fAttached) return kIOReturnExclusiveAccess;
        int shellIdx = -1;
        for (uint32_t i = 0; i < kMaxMappings; ++i) {
            if (fMaps[i].active && fMaps[i].mapId == in.shellMapId) {
                shellIdx = static_cast<int>(i);
                break;
            }
        }
        if (shellIdx < 0 || in.shellBytes > fMaps[shellIdx].length) return kIOReturnNotFound;
        uint64_t gen = 0;
        if (!sm8750_cdsp_snapshot(nullptr, &gen, nullptr, nullptr, nullptr) || !gen) return kIOReturnNotReady;
        if (!ensureCtrlPageLocked()) return kIOReturnNoMemory;
        const uint32_t attrs = in.attrs ? in.attrs : SM8750_FASTRPC_ATTR_UNSIGNED_MODULE;
        if (!allocInitMemLocked(in.shellBytes, in.initMemBytes, attrs)) return kIOReturnNoMemory;

        const uint32_t clientId = (fSessionId << 8) | 2u;
        const char kProcName[] = "erhai-npu";
        const uint32_t nameLen = static_cast<uint32_t>(sizeof(kProcName));

        // Inline payload offsets in fCtrlPage (metadata uses [0 .. 4*40+384 = 544 bytes]):
        constexpr uint32_t kOffInbuf = 0x400u;
        constexpr uint32_t kOffName  = 0x440u;
        constexpr uint32_t kOffPages = 0x480u;
        const uint32_t shellIova = fMaps[shellIdx].smmu.iova + fMaps[shellIdx].pageOffset;
        const FrpcScatteredArg sargs[4] = {
            {fCtrlMap.iova + kOffInbuf, 24u},
            {fCtrlMap.iova + kOffName, nameLen},
            {shellIova, in.shellBytes},
            {fCtrlMap.iova + kOffPages, 16u},
        };
        if (!frpc_metadata_scattered(fCtrlPage, kOffInbuf, &kMetaWriter, fComputeCb, sargs, 4u)) {
            releaseInitMemLocked(/*smmuDetached=*/false);
            return kIOReturnBadArgument;
        }
        // Linux fastrpc_init_create_process inbuf: { client_id, namelen, filelen, pageslen, attrs, siglen }
        frpc_put(fCtrlPage + kOffInbuf + 0u, clientId, 4u);
        frpc_put(fCtrlPage + kOffInbuf + 4u, nameLen, 4u);
        frpc_put(fCtrlPage + kOffInbuf + 8u, in.shellBytes, 4u);
        frpc_put(fCtrlPage + kOffInbuf + 12u, 1u, 4u);
        frpc_put(fCtrlPage + kOffInbuf + 16u, attrs, 4u);
        frpc_put(fCtrlPage + kOffInbuf + 20u, 0u, 4u);
        memcpy(fCtrlPage + kOffName, kProcName, nameLen);
        // fastrpc_phy_page { u64 addr; u64 size; }
        frpc_put(fCtrlPage + kOffPages + 0u,
                 (static_cast<uint64_t>(fComputeCb) << 32) | fInitMemMap.iova, 8u);
        frpc_put(fCtrlPage + kOffPages + 8u, fInitMemBytes, 8u);
        cleanCacheRange(fCtrlPage, kPageBytes);

        ++fMaps[shellIdx].busyCount;
        int32_t dspRet = 0;
        const uint32_t sc = FRPC_SCALARS(FrpcRmidInitCreateAttr, 4u, 0u);
        const IOReturn kr = sendAndWaitRpcLocked(0u, clientId, FrpcPdUser, FrpcInitHandle, sc,
                                                 fCtrlMap.iova, kPageBytes, kDefaultRpcTimeoutMs, dspRet);
        if (fMaps[shellIdx].busyCount) --fMaps[shellIdx].busyCount;
        IOLog("Sm8750FastRpc: INIT_CREATE_UNSIGNED cb=%u client=%#x shell=%uB initMem=%uB kr=%#x dspRet=%d\n",
              fComputeCb, clientId, in.shellBytes, fInitMemBytes, kr, dspRet);
        if (kr != kIOReturnSuccess) return kr;
        if (dspRet == 0) {
            fAttached = true;
            fClientId = clientId;
            fPd = FrpcPdUser;
            fAttachGen = gen;
        } else {
            // CDSP explicitly rejected PD creation and does not own init_mem: return to HLOS now.
            releaseInitMemLocked(/*smmuDetached=*/false);
        }
        bzero(&out, sizeof(out));
        out.clientId = clientId;
        out.computeCb = fComputeCb;
        out.dspRet = dspRet;
        return kIOReturnSuccess;
    }

    IOReturn handleInvokeLocked(const Sm8750FastRpcInvokeIn &in, Sm8750FastRpcInvokeOut &out) {
        if (!fAttached || !fClientId) return kIOReturnNotReady;
        if (in.handle == FrpcInitHandle || in.argCount > SM8750_FASTRPC_MAX_ARGS) return kIOReturnBadArgument;
        const uint32_t expectedArgs = ((in.sc >> 16) & 255u) + ((in.sc >> 8) & 255u);
        if (in.argCount != expectedArgs) return kIOReturnBadArgument;
        if (!ensureCtrlPageLocked()) return kIOReturnNoMemory;

        int argSlots[SM8750_FASTRPC_MAX_ARGS]{};
        FrpcScatteredArg sargs[SM8750_FASTRPC_MAX_ARGS]{};
        for (uint32_t i = 0; i < in.argCount; ++i) {
            const auto &a = in.args[i];
            if (!a.length) {
                argSlots[i] = -1;
                sargs[i] = {0u, 0u};
                continue;
            }
            int found = -1;
            for (uint32_t j = 0; j < kMaxMappings; ++j) {
                if (fMaps[j].active && fMaps[j].mapId == a.mapId) {
                    found = static_cast<int>(j);
                    break;
                }
            }
            if (found < 0 || a.offset > fMaps[found].length || a.length > fMaps[found].length - a.offset) {
                return kIOReturnBadArgument;
            }
            argSlots[i] = found;
            sargs[i] = {fMaps[found].smmu.iova + fMaps[found].pageOffset + a.offset, a.length};
        }
        const uint32_t metaSlot = fMetaSlots.acquire();
        if (!metaSlot) return kIOReturnNoResources;
        uint8_t *metaVa = fCtrlPage + static_cast<size_t>(metaSlot) * kPageBytes;
        const uint32_t metaIova = fCtrlMap.iova + metaSlot * kPageBytes;
        if (!frpc_metadata_scattered(metaVa, kPageBytes, &kMetaWriter, fComputeCb, sargs, in.argCount)) {
            fMetaSlots.release(metaSlot);
            return kIOReturnBadArgument;
        }
        cleanCacheRange(metaVa, kPageBytes);

        for (uint32_t i = 0; i < in.argCount; ++i) {
            if (argSlots[i] >= 0) ++fMaps[argSlots[i]].busyCount;
        }
        int32_t dspRet = 0;
        const uint32_t timeoutMs = in.timeoutMs ? in.timeoutMs : kDefaultRpcTimeoutMs;
        (void)sm8750_cdsp_power_begin_invoke();
        const uint32_t invokeTid = fastrpc::deriveInvokeTid(fClientId, metaSlot);
        const IOReturn kr = sendAndWaitRpcLocked(fClientId, invokeTid, fPd, in.handle, in.sc,
                                                 metaIova, kPageBytes, timeoutMs, dspRet);
        sm8750_cdsp_power_end_invoke();
        fMetaSlots.release(metaSlot);
        for (uint32_t i = 0; i < in.argCount; ++i) {
            if (argSlots[i] >= 0 && fMaps[argSlots[i]].busyCount) --fMaps[argSlots[i]].busyCount;
        }
        if (kr != kIOReturnSuccess) return kr;
        bzero(&out, sizeof(out));
        out.dspRet = dspRet;
        return kIOReturnSuccess;
    }

    IOReturn handleAsyncSubmitLocked(const Sm8750FastRpcAsyncSubmitIn &in, Sm8750FastRpcAsyncSubmitOut &out) {
        if (!fAttached || !fClientId) return kIOReturnNotReady;
        if (!in.jobId || in.invoke.handle == FrpcInitHandle || in.invoke.argCount > SM8750_FASTRPC_MAX_ARGS) {
            return kIOReturnBadArgument;
        }
        const uint32_t expectedArgs = ((in.invoke.sc >> 16) & 255u) + ((in.invoke.sc >> 8) & 255u);
        if (in.invoke.argCount != expectedArgs) return kIOReturnBadArgument;

        uint64_t gen = 0;
        if (!sm8750_cdsp_snapshot(nullptr, &gen, nullptr, nullptr, nullptr) || !gen || gen != fAttachGen) {
            return kIOReturnAborted;
        }
        if (!ensureCtrlPageLocked()) return kIOReturnNoMemory;
        if (!fAsyncReady) {
            if (!fDspQueue.reset(fAttachGen)) return kIOReturnNotReady;
            fAsyncReady = true;
        }
        const uint64_t tNow = nowUs();
        harvestAsyncLocked(tNow);
        if (!fDspQueue.hasRoom()) return kIOReturnNotReady;

        int resIdx = -1;
        for (uint32_t i = 0; i < kAsyncMaxInflight; ++i) {
            if (!fAsyncRes[i].active) { resIdx = static_cast<int>(i); break; }
        }
        if (resIdx < 0) return kIOReturnNotReady;

        int argSlots[SM8750_FASTRPC_MAX_ARGS]{};
        FrpcScatteredArg sargs[SM8750_FASTRPC_MAX_ARGS]{};
        for (uint32_t i = 0; i < in.invoke.argCount; ++i) {
            const auto &a = in.invoke.args[i];
            if (!a.length) {
                argSlots[i] = -1;
                sargs[i] = {0u, 0u};
                continue;
            }
            int found = -1;
            for (uint32_t j = 0; j < kMaxMappings; ++j) {
                if (fMaps[j].active && fMaps[j].mapId == a.mapId) { found = static_cast<int>(j); break; }
            }
            if (found < 0 || a.offset > fMaps[found].length || a.length > fMaps[found].length - a.offset) {
                return kIOReturnBadArgument;
            }
            argSlots[i] = found;
            sargs[i] = {fMaps[found].smmu.iova + fMaps[found].pageOffset + a.offset, a.length};
        }

        const uint32_t metaSlot = fMetaSlots.acquire();
        if (!metaSlot) return kIOReturnNotReady;
        uint8_t *metaVa = fCtrlPage + static_cast<size_t>(metaSlot) * kPageBytes;
        const uint32_t metaIova = fCtrlMap.iova + metaSlot * kPageBytes;
        if (!frpc_metadata_scattered(metaVa, kPageBytes, &kMetaWriter, fComputeCb, sargs, in.invoke.argCount)) {
            fMetaSlots.release(metaSlot);
            return kIOReturnBadArgument;
        }
        cleanCacheRange(metaVa, kPageBytes);

        int wIdx = -1;
        uint64_t ctx = 0;
        if (!gRpcLock) {
            fMetaSlots.release(metaSlot);
            return kIOReturnNotReady;
        }
        IOLockLock(gRpcLock);
        for (uint32_t i = 0; i < kMaxRpcWaiters; ++i) {
            if (!gWaiters[i].active) {
                wIdx = static_cast<int>(i);
                const uint64_t seq = gRpcSerial++;
                ctx = (seq << 12) | ((static_cast<uint64_t>(i) + 1u) << 4) | (fPd & 0xfu);
                gWaiters[i] = {true, false, true, false, fSessionId, &fAsyncWakeTag, ctx, gen, 0, 0};
                break;
            }
        }
        IOLockUnlock(gRpcLock);
        if (wIdx < 0) {
            fMetaSlots.release(metaSlot);
            return kIOReturnNotReady;
        }

        uint32_t timeoutMs = in.invoke.timeoutMs ? in.invoke.timeoutMs : kDefaultRpcTimeoutMs;
        if (timeoutMs < 100u) timeoutMs = 100u;
        if (timeoutMs > kMaxRpcTimeoutMs) timeoutMs = kMaxRpcTimeoutMs;
        uint64_t ticket = 0;
        const int qrc = fDspQueue.submit(in.jobId, ctx, tNow, timeoutMs, ticket);
        if (qrc != 0) {
            clearAsyncWaiterLocked(ctx);
            fMetaSlots.release(metaSlot);
            return (qrc == EAGAIN) ? kIOReturnNotReady : kIOReturnBadArgument;
        }

        const uint32_t invokeTid = fastrpc::deriveInvokeTid(fClientId, metaSlot);
        FrpcInvoke msg{fClientId, invokeTid, ctx, in.invoke.handle, in.invoke.sc,
                       (static_cast<uint64_t>(fComputeCb) << 32) | metaIova, kPageBytes};
        uint8_t wire[FrpcInvokeBytes]{};
        if (!frpc_encode(wire, sizeof(wire), &msg) || sm8750_cdsp_glink_send(wire, sizeof(wire)) != 0) {
            (void)fDspQueue.cancel(ticket, nowUs());
            clearAsyncWaiterLocked(ctx);
            fMetaSlots.release(metaSlot);
            return kIOReturnNotReady;
        }

        AsyncJobRes &res = fAsyncRes[resIdx];
        res.active = true;
        res.ticket = ticket;
        res.wireCtx = ctx;
        res.deadlineUs = tNow + static_cast<uint64_t>(timeoutMs) * 1000ull;
        res.metaSlot = metaSlot;
        res.argCount = in.invoke.argCount;
        for (uint32_t i = 0; i < in.invoke.argCount; ++i) {
            res.argSlots[i] = argSlots[i];
            if (argSlots[i] >= 0) ++fMaps[argSlots[i]].busyCount;
        }
        (void)sm8750_cdsp_power_begin_invoke();
        ++fActiveInvokes;

        bzero(&out, sizeof(out));
        out.ticket = ticket;
        out.queuedDepth = fDspQueue.pendingCount();
        return kIOReturnSuccess;
    }

    IOReturn handleAsyncPollLocked(const Sm8750FastRpcAsyncPollIn &in, Sm8750FastRpcAsyncPollOut &out) {
        bzero(&out, sizeof(out));
        if (!fAsyncReady) return kIOReturnSuccess;
        uint32_t want = in.maxEvents ? in.maxEvents : SM8750_FASTRPC_ASYNC_MAX_BATCH;
        if (want > SM8750_FASTRPC_ASYNC_MAX_BATCH) want = SM8750_FASTRPC_ASYNC_MAX_BATCH;

        harvestAsyncLocked(nowUs());
        fDspQueue.poll(out.events, want, out.count, out.pendingRemaining);
        if (out.count > 0u || out.pendingRemaining == 0u || in.timeoutMs == 0u) {
            return kIOReturnSuccess;
        }

        const uint32_t waitMs = (in.timeoutMs > kMaxRpcTimeoutMs) ? kMaxRpcTimeoutMs : in.timeoutMs;
        AbsoluteTime deadline = 0;
        clock_interval_to_deadline(waitMs, kMillisecondScale, &deadline);
        while (!fDead && out.count == 0u && out.pendingRemaining > 0u) {
            IOLockUnlock(fLock);
            bool timedOut = false;
            IOLockLock(gRpcLock);
            bool anyDone = false;
            for (uint32_t i = 0; i < kMaxRpcWaiters; ++i) {
                if (gWaiters[i].active && gWaiters[i].isAsync && gWaiters[i].ownerSessionId == fSessionId && gWaiters[i].done) {
                    anyDone = true;
                    break;
                }
            }
            if (!anyDone) {
                timedOut = (IOLockSleepDeadline(gRpcLock, &fAsyncWakeTag, deadline, THREAD_UNINT) == THREAD_TIMED_OUT);
            }
            IOLockUnlock(gRpcLock);
            IOLockLock(fLock);
            if (fDead) return kIOReturnAborted;
            harvestAsyncLocked(nowUs());
            fDspQueue.poll(out.events, want, out.count, out.pendingRemaining);
            if (timedOut) break;
        }
        return kIOReturnSuccess;
    }

    IOReturn handleAsyncCancelLocked(const Sm8750FastRpcAsyncCancelIn &in, Sm8750FastRpcAsyncCancelOut &out) {
        bzero(&out, sizeof(out));
        if (!in.ticket) return kIOReturnBadArgument;
        if (!fAsyncReady) return kIOReturnSuccess;
        const uint64_t tNow = nowUs();
        harvestAsyncLocked(tNow);
        const bool cancelled = fDspQueue.cancel(in.ticket, tNow);
        if (cancelled) {
            for (uint32_t r = 0; r < kAsyncMaxInflight; ++r) {
                if (fAsyncRes[r].active && fAsyncRes[r].ticket == in.ticket) {
                    clearAsyncWaiterLocked(fAsyncRes[r].wireCtx);
                    releaseAsyncResLocked(r);
                    break;
                }
            }
            out.cancelled = 1u;
        }
        return kIOReturnSuccess;
    }

    IOReturn handleControlLocked(const Sm8750FastRpcControlIn &in, Sm8750FastRpcControlOut &out) {
        bzero(&out, sizeof(out));
        if (in.reserved != 0u) return kIOReturnBadArgument;
        if (in.request == Sm8750FastRpcControlReserveVtcm ||
            in.request == Sm8750FastRpcControlReleaseVtcm ||
            in.request == Sm8750FastRpcControlQueryVtcm) {
            if (!gArbiter || !gArbiterLock || !fSessionId) return kIOReturnNotReady;
            IOLockLock(gArbiterLock);
            int rc = 0;
            if (in.request == Sm8750FastRpcControlReserveVtcm) {
                rc = gArbiter->reserveVtcm(fSessionId, in.latencyUs);
            } else if (in.request == Sm8750FastRpcControlReleaseVtcm) {
                rc = gArbiter->releaseVtcm(fSessionId, in.latencyUs);
            }
            out.activePerfLevel = gArbiter->sessionVtcmBytes(fSessionId);
            out.dvfsVoteCount = gArbiter->vtcmUsedBytes();
            out.idleSuspended = gArbiter->vtcmFreeBytes();
            out.reserved = gArbiter->activeSessionCount();
            IOLockUnlock(gArbiterLock);
            if (rc == ENOSPC) return kIOReturnNoResources;
            if (rc == EINVAL) return kIOReturnBadArgument;
            if (rc == ENOENT) return kIOReturnNotFound;
            return rc ? kIOReturnError : kIOReturnSuccess;
        }
        if (in.request == Sm8750FastRpcControlSetPerf ||
            in.request == Sm8750FastRpcControlQueryPerf ||
            in.request == Sm8750FastRpcControlPowerSelfTest) {
            uint32_t activeLvl = 0, votes = 0, idleSusp = 0, flags = 0;
            const int rc = sm8750_cdsp_power_control(fSessionId, in.request, in.perfLevel, in.latencyUs,
                                                     &activeLvl, &votes, &idleSusp, &flags);
            out.activePerfLevel = activeLvl;
            out.dvfsVoteCount = votes;
            out.idleSuspended = idleSusp;
            out.reserved = flags;
            if (rc == EINVAL) return kIOReturnBadArgument;
            if (rc == EBUSY) return kIOReturnBusy;
            if (rc == ENOMEM) return kIOReturnNoMemory;
            if (rc == ENODEV) return kIOReturnNotReady;
            return rc ? kIOReturnError : kIOReturnSuccess;
        }
        if (in.request == Sm8750FastRpcControlTriggerSsr) {
            uint64_t newGen = 0;
            uint32_t restarts = 0, online = 0, phase = 0;
            IOLockUnlock(fLock);
            const int rc = sm8750_cdsp_trigger_ssr(&newGen, &restarts, &online, &phase);
            IOLockLock(fLock);
            out.activePerfLevel = static_cast<uint32_t>(newGen);
            out.dvfsVoteCount = restarts;
            out.idleSuspended = online;
            out.reserved = phase;
            if (rc == ENODEV) return kIOReturnNotReady;
            if (rc == ETIMEDOUT) return kIOReturnTimeout;
            return rc ? kIOReturnError : kIOReturnSuccess;
        }
        return kIOReturnNotReady;
    }

public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override {
        if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) return false;
        if (!owningTask) return false;
        fLock = IOLockAlloc();
        if (!fLock) return false;
        fTask = owningTask;
        fEntitled = (clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess);
        return true;
    }

    bool start(IOService *provider) override {
        if (!IOUserClient::start(provider)) return false;
        if (!ERHAI_CDSP_VERIFIED) {
            IOLog("Sm8750FastRpcUserClient blocked: CDSP board verification gate is closed\n");
            return false;
        }
        ensureGlobalsInit();
        if (gArbiter && gArbiterLock) {
            uint64_t gen = 1u;
            (void)sm8750_cdsp_snapshot(nullptr, &gen, nullptr, nullptr, nullptr);
            if (!gen) gen = 1u;
            IOLockLock(gArbiterLock);
            const uint32_t sid = gNextSessionId++;
            uint32_t cb = 0;
            static constexpr uint32_t kPreferredUserPdCbs[] = {2u, 3u, 4u, 5u, 6u, 7u, 8u, 12u, 14u, 0u};
            for (uint32_t pref : kPreferredUserPdCbs) {
                if (gArbiter->allocateSession(sid, gen, pref, 1u, cb) == 0) {
                    fSessionId = sid;
                    fComputeCb = cb;
                    break;
                }
            }
            IOLockUnlock(gArbiterLock);
        }
        if (!fComputeCb) fComputeCb = 2u;
        return true;
    }

    IOReturn clientDied() override {
        if (fLock) {
            IOLockLock(fLock);
            fDead = true;
            teardownAllLocked();
            IOLockUnlock(fLock);
        }
        return IOUserClient::clientDied();
    }

    IOReturn clientClose() override {
        if (fLock) {
            IOLockLock(fLock);
            fDead = true;
            teardownAllLocked();
            IOLockUnlock(fLock);
        }
        terminate();
        return kIOReturnSuccess;
    }

    void stop(IOService *provider) override {
        if (fLock) {
            IOLockLock(fLock);
            fDead = true;
            teardownAllLocked();
            IOLockUnlock(fLock);
            IOLockFree(fLock);
            fLock = nullptr;
        }
        IOUserClient::stop(provider);
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!args || selector >= Sm8750FastRpcMethodCount) return kIOReturnBadArgument;
        if (!ERHAI_CDSP_VERIFIED) return kIOReturnUnsupported;
        if (!fLock) return kIOReturnNotReady;

        IOLockLock(fLock);
        if (fDead) {
            IOLockUnlock(fLock);
            return kIOReturnAborted;
        }
        if (selector != Sm8750FastRpcMethodGetDspInfo && !fEntitled) {
            IOLockUnlock(fLock);
            return kIOReturnNotPrivileged;
        }

        IOReturn kr = kIOReturnBadArgument;
        switch (selector) {
        case Sm8750FastRpcMethodGetDspInfo: {
            if (!args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcDspInfo)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *out = static_cast<Sm8750FastRpcDspInfo *>(args->structureOutput);
            bzero(out, sizeof(*out));
            uint32_t state = 0;
            uint64_t generation = 0;
            bool handed = false, versionAgreed = false, channelUp = false;
            const bool online = sm8750_cdsp_snapshot(&state, &generation, &handed, &versionAgreed, &channelUp);
            out->abiVersion = SM8750_FASTRPC_ABI_VERSION;
            out->cdspOnline = online ? 1u : 0u;
            out->computeCb = fComputeCb ? fComputeCb : 2u;
            out->dspArch = SM8750_FASTRPC_DSP_ARCH_V79;
            out->hvxUnits = 4u;
            out->hmxAvailable = 1u;
            out->vtcmBytes = fastrpc::kSm8750VtcmBytes;
            out->maxMappings = kMaxMappings;
            out->maxPending = 16u;
            out->activeMappings = fActiveMappings;
            out->activeInvokes = fActiveInvokes;
            out->mappedBytes = fMappedBytes;
            out->quarantined = (state == 8u || (fStage1 && fStage1->quarantined())) ? 1u : 0u;
            args->structureOutputSize = sizeof(*out);
            kr = kIOReturnSuccess;
            break;
        }
        case Sm8750FastRpcMethodMemMap: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcMemMapIn) ||
                !args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcMemMapOut)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcMemMapIn *>(args->structureInput);
            auto *out = static_cast<Sm8750FastRpcMemMapOut *>(args->structureOutput);
            kr = handleMemMapLocked(*in, *out);
            if (kr == kIOReturnSuccess) args->structureOutputSize = sizeof(*out);
            break;
        }
        case Sm8750FastRpcMethodMemUnmap: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcMemUnmapIn)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcMemUnmapIn *>(args->structureInput);
            kr = handleMemUnmapLocked(*in);
            break;
        }
        case Sm8750FastRpcMethodInitAttach: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcInitAttachIn) ||
                !args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcInitAttachOut)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcInitAttachIn *>(args->structureInput);
            auto *out = static_cast<Sm8750FastRpcInitAttachOut *>(args->structureOutput);
            kr = handleInitAttachLocked(*in, *out);
            if (kr == kIOReturnSuccess) args->structureOutputSize = sizeof(*out);
            break;
        }
        case Sm8750FastRpcMethodInitCreateUnsigned: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcInitCreateUnsignedIn) ||
                !args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcInitCreateUnsignedOut)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcInitCreateUnsignedIn *>(args->structureInput);
            auto *out = static_cast<Sm8750FastRpcInitCreateUnsignedOut *>(args->structureOutput);
            kr = handleInitCreateUnsignedLocked(*in, *out);
            if (kr == kIOReturnSuccess) args->structureOutputSize = sizeof(*out);
            break;
        }
        case Sm8750FastRpcMethodInvoke: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcInvokeIn) ||
                !args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcInvokeOut)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcInvokeIn *>(args->structureInput);
            auto *out = static_cast<Sm8750FastRpcInvokeOut *>(args->structureOutput);
            kr = handleInvokeLocked(*in, *out);
            if (kr == kIOReturnSuccess) args->structureOutputSize = sizeof(*out);
            break;
        }
        case Sm8750FastRpcMethodAsyncSubmit: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcAsyncSubmitIn) ||
                !args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcAsyncSubmitOut)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcAsyncSubmitIn *>(args->structureInput);
            auto *out = static_cast<Sm8750FastRpcAsyncSubmitOut *>(args->structureOutput);
            kr = handleAsyncSubmitLocked(*in, *out);
            if (kr == kIOReturnSuccess) args->structureOutputSize = sizeof(*out);
            break;
        }
        case Sm8750FastRpcMethodAsyncPoll: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcAsyncPollIn) ||
                !args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcAsyncPollOut)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcAsyncPollIn *>(args->structureInput);
            auto *out = static_cast<Sm8750FastRpcAsyncPollOut *>(args->structureOutput);
            kr = handleAsyncPollLocked(*in, *out);
            if (kr == kIOReturnSuccess) args->structureOutputSize = sizeof(*out);
            break;
        }
        case Sm8750FastRpcMethodAsyncCancel: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcAsyncCancelIn) ||
                !args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcAsyncCancelOut)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcAsyncCancelIn *>(args->structureInput);
            auto *out = static_cast<Sm8750FastRpcAsyncCancelOut *>(args->structureOutput);
            kr = handleAsyncCancelLocked(*in, *out);
            if (kr == kIOReturnSuccess) args->structureOutputSize = sizeof(*out);
            break;
        }
        case Sm8750FastRpcMethodControl: {
            if (!args->structureInput || args->structureInputSize != sizeof(Sm8750FastRpcControlIn) ||
                !args->structureOutput || args->structureOutputSize < sizeof(Sm8750FastRpcControlOut)) {
                kr = kIOReturnBadArgument;
                break;
            }
            auto *in = static_cast<const Sm8750FastRpcControlIn *>(args->structureInput);
            auto *out = static_cast<Sm8750FastRpcControlOut *>(args->structureOutput);
            kr = handleControlLocked(*in, *out);
            if (kr == kIOReturnSuccess) args->structureOutputSize = sizeof(*out);
            break;
        }
        default:
            kr = kIOReturnBadArgument;
            break;
        }
        IOLockUnlock(fLock);
        return kr;
    }
};

OSDefineMetaClassAndStructors(Sm8750FastRpcUserClient, IOUserClient)
