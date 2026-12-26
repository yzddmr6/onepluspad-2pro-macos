// SPDX-License-Identifier: BSD-2-Clause-Patent
// Playback.h: the speaker and the external display at one model of the DSP. What happens to one is not felt by the other, and a
// display whose link goes silent has its graph closed first and plays again once the link is back.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>
#include "Playback.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
using namespace erhai;

static uint32_t le32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static constexpr uint32_t kDisplayTokens = 0x40000000;

// Answers every command at the next turn, returns one period of each stream per 10 ms.
static struct Dsp {
    std::deque<std::vector<uint8_t>> answers;
    std::map<uint32_t, std::deque<GprPacket>> queued;    // WRITEs by the port they came from
    std::map<uint32_t, std::deque<std::vector<uint8_t>>> payloads;
    unsigned inFlight = 0, handle = 0x70;
    uint32_t refuse = 0, refuseTokens = 0;               // this opcode of that playback, once
    uint32_t badWrite = 0;                               // the next WRITE_DONE to this port reports an error

    static bool isDisplay(uint32_t token) { return token >= kDisplayTokens; }
    void reply(const GprPacket &q, uint32_t opcode, const void *payload, uint32_t bytes) {
        GprPacket r{};
        r.dst_domain = q.src_domain; r.src_domain = q.dst_domain;
        r.src_port = q.dst_port; r.dst_port = q.src_port;
        r.token = q.token; r.opcode = opcode;
        std::vector<uint8_t> out(GPR_MAX_PACKET);
        out.resize(gpr_encode(out.data(), GPR_MAX_PACKET, &r, payload, bytes));
        CHECK(!out.empty());
        answers.push_back(out);
    }
    void send(const uint8_t *bytes, unsigned size) {
        GprPacket q;
        CHECK(gpr_decode(bytes, size, &q) == GprOk);
        if (q.opcode == AR_OP_WRITE) {
            const bool display = q.src_port == AR_PORT_DATA + 2;
            CHECK(isDisplay(q.token) == display && (le32(bytes + GPR_HEADER_BYTES) - 0x40000000) / (64 * 1024) == (display ? 2 : 0));
            queued[q.src_port].push_back(q);
            payloads[q.src_port].emplace_back(bytes + GPR_HEADER_BYTES, bytes + size);
            return;
        }
        CHECK(++inFlight == 1);   // one command at a time, whoever's
        uint32_t w[2] = {q.opcode, 0};
        if (q.opcode == refuse && isDisplay(q.token) == isDisplay(refuseTokens)) { w[1] = 1; refuse = 0; }
        if (q.opcode == AR_OP_MEM_MAP && !w[1]) { w[0] = ++handle; reply(q, AR_OP_MEM_MAP_DONE, w, 4); }
        else reply(q, GPR_OP_BASIC_RESULT, w, 8);
    }
    void period() {
        for (auto &[port, writes] : queued) {
            if (writes.empty()) continue;
            const auto &p = payloads[port].front();
            uint32_t w[4] = {le32(&p[0]), le32(&p[4]), le32(&p[8]), badWrite == port ? 5u : 0u};
            if (badWrite == port) badWrite = 0;
            reply(writes.front(), AR_OP_WRITE_DONE, w, sizeof w);
            writes.pop_front();
            payloads[port].pop_front();
        }
    }
} dsp;

static uint64_t clockUs;
static uint8_t memory[3][64 * 1024];
static std::map<std::string, uint64_t> properties;
static std::vector<void *> woken;

