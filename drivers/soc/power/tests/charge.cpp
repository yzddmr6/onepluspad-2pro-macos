// SPDX-License-Identifier: BSD-2-Clause-Patent
// Charge model scenarios against a scripted charger firmware. Build:
// c++ -std=c++17 -fsanitize=address,undefined -I.. -I../protocol charge.cpp
#include "ChargeModel.h"
#include "UsbcPan.h"
#include "BatteryText.h"
#include <assert.h>
#include <stdio.h>
#include <initializer_list>
#include <vector>
using namespace erhaipower;

static uint32_t fixed(uint32_t mv, uint32_t ma) { return (mv / 50) << 10 | ma / 10; }
static uint32_t apdo(uint32_t minMv, uint32_t maxMv, uint32_t ma) {
    return 0xc0000000u | (maxMv / 100) << 17 | (minMv / 100) << 8 | ma / 50;
}

struct Sim {
    ChargeModel m;
    Facts f;
    uint64_t now = 1000;
    std::vector<Write> log;
    std::vector<int> results;     // firmware answers for the next writes, 0 when empty
    int reject = -1;              // a lever the firmware always refuses
    bool stuck = false;           // the pump session does not step
    bool stuckOnOpen = false;     // ... from the first open on
    bool wanted = false;          // the session as the pump last saw it
    uint32_t attachment = 0;
    uint16_t ppsCell = 6100;      // the cell row a PPS session reports
    bool ppsOpen = false;

    Sim() {
        f.battery.known = true; f.battery.mv = 4000; f.battery.ma = 1000; f.battery.temp = 250;
        f.battery.capacity = 5000; f.battery.cycles = 10; f.battery.qualified = true;
        f.battery.fccKnown = f.battery.fccMaxKnown = f.battery.enableKnown = true;
        f.battery.fccUA = 4000000; f.battery.fccMaxUA = 6000000; f.battery.enable = 1;
        f.usb.known = f.usb.online = f.usb.ibusKnown = true; f.usb.vbusUV = 5000000; f.usb.adapterType = 17; f.usb.iclUA = 1500000;
        f.port.known = f.port.connected = f.port.sink = f.port.pd = true;
        f.port.pdos = 2; f.port.pdo[0] = fixed(5000, 3000); f.port.pdo[1] = fixed(9000, 5000);
    }
    void dcp() { f.usb.adapterType = 2; f.port.pd = false; f.port.pdos = 0; }
    // A PD charger with a PPS APDO for the pumps, and the primary pump.
    void pps(uint32_t ma) { f.port.pdos = 3; f.port.pdo[2] = apdo(3300, 11000, ma); f.pump.ppsReady = true; }
    // A charger without PD whose D+/D- the pump may take, and a pump that is there.
    void brick() { dcp(); f.pump.ready = true; }
    bool step() {
        const Write w = m.decide(f, now);
        if (stuckOnOpen && m.pumpWant.session) stuck = true;
        if (stuck) goto written;
        // The pump session steps with what the model wants before the next
        // decision: it detaches on a new attachment, opens on the rising edge
        // and closes on the falling one, keeping the result of a session that
        // ended by itself.
        if (m.pumpWant.attachment != attachment) {
            attachment = m.pumpWant.attachment;
            f.pump.end = PumpStatus::Idle;
            f.pump.responded = f.pump.faulted = false;
        }
        if (m.pumpWant.session && !wanted) f.pump.end = PumpStatus::Running;
        if (!m.pumpWant.session && wanted) {
            if (f.pump.end == PumpStatus::Running) f.pump.end = PumpStatus::Idle;
            f.pump.delivering = f.pump.needsBuckOff = f.pump.buckReady = false;
        }
        wanted = m.pumpWant.session;
        f.pump.seen = m.pumpWant.sequence;
        // A PPS session reports its first request and its targets once open.
        if (m.pumpWant.session && m.pumpWant.kind == PumpWant::Pps && !ppsOpen) {
            ppsOpen = true;
            unsigned target = m.pumpWant.ppsLimitMa < ppsCell ? m.pumpWant.ppsLimitMa : ppsCell;
            if (target > 4000) target = 4000;
            f.pump.ppsTargetMa = uint16_t(target); f.pump.ppsCellMa = ppsCell;
            f.pump.ppsWantMv = 8400; f.pump.ppsWantMa = uint16_t(target < 1000 ? target : 1000);
        }
        if (!m.pumpWant.session && ppsOpen) {
            ppsOpen = false;
            f.pump.ppsWantMv = f.pump.ppsWantMa = f.pump.ppsTargetMa = f.pump.ppsCellMa = 0;
        }
    written:
        if (!w.valid) return false;
        log.push_back(w);
        int r = w.lever == reject ? 7 : 0;
        if (!results.empty()) { r = results.front(); results.erase(results.begin()); }
        m.ack(r, now);
        if (!r && w.lever == Icl) f.usb.iclUA = w.value;
        if (!r && w.lever == Fcc) f.battery.fccUA = w.value;
        if (!r && w.lever == ChgEn) f.battery.enable = w.value;
        now += 50;
        return true;
    }
    // Decisions until nothing is left to write, then the refresh (4 s, 1 s
    // while the input is changing).
    void tick(uint64_t period = 4000) { while (step()) {} now += period; }
    void run(uint64_t ms, uint64_t period = 4000) { const uint64_t end = now + ms; while (now < end) tick(period); }
    // A pump session from insertion to its normal end, and the close.
    void tail() {
        tick(1000);
        const size_t at = mark();
        f.pump.responded = f.pump.delivering = f.pump.needsBuckOff = true; f.usb.ibusUA = 0; tick(1000);
        f.pump.buckReady = true; tick(1000);
        f.pump.end = PumpStatus::Tail; f.pump.delivering = false; tick(1000);
        assert(m.supply.pump.closing && m.supply.suspended && mark() == at + 1);   // nothing moves until closed
        tick(1000);
    }
    size_t mark() const { return log.size(); }
    int find(Lever l, uint32_t v, size_t from = 0) const {
        for (size_t i = from; i < log.size(); ++i) if (log[i].lever == l && log[i].value == v) return int(i);
        return -1;
    }
    unsigned count(Lever l, size_t from = 0) const {
        unsigned n = 0;
        for (size_t i = from; i < log.size(); ++i) n += log[i].lever == l;
        return n;
    }
    int lastEnable() const {
        for (size_t i = log.size(); i--;) if (log[i].lever == ChgEn) return int(log[i].value);
        return -1;
    }
    // The writes from a position on, in order.
    bool seq(size_t from, std::initializer_list<Write> want) const {
        size_t i = from;
        for (const Write &w : want) {
            if (i >= log.size() || log[i].lever != w.lever || log[i].value != w.value) return false;
            ++i;
        }
        return true;
    }
    void raise() {
        tick();
        assert(find(Icl, 500000) >= 0 && find(Pdo, 9000) > find(Icl, 500000));
        f.usb.vbusUV = 9000000; tick();
    }
};

