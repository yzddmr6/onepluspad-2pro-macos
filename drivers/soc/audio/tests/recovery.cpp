// SPDX-License-Identifier: BSD-2-Clause-Patent
// After any failure the next event with new evidence (a new link, the next open) gives working audio again.
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include "AudioRecovery.h"
#include "Sm8750AdspContract.h"
#include "Sm8750Gpr.h"

#define CHECK(x) do { if(!(x)) { std::fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); std::exit(1); } } while(0)

// Minimal host shims so CapturePipeline.cpp compiles and runs directly with real Sm8750AdspContract.h and ErhaiMicBoard.h.
struct IOLock {
    std::mutex mu;
    std::condition_variable_any cv;
    std::atomic<unsigned> sleeps{0};
    void *lastEvent = nullptr;
};
enum { THREAD_UNINT = 0 };
static constexpr bool kOSBooleanTrue = true;
static inline void IOLockLock(IOLock *l) { l->mu.lock(); }
static inline void IOLockUnlock(IOLock *l) { l->mu.unlock(); }
static inline void IOLockSleep(IOLock *l, void *ev, int) {
    l->lastEvent = ev;
    l->sleeps.fetch_add(1, std::memory_order_release);
    l->cv.notify_all();
    l->cv.wait(l->mu);
}
static inline void IOLockWakeup(IOLock *l, void *, bool) { l->cv.notify_all(); }
static inline void IOLog(const char *, ...) {}

class IOService {
public:
    void setProperty(const char *, const char *) {}
    void setProperty(const char *, uint64_t, unsigned) {}
    void setProperty(const char *, bool) {}
};

namespace sm8750power {
static bool gIslandReady = true;
static inline bool llccIslandReady() { return gIslandReady; }
}

namespace erhai {
constexpr unsigned pcmDirectionBytes = 64 * 1024, pcmIova = 0x40000000;
using HardwareAction = int (*)(void *);

static uint8_t gPcmBuf[3 * pcmDirectionBytes];
static bool gPcmWindowOk = true;
static bool gHwInitOk = true;
static int gHwOnResult = 0;
static int gHwOffResult = 0;
static bool gHwOnActive = false;
static bool gHwOffActive = false;
static unsigned gHwOnCalls = 0;
static unsigned gHwOffCalls = 0;

static bool preparePcmWindow() { return gPcmWindowOk; }
static void *pcmAt(unsigned offset) { return gPcmBuf + offset; }
static void dmaInvalidate(void *, unsigned) {}
static bool initializeHardwareJobs(IOLock *, void (*)()) { return gHwInitOk; }
static int captureHardwareOn(void *) { return gHwOnResult; }
static int captureHardwareOff(void *) { return gHwOffResult; }
static bool hasHardwareAction(HardwareAction a) {
    if (a == captureHardwareOn) return gHwOnActive;
    if (a == captureHardwareOff) return gHwOffActive;
    return false;
}
static int runHardwareAction(HardwareAction a, void *owner) {
    if (a == captureHardwareOn) {
        ++gHwOnCalls;
        int r = a(owner);
        gHwOnActive = (r == ArLocalPending);
        return r;
    }
    if (a == captureHardwareOff) {
        ++gHwOffCalls;
        int r = a(owner);
        gHwOffActive = (r == ArLocalPending);
        return r;
    }
    return 0;
}
}

namespace {
struct FakeCapDsp {
    unsigned sent = 0;
    unsigned prmReleases = 0;
    unsigned graphCloses = 0;
    uint32_t refuseOpcode = 0;
    bool silent = false;
    uint32_t nextHandle = 0x80;
    std::deque<std::vector<uint8_t>> replies;
    std::deque<GprPacket> reads;
    std::deque<std::vector<uint8_t>> readPayloads;