struct Env {
    static constexpr uint32_t kIova = 0x40000000;
    static constexpr unsigned kWindow = sizeof memory[0];
    static void lock() {}
    static void unlock() {}
    static void sleep(void *) { CHECK(!"one thread"); }
    static void wakeup(void *event) { woken.push_back(event); }
    static int send(const uint8_t *bytes, unsigned size) { dsp.send(bytes, size); return 0; }
    template<class T> static void property(const char *name, T value) { properties[name] = value; }
    template<class... A> static void log(const char *, A...) {}
    static void irqs(uint64_t (&)[3]) {}
    static uint64_t nowUs() { return clockUs; }
    static void *at(unsigned offset) { return &memory[0][0] + offset; }
    static void clean(void *, unsigned bytes) { CHECK(bytes == periodBytes); }
};
struct Route {
    bool there = true;
    bool usable() const { return there; }
    bool prepare() { return true; }
    void release() {}
    void closed(const ArSeq &, bool) {}
    void cleaned() {}
    void lost() {}
    bool fallback(const ArSeq &) { return false; }
    unsigned fill(void *slot, const Sm8750OutputSink &sink, uint64_t hostTime) { return sink.pull(sink.context, slot, periodFrames, hostTime); }
    static int done(void *) { return 0; }
};
static uint32_t badBuild(const ArSeq *, uint8_t *, uint32_t, uint32_t) { return 0; }
struct Speaker : Route {
    static constexpr const char *kName = "speaker", *kTag = "", *kProperties = "Playback";
    static constexpr uint32_t kTokens = 0, kPort = AR_PORT_DATA;
    static constexpr unsigned kOffset = 0;
    bool failOnce = false, fellBack = false;
    void plan(ArPlaybackPlan &p) { ar_speaker_defaults(&p); p.sink_on = p.sink_off = done; }
    // The clock is held: no PRM command, which the model does not know.
    const ArStep *steps(bool, unsigned *n) {
        if (failOnce) {
            static const ArStep bad[] = {{"experimental open", badBuild, 0, 0, 0, 0, 0, 0, 0, 0}};
            *n = 1;
            return bad;
        }
        return ar_speaker_steps_held(1, 1, n);
    }
    bool fallback(const ArSeq &seq) {
        if (!failOnce || !seq.error) return false;
        failOnce = false;
        fellBack = true;
        return true;
    }
};
struct Display : Route {
    static constexpr const char *kName = "display", *kTag = "display ", *kProperties = "DisplayPlayback";
    static constexpr uint32_t kTokens = kDisplayTokens, kPort = AR_PORT_DATA + 2;
    static constexpr unsigned kOffset = 2 * sizeof memory[0];
    void plan(ArPlaybackPlan &p) { ar_display_defaults(&p); p.sink_on = p.sink_off = done; }
    const ArStep *steps(bool, unsigned *n) { return ar_display_steps(n); }
};

struct Device {
    uint8_t fill;
    unsigned ready = 0, stopped = 0, pulls = 0;
    static uint32_t pull(void *self, void *frames, uint32_t count, uint64_t) {
        auto *d = static_cast<Device *>(self);
        ++d->pulls;
        memset(frames, d->fill, count * frameBytes);
        return count;
    }
    Sm8750OutputSink sink() {
        return {this, [](void *self, uint64_t) { ++static_cast<Device *>(self)->ready; },
                [](void *self, int) { ++static_cast<Device *>(self)->stopped; }, pull};
    }
};

struct Rig {
    Playback<Env, Speaker> speaker;
    Playback<Env, Display> display;
    Device speakerDevice{0x11}, displayDevice{0x22};
    bool dspReady = true;

    Rig() {
        dsp = {};
        properties.clear();
        memset(memory, 0, sizeof memory);
        const Sm8750OutputSink s = speakerDevice.sink(), d = displayDevice.sink();
        speaker.bind(&s);
        display.bind(&d);
    }
    // As ErhaiAudio's worker: one message a turn, then both playbacks.
    void turn() {
        clockUs += 10000;
        dsp.period();
        for (;;) {
            std::vector<uint8_t> m;
            if (!dsp.answers.empty()) {
                m = dsp.answers.front();
                dsp.answers.pop_front();
                ArAnswer a{};
                const int kind = ar_parse(m.data(), uint32_t(m.size()), &a);
                if (kind != ArWriteDone) --dsp.inFlight;
                speaker.packet(m.data(), unsigned(m.size()), clockUs, a, kind);
                display.packet(m.data(), unsigned(m.size()), clockUs, a, kind);
            }
            speaker.run(clockUs / 1000, dspReady, !display.commandPending(), 10000);
            display.run(clockUs / 1000, dspReady, !speaker.commandPending(), 10000);
            if (dsp.answers.empty()) return;
        }
    }
    void turns(unsigned n) { while (n--) turn(); }
    // The display's graph has begun and none of its commands is out.
    void begin() {
        display.run(clockUs / 1000, true, false, 10000);
        CHECK(display.active() && display.open);
    }
    // The speaker plays through whatever this is.
    template<class F> void undisturbed(F f) {
        const unsigned before = speakerDevice.pulls, turnsBefore = unsigned(clockUs / 10000);
        f();
        CHECK(speakerDevice.pulls - before == unsigned(clockUs / 10000) - turnsBefore);
        CHECK(speakerDevice.ready == 1 && !speakerDevice.stopped && !properties.count("PlaybackGraphStops"));
    }
    void bothPlay() {
        speaker.requestLocked(true);
        turns(20);
        CHECK(speakerDevice.ready == 1 && speakerDevice.pulls && !displayDevice.ready);
        undisturbed([&] { display.requestLocked(true); turns(20); });
        CHECK(displayDevice.ready == 1 && displayDevice.pulls);
    }
};

// Each stream's samples are in its own window, and each stops alone.
static void testTwo() {
    Rig r;
    r.bothPlay();
    for (uint8_t b : memory[0]) CHECK(b == 0 || b == 0x11);
    for (uint8_t b : memory[1]) CHECK(b == 0);
    for (uint8_t b : memory[2]) CHECK(b == 0 || b == 0x22);
    CHECK(memory[0][0] == 0x11 && memory[2][0] == 0x22);
    r.undisturbed([&] { r.display.requestLocked(false); r.turns(10); });
    CHECK(!r.display.active() && !r.display.open && properties["DisplayPlaybackGraphStops"] == 1);
    r.speaker.requestLocked(false);
    r.turns(10);
    CHECK(!r.speaker.active() && properties["PlaybackGraphStops"] == 1);
}