int main() {
    { // Property 6 may report SDP; property 7 says PD_SDP and UCSI has a fixed 9 V object.
        Sim s; s.tick();
        const int fv = s.find(Fv, 4490), limit = s.find(Icl, 500000), pdo = s.find(Pdo, 9000);
        assert(s.find(ChgEn, 0) == 0 && fv > 0 && s.find(ChgEn, 1) > fv);   // off, FV, on
        assert(limit > 0 && pdo > limit && s.count(Aicl) == 0 && s.count(Fcc) == 0);
        size_t at = s.mark();
        s.f.usb.vbusUV = 9000000; s.tick();
        assert(s.find(Icl, 3000000, at) >= 0);                        // min(5 A PDO, 3 A board)
        assert(s.find(Fcc, 6000000, at) >= 0);                        // min(property 11, 2 x 6.1 A curve)
        assert(s.m.raised(s.f));
        at = s.mark(); s.run(60000); assert(s.mark() == at);           // steady: nothing more
    }
    { // UCSI goes stale or loses its source list during the raise: no rollback.
        Sim s; s.tick(); size_t at = s.mark();
        s.f.port.known = false; s.run(8000);
        s.f.usb.vbusUV = 9000000; s.tick();
        assert(s.find(Icl, 3000000, at) >= 0);
        s.f.port.known = true; s.f.port.pdos = 0; s.run(8000);
        s.f.port.pdos = 2; s.run(8000);
        assert(s.find(Pdo, 5000) < 0 && s.count(Icl, at) == 1 && s.m.raised(s.f));
    }
    { // VBUS does not rise within 15 s: back to 5 V, back off, try again.
        Sim s; s.tick(); size_t at = s.mark();
        s.run(12000); assert(s.mark() == at);
        s.run(8000);
        const int five = s.find(Pdo, 5000, at), restore = s.find(Icl, 1500000, at);
        assert(five >= 0 && restore > five);
        at = s.mark(); s.run(4000); assert(s.mark() == at);            // 15 s backoff
        s.run(8000); assert(s.find(Icl, 500000, at) >= 0 && s.find(Pdo, 9000, at) >= 0);
        at = s.mark(); s.run(16000); assert(s.find(Pdo, 5000, at) >= 0);
        at = s.mark(); s.run(24000); assert(s.find(Pdo, 9000, at) < 0); // second failure: 30 s
        s.run(12000); assert(s.find(Pdo, 9000, at) >= 0);
        // A success clears the backoff: the next failure waits 15 s again.
        s.f.usb.vbusUV = 9000000; s.tick(); s.f.usb.vbusUV = 5000000; s.tick();
        at = s.mark(); s.run(12000); assert(s.find(Pdo, 9000, at) < 0);
        s.run(8000); assert(s.find(Pdo, 9000, at) >= 0);
    }
    { // VBUS at or above 11 V: standby current, 5 V, then the saved limit.
        Sim s; s.raise(); const size_t at = s.mark();
        s.f.usb.vbusUV = 11500000; s.tick();
        const int standby = s.find(Icl, 500000, at), five = s.find(Pdo, 5000, at);
        assert(standby >= 0 && five > standby && s.find(Icl, 1500000, at) < 0);
        s.f.usb.vbusUV = 5000000; s.tick();
        assert(s.find(Icl, 1500000, at) > five && s.find(Fcc, 4000000, at) >= 0);
    }
    { // Computer port: one AICL rerun, never ICL or PDO; not before APSD named it.
        Sim s; s.f.usb.adapterType = 0; s.f.port.pd = false; s.f.port.pdos = 0;
        s.run(12000); assert(s.count(Aicl) == 0);
        s.f.usb.adapterType = 1; s.run(60000);
        assert(s.count(Aicl) == 1 && s.count(Icl) == 0 && s.count(Pdo) == 0);
        Sim c; c.f.usb.adapterType = 3; c.f.port.known = false; c.run(20000);
        assert(c.count(Aicl) == 1 && c.count(Icl) == 0 && c.count(Pdo) == 0);
        Sim h; h.f.port.sink = false; h.run(20000);                    // the tablet is the host
        assert(h.mark() == 0);
    }
    { // Full above the cut-off at low current, recharge below the recharge voltage.
        Sim s; s.dcp(); s.tick();
        size_t at = s.mark();
        s.f.battery.mv = 4450; s.f.battery.ma = 500; s.f.battery.capacity = 10000;
        s.run(20000); assert(s.find(ChgEn, 0, at) < 0);
        s.run(8000); assert(s.m.full() && s.find(ChgEn, 0, at) >= 0 && s.find(SetFull, 1, at) >= 0);
        at = s.mark(); s.f.battery.ma = 0; s.f.battery.mv = 4380;
        s.run(20000); assert(s.find(ChgEn, 1, at) < 0);
        s.run(8000); assert(!s.m.full() && s.find(ChgEn, 1, at) >= 0 && s.find(SetFull, 0, at) >= 0);
    }
    { // Leaving the warm region raises FV: off, FV, on.
        Sim s; s.f.battery.temp = 460; s.tick();
        assert(s.find(Fv, 4130) >= 0);
        const size_t at = s.mark(); s.f.battery.temp = 300; s.tick();
        const int off = s.find(ChgEn, 0, at), fv = s.find(Fv, 4490, at), on = s.find(ChgEn, 1, at);
        assert(off >= 0 && fv > off && on > fv);
        // A warm cell above the new FV: FV stays, charging stays off.
        Sim w; w.tick(); const size_t from = w.mark();
        w.f.battery.temp = 460; w.f.battery.mv = 4300; w.tick();
        assert(w.find(ChgEn, 0, from) >= 0 && w.find(Fv, 4130, from) < 0 && w.find(ChgEn, 1, from) < 0);
    }
    { // Cell over-voltage stops charging and the raised input until 4.4 V.
        Sim s; s.raise(); size_t at = s.mark();
        s.f.battery.mv = 4610; s.tick(); assert(s.find(ChgEn, 0, at) >= 0 && s.find(Pdo, 5000, at) >= 0);
        at = s.mark(); s.f.usb.vbusUV = 5000000; s.f.battery.mv = 4450; s.run(8000); assert(s.find(ChgEn, 1, at) < 0);
        s.f.battery.mv = 4390; s.tick(); assert(s.find(ChgEn, 1, at) >= 0 && s.find(Pdo, 9000, at) >= 0);
    }
    { // A firmware timer stopped charging: off until the next sample, on, back off.
        Sim s; s.dcp(); s.tick(); s.f.battery.ma = 0; size_t at = s.mark();
        s.run(56000); assert(s.find(ChgEn, 0, at) < 0);
        s.run(12000); const int off = s.find(ChgEn, 0, at);
        assert(off >= 0 && s.find(ChgEn, 1, size_t(off)) > off && s.m.cell.rearms == 1);
        at = s.mark(); s.run(100000); assert(s.find(ChgEn, 0, at) < 0); // 120 s on the second
        s.run(30000); assert(s.find(ChgEn, 0, at) >= 0 && s.m.cell.rearms == 2);
        at = s.mark(); s.f.battery.ma = 800; s.run(300000); assert(s.find(ChgEn, 0, at) < 0);
    }
    { // 80 % stop, 75 % resume, and the input stays at 9 V meanwhile.
        Sim s; s.raise(); s.f.limit = 80; size_t at = s.mark();
        s.f.battery.capacity = 8000; s.tick(); assert(s.find(ChgEn, 0, at) >= 0);
        s.f.battery.capacity = 7600; s.run(20000); assert(s.find(ChgEn, 1, at) < 0);
        s.f.battery.capacity = 7499; s.tick(); assert(s.find(ChgEn, 1, at) >= 0);
        assert(s.find(Pdo, 5000) < 0 && s.count(Pdo) == 1 && s.m.raised(s.f));
    }
    { // The 48 h charge time stops while held and starts over on resume.
        Sim s; s.dcp(); s.f.battery.ma = 800; s.run(47 * 3600000ull);
        assert(s.lastEnable() == 1);
        s.run(2 * 3600000ull); assert(s.lastEnable() == 0);             // vendor limit without a hold
        Sim h; h.dcp(); h.f.battery.ma = 800; h.f.limit = 80; h.f.battery.capacity = 8000;
        h.run(50 * 3600000ull); assert(h.lastEnable() == 0);
        h.f.battery.capacity = 7400; h.run(3600000); assert(h.lastEnable() == 1);
    }
    { // A refused input write never holds back charging; it is retried every 4 s.
        Sim s; s.reject = Icl; s.run(20000);
        assert(s.lastEnable() == 1 && s.count(Icl) >= 4 && s.count(Icl) <= 6 && s.count(Pdo) == 0);
        Sim l; l.results = {0, 0, 0, 0, -60}; l.tick();                 // the final enable timed out
        assert(l.log[4].lever == ChgEn && l.find(Pdo, 9000) > 4 && l.count(ChgEn) == 2);
        l.tick(); assert(l.lastEnable() == 1 && l.count(ChgEn) == 4);   // unknown: off, then on
    }
    { // A charger the firmware turned back on against a stop is stopped again, once per cell period.
        Sim s; s.dcp(); s.f.limit = 80; s.f.battery.capacity = 8500; s.tick();
        assert(s.lastEnable() == 0); size_t at = s.mark();
        s.f.battery.enable = 1; s.step(); assert(s.mark() == at + 1 && s.log[at].lever == ChgEn && !s.log[at].value);
        s.f.battery.enable = 1; assert(!s.step());                      // an overriding firmware: no write loop
        s.now += 4000; assert(s.step() && s.lastEnable() == 0);
    }
    { // A firmware that stops by itself is not fought through the readback; an unwritten FCC is never touched.
        Sim s; s.dcp(); s.tick(); size_t at = s.mark();
        s.f.battery.enable = 0; s.tick(); assert(s.mark() == at);
        s.f.battery.fccUA = 3000000; s.tick(); assert(s.mark() == at);
    }
    { // No usable cell sample: charging off at the normal FV until there is one.
        Sim s; s.dcp(); s.tick(); size_t at = s.mark();
        s.f.battery.known = false; s.tick(); assert(s.lastEnable() == 0 && s.find(Fv, 4490, at) < 0);
        s.f.battery.known = true; s.tick(); assert(s.lastEnable() == 1);
    }
    { // A new transport loses every acknowledgement: everything again.
        Sim s; s.raise(); s.m.transportReset(); const size_t at = s.mark(); s.tick();
        const int off = s.find(ChgEn, 0, at), on = s.find(ChgEn, 1, at);
        assert(off == int(at) && s.find(Fv, 4490, at) > off && on > s.find(Fv, 4490, at) &&
               s.find(Icl, 3000000, at) > on && s.find(Pdo, 9000, at) > on);
    }
    { // Removal: withdraw the cell decisions, restore the input votes, start over.
        Sim s; s.raise(); size_t at = s.mark();
        s.f.usb.online = false; s.f.usb.vbusUV = 0; s.f.port.connected = false; s.tick();
        assert(s.find(Fv, 4490, at) >= 0 && s.find(Fcc, 4000000, at) >= 0 && s.find(ChgEn, 1, at) > s.find(Fv, 4490, at) &&
               s.find(Icl, 1500000, at) >= 0 && s.find(Pdo, 5000, at) >= 0);
        at = s.mark(); s.run(20000); assert(s.mark() == at);
        s.f.usb.online = true; s.f.usb.vbusUV = 5000000; s.f.usb.adapterType = 1;
        s.f.port.connected = true; s.f.port.pd = false; s.f.port.pdos = 0; s.run(20000);
        assert(s.find(ChgEn, 0, at) == int(at) && s.find(Fv, 4490, at) > int(at) && s.lastEnable() == 1);
        assert(s.count(Aicl, at) == 1 && s.count(Icl, at) == 0 && s.count(Pdo, at) == 0);
    }
    // The charge pump path (qcom_battmgr.c pd_update's serial line at 923afcd8b90b).
    { // An SVOOC brick: the cell plan, then a session at 5 V once the pump measured its connector;
      // ICL 0 only after the curve; the buck sample after its answer.
        Sim s; s.brick(); s.tick(1000);
        assert(s.m.pumpWant.session && s.m.supply.path == Supply::Pump && s.m.rising(s.f) && s.lastEnable() == 1);
        s.f.pump.responded = s.f.pump.delivering = true; const size_t at = s.mark(); s.run(3000, 1000);
        assert(s.mark() == at);                                        // the session owns input and cell
        s.f.pump.needsBuckOff = true; s.f.usb.ibusUA = 2000;
        assert(s.step() && s.log[at].lever == Icl && s.log[at].value == 0 && !s.m.pumpWant.buckSampled);
        assert(!s.step() && s.m.pumpWant.buckSampled && s.m.pumpWant.buckUA == 2000);
        s.f.pump.buckReady = true;
        assert(!s.step() && !s.m.pumpWant.buckSampled && s.m.supply.reason == Supply::InUse);
        assert(s.m.computerPort(s.f) == false);
    }
    { // Declined: a PD charger takes 9 V once the session reports closed and the pump is not tried
      // again; a DCP brick stays at 5 V and is tried again after 30 s, then 60 s.
        Sim s; s.f.pump.ready = true; s.tick(1000);                     // an original adapter with PD: no 9 V first
        assert(s.m.pumpWant.session && s.m.supply.path == Supply::Pump && s.count(Pdo) == 0 && s.count(Icl) == 0);
        s.f.pump.end = PumpStatus::Declined; s.f.pump.seen = s.m.pumpWant.sequence;
        assert(!s.step() && !s.m.pumpWant.session && s.m.supply.path == Supply::Pump && s.m.supply.pump.closing);
        s.tick(1000);
        assert(!s.m.supply.pump.closing && s.find(Icl, 500000) > s.find(ChgEn, 1) && s.find(Pdo, 9000) > s.find(Icl, 500000));
        s.f.usb.vbusUV = 9000000; s.run(600000);
        assert(!s.m.pumpWant.session && s.m.raised(s.f) && s.m.supply.reason == Supply::PumpDeclined);
        Sim d; d.brick(); d.tick(1000); d.f.pump.end = PumpStatus::Declined; d.tick(1000); d.tick(1000);
        assert(!d.m.pumpWant.session && d.lastEnable() == 1 && d.count(Aicl) == 1 && d.count(Icl) == 0);
        d.run(24000); assert(!d.m.pumpWant.session);
        d.run(12000); assert(d.m.pumpWant.session);
        d.f.pump.end = PumpStatus::Declined; d.tick(1000);
        d.run(52000); assert(!d.m.pumpWant.session);
        d.run(12000); assert(d.m.pumpWant.session);
    }
    { // Failed after delivering on a PD charger: 9 V, then 30 s after the last delivery back to 5 V and a new session.
        Sim s; s.f.pump.ready = true; s.tick(1000);
        s.f.pump.responded = s.f.pump.delivering = true; s.tick(1000);
        s.f.pump.delivering = false; s.f.pump.end = PumpStatus::Failed; s.tick(1000);
        assert(!s.m.pumpWant.session && s.find(Pdo, 9000) < 0);           // 9 V only once closed
        s.tick(1000); assert(s.find(Pdo, 9000) >= 0);
        s.f.usb.vbusUV = 9000000; s.run(20000); size_t at = s.mark();
        assert(s.m.raised(s.f) && s.m.supply.reason == Supply::PumpBackoff);
        s.run(12000); assert(s.find(Icl, 500000, at) >= 0 && s.find(Pdo, 5000, at) > s.find(Icl, 500000, at));
        assert(!s.m.pumpWant.session);                                  // VBUS still 9 V
        s.f.usb.vbusUV = 5000000; s.run(3000, 1000);
        assert(s.find(Icl, 1500000, at) > s.find(Pdo, 5000, at) && s.m.pumpWant.session);
    }
    { // A hot connector or a protection exit keeps the pump off, never the buck.
        Sim s; s.brick(); s.f.pump.blocked = true; s.run(20000);
        assert(!s.m.pumpWant.session && s.lastEnable() == 1 && s.count(Aicl) == 1 && s.m.supply.reason == Supply::PumpBlocked);
        s.f.pump.blocked = false; s.tick(1000); assert(s.m.pumpWant.session);
        s.f.pump.responded = s.f.pump.delivering = true; s.tick(1000);
        s.f.pump.faulted = true; s.f.pump.delivering = false; s.f.pump.end = PumpStatus::Failed; s.tick(1000);
        assert(!s.m.pumpWant.session); s.run(600000);
        assert(!s.m.pumpWant.session && s.lastEnable() == 1 && s.m.supply.reason == Supply::PumpFaulted);
        const int vote = s.find(Icl, 2000000);                         // the known brick's 10 W at 5 V, then AICL
        assert(vote >= 0 && s.find(Aicl, 0, size_t(vote)) > vote && s.count(Aicl) == 2);
    }
    { // A normal end: output off and the buck input released, 15 s wait, FFC at 4.63 V with 1.5 A
      // then 1 A, 48 s idle with the output off, then the normal FV and the saved FCC.
        Sim s; s.brick(); s.f.battery.mv = 4400; s.f.battery.capacity = 9000; s.tail();
        const size_t suspend = size_t(s.find(Icl, 0));
        const int off = s.find(ChgEn, 0, suspend), release = s.find(Icl, 0xffffffffu);
        assert(off > int(suspend) && release > off && s.find(FullPara, 6 << 3 | 1 << 1) > off && s.count(ChgEn, suspend) == 1);
        assert(s.find(Icl, 2000000) > release && s.m.cell.phase == Cell::FfcWait && s.m.supply.reason == Supply::PumpDone);
        size_t at = s.mark(); s.run(12000); assert(s.mark() == at);
        s.f.battery.ma = 1400; s.run(8000);
        const int fv = s.find(Fv, 4630, at), fcc = s.find(Fcc, 1500000, at), on = s.find(ChgEn, 1, at);
        assert(fv >= 0 && fcc > fv && s.find(FullPara, 6 << 3 | 2 << 1, at) > fcc && on > fcc && s.m.cell.phase == Cell::FfcFast);
        at = s.mark(); s.f.battery.mv = 4545; s.run(12000); assert(s.find(Fcc, 1000000, at) < 0);
        s.run(4000); assert(s.find(Fcc, 1000000, at) >= 0);             // four voltage hits
        at = s.mark(); s.f.battery.mv = 4450; s.f.battery.ma = 800; s.run(8000);  // two current hits
        assert(s.m.cell.phase == Cell::FfcIdle && s.find(ChgEn, 0, at) == int(at) && s.find(Fv, 4490, at) > int(at) &&
               s.find(Fcc, 4000000, at) > int(at) && s.find(FullPara, 6 << 3 | 3 << 1, at) >= 0 && s.lastEnable() == 0);
        at = s.mark(); s.run(44000); assert(s.mark() == at);
        s.run(4000);                                                    // the twelfth idle sample
        assert(s.m.cell.phase == Cell::Normal && s.find(FullPara, 6 << 3, at) >= 0 && s.lastEnable() == 1);
        assert(s.count(Fcc) == 3 && !s.m.pumpWant.session);              // no envelope, no pump while the tail is owned
    }
    { // Full after the tail; a recharge ends the tail and the pump gets its next session at once.
        Sim s; s.brick(); s.tail(); s.f.battery.capacity = 10000; s.f.battery.mv = 4490; s.run(20000);
        assert(s.m.full() && s.find(SetFull, 1) >= 0 && s.lastEnable() == 0 && !s.m.pumpWant.session);
        s.f.battery.mv = 4380; s.f.battery.ma = 0; s.run(20000); assert(s.m.full());
        const size_t at = s.mark(); s.run(4000);                       // the sixth sample at or below 4390 mV
        // The cell side first (SET_FULL 0, CHG_EN 1), then the session; nothing written after it opened.
        assert(!s.m.full() && s.find(SetFull, 0, at) >= 0 && s.find(ChgEn, 1, at) > s.find(SetFull, 0, at) &&
               s.lastEnable() == 1 && s.log.back().lever == ChgEn && s.m.pumpWant.session);
    }
    { // The adapter's reset after a session: 1.2 s without VBUS is no removal, 4 s is. With the plug
      // detected the tail and the attachment stay; without it the attachment ends at once.
        Sim s; s.brick(); s.tail(); s.tick(); size_t at = s.mark();
        const uint32_t attachment = s.m.pumpWant.attachment;
        s.f.usb.cidKnown = true; s.f.usb.cid = 1;
        s.f.usb.online = false; s.f.usb.vbusUV = 200000; s.run(1200, 400);
        assert(s.mark() == at && s.m.online && s.m.rising(s.f) && s.m.pumpWant.online);
        s.f.usb.online = true; s.f.usb.vbusUV = 5000000; s.tick(1000);
        assert(s.find(ChgEn, 0, at) == int(at) && s.find(Icl, 2000000, at) > int(at) && s.count(Aicl, at) == 1);
        assert(s.m.cell.phase == Cell::FfcWait && s.m.supply.pump.tail && s.m.supply.pump.evidence);
        assert(s.m.pumpWant.attachment == attachment);
        at = s.mark(); s.f.usb.cid = 0; s.f.usb.online = false; s.f.usb.vbusUV = 200000; s.run(2800, 400);
        assert(s.mark() == at && s.m.online && s.m.pumpWant.attachment == attachment + 1 && !s.m.supply.pump.tail);
        s.run(1200, 400);
        assert(!s.m.online && s.find(Fv, 4490, at) >= 0 && s.find(Icl, 0xffffffffu, at) >= 0 && !s.m.supply.pump.evidence);
        assert(s.m.pumpWant.attachment == attachment + 1 && !s.m.pumpWant.online);
        Sim c; c.brick(); c.tail(); c.f.usb.online = false; c.f.usb.vbusUV = 0; c.f.usb.cidKnown = true; c.f.usb.cid = 1;
        c.run(2000, 1000); assert(c.m.online && !c.m.unpowered(c.now));
        c.run(8000, 1000); assert(c.m.online && c.m.unpowered(c.now));   // the plug is still detected, without power
    }
    { // Removal during a delivery: the hold runs out, the suspended input is released (retried until
      // taken), everything learnt about the attachment goes, the next one starts clean.
        Sim s; s.brick(); s.tick(1000);
        s.f.pump.responded = s.f.pump.delivering = s.f.pump.needsBuckOff = true; s.tick(1000);
        assert(s.m.supply.suspended && s.m.levers.same(Icl, 0));
        size_t at = s.mark(); s.reject = Icl;
        s.f.usb.online = false; s.f.usb.vbusUV = 0; s.f.port.connected = false; s.run(2000, 1000);
        assert(s.m.online && s.mark() == at);                           // the 3 s hold
        s.run(10000, 1000);
        assert(!s.m.online && !s.m.pumpWant.session && !s.m.supply.pump.evidence && s.m.supply.path == Supply::Base);
        assert(s.m.supply.suspended && s.count(Icl, at) >= 2 && s.find(Icl, 0xffffffffu, at) >= 0);
        s.reject = -1; s.run(8000);                                     // next try after the 4 s lever retry
        assert(!s.m.supply.suspended && !s.m.supply.vote);
        at = s.mark(); s.f.pump = {}; s.f.pump.ready = true; s.f.pump.seen = s.m.pumpWant.sequence;
        s.f.usb.online = true; s.f.usb.vbusUV = 5000000; s.f.port.connected = true; s.tick(1000);
        assert(s.m.pumpWant.session && s.count(Icl, at) == 0 && s.lastEnable() == 1);   // no suspension carried over
    }
    { // Unknown or Type-C current without PD: one try once BC1.2 detection is over, none after no answer.
      // A computer port named after a moment of unknown type is never tried.
        Sim s; s.dcp(); s.f.usb.adapterType = 0; s.f.pump.ready = true; s.tick(1000);
        assert(!s.m.pumpWant.session);
        s.run(2000, 1000); assert(s.m.pumpWant.session);
        s.f.pump.end = PumpStatus::Declined; s.tick(1000); s.tick(1000);
        s.run(600000); assert(!s.m.pumpWant.session && s.m.supply.path == Supply::Base);
        Sim c; c.dcp(); c.f.usb.adapterType = 0; c.f.pump.ready = true; c.tick(1000);
        c.f.usb.adapterType = 1; c.run(600000); assert(!c.m.pumpWant.session && c.m.supply.pump.openSeq == 0);
        Sim t; t.dcp(); t.f.usb.adapterType = 5; t.f.pump.ready = true; t.run(3000, 1000);
        t.f.pump.responded = true; t.f.pump.end = PumpStatus::Failed; t.tick(1000); t.tick(1000);
        t.run(28000); assert(!t.m.pumpWant.session);
        t.run(8000); assert(t.m.pumpWant.session);                      // answered: the normal retries
    }
    { // A pump that never reports the withdrawal: the input stays suspended for 3 s, then it counts as
      // closed. A report the pump made before it saw the current want is never taken as a result.
        Sim s; s.brick(); s.tick(1000);
        s.f.pump.responded = s.f.pump.delivering = s.f.pump.needsBuckOff = true; s.tick(1000);
        assert(s.m.levers.same(Icl, 0));
        const size_t at = s.mark();
        s.stuck = true; s.f.stop = true; s.tick(1000);
        assert(!s.m.pumpWant.session && s.m.supply.pump.closing && s.mark() == at);
        s.run(2000, 1000); assert(s.m.supply.pump.closing && s.mark() == at && s.m.pumpCloseTimeouts == 0);
        s.tick(1000);
        assert(!s.m.supply.pump.closing && s.m.pumpCloseTimeouts == 1 && s.find(Icl, 0xffffffffu) > 0);
        Sim d; d.brick(); d.tick(1000); d.f.pump.end = PumpStatus::Declined; d.tick(1000); d.tick(1000);
        assert(d.m.supply.pump.failures == 1);
        d.stuck = true;
        while (!d.m.pumpWant.session) d.tick(1000);                    // the retry opens; the pump still shows Declined
        d.tick(1000); assert(d.m.pumpWant.session && d.m.supply.pump.failures == 1 && !d.m.pumpOpenTimeouts);
        d.stuck = false; d.tick(1000); assert(d.m.pumpWant.session && d.f.pump.end == PumpStatus::Running);
    }
    { // A pump thread that never answers an open: after 3 s a failure, and 9 V at once; the next try
      // waits for its backoff. A report that answers does not count.
        Sim s; s.f.pump.ready = true; s.stuckOnOpen = true; s.tick(1000);
        assert(s.m.pumpWant.session && s.count(Pdo) == 0);
        s.run(2000, 1000); assert(s.m.pumpWant.session && !s.m.pumpOpenTimeouts);
        s.tick(1000);
        assert(!s.m.pumpWant.session && s.m.pumpOpenTimeouts == 1 && s.m.supply.pump.failures == 1 &&
               s.find(Pdo, 9000) > s.find(Icl, 500000) && s.m.supply.path == Supply::Fixed9);
        s.f.usb.vbusUV = 9000000; s.run(20000); assert(!s.m.pumpWant.session && s.m.pumpOpenTimeouts == 1);
        // A pump that never reports its connector: 5 V for 3 s, then the 9 V path as before.
        Sim d; d.f.pump.ready = true; d.stuck = true; d.run(2000, 1000);
        assert(!d.m.pumpWant.session && d.count(Pdo) == 0 && d.m.rising(d.f));
        d.run(2000, 1000); assert(!d.m.pumpWant.session && d.find(Pdo, 9000) >= 0 && !d.m.pumpOpenTimeouts);
    }
    { // A hot connector at insertion is a measurement: 9 V at once, the pump later.
        Sim s; s.f.pump.ready = s.f.pump.blocked = true; s.tick(1000);
        assert(!s.m.pumpWant.session && s.find(Pdo, 9000) > s.find(Icl, 500000) && s.m.supply.pump.missing);
    }
    // QC 9 V (qcom_battmgr_pd_update's QC line) and PPS through the pumps (erhai_pps.c).
    { // QC: HVDCP detection on a DCP every 30 s; once the firmware names HVDCP: 500 mA, 9 V, then
      // USB_CURR_MAX capped at 3 A and one AICL at 9 V.
        Sim s; s.dcp(); s.tick();
        assert(s.find(QcDetect, 0) > s.find(ChgEn, 1) && s.count(QcDetect) == 1 && s.count(Qc) == 0);
        size_t at = s.mark(); s.run(24000); assert(s.count(QcDetect, at) == 0);
        s.run(8000); assert(s.count(QcDetect, at) == 1 && s.m.supply.reason == Supply::NotPd);
        at = s.mark(); s.f.usb.adapterType = 0x80; s.f.usb.maxKnown = true; s.f.usb.maxUA = 3500000; s.tick(1000);
        assert(s.seq(at, {{true, Icl, 500000}, {true, Qc, 9000}}) && s.m.supply.path == Supply::Qc9 && s.m.rising(s.f));
        at = s.mark(); s.f.usb.vbusUV = 8900000; s.tick();
        assert(s.find(Icl, 3000000, at) >= 0 && s.find(Aicl, 0, at) > s.find(Icl, 3000000, at) && s.m.raised(s.f));
        assert(s.find(Fcc, 6000000, at) >= 0 && s.m.supply.reason == Supply::InUse);   // the raised envelope
        at = s.mark(); s.run(120000); assert(s.mark() == at);           // steady: no AICL, QC or detection again
        // Unknown USB_CURR_MAX: 2 A. A PD source, a computer port or an SVOOC brick: no detection.
        Sim u; u.dcp(); u.f.usb.realKnown = true; u.f.usb.realType = 0x82; u.tick(1000); u.f.usb.vbusUV = 9000000; u.tick();
        assert(u.find(Icl, 2000000) > u.find(Qc, 9000) && u.count(QcDetect) == 0);
        Sim p; p.run(60000); assert(p.count(QcDetect) == 0 && p.count(Qc) == 0);
        Sim c; c.dcp(); c.f.usb.adapterType = 1; c.run(60000); assert(c.count(QcDetect) == 0);
        Sim b; b.brick(); b.tick(1000); b.f.pump.responded = true; b.f.pump.end = PumpStatus::Failed; b.run(120000);
        assert(b.count(QcDetect) == 0 && b.count(Qc) == 0);
        // An SVOOC brick the firmware names (real type 9) while the pumps are not ready: no detection either.
        Sim n; n.dcp(); n.f.usb.realKnown = true; n.f.usb.realType = 9; n.run(60000);
        assert(n.count(QcDetect) == 0 && n.count(Qc) == 0);
    }
    { // QC that has not risen 350 ms after the request: 5 V, the saved limit, 15 s back off; at 11 V too.
        Sim s; s.dcp(); s.f.usb.adapterType = 0x81; s.tick(1000);
        size_t at = s.mark(); s.tick(1000);
        const int five = s.find(Qc, 5000, at);
        assert(five >= 0 && s.find(Icl, 1500000, at) > five && s.m.supply.path == Supply::Base);
        at = s.mark(); s.run(12000, 1000); assert(s.find(Qc, 9000, at) < 0 && s.m.supply.reason == Supply::BackingOff);
        for (int i = 0; i < 4 && s.find(Qc, 9000, at) < 0; ++i) s.tick(1000);
        assert(s.find(Qc, 9000, at) >= 0);
        at = s.mark(); s.f.usb.vbusUV = 11200000; s.tick(1000);
        assert(s.seq(at, {{true, Qc, 5000}}) && s.m.supply.path == Supply::Base);
        s.f.usb.vbusUV = 5000000; at = s.mark(); s.run(28000, 1000); assert(s.find(Qc, 9000, at) < 0);   // 30 s
        s.run(4000, 1000); assert(s.find(Qc, 9000, at) >= 0);
    }
    { // PPS, 3 A source: at 5 V at once, the entry in its order, the request the firmware took for the
      // session; the buck suspended and released on the session's word; its requests in order.
        Sim s; s.pps(3000); s.tick(1000);
        assert(s.m.pumpWant.session && s.m.pumpWant.kind == PumpWant::Pps && s.m.supply.path == Supply::Pps);
        assert(s.m.pumpWant.ppsMinMv == 3300 && s.m.pumpWant.ppsMaxMv == 11000 && s.m.pumpWant.ppsLimitMa == 3000);
        assert(s.count(Pdo) == 0 && s.count(Icl) == 0);
        size_t at = s.mark(); s.tick(1000);
        assert(s.seq(at, {{true, PpsEn, 1}, {true, PpsMv, 8400}, {true, PpsMa, 1000}, {true, Icl, 3000000},
                          {true, FastAllow, 1}, {true, ChgEn, 1}, {true, Fcc, 6000000}, {true, CpInit, 1}, {true, Mos, 1}}));
        assert(s.m.pumpWant.ppsEntered && s.m.pumpWant.ppsMv == 8400 && s.m.pumpWant.ppsMa == 1000 && !s.m.pumpWant.ppsRefused);
        at = s.mark(); s.f.pump.ppsWantMv = 8800; s.f.pump.ppsWantMa = 2000; s.tick(1000);
        assert(s.seq(at, {{true, PpsMv, 8800}, {true, PpsMa, 2000}}) && s.mark() == at + 2 && s.m.pumpWant.ppsMa == 2000);
        at = s.mark(); s.f.pump.needsBuckOff = true; s.f.usb.ibusUA = 300; s.tick(1000);
        assert(s.seq(at, {{true, Icl, 0}}) && s.m.pumpWant.buckSampled && s.m.pumpWant.buckUA == 300 && s.m.supply.suspended);
        s.f.pump.buckReady = true; s.tick(1000);
        at = s.mark(); s.f.pump.needsBuckOff = s.f.pump.buckReady = false; s.tick(1000);
        assert(s.seq(at, {{true, Icl, 0xffffffffu}}) && !s.m.supply.suspended && s.m.pumpWant.session);
        // Outside the APDO or above the source's limit: never written, refused.
        at = s.mark(); s.f.pump.ppsWantMv = 11200; s.tick(1000);
        assert(s.mark() == at && s.m.pumpWant.ppsRefused && s.m.pumpWant.ppsMv == 8800);
        // A refused request: refused, not sent again for 4 s; another one at once.
        s.f.pump.ppsWantMv = 9000; s.f.pump.ppsWantMa = 2500; s.results = {7}; at = s.mark(); s.tick(1000);
        assert(s.seq(at, {{true, PpsMv, 9000}}) && s.mark() == at + 1 && s.m.pumpWant.ppsRefused);
        s.tick(1000); s.tick(1000); assert(s.mark() == at + 1);
        s.run(2000, 1000); assert(s.seq(at + 1, {{true, PpsMv, 9000}, {true, PpsMa, 2500}}) && !s.m.pumpWant.ppsRefused);
        assert(s.m.supply.reason == Supply::InUse && s.m.rising(s.f));
    }
    { // PPS, 5 A source: the limit is the APDO's 5 A, then the grant once read; the entry's input
      // limit is 3 A at most.
        Sim s; s.pps(5000); s.tick(1000); s.tick(1000);
        assert(s.m.pumpWant.ppsLimitMa == 5000 && s.find(Icl, 3000000) >= 0 && s.find(PpsMa, 1000) >= 0);
        assert(s.f.pump.ppsTargetMa == 4000);
        s.f.usb.ppsMaxKnown = true; s.f.usb.ppsMaxMa = 4500; s.tick(1000);
        assert(s.m.pumpWant.ppsLimitMa == 4500);
        s.f.usb.ppsMaxKnown = false; s.f.port.known = false; s.tick(1000);
        assert(s.m.pumpWant.ppsLimitMa == 4500 && s.m.pumpWant.ppsMaxMv == 11000);   // a lost read is no change
        Sim n; n.f.port.pdos = 3; n.f.port.pdo[2] = apdo(3300, 5900, 3000); n.f.pump.ppsReady = true; n.tick(1000);
        assert(!n.m.pumpWant.session && n.m.supply.path == Supply::Fixed9 && n.m.pumpWant.ppsLimitMa == 0);
        n.f.usb.vbusUV = 9000000; n.tick(); assert(n.m.supply.reason == Supply::NoApdo);
    }
    { // A PPS session that fails: the pumps off first, then the revert in its order, and the fixed
      // contract in the same tick once VBUS is back at 5 V; PPS again from 9 V in its retry slot.
        Sim s; s.pps(3000); s.tick(1000); s.tick(1000);
        s.f.usb.vbusUV = 8400000; s.f.pump.delivering = true; s.tick(1000);
        s.f.pump.delivering = false; s.f.pump.end = PumpStatus::Failed; size_t at = s.mark(); s.tick(1000);
        assert(s.mark() == at && !s.m.pumpWant.session && s.m.supply.path == Supply::Pps);   // closing: nothing written
        s.tick(1000);
        assert(s.seq(at, {{true, PpsMa, 1000}, {true, PpsMv, 5000}, {true, Mos, 0}, {true, FastAllow, 0}, {true, ChgEn, 1},
                          {true, PpsEn, 0}, {true, Pdo, 5000}, {true, Fcc, 4000000}, {true, Icl, 0xffffffffu}}));
        assert(s.mark() == at + 9 && s.m.supply.path == Supply::Pps && s.m.supply.ppsDirty);  // VBUS still 8.4 V
        at = s.mark(); s.tick(1000); assert(s.find(PpsEn, 0, at) >= 0);   // still high after one PD poll: again
        at = s.mark(); s.f.usb.vbusUV = 5000000; s.tick(1000);
        assert(s.seq(at, {{true, Icl, 500000}, {true, Pdo, 9000}}) && s.m.supply.path == Supply::Fixed9 && !s.m.supply.ppsDirty);
        s.f.usb.vbusUV = 9000000; s.tick(); at = s.mark();
        assert(s.m.supply.reason == Supply::PumpBackoff && !s.m.pumpWant.session);
        s.run(20000); assert(s.find(Pdo, 5000, at) < 0);
        s.run(8000);                                                    // 30 s after it delivered
        assert(s.find(Icl, 500000, at) >= 0 && s.find(Pdo, 5000, at) > s.find(Icl, 500000, at) &&
               !s.m.pumpWant.session && s.m.rising(s.f));
        s.f.usb.vbusUV = 5000000; s.run(2000, 1000);                   // the limit found before 9 V: released
        assert(s.find(Icl, 0xffffffffu, at) > s.find(Pdo, 5000, at) && s.m.pumpWant.session &&
               s.m.pumpWant.kind == PumpWant::Pps && !s.m.pumpWant.ppsRefused);
    }
    { // A refused entry write ends the session (a refused request is the session's to end), the
      // revert follows; exhausted keeps PPS off until the session clears it; a withdrawn PPS session
      // that never reports closed holds the input for 7 s.
        Sim s; s.pps(3000); s.tick(1000); s.reject = FastAllow; size_t at = s.mark(); s.tick(1000);
        assert(s.seq(at, {{true, PpsEn, 1}, {true, PpsMv, 8400}, {true, PpsMa, 1000}, {true, Icl, 3000000}, {true, FastAllow, 1}}));
        assert(!s.m.pumpWant.session && s.find(PpsEn, 0, at) > 0 && s.m.supply.ppsDirty);   // FastAllow 0 refused too
        const size_t revert = s.mark(); s.reject = -1; s.run(3000, 1000); assert(s.mark() == revert);
        s.tick(1000);                                                   // the revert again after the lever retry
        assert(s.find(PpsEn, 0, revert) >= 0 && s.find(Pdo, 9000, revert) > s.find(Icl, 0xffffffffu, revert));
        Sim r; r.pps(3000); r.tick(1000); r.results = {0, 7}; r.tick(1000);
        assert(r.m.pumpWant.session && r.m.pumpWant.ppsRefused && !r.m.pumpWant.ppsEntered);
        Sim e; e.pps(3000); e.f.pump.exhausted = true; e.tick(1000);
        assert(!e.m.pumpWant.session && e.m.supply.path == Supply::Fixed9);
        e.f.usb.vbusUV = 9000000; e.tick(); assert(e.m.supply.reason == Supply::PpsExhausted);
        e.run(60000); assert(!e.m.pumpWant.session);
        e.f.pump.exhausted = false; at = e.mark(); e.run(4000); e.run(30000);    // cleared: PPS in the next slot
        assert(e.find(Pdo, 5000, at) >= 0);
        Sim t; t.pps(3000); t.tick(1000); t.tick(1000); t.stuck = true; t.f.stop = true; at = t.mark(); t.tick(1000);
        assert(!t.m.pumpWant.session && t.m.supply.pump.closing);
        t.run(5000, 1000); assert(t.m.supply.pump.closing && t.mark() == at);
        t.run(2000, 1000); assert(!t.m.supply.pump.closing && t.m.pumpCloseTimeouts == 1 && t.find(PpsEn, 0, at) >= 0);
    }
    { // SUPERVOOC first on a charger it may be; declined, PPS at 5 V without 9 V in between. A removal
      // during a PPS session holds until it closed; the revert then runs offline.
        Sim s; s.pps(3000); s.f.pump.ready = true; s.tick(1000);
        assert(s.m.pumpWant.session && s.m.pumpWant.kind == PumpWant::Svooc);
        s.f.pump.end = PumpStatus::Declined; s.tick(1000); s.tick(1000);
        assert(s.m.pumpWant.session && s.m.pumpWant.kind == PumpWant::Pps && s.count(Pdo) == 0);
        s.tick(1000); assert(s.m.pumpWant.ppsEntered);
        size_t at = s.mark(); s.stuck = true;
        s.f.usb.online = false; s.f.usb.vbusUV = 0; s.f.port.connected = false; s.run(5000, 1000);
        assert(s.m.online && s.mark() == at && s.m.supply.pump.closing);    // pumps not yet off
        s.stuck = false; s.run(3000, 1000);
        assert(!s.m.online && s.find(PpsEn, 0, at) >= 0 && s.find(Pdo, 5000, at) >= 0 && !s.m.supply.ppsDirty);
        at = s.mark(); s.run(20000); assert(s.mark() == at);
    }
    { // The port as a USB source (qcom_battmgr_otg_init/otg_worker): source detection once, the boost only on the
      // firmware's request and after charging stood down, the current limit first, off at once when the sink leaves.
        Sim s; s.m.otgBoostMa = 1250; s.tick();
        const int ap = s.find(OtgAp, 1), sw = s.find(OtgSwitch, 1);
        assert(ap > s.find(ChgEn, 1) && sw > ap && s.m.otgReady && s.count(OtgVbus) == 0);
        size_t at = s.mark(); s.run(20000); assert(s.count(OtgAp, at) == 0 && s.count(OtgVbus, at) == 0);
        // A sink is attached: the charger input goes away, the firmware asks for VBUS.
        s.f.usb.online = true; s.f.port.sink = false; s.f.port.pd = false; s.f.port.pdos = 0; s.f.usb.adapterType = 0;
        s.m.otgRequest = true; at = s.mark(); s.run(8000);
        const int ma = s.find(OtgMa, 1250, at), on = s.find(OtgVbus, 1, at);
        assert(ma >= 0 && on > ma && s.m.otgVbus && !s.m.online);
        assert(s.count(Pdo, unsigned(on)) == 0 && s.count(Icl, unsigned(on)) == 0);   // no charging writes on our own bus
        at = s.mark(); s.run(20000); assert(s.mark() == at);
        // The sink leaves: off first, nothing else before it.
        s.m.otgRequest = false; s.f.usb.online = false; at = s.mark(); s.tick();
        assert(s.seq(at, {{true, OtgVbus, 0}}) && !s.m.otgVbus);
        // A refused boost is retried after the retry period, a refused current limit is not.
        Sim r; r.m.otgBoostMa = 900; r.tick(); r.f.usb.online = false; r.run(8000);
        r.m.otgRequest = true; r.results = {7, 0, 7}; at = r.mark(); r.tick();
        assert(r.seq(at, {{true, OtgMa, 900}, {true, OtgVbus, 1}}) && r.m.otgVbus);
        r.m.otgRequest = false; r.tick(); assert(r.count(OtgVbus) == 2 && r.m.otgVbus);   // off refused: still on
        r.run(8000); assert(r.count(OtgVbus) == 3 && !r.m.otgVbus);
        // A restarted firmware starts with the boost off: detection is enabled again.
        r.m.firmwareReset(); at = r.mark(); r.tick();
        assert(r.find(OtgAp, 1, at) >= 0 && r.find(OtgSwitch, 1, at) >= 0 && !r.m.otgVbus);
        // Without a positive board limit (otgBoostMa == 0) nothing of this is written.
        Sim n; n.m.otgRequest = true; n.run(20000);
        assert(n.count(OtgAp) == 0 && n.count(OtgVbus) == 0 && n.count(OtgMa) == 0);
    }
    { // Flexible 50-95% charge limit validation, NVRAM parsing, boot-arg precedence, and 5% hysteresis across bounds.
        assert(ChargeModel::validLimit(0) && ChargeModel::validLimit(50) && ChargeModel::validLimit(80) && ChargeModel::validLimit(95));
        assert(!ChargeModel::validLimit(1) && !ChargeModel::validLimit(49) && !ChargeModel::validLimit(96) && !ChargeModel::validLimit(100));
        unsigned parsed = 999;
        assert(ChargeModel::parseLimit("0", 1, parsed) && parsed == 0);
        assert(ChargeModel::parseLimit("50", 2, parsed) && parsed == 50);
        assert(ChargeModel::parseLimit(" 85\n\0", 5, parsed) && parsed == 85);
        assert(ChargeModel::parseLimit("95", 2, parsed) && parsed == 95);
        parsed = 77;
        assert(!ChargeModel::parseLimit(nullptr, 0, parsed) && !ChargeModel::parseLimit("", 0, parsed));
        assert(!ChargeModel::parseLimit("   ", 3, parsed) && !ChargeModel::parseLimit("49", 2, parsed));
        assert(!ChargeModel::parseLimit("96", 2, parsed) && !ChargeModel::parseLimit("100", 3, parsed));
        assert(!ChargeModel::parseLimit("80a", 3, parsed) && !ChargeModel::parseLimit("-80", 3, parsed));
        assert(!ChargeModel::parseLimit("999999999999", 12, parsed) && parsed == 77);
        // Precedence: explicit boot-arg overrides NVRAM (including 0 to disable), invalid boot-arg falls back to 0.
        assert(ChargeModel::resolveInitialLimit(true, 70, true, 85) == 70);
        assert(ChargeModel::resolveInitialLimit(true, 0, true, 85) == 0);
        assert(ChargeModel::resolveInitialLimit(true, 49, true, 85) == 0);
        assert(ChargeModel::resolveInitialLimit(false, 0, true, 90) == 90);
        assert(ChargeModel::resolveInitialLimit(false, 0, true, 96) == 0);
        assert(ChargeModel::resolveInitialLimit(false, 0, false, 80) == 0);
        // 50% lower bound: hold at 50%, stay held at 45%, resume below 45%; invalid limits (49, 96) never hold.
        Sim low; low.raise(); low.f.limit = 50; size_t at = low.mark();
        low.f.battery.capacity = 5000; low.tick(); assert(low.m.held && low.find(ChgEn, 0, at) >= 0);
        low.f.battery.capacity = 4500; low.run(12000); assert(low.m.held && low.find(ChgEn, 1, at) < 0);
        low.f.battery.capacity = 4499; low.tick(); assert(!low.m.held && low.find(ChgEn, 1, at) >= 0);
        // 95% upper bound: hold at 95%, stay held at 90%, resume below 90%.
        Sim hi; hi.raise(); hi.f.limit = 95; at = hi.mark();
        hi.f.battery.capacity = 9500; hi.tick(); assert(hi.m.held && hi.find(ChgEn, 0, at) >= 0);
        hi.f.battery.capacity = 9000; hi.run(12000); assert(hi.m.held && hi.find(ChgEn, 1, at) < 0);
        hi.f.battery.capacity = 8999; hi.tick(); assert(!hi.m.held && hi.find(ChgEn, 1, at) >= 0);
        // Out-of-range limits never hold charging.
        Sim inv; inv.dcp(); inv.f.limit = 49; inv.f.battery.capacity = 9900; inv.tick(); assert(!inv.m.held);
        inv.f.limit = 96; inv.tick(); assert(!inv.m.held);
    }
    UsbcPanState pan = {1, 0, 0, 0}; uint8_t wire[32] = {};
    assert(usbc_pan_next(&pan, wire) == 24);
    pbat_put32(wire, USBC_PAN_OWNER); pbat_put32(wire + 4, 2); pbat_put32(wire + 8, 0x16);
    assert(usbc_pan_receive(&pan, wire, 32) == UsbcPanNotified);
    puts("PASS: source paths, 9 V fallback and backoff, cell supervision, hold, refused and lost writes, readback, transport and removal, "
         "pump sessions, retries, protections, buck tail, source reset, guessed sources, close and open timeouts, stale reports, "
         "QC detection, rise and failure, PPS entry, requests, buck, 3 A and 5 A sources, revert and hand-over, retry slot, "
         "refusals, exhausted, close timeout, SUPERVOOC first, removal");
}