    void loseLink() {
        replies.clear();
        reads.clear();
        readPayloads.clear();
    }
    void reset() {
        sent = prmReleases = graphCloses = 0;
        refuseOpcode = 0;
        silent = false;
        nextHandle = 0x80;
        loseLink();
    }
    void pushReply(const GprPacket &q, uint32_t opcode, const void *payload, uint32_t bytes) {
        GprPacket r{};
        r.dst_domain = q.src_domain; r.src_domain = q.dst_domain;
        r.src_port = q.dst_port; r.dst_port = q.src_port;
        r.token = q.token; r.opcode = opcode;
        std::vector<uint8_t> out(GPR_MAX_PACKET);
        out.resize(gpr_encode(out.data(), GPR_MAX_PACKET, &r, payload, bytes));
        CHECK(!out.empty());
        replies.push_back(out);
    }
    int send(const void *data, uint32_t length) {
        GprPacket q{};
        CHECK(gpr_decode(static_cast<const uint8_t *>(data), length, &q) == GprOk);
        ++sent;
        if (q.opcode == AR_OP_PRM_RELEASE) ++prmReleases;
        if (q.opcode == AR_OP_GRAPH_CLOSE) ++graphCloses;
        if (silent) return 0;
        if (q.opcode == AR_OP_READ) {
            reads.push_back(q);
            const auto *b = static_cast<const uint8_t *>(data);
            readPayloads.emplace_back(b + GPR_HEADER_BYTES, b + length);
            return 0;
        }
        uint32_t w[2] = {q.opcode, 0};
        if (refuseOpcode && q.opcode == refuseOpcode) { w[1] = 1; refuseOpcode = 0; }
        if (q.opcode == AR_OP_MEM_MAP && !w[1]) {
            w[0] = ++nextHandle;
            pushReply(q, AR_OP_MEM_MAP_DONE, w, 4);
        } else {
            const uint32_t op = q.opcode == AR_OP_PRM_REQUEST ? AR_OP_PRM_REQUEST_DONE
                              : q.opcode == AR_OP_PRM_RELEASE ? AR_OP_PRM_RELEASE_DONE
                              : GPR_OP_BASIC_RESULT;
            pushReply(q, op, w, 8);
        }
        return 0;
    }
    std::vector<uint8_t> makeReadDone(uint32_t dataBytes) {
        CHECK(!reads.empty());
        const GprPacket q = reads.front();
        const std::vector<uint8_t> p = readPayloads.front();
        reads.pop_front();
        readPayloads.pop_front();
        uint32_t w[14] = {};
        w[0] = 0; // status
        memcpy(&w[1], &p[0], 4); // addr lo
        memcpy(&w[2], &p[4], 4); // addr hi
        memcpy(&w[3], &p[8], 4); // handle
        w[4] = dataBytes;
        GprPacket r{};
        r.dst_domain = q.src_domain; r.src_domain = q.dst_domain;
        r.src_port = q.dst_port; r.dst_port = q.src_port;
        r.token = q.token; r.opcode = AR_OP_READ_DONE;
        std::vector<uint8_t> out(GPR_MAX_PACKET);
        out.resize(gpr_encode(out.data(), GPR_MAX_PACKET, &r, w, sizeof w));
        CHECK(!out.empty());
        return out;
    }
} gCapDsp;
} // namespace

extern "C" int sm8750_adsp_send(Sm8750AdspChannel *, const void *data, uint32_t length) {
    return gCapDsp.send(data, length);
}

#include "../CapturePipeline.cpp"

