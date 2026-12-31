// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the board's actual display-off path without generating HID events.
#include "Nt36536Gesture.h"
#include "PenFrame.h"
#include <ErhaiTouchWakeGrant.h>
#include <assert.h>
#include <initializer_list>
#include <string.h>
#include <vector>

// Only the report checksum from Nt36536Protocol.h should run here. protocol.c covers the pins.
static inline void touch_spi_set(touch_spi *, touch_spi_pin, int) { assert(false); }
static inline uint32_t touch_spi_get(touch_spi *, touch_spi_pin) { assert(false); return 0; }
static inline void touch_spi_barrier(touch_spi *) { assert(false); }
static inline void touch_spi_pace(touch_spi *) { assert(false); }
static inline void touch_spi_pace_queued(touch_spi *) { assert(false); }
static inline void touch_spi_pace_loaded(touch_spi *, uint32_t) { assert(false); }
static inline void touch_delay_us(unsigned) { assert(false); }

namespace {
using namespace erhaitouch;
struct Board {
    Gesture g;
    WakeGrant grant;
    bool reload = false, live = true, latched = false, armed = false;
    bool permit = true, accept = true, early = false, cancelRead = false;
    unsigned sleepAcks = 0, lostSleep = 0, wakeCalls = 0;
    bool sleepInRead = false, sleepAtRequest = false;
    uint16_t noAck = 0, cancel = 0, current = 0;
    std::vector<uint16_t> writes;
    std::vector<unsigned> delays;
    uint8_t report[kReportBytes]{};

    Board() { grant.displayOff(true); }
    void pass() { g.park(*this, reload); }
    void prepare() {
        assert(grant.request());
        pass();
        assert(grant.ready() && !armed && !sleepAcks);
    }
    void listen() {
        prepare();
        assert(grant.arm(1, 2));
        pass();
    }
    void releaseContacts() { armed = false; }
    bool beginGesture() { return grant.begin() && live && permit; }
    bool gestureValid() const { return live && grant.valid(); }
    bool shouldPark() const { return grant.parked(); }
    bool prepared() { return grant.prepared(); }
    bool waitingForPanel() const { return grant.ready(); }
    void endGesture() { grant.finish(); }
    bool irqLatched() const { return latched; }
    void maskAndClearIrq() { armed = latched = false; }
    void armIrq() { assert(gestureValid()); armed = true; }
    void ackSleep() { assert(!armed && !g.opened); ++sleepAcks; }
    void sleepCommandFailed() { ++lostSleep; }
    void writeCommand(uint8_t c) {
        writes.push_back(current = c);
        if (early && c == 0x13) latched = true;
    }
    bool stopPen() {
        return stylus::scanModeCommand(stylus::kPenTypeOff, [&](uint16_t w) {
            if (!gestureValid()) return false;
            writes.push_back(current = w);
            return true;
        }, [&] { return readCommand(); }, [&](unsigned ms) { sleepMs(ms); });
    }
    void sleepMs(unsigned ms) {
        delays.push_back(ms);
        if (current == cancel && ms == 20) grant.systemSleep(true);
    }
    uint8_t readCommand() const {
        if (current == cancel) return 1; // Normally a rewrite, but PM just revoked permission.
        return current == noAck ? uint8_t(current) : 0;
    }
    void readGesture(uint8_t *p, unsigned len) {
        assert(!armed && len == sizeof(report));
        memcpy(p, report, len);
        if (cancelRead) grant.revoke();
        if (sleepInRead) grant.systemSleep(true);
    }
    bool requestDisplay() {
        if (sleepAtRequest) {
            grant.systemSleep(true);
            assert(!grant.consume());
            return false;
        }
        assert(!armed && grant.consume());
        ++wakeCalls;
        return accept;
    }
    void frame(unsigned id, unsigned group = 0) {
        memset(report, 0, sizeof(report));
        report[0] = uint8_t((group ? 30 : id) << 3);
        report[1] = group;
        report[2] = group ? id : 0;
        report[64] = uint8_t(-report[0] - report[1] - report[2]);
        report[119] = 1; // Not part of the touch checksum.
        latched = true;
    }
};
}

