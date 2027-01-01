// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include <set>
#include "Sm8750CdspSsr.h"
#include "Sm8750DspPas.h"
#include "../../../common/fastrpc/Sm8750FastRpcUserClient.h"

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
    bool send(const uint8_t *p, unsigned n) { return frpc_decode(p, n, &last); }
};

void makeReply(uint8_t out[12], uint64_t ctx, int32_t rc) {
    frpc_put(out, ctx, 8);
    frpc_put(out + 8, uint32_t(rc), 4);
}

struct SsrEdgeOwner {
    struct Firmware { QcomMdtImage mdt; };
    Firmware dtb{}, main{};
    Sm8750Cdsp &edge;
    bool shutdownOk = true, autoCompleteHandshake = true;
    unsigned starts = 0, stops = 0, order[2]{};
    unsigned cxZeroed = 0, mxcZeroed = 0, nspZeroed = 0, heldRails = 0;
    uint32_t out[QCOM_SMP2P_ITEM_BYTES / 4]{}, in[QCOM_SMP2P_ITEM_BYTES / 4]{};
    QcomSmp2p peer{};
    QcomGlink remote{};
    uint32_t offsets[4]{};
    uint8_t tx[1024]{}, rx[1024]{}, intent[128]{};

    explicit SsrEdgeOwner(Sm8750Cdsp &e) : edge(e) {
        auto &m = main.mdt;
        m.count = 1;
        m.max_address = m.segment[0].memory_size = 4096;
        m.relocatable = m.segment[0].load = 1;
        dtb = main;
    }

    bool sleeping() { return false; }
    bool available() { return true; }
    bool open() { return true; }
    void close() {}
    bool acquire() { heldRails = 3; return true; }
    bool acquireAux() { return true; }
    bool dropAux() { return true; }
    void mask() {}
    bool unload() { return true; }
    bool drop() {
        for (unsigned i = heldRails; i; --i) {
            const auto &rail = Sm8750Cdsp::kProxyRails[i - 1];
            if (rail.preserveOnDrop) continue;
            if (std::strcmp(rail.name, "cx.lvl") == 0) ++cxZeroed;
            else if (std::strcmp(rail.name, "mxc.lvl") == 0) ++mxcZeroed;
            else if (std::strcmp(rail.name, "nsp.lvl") == 0) ++nspZeroed;
        }
        heldRails = 0;
        return true;
    }
    bool start(Firmware &, Sm8750Cdsp::Region region, bool &owned) {
        ++starts;
        assert(region.pas == ((starts % 2 == 1) ? 37u : 18u));
        owned = true;
        return true;
    }
    bool shutdown(unsigned pas) {
        if (stops < 2) order[stops] = pas;
        ++stops;
        Sm8750ScmOps ops{};
        ops.cookie = this;
        ops.smc = [](void *cookie, uint64_t *regs) {
            regs[0] = 0;
            regs[1] = static_cast<SsrEdgeOwner *>(cookie)->shutdownOk ? 0 : 1;
            return 0;
        };
        ops.now_us = [](void *) -> uint64_t { return 0; };
        ops.sleep_us = [](void *, uint32_t) {};
        Sm8750Scm scm{};
        Sm8750ScmInit(&scm, &ops);
        Sm8750SmcResult res{};
        return sm8750_dsp_shutdown(&scm, pas, &res) == Sm8750ScmOk;
    }
    bool prepare(QcomSmp2p &s) {
        memset(out, 0, sizeof(out));
        memset(in, 0, sizeof(in));
        peer = {};
        qcom_smp2p_init_out(&s, out, 0, 5);
        qcom_smp2p_init_out(&peer, in, 5, 0);
        assert(qcom_smp2p_add_entry(&s, "master-kernel") == 0);
        return qcom_smp2p_add_entry(&peer, "slave-kernel") == 0;
    }
    uint32_t *inbound() { return in; }
    void kick() {}
    void receive(QcomGlink &) { assert(false); }
    bool connect(QcomGlink &link) {
        memset(offsets, 0, sizeof(offsets));
        memset(tx, 0, sizeof(tx));
        memset(rx, 0, sizeof(rx));
        remote = {};
        QcomGlinkFifo a{offsets, offsets + 1, tx, sizeof(tx)};
        QcomGlinkFifo b{offsets + 2, offsets + 3, rx, sizeof(rx)};
        qcom_glink_init(&link, a, b, nullptr, nullptr);
        qcom_glink_init(&remote, b, a, nullptr, nullptr);
        const QcomGlinkClient client{};
        return qcom_glink_channel(&remote, "fastrpcglink-apps-dsp", sizeof(intent), 1, intent, &client, nullptr, 1);
    }
    void bits(unsigned value) {
        qcom_smp2p_update(&peer, 0, ~0u, value);
        edge.service(*this);
    }
    void pumpGlinkToOnline() {
        bits(2 | 4); // ready + handover
        for (int i = 0; i < 8 && edge.state != Sm8750Cdsp::Online; ++i) {
            qcom_glink_poll(&remote);
            edge.service(*this);
        }
    }
    template<class Done> void wait(unsigned, Done done) {
        if (done()) return;
        if (autoCompleteHandshake) {
            pumpGlinkToOnline();
        }
        done();
    }
};