namespace {
using namespace erhai;

// A DSP that answers each command with `status`, except the commands listed in `silent` (never answered).
struct Dsp {
    unsigned commands = 0, closes = 0, unmaps = 0;
    uint32_t status = 0;
    int silentFrom = -1, silentTo = -1;
};
int ampsOn(void *) { return 0; }
int ampsOff(void *) { return 0; }

uint32_t answer(const uint8_t *q, uint32_t n, uint8_t *out, uint32_t status) {
    GprPacket p{}, r{};
    CHECK(gpr_decode(q,n,&p)==GprOk);
    r.dst_domain=p.src_domain; r.src_domain=p.dst_domain; r.src_port=p.dst_port; r.dst_port=p.src_port; r.token=p.token;
    uint32_t w[2]={p.opcode,status};
    if(p.opcode==AR_OP_MEM_MAP && !status) { r.opcode=AR_OP_MEM_MAP_DONE; w[0]=0x77; return gpr_encode(out,GPR_MAX_PACKET,&r,w,4); }
    r.opcode=p.opcode==AR_OP_PRM_REQUEST?AR_OP_PRM_REQUEST_DONE:p.opcode==AR_OP_PRM_RELEASE?AR_OP_PRM_RELEASE_DONE:GPR_OP_BASIC_RESULT;
    return gpr_encode(out,GPR_MAX_PACKET,&r,w,8);
}
void drive(ArSeq &s, Dsp &d, uint32_t (*status)(const GprPacket &)=nullptr) {
    uint8_t pkt[GPR_MAX_PACKET], rsp[GPR_MAX_PACKET];
    for(unsigned guard=0; guard<200; ++guard) {
        const uint32_t n=ar_seq_next(&s,pkt,sizeof pkt);
        if(!n) return;
        GprPacket p{};
        CHECK(gpr_decode(pkt,n,&p)==GprOk);
        d.closes+=p.opcode==AR_OP_GRAPH_CLOSE;
        d.unmaps+=p.opcode==AR_OP_MEM_UNMAP;
        const int k=int(d.commands++);
        if(k>=d.silentFrom && k<=d.silentTo) { ar_seq_timeout(&s); continue; }
        CHECK(ar_seq_receive(&s,rsp,answer(pkt,n,rsp,status?status(p):d.status))!=ArSeqIgnored);
    }
    CHECK(false);
}
ArPlaybackPlan speakerPlan;
void speaker(ArSeq &s) {
    ar_speaker_defaults(&speakerPlan);
    speakerPlan.buffer_phys=0x40000000; speakerPlan.buffer_bytes=0x10000;
    speakerPlan.sink_on=ampsOn; speakerPlan.sink_off=ampsOff;
    unsigned n;
    const ArStep *steps=ar_speaker_steps(&n);
    ar_seq_init(&s,steps,n,AR_PORT_APM,AR_PORT_PRM,0x1000,&speakerPlan);
}

void queueFull() {
    struct M { int v; };
    RxRing<M,40> ring;
    for(int i=0;i<41;++i) if(M *m=ring.reserve()) { m->v=i; ring.commit(); }
    CHECK(ring.count==40 && ring.dropped==1);
    M m;
    CHECK(ring.pop(m) && m.v==0);
    CHECK(ring.reserve()!=nullptr);
    // Dropping a packet says nothing about the DSP: the session stays up.
    DspLink link; DspSession dsp;
    link.state(true);
    CHECK(dsp.observe(link,0,false)==DspSession::Back);
    CHECK(dsp.observe(link,0,false)==DspSession::None && !dsp.down);
}

void linkGenerations() {
    DspLink link; DspSession dsp;
    CHECK(dsp.observe(link,0,false)==DspSession::None && dsp.down);
    link.state(true);
    CHECK(dsp.observe(link,0,false)==DspSession::Back);
    // The channel bounced before the worker looked: lost and back in one pass.
    link.state(false); link.state(true);
    CHECK(dsp.observe(link,0,false)==(DspSession::Lost|DspSession::Back));
    // Down, then up again later.
    link.state(false);
    CHECK(dsp.observe(link,0,false)==DspSession::Lost && dsp.down);
    CHECK(dsp.observe(link,0,false)==DspSession::None);
    link.state(true);
    CHECK(dsp.observe(link,0,false)==DspSession::Back);
    // A fatal report with the channel still up: lost until the channel goes down and up (a new DSP).
    CHECK(dsp.observe(link,1,true)==DspSession::Lost);
    CHECK(dsp.observe(link,1,false)==DspSession::None && dsp.down);
    link.state(false);
    CHECK(dsp.observe(link,1,false)==DspSession::None);
    link.state(true);
    CHECK(dsp.observe(link,1,true)==DspSession::None);   // the fatal bit still set: not yet
    CHECK(dsp.observe(link,1,false)==DspSession::Back);
    // Fatal reports from before the worker started are history, not a loss.
    DspLink later; DspSession fresh;
    later.state(true);
    CHECK(fresh.observe(later,3,false)==DspSession::Back);
}

void unconfirmedCloseThenOpen() {
    // The stop's GRAPH_CLOSE answers never come: the close is unconfirmed.
    ArSeq s; Dsp d;
    speaker(s);
    drive(s,d);
    CHECK(s.state==ArSeqUp && s.handle==0x77);
    d.silentFrom=int(d.commands)+3; d.silentTo=int(d.commands)+100;
    ar_seq_stop(&s);
    drive(s,d);
    CHECK(s.state==ArSeqDown && s.undo_errors);
    GraphLeftovers left; Amplifiers amps; amps.probed(true);
    left.closed(s); amps.closed(s);
    CHECK(left.uncertain && left.handle==0x77 && !amps.ready);
    // The next open clears it: every undo goes out, refusals ("not open") do not stop the pass.
    Dsp next; next.status=0x9;
    ArSeq c; unsigned n;
    const ArStep *steps=ar_speaker_steps(&n);
    ar_seq_init_cleanup(&c,steps,n,AR_PORT_APM,AR_PORT_PRM,0x1200,&speakerPlan,left.handle);
    drive(c,next);
    CHECK(c.state==ArSeqDown && next.closes==2 && next.unmaps==1 && c.undo_errors);
    left.cleaned(c);
    CHECK(!left.uncertain && left.handle==0);
    // ... and the plan comes up again.
    CHECK(amps.probeAtOpen());
    amps.probed(true);
    Dsp fine;
    speaker(s);
    drive(s,fine);
    CHECK(s.state==ArSeqUp);
    // A cleanup that is not answered either keeps the next open's cleanup due.
    Dsp mute; mute.silentFrom=0; mute.silentTo=100;
    ar_seq_init_cleanup(&c,steps,n,AR_PORT_APM,AR_PORT_PRM,0x1400,&speakerPlan,0x77);
    drive(c,mute);
    left.uncertain=true; left.cleaned(c);
    CHECK(left.uncertain);
    // A cleanup unwound because the DSP went down leaves nothing on the new DSP.
    ArSeq lost{}; lost.dsp_down=1; lost.timeouts=1;
    left.uncertain=true; left.handle=0x77;
    left.cleaned(lost);
    CHECK(!left.uncertain && left.handle==0);
}

void ampFailureProbesAgain() {
    Amplifiers amps;
    CHECK(amps.probeAtOpen());
    amps.probed(false);
    CHECK(amps.probeAtOpen());   // the next open probes again
    amps.probed(true);
    CHECK(!amps.probeAtOpen());
    ArSeq s{}; s.error=ArSeqErrLocal;   // the start of the amplifiers failed
    amps.closed(s);
    CHECK(amps.probeAtOpen());
}

void heldClockReleased() {
    unsigned held, keep, all;
    const ArStep *r=ar_speaker_steps_held(1,0,&held);
    ar_speaker_steps_held(1,1,&keep);
    ar_speaker_steps(&all);
    CHECK(held==all && keep==all-1 && !r[0].build && r[0].undo);
}

void spfWithoutLimit() {
    GprSpfProbe p;
    gpr_spf_init(&p,GPR_PORT_APM,0);
    uint8_t q[GPR_HEADER_BYTES];
    for(unsigned i=0;i<1000;++i) {
        CHECK(gpr_spf_next(&p,q));
        CHECK(gpr_spf_timeout(&p)!=SpfDone);
    }
    CHECK(p.state==SpfIdle);
}

// ---- CapturePipeline host tests ----
struct CapRig {
    IOService svc;
    IOLock lk;
    uint64_t now = 1000;
    unsigned readyCount = 0, stoppedCount = 0;
    uint32_t lastReady = 0, lastStopped = 0;
    bool callbackSawUnlocked = true;

