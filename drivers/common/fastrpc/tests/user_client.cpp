// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include <set>
#include "../FastRpcInitMem.h"
#include "../Sm8750FastRpcUserClient.h"

namespace {
constexpr uint64_t kPoolPa = 0x8c0000000ull;
alignas(4096) uint64_t gTables[5 * 512];

struct MockSmmu {
    bool trusted = true, responds = true, stopped = false;
    std::set<uint64_t> pins;
    bool verify(unsigned cb, const cdsp::Stream *streams, uint64_t base, unsigned n) {
        return trusted && cdsp::selectable(cb) && streams == cdsp::streams && base == kPoolPa && n <= 5;
    }
    bool pin(uint64_t pa) { return pins.insert(pa).second; }
    void unpin(uint64_t pa) { assert(pins.erase(pa) == 1); }
    bool sync(unsigned, uint64_t start, uint64_t length) {
        assert(start && length && start + length <= (1ull << 32));
        return responds;
    }
    bool detached(unsigned) { return stopped; }
};

struct MockTx {
    FrpcWriter writer{
        [](uint8_t *a, uint32_t n) { memset(a, 0, n); },
        [](uint8_t *a, uint32_t v) { frpc_put(a, v, 4); },
        [](uint8_t *a, uint64_t v) { frpc_put(a, v, 8); }
    };
    FrpcInvoke last{};
    bool accept = true;
    bool send(const uint8_t *p, unsigned n) { return accept && frpc_decode(p, n, &last); }
};

void makeReply(uint8_t out[12], uint64_t ctx, int32_t rc) {
    frpc_put(out, ctx, 8);
    frpc_put(out + 8, uint32_t(rc), 4);
}
} // namespace