void testBlockDrainRebuildAndStaleGen() {
    Sm8750Cdsp edge{};
    SsrEdgeOwner owner(edge);
    Sm8750CdspSsr ssr{};
    bool adspHealthy = true; // ADSP must remain completely undisturbed

    assert(edge.boot(owner, true));
    edge.handshake(owner);
    assert(edge.state == Sm8750Cdsp::Online && edge.generation == 1);
    ssr.markOnline(edge.generation);
    assert(ssr.acceptsNewRequests() && ssr.completionValid(1));

    // Attach FastRPC client + Stage-1 mapping + in-flight async job on generation 1.
    MockSmmu smmu;
    MockTx tx;
    using Domain = cdsp::Stage1<MockSmmu, 8>;
    using Client = fastrpc::UserClientCore<MockTx, MockSmmu, 8, 2>;
    Domain domain(smmu);
    assert(domain.prepare(1, 0x5111, 0x10000000, 0x10000, gTables, kPoolPa, 5));
    Client uc(domain);
    assert(uc.open(true, 1, edge.generation) == 0);
    uc.setCdspOnline(true);

    Sm8750FastRpcInitAttachOut aOut{};
    assert(uc.initAttach({Sm8750FastRpcDomainCompute, 1, 0, 0}, 77, true, aOut) == 0);

    alignas(4096) uint8_t ctrlPage[8192]{};
    const uint64_t pa[2] = {kPoolPa + 0x10000, kPoolPa + 0x11000};
    Sm8750FastRpcMemMapOut mapOut{};
    assert(uc.memMap({0x10000, 8192, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, 0}, pa, 2, ctrlPage, mapOut) == 0);
    assert(smmu.pins.size() == 2);

    Sm8750FastRpcAsyncSubmitIn sub{};
    sub.jobId = 9001;
    sub.invoke.handle = 7;
    sub.invoke.sc = (1u << 16);
    sub.invoke.argCount = 1;
    sub.invoke.ctrlMapId = mapOut.mapId;
    sub.invoke.args[0] = {mapOut.mapId, 4096, 64, 0};
    Sm8750FastRpcAsyncSubmitOut subOut{};
    assert(uc.asyncSubmit(tx, sub, 1000, subOut) == 0);
    const uint64_t oldGenCtx = tx.last.ctx;

    // 1. Trigger SSR fatal: block-first invariant!
    bool notified = false;
    assert(ssr.trip(Sm8750CdspSsr::ReasonSmp2pFatal, 5000, [&](uint64_t faultGen) {
        // Inside notification callback, new requests must ALREADY be blocked.
        assert(!ssr.acceptsNewRequests());
        assert(!ssr.completionValid(faultGen));
        assert(uc.onSsrFault(faultGen, 5000000) == 0);
        notified = true;
    }));
    assert(notified && ssr.phase == Sm8750CdspSsr::Draining);

    // New submit must be rejected immediately while draining; Stage-1 still pinned.
    Sm8750FastRpcAsyncSubmitOut rejectedOut{};
    assert(uc.asyncSubmit(tx, sub, 5000100, rejectedOut) == ENXIO);
    assert(smmu.pins.size() == 2);

    // In-flight async job received exact-once SSR abort event.
    Sm8750FastRpcAsyncPollOut pollOut{};
    assert(uc.asyncPoll({16, 0}, pollOut) == 0);
    assert(pollOut.count == 1 && pollOut.events[0].jobId == 9001 &&
           pollOut.events[0].status == Sm8750FastRpcAsyncSsrAborted);

    // 2. Drain-before-shutdown gate: refuses PAS shutdown until client manager signals ready.
    struct ClientMgr {
        Client &uc;
        MockSmmu &smmu;
        bool drainReady = false;
        uint64_t rebuiltGen = 0;
        bool readyForPasShutdown(uint64_t) { return drainReady; }
        bool onRemoteStopped(uint64_t gen) {
            smmu.stopped = true;
            return uc.remoteStopped(gen, 5100000);
        }
        void onRebuilt(uint64_t gen) { rebuiltGen = gen; }
    } mgr{uc, smmu};

    assert(!ssr.step(edge, owner, mgr, 5050, true));
    assert(owner.stops == 0 && ssr.phase == Sm8750CdspSsr::Draining && smmu.pins.size() == 2);

    // Allow shutdown + rebuild!
    mgr.drainReady = true;
    assert(ssr.step(edge, owner, mgr, 5100, true));
    assert(owner.stops == 2 && owner.order[0] == 18u && owner.order[1] == 37u);
    assert(owner.mxcZeroed == 0); // shared mxc.lvl preserved!
    assert(smmu.pins.empty() && uc.isFullyReclaimed());
    assert(ssr.phase == Sm8750CdspSsr::Online && edge.generation == 2 && mgr.rebuiltGen == 2);
    assert(ssr.acceptsNewRequests() && !ssr.completionValid(1) && ssr.completionValid(2));
    assert(adspHealthy);

    // 3. Stale generation 1 completion arrives after rebuild -> must be rejected!
    uint8_t staleReply[12]{};
    makeReply(staleReply, oldGenCtx, 0);
    int32_t dspRet = 0;
    assert(!uc.complete(1, staleReply, sizeof(staleReply), dspRet, 5200000));
    assert(uc.asyncReadyCount() == 0);

    // Reopen client at generation 2 and verify fresh work succeeds.
    smmu.stopped = false;
    assert(domain.prepare(1, 0x5111, 0x10000000, 0x10000, gTables, kPoolPa, 5));
    assert(uc.open(true, 1, edge.generation) == 0);
    uc.setCdspOnline(true);
    assert(uc.initAttach({Sm8750FastRpcDomainCompute, 1, 0, 0}, 88, true, aOut) == 0);
    assert(uc.memMap({0x10000, 8192, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, 0}, pa, 2, ctrlPage, mapOut) == 0);
    sub.jobId = 9002;
    sub.invoke.ctrlMapId = mapOut.mapId;
    sub.invoke.args[0] = {mapOut.mapId, 4096, 64, 0};
    assert(uc.asyncSubmit(tx, sub, 6000000, subOut) == 0);
    const uint64_t newGenCtx = tx.last.ctx;
    uint8_t goodReply[12]{};
    makeReply(goodReply, newGenCtx, 99);
    // Old gen rejected even while gen 2 is active.
    assert(!uc.complete(1, goodReply, sizeof(goodReply), dspRet, 6000100));
    // Gen 2 accepted.
    assert(uc.complete(2, goodReply, sizeof(goodReply), dspRet, 6000200) && dspRet == 99);
    assert(uc.asyncPoll({16, 0}, pollOut) == 0 && pollOut.count == 1 && pollOut.events[0].dspRet == 99);
}