// The DSP refuses the display's graph: its open fails, once, and the next one works.
static void testRefused() {
    Rig r;
    r.speaker.requestLocked(true);
    r.turns(20);
    dsp.refuse = AR_OP_GRAPH_START;
    dsp.refuseTokens = kDisplayTokens;
    r.undisturbed([&] {
        r.display.requestLocked(true);
        r.turns(20);
        CHECK(r.displayDevice.stopped == 1 && !r.displayDevice.ready && !r.display.active() && !r.display.wantsStartLocked());
        r.display.requestLocked(false);
        r.display.requestLocked(true);
        r.turns(20);
        CHECK(r.displayDevice.ready == 1);
    });
}

// A period the DSP failed rebuilds that stream for the same open.
static void testPeriodError() {
    Rig r;
    r.bothPlay();
    r.undisturbed([&] {
        dsp.badWrite = Display::kPort;
        r.turns(30);
    });
    CHECK(r.displayDevice.ready == 2);
}

// The link goes silent: nothing plays once `open` fell, and the port's thread is told; ready again, the stream is back for the same open.
static void testSilent() {
    Rig r;
    r.bothPlay();
    r.undisturbed([&] {
        r.display.route.there = false;
        woken.clear();
        for (unsigned n = 0; r.display.open; ++n) { CHECK(n < 10); r.turn(); }
        bool told = false;
        for (void *event : woken) told |= event == &r.display.open;
        CHECK(told && !r.display.active() && dsp.queued[Display::kPort].empty());
        r.turns(20);
        CHECK(!r.display.active() && r.displayDevice.ready == 1 && !r.display.wantsStartLocked());
        r.display.route.there = true;
        CHECK(r.display.wantsStartLocked());
        r.turns(20);
        CHECK(r.displayDevice.ready == 2);
        // Silent again before the stream was up.
        r.display.route.there = false;
        r.turns(20);
        r.display.route.there = true;
        r.begin();
        r.display.route.there = false;
        r.turns(20);
        CHECK(!r.display.active() && r.displayDevice.ready == 2);
        r.display.route.there = true;
        r.turns(20);
        CHECK(r.displayDevice.ready == 3);
    });
    // An open while it is silent fails at once.
    r.display.requestLocked(false);
    r.turns(10);
    r.display.route.there = false;
    const unsigned stopped = r.displayDevice.stopped;
    r.display.requestLocked(true);
    r.turn();
    CHECK(r.displayDevice.stopped == stopped + 1 && !r.display.active());
}

// An unconfirmed close is cleared before the next open; a link that went silent meanwhile does not leave the port's thread waiting.
static void testCleanupSilent() {
    Rig r;
    r.bothPlay();
    dsp.refuse = AR_OP_GRAPH_STOP;
    dsp.refuseTokens = kDisplayTokens;
    r.display.requestLocked(false);
    r.turns(10);
    CHECK(properties["DisplayPlaybackUnconfirmedClose"] == 1);
    r.display.requestLocked(true);
    r.begin();
    r.display.route.there = false;
    woken.clear();
    r.turns(10);
    bool told = false;
    for (void *event : woken) told |= event == &r.display.open;
    CHECK(told && !r.display.open);
    r.display.route.there = true;
    r.turns(20);
    CHECK(r.displayDevice.ready == 2);
}

// A graph whose route can fall back is rebuilt at once as the fallback graph, without stopping the sink.
static void testFallback() {
    Rig r;
    r.speaker.route.failOnce = true;
    r.speaker.requestLocked(true);
    r.turns(20);
    CHECK(r.speaker.route.fellBack && !r.speaker.route.failOnce);
    CHECK(r.speakerDevice.ready == 1 && r.speakerDevice.pulls > 0 && r.speakerDevice.stopped == 0);
    CHECK(r.speaker.active() && properties["PlaybackGraphStarts"] == 1);
    r.undisturbed([&] { r.turns(10); });
}

// The DSP restarted under both.
static void testLost() {
    Rig r;
    r.bothPlay();
    dsp.queued.clear();
    dsp.payloads.clear();
    r.dspReady = false;
    r.speaker.lost();
    r.display.lost();
    r.turns(5);
    CHECK(!r.speaker.active() && !r.display.active() && !dsp.inFlight);
    r.speaker.back();
    r.display.back();
    r.dspReady = true;
    r.turns(40);
    CHECK(r.speakerDevice.ready == 2 && r.displayDevice.ready == 2);
}

int main() {
    testTwo();
    testRefused();
    testPeriodError();
    testSilent();
    testCleanupSilent();
    testFallback();
    testLost();
    puts("PASS playback");
}