int main() {
    MockSmmu smmu;
    MockTx tx;
    using Domain = cdsp::Stage1<MockSmmu, 8>;
    using Client = fastrpc::UserClientCore<MockTx, MockSmmu, 8, 4>;

    Domain domain(smmu);
    assert(domain.prepare(1, 0x5111, 0x10000000, 0x10000, gTables, kPoolPa, 5));

    Client uc(domain);
    Sm8750FastRpcDspInfo info{};
    assert(uc.getDspInfo(info) == ENXIO);

    // Permission & selectable CB checks.
    assert(uc.open(false, 1, 1) == EPERM);
    assert(uc.open(true, 13, 1) == EINVAL); // cb@13 is ambiguous on OPD2413
    assert(uc.open(true, 1, 0) == EINVAL);
    assert(uc.open(true, 1, 1) == 0);
    assert(uc.open(true, 1, 1) == EBUSY);

    assert(uc.getDspInfo(info) == 0);
    assert(info.abiVersion == SM8750_FASTRPC_ABI_VERSION && info.dspArch == 79 && info.cdspOnline == 0);

    // Offline CDSP rejects attach.
    Sm8750FastRpcInitAttachIn attachIn{Sm8750FastRpcDomainCompute, 1, 0, 0};
    Sm8750FastRpcInitAttachOut attachOut{};
    assert(uc.initAttach(attachIn, 42, true, attachOut) == ENODEV);

    uc.setCdspOnline(true);

    // Map shell & control arenas; test bounds/flags validation.
    alignas(4096) uint8_t shellPage[4096]{};
    alignas(4096) uint8_t ctrlPage[8192]{};
    alignas(4096) uint8_t releasePage[4096]{};
    const uint64_t shellPa[1] = {kPoolPa + 0x10000};
    const uint64_t ctrlPa[2] = {kPoolPa + 0x20000, kPoolPa + 0x21000};

    Sm8750FastRpcMemMapOut shellOut{}, ctrlOut{};
    assert(uc.memMap({0, 4096, SM8750_FASTRPC_MAP_READ, 0}, shellPa, 1, shellPage, shellOut) == EINVAL);
    assert(uc.memMap({0x10000, 0, SM8750_FASTRPC_MAP_READ, 0}, shellPa, 1, shellPage, shellOut) == EINVAL);
    assert(uc.memMap({0x10000, 4096, 0x80u, 0}, shellPa, 1, shellPage, shellOut) == EINVAL);
    assert(uc.memMap({UINT64_MAX - 10, 4096, SM8750_FASTRPC_MAP_READ, 0}, shellPa, 1, shellPage, shellOut) == EINVAL);

    assert(uc.memMap({0x10000, 4096, SM8750_FASTRPC_MAP_EXEC_SHELL, 0}, shellPa, 1, shellPage, shellOut) == 0);
    assert(uc.memMap({0x20000, 8192, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, 0},
                     ctrlPa, 2, ctrlPage, ctrlOut) == 0);
    assert(shellOut.dspAddr64 == ((1ull << 32) | shellOut.iova32));
    assert(smmu.pins.size() == 3);

    // INIT_CREATE_UNSIGNED requires unsigned attr and valid shell size.
    Sm8750FastRpcInitCreateUnsignedOut cuOut{};
    assert(uc.initCreateUnsigned({3, 1, shellOut.mapId, 2048, 4096, 0}, 42, true, cuOut) == EINVAL);
    assert(uc.initCreateUnsigned({3, 1, shellOut.mapId, 8192, 4096, SM8750_FASTRPC_ATTR_UNSIGNED_MODULE},
                                 42, true, cuOut) == EINVAL);
    assert(uc.initCreateUnsigned({3, 1, shellOut.mapId, 2048, 4096, SM8750_FASTRPC_ATTR_UNSIGNED_MODULE},
                                 42, true, cuOut) == 0);
    assert(cuOut.clientId == 42 && cuOut.computeCb == 1);

    // Shell mapping is pinned while unsigned PD is active.
    assert(uc.memUnmap({shellOut.mapId, 0}) == EBUSY);

    // Invoke validation: handle=1 rejected, argCount mismatch rejected, out-of-bounds rejected.
    Sm8750FastRpcInvokeIn inv{};
    inv.handle = 1;
    inv.sc = (1u << 16);
    inv.argCount = 1;
    inv.ctrlMapId = ctrlOut.mapId;
    inv.args[0] = {ctrlOut.mapId, 4096, 64, 0};
    assert(uc.invoke(tx, inv) == EINVAL);

    inv.handle = 7;
    inv.args[0] = {ctrlOut.mapId, 8192, 64, 0};
    assert(uc.invoke(tx, inv) == EINVAL);

    // Valid invoke pins ctrl buffer until completion.
    inv.args[0] = {ctrlOut.mapId, 4096, 64, 0};
    assert(uc.invoke(tx, inv) == 0);
    const uint64_t ctx1 = tx.last.ctx;
    assert(uc.memUnmap({ctrlOut.mapId, 0}) == EBUSY);

    uint8_t reply[12]{};
    int32_t dspRet = 99;
    makeReply(reply, ctx1, -5);
    assert(!uc.complete(2, reply, sizeof(reply), dspRet)); // wrong generation ignored
    assert(uc.complete(1, reply, sizeof(reply), dspRet) && dspRet == -5);

    // Start another invoke, then trigger clientDied: pages stay pinned until both invoke & INIT_RELEASE complete.
    assert(uc.invoke(tx, inv) == 0);
    const uint64_t ctxInflight = tx.last.ctx;
    assert(uc.clientDied(tx, 0x1000f000u, 4096u, releasePage) == 0);
    const uint64_t ctxRelease = tx.last.ctx;
    assert(uc.invoke(tx, inv) == ENXIO);
    assert(uc.memUnmap({ctrlOut.mapId, 0}) == ENXIO);
    assert(smmu.pins.size() == 3 && !uc.isFullyReclaimed());

    makeReply(reply, ctxRelease, 0);
    assert(!uc.complete(1, reply, sizeof(reply), dspRet));
    assert(smmu.pins.size() == 3 && !uc.isFullyReclaimed()); // inflight still active

    makeReply(reply, ctxInflight, 0);
    assert(!uc.complete(1, reply, sizeof(reply), dspRet));
    assert(uc.isFullyReclaimed() && smmu.pins.empty());

    // Second lifecycle: clientDied + timeout -> quarantined until matching remoteStopped().
    assert(uc.open(true, 1, 2) == 0);
    assert(uc.memMap({0x30000, 8192, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, 0},
                     ctrlPa, 2, ctrlPage, ctrlOut) == 0);
    assert(uc.initAttach({3, 1, 0, 0}, 43, true, attachOut) == 0);
    inv.ctrlMapId = ctrlOut.mapId;
    inv.args[0] = {ctrlOut.mapId, 4096, 64, 0};
    assert(uc.invoke(tx, inv) == 0);
    assert(uc.clientDied(tx, 0x1000f000u, 4096u, releasePage) == 0);
    uc.timeout();
    assert(uc.isQuarantined() && smmu.pins.size() == 2);
    assert(uc.getDspInfo(info) == 0 && info.quarantined == 1);
    assert(!uc.remoteStopped(1)); // wrong generation
    assert(!uc.remoteStopped(2)); // hardware not detached yet
    assert(smmu.pins.size() == 2);
    smmu.stopped = true;
    assert(uc.remoteStopped(2) && uc.isFullyReclaimed() && smmu.pins.empty());

    // N1-6d: UserPD init_mem sizing (Linux FASTRPC_INITLEN_MIN + FASTRPC_UNSIGNED_EXTRA_LEN),
    // 1 MiB contiguous PA validation, MP_ASSIGN pairing, and quarantine on return failure.
    assert(fastrpc::calcInitMemBytes(1334884u, 2u << 20, SM8750_FASTRPC_ATTR_UNSIGNED_MODULE) == (8u << 20));
    assert(fastrpc::calcInitMemBytes(4096u, 0u, SM8750_FASTRPC_ATTR_UNSIGNED_MODULE) == (5u << 20));
    assert(fastrpc::calcInitMemBytes(4096u, 0u, 0u) == (3u << 20));
    assert(fastrpc::calcInitMemBytes(4u << 20, 0u, SM8750_FASTRPC_ATTR_UNSIGNED_MODULE) == (12u << 20));

    assert(fastrpc::isContiguousInitMemValid(0x8a0000000ull, 8u << 20, 8u << 20));
    assert(fastrpc::isContiguousInitMemValid(0x84000000ull, 8u << 20, 8u << 20));
    assert(!fastrpc::isContiguousInitMemValid(0x8a0001000ull, 8u << 20, 8u << 20));
    assert(!fastrpc::isContiguousInitMemValid(0x8a0000000ull, 4u << 20, 8u << 20));
    assert(!fastrpc::isContiguousInitMemValid(0x7ff00000ull, 8u << 20, 8u << 20));

    struct MockInitOps {
        uint64_t nextPa = 0x8a0000000ull;
        uint64_t nextSeg = 8u << 20;
        bool allocOk = true, mapOk = true, toCdspOk = true, toHlosOk = true;
        int allocs = 0, frees = 0, maps = 0, unmaps = 0, flushes = 0, toCdsp = 0, toHlos = 0;
        bool allocContiguous(uint32_t, uint64_t &pa, uint64_t &seg) {
            if (!allocOk) return false;
            ++allocs; pa = nextPa; seg = nextSeg; return true;
        }
        bool mapSmmu(uint64_t, uint32_t) { if (!mapOk) return false; ++maps; return true; }
        bool unmapSmmu() { ++unmaps; return true; }
        void zeroAndFlush() { ++flushes; }
        bool assignToCdsp(uint64_t, uint32_t) { ++toCdsp; return toCdspOk; }
        bool assignToHlos(uint64_t, uint32_t) { ++toHlos; return toHlosOk; }
        void freeBuffer() { ++frees; }
    } imOps;
    fastrpc::InitMemGuard<MockInitOps> guard(imOps);
    // 1) Normal acquire + release pairs MP_ASSIGN and frees cleanly.
    assert(guard.acquire(8u << 20) && guard.active() && imOps.flushes == 1 && imOps.toCdsp == 1);
    assert(guard.release(false) && guard.currentState() == fastrpc::InitMemState::Empty);
    assert(imOps.toHlos == 1 && imOps.unmaps == 1 && imOps.frees == 1);
    // 2) MP_ASSIGN(HLOS->CDSP) failure rolls back cleanly without leaking.
    imOps.toCdspOk = false;
    assert(!guard.acquire(8u << 20) && guard.currentState() == fastrpc::InitMemState::Empty);
    assert(imOps.unmaps == 2 && imOps.frees == 2);
    // 3) MP_ASSIGN(CDSP->HLOS) failure MUST quarantine and NEVER call freeBuffer().
    imOps.toCdspOk = true;
    imOps.toHlosOk = false;
    assert(guard.acquire(8u << 20) && guard.active());
    assert(!guard.release(true) && guard.currentState() == fastrpc::InitMemState::Quarantined);
    assert(imOps.frees == 2);
    assert(!guard.release(true) && imOps.frees == 2);

    // Concurrent INVOKE metadata slot pool + unique non-zero TID derivation.
    fastrpc::MetaSlotPool pool;
    assert(pool.activeCount() == 0u);
    uint32_t slots[fastrpc::kCtrlMetaPages]{};
    uint32_t tids[fastrpc::kCtrlMetaPages]{};
    for (uint32_t i = 0; i < fastrpc::kCtrlMetaPages - 1u; ++i) {
        slots[i] = pool.acquire();
        assert(slots[i] >= 1u && slots[i] < fastrpc::kCtrlMetaPages);
        tids[i] = fastrpc::deriveInvokeTid(0x102u, slots[i]);
        assert(tids[i] != 0u);
        for (uint32_t j = 0; j < i; ++j) {
            assert(slots[i] != slots[j]);
            assert(tids[i] != tids[j]);
        }
    }
    assert(pool.activeCount() == fastrpc::kCtrlMetaPages - 1u);
    assert(pool.acquire() == 0u);
    pool.release(slots[3]);
    assert(pool.activeCount() == fastrpc::kCtrlMetaPages - 2u);
    assert(pool.acquire() == slots[3]);
    pool.reset();
    assert(pool.activeCount() == 0u);
    assert(fastrpc::deriveInvokeTid(0x00010000u, 1u) != 0u);
    return 0;
}