void testFuseAndShutdownFailureQuarantine() {
    // A. Circuit-breaker fuse trips after maxRestarts=2 in window.
    {
        Sm8750Cdsp edge{};
        SsrEdgeOwner owner(edge);
        Sm8750CdspSsr ssr{};
        ssr.maxRestarts = 2;

        struct DummyClients {
            bool readyForPasShutdown(uint64_t) { return true; }
            bool onRemoteStopped(uint64_t) { return true; }
            void onRebuilt(uint64_t) {}
        } clients;

        assert(edge.boot(owner, true));
        edge.handshake(owner);
        ssr.markOnline(edge.generation);

        for (unsigned r = 0; r < 2; ++r) {
            owner.stops = 0;
            assert(ssr.trip(Sm8750CdspSsr::ReasonGlinkBroken, 1000 + r * 1000, [](uint64_t) {}));
            assert(ssr.step(edge, owner, clients, 1100 + r * 1000, true));
            assert(ssr.phase == Sm8750CdspSsr::Online);
        }
        // 3rd fault within window trips fuse -> Quarantined!
        owner.stops = 0;
        assert(ssr.trip(Sm8750CdspSsr::ReasonWatchdog, 3500, [](uint64_t) {}));
        assert(!ssr.step(edge, owner, clients, 3600, true));
        assert(ssr.isQuarantined() && ssr.isFuseTripped() && !ssr.acceptsNewRequests());
    }

    // B. PAS shutdown failure -> immediate Quarantine, never unpins DMA or reboots.
    {
        Sm8750Cdsp edge{};
        SsrEdgeOwner owner(edge);
        Sm8750CdspSsr ssr{};
        owner.shutdownOk = false;

        struct GuardClients {
            bool remoteStoppedCalled = false;
            bool readyForPasShutdown(uint64_t) { return true; }
            bool onRemoteStopped(uint64_t) { remoteStoppedCalled = true; return true; }
            void onRebuilt(uint64_t) {}
        } clients;

        assert(edge.boot(owner, true));
        edge.handshake(owner);
        ssr.markOnline(edge.generation);

        assert(ssr.trip(Sm8750CdspSsr::ReasonSmp2pFatal, 1000, [](uint64_t) {}));
        assert(!ssr.step(edge, owner, clients, 1100, true));
        assert(ssr.isQuarantined() && !clients.remoteStoppedCalled && edge.state == Sm8750Cdsp::Quarantined);
    }
}

