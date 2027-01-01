// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include <set>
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

void testStandaloneDspQueue() {
    fastrpc::DspQueue<2, 4> q;
    uint64_t t1 = 0, t2 = 0, t3 = 0;

    // Disconnected before reset.
    assert(q.submit(1, 0x10, 1000, 10, t1) == ENOTCONN);
    assert(!q.reset(0));
    assert(q.reset(1));
    assert(!q.reset(1)); // generation must strictly increase

    // Submit up to MaxInflight=2; 3rd hits backpressure (EAGAIN).
    assert(q.submit(101, 0x11, 1000, 50, t1) == 0 && t1 == 1);
    assert(q.submit(102, 0x11, 1000, 50, t2) == EEXIST); // duplicate wireCtx
    assert(q.submit(102, 0x22, 1000, 50, t2) == 0 && t2 == 2);
    assert(q.submit(103, 0x33, 1000, 50, t3) == EAGAIN);

    // Stale generation completion rejected; normal completion succeeds once; duplicate ignored.
    assert(!q.completeWire(2, 0x11, 7, 1500));
    assert(q.completeWire(1, 0x11, 7, 1500));
    assert(!q.completeWire(1, 0x11, 7, 1600)); // zero double completion
    assert(q.pendingCount() == 1 && q.readyCount() == 1);

    // Timeout expires ticket 2; late wire reply afterwards must not double-complete.
    assert(q.tickTimeouts(50999) == 0);
    assert(q.tickTimeouts(51000) == 1);
    assert(!q.completeWire(1, 0x22, 0, 52000));
    assert(!q.cancel(t2, 52000));
    assert(q.pendingCount() == 0 && q.readyCount() == 2);

    // Fill remaining completion ring (cap=4) to verify ring-full backpressure.
    uint64_t t4 = 0, t5 = 0, t6 = 0;
    assert(q.submit(104, 0x44, 60000, 100, t4) == 0);
    assert(q.submit(105, 0x55, 60000, 100, t5) == 0);
    assert(q.cancel(t4, 60100));
    assert(!q.cancel(t4, 60200)); // cancel is exact-once
    // active=1 (t5) + ready=3 (t1,t2,t4) == 4 == CompletionCap -> backpressure!
    assert(q.submit(106, 0x66, 60200, 100, t6) == EAGAIN);

    // Disconnect flushes t5 once; repeated disconnect emits 0 extra events.
    assert(q.disconnect(61000) == 1);
    assert(q.disconnect(61001) == 0);
    assert(q.submit(107, 0x77, 61002, 100, t6) == ENOTCONN);

    Sm8750FastRpcAsyncEvent evs[8]{};
    uint32_t count = 0, pending = 99;
    q.poll(evs, 8, count, pending);
    assert(count == 4 && pending == 0);
    assert(evs[0].ticket == t1 && evs[0].status == Sm8750FastRpcAsyncOk && evs[0].dspRet == 7 && evs[0].latencyUs == 500);
    assert(evs[1].ticket == t2 && evs[1].status == Sm8750FastRpcAsyncTimeout && evs[1].dspRet == -ETIMEDOUT);
    assert(evs[2].ticket == t4 && evs[2].status == Sm8750FastRpcAsyncCancelled && evs[2].dspRet == -ECANCELED);
    assert(evs[3].ticket == t5 && evs[3].status == Sm8750FastRpcAsyncDisconnected && evs[3].dspRet == -ECONNRESET);
    assert(q.totalSubmitted() == 4 && q.totalCompleted() == 4);
}

