// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <initializer_list>
#include <cassert>
#include <cstring>
#include "Sm8750Cdsp.h"
#include "Sm8750DspPas.h"

using Edge = Sm8750Cdsp;
struct Fixture {
    struct Firmware {QcomMdtImage mdt;};
    Firmware dtb{}, main{};
    Edge edge{};
    unsigned calls = 0, starts = 0, fail = 0, drops = 0, stops = 0, closes = 0;
    unsigned auxAcquires = 0, auxDrops = 0;
    unsigned cxZeroed = 0, mxcZeroed = 0, nspZeroed = 0;
    unsigned heldRails = 0;
    unsigned order[2]{};
    bool shutdownOk = true, availableNow = true, failAux = false, dropAuxOk = true;
    uint32_t out[QCOM_SMP2P_ITEM_BYTES/4]{}, in[QCOM_SMP2P_ITEM_BYTES/4]{};
    QcomSmp2p peer{};
    QcomGlink remote{};
    uint32_t offsets[4]{};
    uint8_t tx[1024]{}, rx[1024]{}, intent[128]{};

    Fixture() {
        auto &m = main.mdt;
        m.count = 1;
        m.max_address = m.segment[0].memory_size = 4096;
        m.relocatable = m.segment[0].load = 1;
        dtb = main;
    }
    bool asleep = false;
    unsigned response = 0, kicks = 0;
    bool sleeping() {return asleep;}
    template<class Done> void wait(unsigned ms, Done done) {
        assert(ms == 5000);
        if (done()) return;
        if (edge.state == Edge::Stopping) {
            assert(qcom_smp2p_out_value(&edge.signals, 0) == 1);
            assert(edge.send("a", 1) == QcomGlinkNotOpen);
            bits(response);
        }
        done();
    }
    bool available() {++calls; return availableNow;}
    bool open() {++calls; return true;}
    bool acquire() {
        ++calls;
        heldRails = 3;
        return true;
    }
    bool acquireAux() {++auxAcquires; return !failAux;}
    bool dropAux() {++auxDrops; return dropAuxOk;}
    void mask() {++calls;}
    void close() {++closes;}
    bool drop() {
        ++drops;
        for (unsigned i = heldRails; i; --i) {
            const auto &rail = Edge::kProxyRails[i - 1];
            if (rail.preserveOnDrop) continue;
            if (std::strcmp(rail.name, "cx.lvl") == 0) ++cxZeroed;
            else if (std::strcmp(rail.name, "mxc.lvl") == 0) ++mxcZeroed;
            else if (std::strcmp(rail.name, "nsp.lvl") == 0) ++nspZeroed;
        }
        heldRails = 0;
        return true;
    }
    bool unload() {++calls; return true;}
    bool start(Firmware &, Edge::Region region, bool &owned) {
        ++starts;
        assert(region.pas == (starts == 1 ? 37u : 18u));
        owned = fail != 2*starts-1;
        return owned && fail != 2*starts;
    }
    bool shutdown(unsigned pas) {
        assert(stops < 2);
        order[stops++] = pas;
        Sm8750ScmOps ops{};
        ops.cookie = this;
        ops.smc = [](void *cookie, uint64_t *regs) {
            assert(regs[0] == 0x42000206 && (regs[2] == 18 || regs[2] == 37));
            regs[0] = 0;
            regs[1] = static_cast<Fixture *>(cookie)->shutdownOk ? 0 : 1;
            return 0;
        };
        ops.now_us = [](void *) -> uint64_t {return 0;};
        ops.sleep_us = [](void *, uint32_t) {};
        Sm8750Scm scm{};
        Sm8750ScmInit(&scm,&ops);
        Sm8750SmcResult result{};
        return sm8750_dsp_shutdown(&scm,pas,&result) == Sm8750ScmOk;
    }
    bool prepare(QcomSmp2p &s) {
        qcom_smp2p_init_out(&s, out, 0, 5);
        qcom_smp2p_init_out(&peer, in, 5, 0);
        assert(qcom_smp2p_add_entry(&s, "master-kernel") == 0);
        return qcom_smp2p_add_entry(&peer, "slave-kernel") == 0;
    }
    uint32_t *inbound() {return in;}
    void kick() {++kicks;}
    void receive(QcomGlink &) {assert(false);}
    bool connect(QcomGlink &link) {
        QcomGlinkFifo a{offsets, offsets+1, tx, sizeof tx}, b{offsets+2, offsets+3, rx, sizeof rx};
        qcom_glink_init(&link, a, b, nullptr, nullptr);
        qcom_glink_init(&remote, b, a, nullptr, nullptr);
        const QcomGlinkClient client{};
        return qcom_glink_channel(&remote, "fastrpcglink-apps-dsp", sizeof intent, 1, intent, &client, nullptr, 1);
    }
    void bits(unsigned value) {
        qcom_smp2p_update(&peer, 0, ~0u, value);
        edge.service(*this);
    }
    void boot() {
        assert(edge.boot(*this,true) && edge.state == Edge::Waiting);
        assert(edge.send("a",1) == QcomGlinkNotOpen);
        bits(2);
        assert(edge.state == Edge::Negotiating);
    }
};