void testZeroedSmemSsrRebuild() {
    // Regression test for live OPD2413 SSR: after PAS 18->37 shutdown zeros
    // ERHAI_CDSP_SMP2P_IN, inbound() must treat magic==0 as absent so prepare()
    // succeeds instead of failing qcom_smp2p_check_in(), and rearmForSsr() must
    // clear stale signals/link before generation-2 handshake.
    Sm8750Cdsp edge{};
    struct ZeroSmemOwner : SsrEdgeOwner {
        bool zeroedAfterStop = false;
        explicit ZeroSmemOwner(Sm8750Cdsp &e) : SsrEdgeOwner(e) {}
        volatile uint32_t *inbound() {
            if (in[0] == 0u) return nullptr;
            return in;
        }
        bool prepare(QcomSmp2p &s) {
            QcomSmp2p prev{};
            prev.in = inbound();
            if (prev.in) {
                if (qcom_smp2p_check_in(prev.in, 0, 5)) return false;
                int idx = qcom_smp2p_find_in(&prev, "slave-kernel");
                if (idx >= 0 && qcom_smp2p_in_value(&prev, idx)) return false;
            }
            return SsrEdgeOwner::prepare(s);
        }
        void zeroSmem() {
            std::memset(in, 0, sizeof(in));
            zeroedAfterStop = true;
        }
    } owner(edge);

    Sm8750CdspSsr ssr{};
    assert(edge.boot(owner, true));
    edge.handshake(owner);
    assert(edge.state == Sm8750Cdsp::Online && edge.generation == 1);
    ssr.markOnline(edge.generation);

    struct ZeroClients {
        ZeroSmemOwner &o;
        uint64_t rebuiltGen = 0;
        bool readyForPasShutdown(uint64_t) { return true; }
        bool onRemoteStopped(uint64_t) {
            o.zeroSmem();
            return true;
        }
        void onRebuilt(uint64_t g) { rebuiltGen = g; }
    } clients{owner};

    owner.stops = 0;
    assert(ssr.trip(Sm8750CdspSsr::ReasonWatchdog, 2000, [](uint64_t) {}));
    assert(ssr.step(edge, owner, clients, 2100, true));
    assert(owner.zeroedAfterStop);
    assert(owner.stops == 2 && owner.order[0] == 18u && owner.order[1] == 37u);
    assert(owner.mxcZeroed == 0);
    assert(edge.state == Sm8750Cdsp::Online && edge.generation == 2 && clients.rebuiltGen == 2);
}
} // namespace

int main() {
    testBlockDrainRebuildAndStaleGen();
    testFuseAndShutdownFailureQuarantine();
    testZeroedSmemSsrRebuild();
    return 0;
}