void testUserClientAsyncFlow() {
    MockSmmu smmu;
    MockTx tx;
    using Domain = cdsp::Stage1<MockSmmu, 8>;
    using Client = fastrpc::UserClientCore<MockTx, MockSmmu, 8, 2>;

    Domain domain(smmu);
    assert(domain.prepare(1, 0x5111, 0x10000000, 0x20000, gTables, kPoolPa, 5));

    Client uc(domain);
    assert(uc.open(true, 1, 1) == 0);
    uc.setCdspOnline(true);

    Sm8750FastRpcInitAttachOut aOut{};
    assert(uc.initAttach({Sm8750FastRpcDomainCompute, 1, 0, 0}, 55, true, aOut) == 0);

    alignas(4096) uint8_t c1[8192]{}, c2[8192]{}, c3[8192]{}, relPage[4096]{};
    const uint64_t pa1[2] = {kPoolPa + 0x10000, kPoolPa + 0x11000};
    const uint64_t pa2[2] = {kPoolPa + 0x12000, kPoolPa + 0x13000};
    const uint64_t pa3[2] = {kPoolPa + 0x14000, kPoolPa + 0x15000};
    Sm8750FastRpcMemMapOut m1{}, m2{}, m3{};
    assert(uc.memMap({0x10000, 8192, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, 0}, pa1, 2, c1, m1) == 0);
    assert(uc.memMap({0x20000, 8192, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, 0}, pa2, 2, c2, m2) == 0);
    assert(uc.memMap({0x30000, 8192, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, 0}, pa3, 2, c3, m3) == 0);

    auto makeSub = [](uint64_t jobId, uint32_t mapId, uint32_t timeoutMs) {
        Sm8750FastRpcAsyncSubmitIn s{};
        s.jobId = jobId;
        s.invoke.handle = 7;
        s.invoke.sc = (1u << 16);
        s.invoke.argCount = 1;
        s.invoke.timeoutMs = timeoutMs;
        s.invoke.ctrlMapId = mapId;
        s.invoke.args[0] = {mapId, 4096, 64, 0};
        return s;
    };

    Sm8750FastRpcAsyncSubmitOut s1{}, s2{}, s3{};
    assert(uc.asyncSubmit(tx, makeSub(1001, m1.mapId, 20), 1000, s1) == 0);
    const uint64_t ctx1 = tx.last.ctx;
    assert(uc.asyncSubmit(tx, makeSub(1002, m2.mapId, 20), 1000, s2) == 0);
    const uint64_t ctx2 = tx.last.ctx;
    // MaxPending == 2 -> 3rd async submit hits backpressure EAGAIN.
    assert(uc.asyncSubmit(tx, makeSub(1003, m3.mapId, 20), 1000, s3) == EAGAIN);

    // Complete ctx2 out-of-order, then inject duplicate reply for ctx2.
    uint8_t reply[12]{};
    int32_t dspRet = 0;
    makeReply(reply, ctx2, 42);
    assert(uc.complete(1, reply, sizeof(reply), dspRet, 1300) && dspRet == 42);
    assert(!uc.complete(1, reply, sizeof(reply), dspRet, 1400)); // duplicate ignored

    // Timeout ctx1; then inject late wire reply for ctx1 -> session releases lease,
    // but DspQueue must NOT emit a second completion event.
    assert(uc.asyncTick(25000) == 1);
    makeReply(reply, ctx1, 0);
    assert(uc.complete(1, reply, sizeof(reply), dspRet, 26000));

    Sm8750FastRpcAsyncPollOut pOut{};
    assert(uc.asyncPoll({16, 0}, pOut) == 0);
    assert(pOut.count == 2 && pOut.pendingRemaining == 0);
    assert(pOut.events[0].jobId == 1002 && pOut.events[0].status == Sm8750FastRpcAsyncOk && pOut.events[0].dspRet == 42);
    assert(pOut.events[1].jobId == 1001 && pOut.events[1].status == Sm8750FastRpcAsyncTimeout && pOut.events[1].dspRet == -ETIMEDOUT);

    // Submit a new job and trigger clientDied() disconnect -> exact-once Disconnected event.
    assert(uc.asyncSubmit(tx, makeSub(1004, m3.mapId, 100), 30000, s3) == 0);
    const uint64_t ctx3 = tx.last.ctx;
    assert(uc.clientDied(tx, 0x10080000, 4096, relPage, 31000) == 0);
    const uint64_t relCtx = tx.last.ctx;
    // Further submit rejected after disconnect.
    assert(uc.asyncSubmit(tx, makeSub(1005, m1.mapId, 100), 31100, s1) == ENXIO);

    // Complete in-flight + release; no double completion in asyncPoll.
    makeReply(reply, ctx3, 0);
    assert(!uc.complete(1, reply, sizeof(reply), dspRet, 31200));
    makeReply(reply, relCtx, 0);
    assert(!uc.complete(1, reply, sizeof(reply), dspRet, 31300));
    assert(uc.isFullyReclaimed() && smmu.pins.empty());

    assert(uc.asyncPoll({16, 0}, pOut) == 0);
    assert(pOut.count == 1 && pOut.pendingRemaining == 0);
    assert(pOut.events[0].jobId == 1004 && pOut.events[0].status == Sm8750FastRpcAsyncDisconnected);
}
} // namespace

int main() {
    testStandaloneDspQueue();
    testUserClientAsyncFlow();
    return 0;
}