int main()
{
    {
        Fixture f;
        assert(!f.edge.boot(f,false) && !f.calls && !f.starts);
        f.availableNow = false;
        assert(!f.edge.boot(f,true) && f.calls == 1);
        f.availableNow = true;
        f.main.mdt.max_address = Edge::image().size + 1;
        assert(!f.edge.boot(f,true) && !f.starts && !f.drops);
        auto m = f.dtb.mdt;
        m.relocatable = 0;
        assert(!Edge::dtb().fits(m));
        m.segment[0].address = Edge::dtb().base + Edge::dtb().size - 4096;
        assert(Edge::dtb().fits(m));
        ++m.segment[0].address;
        assert(!Edge::dtb().fits(m));
    }
    for (unsigned i=1; i<=4; ++i) {
        Fixture f;
        f.fail = i;
        assert(!f.edge.boot(f,true) && f.edge.state == Edge::Fault);
        assert(f.stops == i/2 && f.drops == 1 && f.closes == 1);
        if (f.stops) assert(f.order[f.stops-1] == 37);
        if (f.stops == 2) assert(f.order[0] == 18);
        assert(!f.edge.boot(f,true));
    }
    {
        Fixture f;
        f.fail = 4;
        f.shutdownOk = false;
        assert(!f.edge.boot(f,true) && f.edge.state == Edge::Quarantined);
        assert(f.stops == 1 && f.order[0] == 18 && !f.drops && !f.closes);
    }
    {
        Fixture f;
        assert(f.edge.boot(f,true) && !f.edge.signals.in);
        f.asleep = true;
        f.edge.handshake(f);
        f.edge.suspend(f);
        assert(f.edge.state == Edge::Fault && f.stops == 2 && !f.edge.rearm());
    }
    for (bool ready : {false, true}) {
        Fixture f;
        assert(f.edge.boot(f,true));
        if (ready) f.bits(2);
        f.edge.handshake(f);
        assert(f.edge.state == Edge::Fault && f.stops == 2);
    }
    for (unsigned ack : {0u, 8u, 9u, 10u}) {
        Fixture f;
        f.boot();
        f.asleep = true;
        if (ack == 10) f.bits(10); // stale acknowledgement
        f.response = ack;
        unsigned before = f.kicks;
        f.edge.suspend(f);
        assert(f.kicks == before + (ack == 10 ? 0 : 2));
        assert(!qcom_smp2p_out_value(&f.edge.signals,0));
        assert(f.edge.state == (ack == 8 ? Edge::Stopped : Edge::Fault));
        f.bits(8);
        assert(f.stops == 2);
        if (ack == 8) {
            assert(f.edge.rearm() && !f.edge.channel && !f.edge.handed && !f.edge.ack);
            f.asleep = false;
            f.starts = 0;
            f.boot();
            for (unsigned i=0; i<6; ++i) {
                assert(qcom_glink_poll(&f.remote) >= 0);
                f.bits(6);
            }
            assert(f.edge.state == Edge::Online);
        } else assert(!f.edge.rearm());
    }
    for (unsigned cmd : {unsigned(QCOM_GLINK_OPEN), unsigned(QCOM_GLINK_VERSION_ACK)}) {
        Fixture f;
        f.boot();
        f.rx[0] = cmd;
        f.rx[2] = 2;
        f.offsets[2] = 8;
        f.bits(2);
        assert(f.edge.state == Edge::Fault && f.stops == 2);
    }
    for (unsigned end = 0; end < 3; ++end) {
        Fixture f;
        f.boot();
        for (unsigned i=0; i<6; ++i) {
            assert(qcom_glink_poll(&f.remote) >= 0);
            f.bits(2);
        }
        assert(f.edge.link.version_agreed && f.edge.channel->up);
        assert(f.edge.send("a",1) == QcomGlinkNotOpen);
        f.bits(6);
        assert(f.edge.state == Edge::Online && f.edge.send("a",1) == 0);
        if (end) f.bits(end == 1 ? 7 : 0);
        else {f.response = 8; f.edge.suspend(f);}
        f.bits(6);
        assert(f.edge.state == (end ? Edge::Fault : Edge::Stopped));
        assert(f.edge.send("a",1) == QcomGlinkNotOpen && f.drops == 1);
        assert(f.auxAcquires == 1 && f.auxDrops == 1);
        assert(f.cxZeroed == 1 && f.nspZeroed == 1 && f.mxcZeroed == 0);
        assert(f.stops == 2 && f.order[0] == 18 && f.order[1] == 37);
    }
    // N0-6 hardening: shared mxc.lvl must never be zeroed on error rollback,
    // aux XO/interconnect acquisition failure rolls back cleanly, and on-demand
    // bringup remains gated by both client demand and board verification.
    {
        Fixture f;
        f.failAux = true;
        assert(!f.edge.boot(f, true) && f.edge.state == Edge::Fault);
        assert(f.auxAcquires == 1 && f.auxDrops == 1 && f.drops == 1);
        assert(f.cxZeroed == 1 && f.nspZeroed == 1 && f.mxcZeroed == 0);
        assert(f.stops == 0 && f.closes == 1);
    }
    {
        Fixture f;
        f.dropAuxOk = false;
        f.boot();
        f.bits(6);
        assert(f.edge.state == Edge::Quarantined && f.auxDrops == 1 && f.mxcZeroed == 0);
    }
    {
        assert(!Edge::shouldStart(Edge::BringupDisabled, true, true));
        assert(!Edge::shouldStart(Edge::BringupBootTime, false, false));
        assert(Edge::shouldStart(Edge::BringupBootTime, false, true));
        assert(!Edge::shouldStart(Edge::BringupOnDemand, false, true));
        assert(Edge::shouldStart(Edge::BringupOnDemand, true, true));
        assert(!Edge::shouldStart(Edge::BringupOnDemand, true, false));
    }
    // N0-7 aux XO/CO0 BCM constants & global-sync MP_ASSIGN extended SCM call.
    {
        assert(std::strcmp(Edge::kAuxClockName, "xo.lvl") == 0);
        assert(std::strcmp(Edge::kAuxBcmName, "CO0") == 0);
        assert(Edge::kAuxBcmOn == 0x60000001u && Edge::kAuxBcmOff == 0x40000000u);
        assert(Edge::kCrashReasonSmemItem == 601u);
        assert(Edge::kVmidHlos == 0x3u && Edge::kVmidCdsp == 0x1eu && Edge::kPermRw == 0x6u);

        Sm8750DspAssignMemBuf buf{};
        constexpr uint64_t kPhys = 0x12340000ull;
        sm8750_dsp_prepare_assign_shared(&buf, kPhys, ERHAI_CDSP_SHARED_BASE, ERHAI_CDSP_SHARED_SIZE,
                                         Edge::kVmidHlos, Edge::kVmidCdsp, Edge::kPermRw);
        assert(buf.region.mem_addr == ERHAI_CDSP_SHARED_BASE && buf.region.mem_size == ERHAI_CDSP_SHARED_SIZE);
        assert(buf.src_vm == 0x3u);
        assert(buf.dest[0].vmid == 0x3u && buf.dest[0].perm == 0x6u && buf.dest[0].ctx == 0 && buf.dest[0].ctx_size == 0);
        assert(buf.dest[1].vmid == 0x1eu && buf.dest[1].perm == 0x6u && buf.dest[1].ctx == 0 && buf.dest[1].ctx_size == 0);
        assert(buf.extra[0] == 4u && buf.extra[1] == kPhys + __builtin_offsetof(Sm8750DspAssignMemBuf, dest));
        assert(buf.extra[2] == 48u && buf.extra[3] == 0u);

        struct AssignCtx { uint64_t x1; unsigned calls; } ctx{0, 0};
        Sm8750ScmOps ops{};
        ops.cookie = &ctx;
        ops.smc = [](void *cookie, uint64_t *regs) {
            auto *c = static_cast<AssignCtx *>(cookie);
            ++c->calls;
            assert(regs[0] == 0x42000c16u);
            assert(regs[1] == 0x00001117u);
            assert(regs[2] == kPhys + __builtin_offsetof(Sm8750DspAssignMemBuf, region));
            assert(regs[3] == 16u);
            assert(regs[4] == kPhys + __builtin_offsetof(Sm8750DspAssignMemBuf, src_vm));
            assert(regs[5] == kPhys + __builtin_offsetof(Sm8750DspAssignMemBuf, extra));
            regs[0] = 0;
            regs[1] = c->x1;
            return 0;
        };
        ops.now_us = [](void *) -> uint64_t { return 0; };
        ops.sleep_us = [](void *, uint32_t) {};
        Sm8750Scm scm{};
        Sm8750ScmInit(&scm, &ops);
        Sm8750SmcResult res{};
        assert(sm8750_dsp_assign_shared(&scm, kPhys, &res) == Sm8750ScmOk && ctx.calls == 1);
        ctx.x1 = 1;
        assert(sm8750_dsp_assign_shared(&scm, kPhys, &res) == Sm8750ScmResultError && ctx.calls == 2);
        const uint64_t badArgs[4] = {1, 2, 3, 0};
        assert(Sm8750ScmCallExt(&scm, SM8750_SCM_MP_ASSIGN, SM8750_SCM_MP_ASSIGN_ARGINFO, badArgs, &res) == Sm8750ScmArgument);
        assert(Sm8750ScmCallExt(&scm, SM8750_SCM_MP_ASSIGN, SM8750_SCM_ARGS(4, 0, 0, 0, 0), badArgs, &res) == Sm8750ScmArgument);

        // N1-6d single-target MP_ASSIGN for UserPD init_mem (HLOS -> CDSP RWX and symmetric return).
        assert(Edge::kPermRwx == 0x7u);
        Sm8750DspAssignMemBuf single{};
        sm8750_dsp_prepare_assign_single(&single, kPhys, 0x8a0000000ull, 8u << 20,
                                         Edge::kVmidHlos, Edge::kVmidCdsp, Edge::kPermRwx);
        assert(single.region.mem_addr == 0x8a0000000ull && single.region.mem_size == (8u << 20));
        assert(single.src_vm == 0x3u && single.dest[0].vmid == 0x1eu && single.dest[0].perm == 0x7u);
        assert(single.dest[1].vmid == 0u && single.dest[1].perm == 0u);
        assert(single.extra[0] == 4u && single.extra[2] == 24u && single.extra[3] == 0u);
        ctx.x1 = 0;
        assert(sm8750_dsp_assign_shared(&scm, kPhys, &res) == Sm8750ScmOk && ctx.calls == 3);
    }
}