int main()
{
    using Words = std::vector<uint16_t>;
    const Words entry{0x117f, 0x13}, parked{0x117f, 0x13, 0x11};
    for (unsigned group : {0u, 1u}) {
        Board b;
        b.frame(15, group);
        assert(doubleTap(b.report, sizeof b.report) && !doubleTap(b.report, sizeof b.report - 1));
        b.prepare(); // Clear a latched contact from before the command.
        assert(!b.latched && b.writes == entry && b.delays == std::vector<unsigned>({20, 20, 50}));
        b.frame(15, group);
        b.pass();
        assert(!b.armed && b.latched && !b.wakeCalls);
        assert(b.grant.arm(1, 2));
        b.pass();
        b.frame(15);
        b.pass();
        assert(b.g.pending && !b.armed && b.wakeCalls == 1 && !b.grant.consume());
        b.grant.revoke();
        b.pass();
        assert(b.writes == parked && !b.g.pending && b.sleepAcks == 1);
    }
    {
        Board b;
        b.frame(15);
        b.early = true; // IRQ between the write and the ACK.
        b.listen();
        assert(b.wakeCalls == 1 && !b.armed);
    }
    {
        Board b;
        b.listen();
        assert(b.armed);
        for (unsigned id = 0; id < 32; ++id) {
            if (id == 15) continue;
            b.frame(id);
            b.pass();
            assert(!b.wakeCalls && b.armed);
        }
        b.frame(15, 2);
        b.pass();
        b.frame(15, 1);
        b.report[64] ^= 1;
        b.pass();
        assert(b.armed && b.writes == entry && !b.wakeCalls);
    }
    for (unsigned code : {0x77, 0xfd, 0xfe}) {
        Board b;
        b.listen();
        const unsigned limit = code == 0x77 ? 1 : NT36536_WATCHDOG_REPORTS;
        auto report = [&] {
            memset(b.report, 0, sizeof b.report);
            memset(b.report, code, 6);
            b.report[64] = uint8_t(-6 * code);
            b.latched = true;
            b.pass();
        };
        for (unsigned i = 1; i < limit; ++i) report();
        b.frame(3);
        b.pass(); // Nonconsecutive watchdog reports must not accumulate.
        for (unsigned i = 1; i < limit; ++i) report();
        assert(b.armed && !b.reload);
        report();
        assert(!b.armed && b.reload && !b.g.opened && !b.wakeCalls && b.writes == parked);
        b.frame(15);
        b.pass();
        assert(!b.armed && !b.wakeCalls && b.writes == parked);
    }
    for (unsigned now : {2, 3}) {
        Board b;
        b.prepare();
        b.frame(15);
        assert(!b.grant.arm(now, 2)); // DCS finished at or after the reply deadline.
        b.pass();
        assert(!b.armed && !b.wakeCalls && !b.grant.valid() && b.writes == parked);
    }
    for (unsigned reason = 0; reason < 5; ++reason) {
        Board b;
        switch (reason) {
        case 0: b.grant.enable(false); b.grant.enable(true); break;
        case 1: b.grant.revoke(); b.grant.displayOff(true); break; // Coalesced on/off.
        case 2: b.grant.systemSleep(true); b.grant.systemSleep(false); break;
        case 3: b.grant.stop(); break;
        case 4: b.grant.displayOff(false); break;
        }
        assert(!b.grant.request());
        b.pass();
        assert(!b.armed && !b.g.opened && b.writes.empty());
        b.grant.displayOff(false);
        b.grant.displayOff(true);
        assert(b.grant.request() == (reason != 3));
    }
    for (unsigned reason = 0; reason < 3; ++reason) {
        Board b;
        assert(b.grant.request());
        if (!reason) b.live = false;
        if (reason == 1) b.permit = false;
        if (reason == 2) b.reload = true;
        b.pass();
        assert(!b.grant.waiting() && !b.grant.arm(1, 2) && !b.armed && b.writes.empty() && b.sleepAcks);
    }
    for (unsigned reason = 0; reason < 4; ++reason) {
        Board b;
        if (reason < 2) b.noAck = reason ? 0x13 : 0x117f;
        else b.cancel = reason == 2 ? 0x117f : 0x13;
        assert(b.grant.request());
        b.pass();
        assert(b.reload && !b.g.opened && !b.grant.arm(1, 2) && b.sleepAcks == 1);
        assert(b.writes == (reason % 2 ? parked : Words{0x117f}));
    }
    for (unsigned reason = 0; reason < 8; ++reason) {
        Board b;
        b.prepare();
        if (reason) {
            assert(b.grant.arm(1, 2));
            b.pass();
            assert(b.armed);
        }
        b.frame(15);
        switch (reason) {
        case 0: b.grant.revoke(); break; // DCS failed before arm.
        case 1: b.grant.enable(false); break;
        case 2: b.cancelRead = true; break; // Hall or a pending wake during SPI.
        case 3: b.sleepInRead = true; break;
        case 4: b.sleepAtRequest = true; break;
        case 5: b.grant.stop(); break;
        case 6: b.grant.systemSleep(true); b.noAck = 0x11; break;
        case 7: b.accept = false; break;
        }
        b.pass();
        assert(!b.g.opened && !b.armed && b.sleepAcks == 1 && b.reload);
        assert(b.writes == parked && b.wakeCalls == (reason == 7) && b.lostSleep == (reason == 6));
        assert(!b.grant.arm(1, 2) && !b.grant.request());
    }
    return 0;
}