    static void noopNotify() {}
    static void onReady(void *ctx, uint32_t attempt) {
        auto *r = static_cast<CapRig *>(ctx);
        if (!r->lk.mu.try_lock()) r->callbackSawUnlocked = false;
        else r->lk.mu.unlock();
        ++r->readyCount;
        r->lastReady = attempt;
    }
    static void onStopped(void *ctx, uint32_t attempt) {
        auto *r = static_cast<CapRig *>(ctx);
        if (!r->lk.mu.try_lock()) r->callbackSawUnlocked = false;
        else r->lk.mu.unlock();
        ++r->stoppedCount;
        r->lastStopped = attempt;
    }
    explicit CapRig(bool hwInit = true) {
        gCapDsp.reset();
        memset(gPcmBuf, 0, sizeof gPcmBuf);
        gPcmWindowOk = true;
        gHwInitOk = hwInit;
        gHwOnResult = 0;
        gHwOffResult = 0;
        gHwOnActive = gHwOffActive = false;
        gHwOnCalls = gHwOffCalls = 0;
        sm8750power::gIslandReady = true;
        CHECK(erhaicapture::initialize(&svc, &lk, nullptr, noopNotify) == hwInit);
        const Sm8750InputSink s = {this, onReady, onStopped};
        erhaicapture::bind(&s);
    }
    void request(int id) {
        IOLockLock(&lk);
        erhaicapture::requestLocked(id);
        IOLockUnlock(&lk);
    }
    void step(bool dspReady = true, bool allow = true) {
        now += 10;
        if (!gCapDsp.replies.empty()) {
            auto pkt = gCapDsp.replies.front();
            gCapDsp.replies.pop_front();
            ArAnswer a{};
            int kind = ar_parse(pkt.data(), uint32_t(pkt.size()), &a);
            erhaicapture::packet(pkt.data(), unsigned(pkt.size()), a, kind);
        }
        erhaicapture::advance(now, dspReady, allow);
    }
    void drive(unsigned n, bool dspReady = true) {
        while (n--) step(dspReady);
    }
    void deliverRead(uint32_t dataBytes, int16_t sampleValue) {
        CHECK(!gCapDsp.reads.empty());
        const unsigned slot = (gCapDsp.reads.front().token - erhaicapture::pump.token_base);
        CHECK(slot < erhaicapture::slots);
        auto *dst = static_cast<int16_t *>(pcmAt(pcmDirectionBytes + slot * erhaicapture::periodBytes));
        for (unsigned i = 0; i < dataBytes / sizeof(int16_t); ++i) dst[i] = sampleValue;
        auto pkt = gCapDsp.makeReadDone(dataBytes);
        ArAnswer a{};
        int kind = ar_parse(pkt.data(), uint32_t(pkt.size()), &a);
        erhaicapture::packet(pkt.data(), unsigned(pkt.size()), a, kind);
    }
};

void captureColdStartReady() {
    CapRig r;
    r.request(7);
    r.drive(60, true);
    CHECK(!gCapDsp.reads.empty() && r.readyCount == 0 && r.stoppedCount == 0);
    // A zero-byte READ_DONE does not signal readiness.
    r.deliverRead(0, 0);
    CHECK(r.readyCount == 0 && r.stoppedCount == 0);
    // First full period (240 stereo frames = 960 bytes) signals ready(7) once outside lock.
    r.deliverRead(960, 0x1234);
    CHECK(r.readyCount == 1 && r.lastReady == 7 && r.stoppedCount == 0 && r.callbackSawUnlocked);
    int16_t plain[240 * 2] = {}, rec[240 * 2] = {};
    IOLockLock(&r.lk);
    const unsigned popped = erhaicapture::popLocked(plain, rec, 240);
    IOLockUnlock(&r.lk);
    CHECK(popped == 240 && plain[0] == 0x1234 && rec[0] != 0);
    // Second period does not re-fire ready.
    r.deliverRead(960, 0x2222);
    CHECK(r.readyCount == 1);
}

void captureFailFastAndNegativeStop() {
    // 1. !dspReady fails fast once; reconnect() + dspReady before requestLocked(0) does not restart.
    {
        CapRig r;
        r.request(11);
        r.step(false);
        CHECK(r.stoppedCount == 1 && r.lastStopped == 11 && r.readyCount == 0);
        erhaicapture::reconnect();
        const unsigned sentBefore = gCapDsp.sent;
        r.drive(10, true);
        IOLockLock(&r.lk);
        const bool needs = erhaicapture::needsStartLocked();
        IOLockUnlock(&r.lk);
        CHECK(!needs && gCapDsp.sent == sentBefore && gHwOnCalls == 0 && r.readyCount == 0 && r.stoppedCount == 1);
        // A new attempt ID starts cleanly.
        r.request(12);
        r.drive(60, true);
        r.deliverRead(960, 0x1111);
        CHECK(r.readyCount == 1 && r.lastReady == 12);
        // Negative input is treated as stop (on = false).
        r.request(-1);
        r.drive(60, true);
        CHECK(!erhaicapture::active());
    }
    // 2. !usable() fails fast immediately.
    {
        CapRig r(false);
        r.request(13);
        r.step(true);
        CHECK(r.stoppedCount == 1 && r.lastStopped == 13 && r.callbackSawUnlocked);
    }
    // 3. New attempt arriving while superseded epoch unwinds during DSP-down fails fast.
    {
        CapRig r;
        r.request(14);
        r.drive(60, true);
        r.deliverRead(960, 0x1000);
        CHECK(r.readyCount == 1);
        erhaicapture::disconnect(true);
        r.request(15);
        r.step(false);
        CHECK(r.stoppedCount == 1 && r.lastStopped == 15);
    }
}

void captureFailurePathsAndCleanup() {
    // 1. !preparePcmWindow()
    {
        CapRig r;
        gPcmWindowOk = false;
        r.request(21);
        r.step(true);
        CHECK(r.stoppedCount == 1 && r.lastStopped == 21 && !erhaicapture::active());
    }
    // 2. ClockUp ArSeqFailed
    {
        CapRig r;
        gCapDsp.refuseOpcode = AR_OP_PRM_REQUEST;
        r.request(22);
        r.drive(40, true);
        CHECK(r.stoppedCount == 1 && r.lastStopped == 22 && !erhaicapture::active());
    }
    // 3. HardwareOn result != 0
    {
        CapRig r;
        gHwOnResult = -1;
        r.request(23);
        r.drive(60, true);
        CHECK(r.stoppedCount == 1 && r.lastStopped == 23 && !erhaicapture::active());
    }
    // 4. Graph failure before ready
    {
        CapRig r;
        gCapDsp.refuseOpcode = AR_OP_GRAPH_START;
        r.request(24);
        r.drive(80, true);
        CHECK(r.stoppedCount == 1 && r.lastStopped == 24 && !erhaicapture::active());
    }
    // 5. Cleanup unconfirmed (!s.dsp_down) fails attempt; same-pass Lost|Back during Cleanup clears uncertain.
    {
        CapRig r;
        r.request(25);
        r.drive(60, true);
        r.deliverRead(960, 0x0500);
        CHECK(r.readyCount == 1);
        // Stop with silent DSP so graph close times out -> graphLeft.uncertain = true.
        gCapDsp.silent = true;
        r.request(0);
        for (unsigned i = 0; i < 60 && erhaicapture::active(); ++i) {
            r.now += 6000;
            erhaicapture::advance(r.now, true, true);
        }
        CHECK(!erhaicapture::active() && erhaicapture::graphLeft.uncertain);
        // Next open enters Cleanup while DSP stays silent -> fails with stopped(26) and stays uncertain.
        r.request(26);
        for (unsigned i = 0; i < 60; ++i) {
            r.now += 6000;
            erhaicapture::advance(r.now, true, true);
            if (!erhaicapture::active() && i > 0) break;
        }
        CHECK(r.stoppedCount == 1 && r.lastStopped == 26 && erhaicapture::graphLeft.uncertain);
        // Next open enters Cleanup, then same-pass Lost|Back clears uncertain via GraphLeftovers::cleaned().
        gCapDsp.silent = false;
        r.request(27);
        r.step(true); // enters Cleanup
        CHECK(erhaicapture::active() && erhaicapture::phase == erhaicapture::Cleanup);
        erhaicapture::disconnect(true);
        gCapDsp.loseLink();
        erhaicapture::reconnect();
        r.drive(5, false);
        CHECK(!erhaicapture::active() && !erhaicapture::graphLeft.uncertain && r.stoppedCount == 2 && r.lastStopped == 27);
        // Reopen with dspReady == true starts directly in ClockUp (zero cleanup GRAPH_CLOSE).
        const unsigned closesBefore = gCapDsp.graphCloses;
        r.request(28);
        r.drive(60, true);
        r.deliverRead(960, 0x0700);
        CHECK(gCapDsp.graphCloses == closesBefore && r.readyCount == 2 && r.lastReady == 28);
    }
}

void captureSupersededUnwind() {
    CapRig r;
    gCapDsp.refuseOpcode = AR_OP_GRAPH_START;
    r.request(30);
    // Advance until Graph has started unwinding after refusal, before reaching Idle.
    for (unsigned i = 0; i < 60; ++i) {
        r.step(true);
        if (erhaicapture::phase == erhaicapture::Graph &&
            (erhaicapture::graph.state == ArSeqUnwinding || erhaicapture::graph.pending_undo)) break;
    }
    CHECK(erhaicapture::phase == erhaicapture::Graph &&
          (erhaicapture::graph.state == ArSeqUnwinding || erhaicapture::graph.pending_undo));
    // Supersede with attempt 31 while attempt 30 unwinds.
    r.request(31);
    for (unsigned i = 0; i < 100 && gCapDsp.reads.empty(); ++i) r.step(true);
    CHECK(r.stoppedCount == 0 && !gCapDsp.reads.empty());
    r.deliverRead(960, 0x0900);
    CHECK(r.readyCount == 1 && r.lastReady == 31 && r.stoppedCount == 0);
}

void captureLostBackDuringHardwareOn() {
    // Case A: pre-ready, Lost|Back while captureHardwareOn is pending with llccIslandReady() == true.
    {
        CapRig r;
        sm8750power::gIslandReady = true;
        gHwOnResult = ArLocalPending;
        r.request(40);
        for (unsigned i = 0; i < 40 && !gHwOnActive; ++i) r.step(true);
        CHECK(erhaicapture::phase == erhaicapture::HardwareOn && gHwOnActive);
        const unsigned sentBefore = gCapDsp.sent, releasesBefore = gCapDsp.prmReleases;
        erhaicapture::disconnect(true);
        erhaicapture::reconnect();
        r.step(false);
        CHECK(r.stoppedCount == 1 && r.lastStopped == 40);
        // HardwareOn completes with 0: must NOT enter startGraph(), must unwind via HardwareOff -> closeClocks() -> Idle with 0 GPR packets.
        gHwOnResult = 0;
        r.drive(10, false);
        CHECK(!erhaicapture::active() && gHwOffCalls == 1 && gCapDsp.sent == sentBefore && gCapDsp.prmReleases == releasesBefore);
    }
    // Case B: post-ready rebuild, Lost|Back while captureHardwareOn is pending with llccIslandReady() == true.
    {
        CapRig r;
        sm8750power::gIslandReady = true;
        r.request(41);
        r.drive(60, true);
        r.deliverRead(960, 0x0a00);
        CHECK(r.readyCount == 1 && r.lastReady == 41);
        // First DSP loss + back triggers rebuild.
        erhaicapture::disconnect(true);
        gCapDsp.loseLink();
        erhaicapture::reconnect();
        r.drive(10, false);
        CHECK(!erhaicapture::active() && r.stoppedCount == 0);
        gHwOnResult = ArLocalPending;
        for (unsigned i = 0; i < 40 && !gHwOnActive; ++i) r.step(true);
        CHECK(erhaicapture::phase == erhaicapture::HardwareOn && gHwOnActive);
        // Second Lost|Back while HardwareOn is pending.
        const unsigned sentBefore = gCapDsp.sent, releasesBefore = gCapDsp.prmReleases;
        const unsigned offBefore = gHwOffCalls;
        erhaicapture::disconnect(true);
        erhaicapture::reconnect();
        gHwOnResult = 0;
        r.drive(10, false);
        CHECK(!erhaicapture::active() && gHwOffCalls == offBefore + 1 &&
              gCapDsp.sent == sentBefore && gCapDsp.prmReleases == releasesBefore && r.stoppedCount == 0);
        // Once dspReady == true, rebuilds cleanly from ClockUp without duplicate ready or spurious stopped.
        r.drive(60, true);
        CHECK(!gCapDsp.reads.empty());
        r.deliverRead(960, 0x0b00);
        CHECK(r.readyCount == 1 && r.stoppedCount == 0);
    }
    // Case C: pre-launch HardwareOn (!hasHardwareAction(captureHardwareOn)) with Lost|Back + dspReady == true.
    {
        CapRig r;
        sm8750power::gIslandReady = true;
        r.request(42);
        // Step until ClockUp transitions to HardwareOn (before HardwareOn executes).
        for (unsigned i = 0; i < 40 && erhaicapture::phase != erhaicapture::HardwareOn; ++i) r.step(true);
        CHECK(erhaicapture::phase == erhaicapture::HardwareOn && gHwOnCalls == 0 && !gHwOnActive);
        const unsigned sentBefore = gCapDsp.sent;
        erhaicapture::disconnect(true);
        erhaicapture::reconnect();
        r.step(true); // dspReady == true, but clocksHeld == false!
        CHECK(gHwOnCalls == 0 && !erhaicapture::active() && gCapDsp.sent == sentBefore);
    }
}

void captureBindFence() {
    CapRig r;
    struct Fence {
        std::mutex mu;
        std::condition_variable cv;
        bool inCallback = false;
        bool release = false;
        uint32_t seenAttempt = 0;
    } fence;
    const Sm8750InputSink blockingSink = {
        &fence,
        [](void *ctx, uint32_t attempt) {
            auto *f = static_cast<Fence *>(ctx);
            std::unique_lock<std::mutex> g(f->mu);
            f->seenAttempt = attempt;
            f->inCallback = true;
            f->cv.notify_all();
            f->cv.wait(g, [&] { return f->release; });
        },
        nullptr
    };
    erhaicapture::bind(&blockingSink);
    r.request(50);
    r.drive(60, true);
    CHECK(!gCapDsp.reads.empty());
    const unsigned slot = gCapDsp.reads.front().token - erhaicapture::pump.token_base;
    auto *dst = static_cast<int16_t *>(pcmAt(pcmDirectionBytes + slot * erhaicapture::periodBytes));
    for (unsigned i = 0; i < 480; ++i) dst[i] = 0x0c00;
    auto pkt = gCapDsp.makeReadDone(960);
    ArAnswer a{};
    int kind = ar_parse(pkt.data(), uint32_t(pkt.size()), &a);

    std::atomic<bool> bindDone{false};
    std::thread t1([&] { erhaicapture::packet(pkt.data(), unsigned(pkt.size()), a, kind); });
    {
        std::unique_lock<std::mutex> g(fence.mu);
        fence.cv.wait(g, [&] { return fence.inCallback; });
    }
    const unsigned sleepsBefore = r.lk.sleeps.load(std::memory_order_acquire);
    std::thread t2([&] {
        erhaicapture::bind(nullptr);
        bindDone.store(true, std::memory_order_release);
    });
    // Wait deterministically until t2 enters IOLockSleep on &calling.
    {
        std::unique_lock<std::mutex> g(r.lk.mu);
        r.lk.cv.wait(g, [&] { return r.lk.sleeps.load(std::memory_order_acquire) > sleepsBefore; });
        CHECK(!bindDone.load(std::memory_order_acquire) && r.lk.lastEvent == &erhaicapture::calling);
    }
    {
        std::lock_guard<std::mutex> g(fence.mu);
        fence.release = true;
    }
    fence.cv.notify_all();
    t1.join();
    t2.join();
    CHECK(bindDone.load(std::memory_order_acquire) && fence.seenAttempt == 50);
}
}

int main() {
    queueFull();
    linkGenerations();
    unconfirmedCloseThenOpen();
    ampFailureProbesAgain();
    heldClockReleased();
    spfWithoutLimit();
    captureColdStartReady();
    captureFailFastAndNegativeStop();
    captureFailurePathsAndCleanup();
    captureSupersededUnwind();
    captureLostBackDuringHardwareOn();
    captureBindFence();
    std::puts("audio recovery: ok");
}
