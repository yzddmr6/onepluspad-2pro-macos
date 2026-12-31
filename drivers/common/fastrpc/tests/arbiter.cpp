// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include <set>
#include "../FastRpcArbiter.h"
#include "../Sm8750FastRpcUserClient.h"

namespace {
constexpr uint64_t kPoolPa1 = 0x8c0000000ull;
constexpr uint64_t kPoolPa2 = 0x8c1000000ull;
alignas(4096) uint64_t gTables1[5 * 512];
alignas(4096) uint64_t gTables2[5 * 512];

struct MockSmmu {
    uint64_t expectedBase = 0;
    bool stopped = false;
    std::set<uint64_t> pins;
    bool verify(unsigned cb, const cdsp::Stream *streams, uint64_t base, unsigned n) {
        return cdsp::selectable(cb) && streams == cdsp::streams && base == expectedBase && n <= 5;
    }
    bool pin(uint64_t pa) { return pins.insert(pa).second; }
    void unpin(uint64_t pa) { assert(pins.erase(pa) == 1); }
    bool sync(unsigned, uint64_t start, uint64_t length) {
        assert(start && length && start + length <= (1ull << 32));
        return true;
    }
    bool detached(unsigned) { return stopped; }
};

void testCbIsolationAndExhaustion() {
    fastrpc::MultiSessionArbiter arb;
    // OPD2413 has 11 rows (1..8, 12, 13, 14); ambiguous cb@13 must be excluded.
    const uint32_t totalCbs = arb.selectableCbCount();
    assert(totalCbs >= 2u && totalCbs <= 11u);

    uint32_t badCb = 0;
    assert(arb.allocateSession(1, 1, 13, 1, badCb) == EINVAL); // cb@13 is ambiguous
    assert(arb.allocateSession(0, 1, 0, 1, badCb) == EINVAL);
    assert(arb.allocateSession(1, 0, 0, 1, badCb) == EINVAL);
    assert(arb.allocateSession(1, 1, 0, 0, badCb) == EINVAL);

    // Exhaust every selectable CB and confirm uniqueness.
    std::set<uint32_t> owned;
    for (uint32_t sid = 1; sid <= totalCbs; ++sid) {
        uint32_t cb = 0;
        assert(arb.allocateSession(sid, 1, 0, 1, cb) == 0);
        assert(cdsp::selectable(cb));
        assert(owned.insert(cb).second); // strictly exclusive CB per session
        assert(arb.verifyOwnership(sid, cb, 1));
        assert(!arb.verifyOwnership(sid, cb, 2)); // stale/wrong gen rejected
        if (sid > 1) {
            assert(!arb.verifyOwnership(sid - 1, cb, 1)); // cross-domain rejected
        }
    }
    // Duplicate sessionId rejected with EEXIST; new session when full rejected with ENOSPC.
    uint32_t extra = 0;
    assert(arb.allocateSession(1, 1, 0, 1, extra) == EEXIST);
    assert(arb.allocateSession(totalCbs + 1, 1, 0, 1, extra) == ENOSPC);

    // Releasing one session frees its exact CB for reuse.
    assert(arb.releaseSession(1) == 0);
    assert(arb.releaseSession(1) == ENOENT);
    assert(arb.allocateSession(totalCbs + 1, 1, 0, 1, extra) == 0);
    assert(arb.activeSessionCount() == totalCbs);
}

void testVtcmBoundsAndReclamation() {
    fastrpc::MultiSessionArbiter arb;
    assert(arb.vtcmTotalBytes() == fastrpc::kSm8750VtcmBytes);
    assert(arb.vtcmFreeBytes() == 8u * 1024u * 1024u);

    uint32_t cbVision = 0, cbLlm = 0;
    assert(arb.allocateSession(10, 1, 0, 1, cbVision) == 0);
    assert(arb.allocateSession(20, 1, 0, 3, cbLlm) == 0);
    assert(cbVision != cbLlm);

    // Verify independent Stage-1 SMMU domains on the two allocated CBs.
    MockSmmu smmu1{kPoolPa1, false, {}}, smmu2{kPoolPa2, false, {}};
    cdsp::Stage1<MockSmmu, 4> dom1(smmu1), dom2(smmu2);
    assert(dom1.prepare(cbVision, 0x5111, 0x10000000, 0x10000, gTables1, kPoolPa1, 5));
    assert(dom2.prepare(cbLlm, 0x5111, 0x10000000, 0x10000, gTables2, kPoolPa2, 5));

    // Over-total request (> 8 MiB) rejected with ENOSPC.
    assert(arb.reserveVtcm(10, 9u * 1024u * 1024u) == ENOSPC);
    assert(arb.reserveVtcm(10, 0u) == EINVAL);

    // 3 MiB Vision + 5 MiB LLM == 8 MiB exact saturation.
    assert(arb.reserveVtcm(10, 3u * 1024u * 1024u) == 0);
    assert(arb.reserveVtcm(20, 5u * 1024u * 1024u) == 0);
    assert(arb.vtcmUsedBytes() == 8u * 1024u * 1024u && arb.vtcmFreeBytes() == 0u);

    // Any further 4 KiB request deterministically returns ENOSPC.
    assert(arb.reserveVtcm(10, 4096u) == ENOSPC);
    assert(arb.reserveVtcm(20, 4096u) == ENOSPC);

    // Partial release frees exact bytes.
    assert(arb.releaseVtcm(20, 6u * 1024u * 1024u) == EINVAL);
    assert(arb.releaseVtcm(20, 1u * 1024u * 1024u) == 0);
    assert(arb.vtcmFreeBytes() == 1u * 1024u * 1024u);
    assert(arb.reserveVtcm(10, 1u * 1024u * 1024u) == 0);
    assert(arb.sessionVtcmBytes(10) == 4u * 1024u * 1024u);

    // clientDied (releaseSession) reclaims Vision's 4 MiB cleanly.
    assert(arb.releaseSession(10) == 0);
    assert(arb.vtcmUsedBytes() == 4u * 1024u * 1024u);
    assert(arb.vtcmFreeBytes() == 4u * 1024u * 1024u);

    // SSR on generation 1 reclaims LLM's remaining 4 MiB + CB (zero leak).
    assert(arb.reclaimOnSsr(1) == 1u);
    assert(arb.activeSessionCount() == 0u);
    assert(arb.vtcmUsedBytes() == 0u && arb.vtcmFreeBytes() == 8u * 1024u * 1024u);

    // Generation 2 session can immediately reserve the full 8 MiB.
    uint32_t cbGen2 = 0;
    assert(arb.allocateSession(30, 2, cbLlm, 2, cbGen2) == 0 && cbGen2 == cbLlm);
    assert(arb.reserveVtcm(30, 8u * 1024u * 1024u) == 0);
    assert(arb.releaseSession(30) == 0 && arb.vtcmUsedBytes() == 0u);
}

void testConcurrentFairnessAndAntiStarvation() {
    fastrpc::MultiSessionArbiter arb;
    uint32_t cbVision = 0, cbLlm = 0, cbBg = 0;
    // Concurrent Vision (weight 3), LLM (weight 6), Background Whisper (weight 1).
    assert(arb.allocateSession(100, 1, 0, 3, cbVision) == 0);
    assert(arb.allocateSession(200, 1, 0, 6, cbLlm) == 0);
    assert(arb.allocateSession(300, 1, 0, 1, cbBg) == 0);
    assert(arb.setRunnable(100, true) == 0);
    assert(arb.setRunnable(200, true) == 0);
    assert(arb.setRunnable(300, true) == 0);

    for (unsigned i = 0; i < 180; ++i) {
        uint32_t sid = 0, cb = 0;
        assert(arb.pickNext(sid, cb));
        assert(arb.verifyOwnership(sid, cb, 1));
    }

    const uint64_t dVision = arb.sessionDispatches(100);
    const uint64_t dLlm = arb.sessionDispatches(200);
    const uint64_t dBg = arb.sessionDispatches(300);
    assert(dVision + dLlm + dBg == 180u);
    // Higher-weight LLM gets strictly more dispatches than Vision, and Vision > Bg.
    assert(dLlm > dVision && dVision > dBg);
    // Low-weight Background session must NEVER starve (hard cap <= kMaxStarveSkips).
    assert(dBg >= 20u);
    assert(arb.sessionMaxSkips(100) <= fastrpc::kMaxStarveSkips);
    assert(arb.sessionMaxSkips(200) <= fastrpc::kMaxStarveSkips);
    assert(arb.sessionMaxSkips(300) <= fastrpc::kMaxStarveSkips);
}
} // namespace

int main() {
    testCbIsolationAndExhaustion();
    testVtcmBoundsAndReclamation();
    testConcurrentFairnessAndAntiStarvation();
    return 0;
}
