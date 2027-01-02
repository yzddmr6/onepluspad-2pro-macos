// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PenEvents.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using namespace erhaitouch::stylus;

struct Rig {
    PenTracker tracker;
    std::vector<PenEvent> events;
    uint64_t now = 100000;

    void frame(int32_t x, int32_t y, int32_t pressure, uint8_t buttons = 0, uint32_t clickMs = 500) {
        now += 4;
        const uint8_t flags = uint8_t((pressure ? kTip : 0) | buttons);
        tracker.frame({{x, y}, {flags, pressure, 10, -20}}, now, clickMs, [this](const PenEvent &e) { events.push_back(e); });
    }
    bool leave() { return tracker.leave([this](const PenEvent &e) { events.push_back(e); }); }
    void tap(int32_t x, int32_t y, uint8_t buttons = 0) { frame(x, y, 3000, buttons); frame(x, y, 0, buttons); }
    // The kinds since the last call, a letter each: E L m d g u, capitals D G U for the right button.
    std::string kinds() {
        std::string out;
        for (const PenEvent &e : events) out += (e.right ? "ELmDGU" : "ELmdgu")[e.kind];
        events.clear();
        return out;
    }
};

static float asFloat(uint32_t bits) { float f; memcpy(&f, &bits, sizeof f); return f; }

int main() {
    // A stroke: near, down, drawn, up, away.
    {
        Rig r;
        r.frame(1000, 2000, 0);
        r.frame(1010, 2010, 1);
        r.frame(2000, 2100, 16384);
        r.frame(2010, 2110, 0);
        const std::vector<PenEvent> e = r.events;
        assert(r.kinds() == "Emdgu" && r.leave() && r.kinds() == "L" && !r.leave());
        assert(e[1].sample.point.x == 1000 && !e[1].sample.axes.pressure && e[1].sample.axes.tiltY == -20);
        assert(e[2].sample.axes.pressure == 1 && e[2].clicks == 1);
        assert(e[3].sample.axes.pressure == 16384 && e[3].press == e[2].press);
        assert(e[4].press == e[2].press && !e[4].clicks && !e[4].sample.axes.pressure);
    }
    // Two taps make a double-click, also when the pen left between them; time, distance, a stroke and the other tip end it.
    {
        Rig r;
        r.tap(5000, 5000);
        r.leave();
        r.tap(5000 + kTapSlop, 5000 - kTapSlop);
        assert(r.events[1].clicks == 1 && r.events[2].clicks == 1);
        assert(r.events[5].clicks == 2 && r.events[6].clicks == 2 && r.events[5].press != r.events[1].press);
        r.kinds();
        r.tap(5000 + 2 * kTapSlop + 1, 5000 - kTapSlop);
        assert(r.events[0].clicks == 1);
        r.now += 500;
        r.kinds();
        r.tap(5000 + 2 * kTapSlop + 1, 5000 - kTapSlop);
        assert(r.events[0].clicks == 1);
        r.kinds();
        r.frame(9000, 9000, 100);
        r.frame(9400, 9000, 100);
        r.frame(9000, 9000, 0);
        r.tap(9000, 9000);
        assert(r.events[2].clicks == 0 && r.events[3].clicks == 1);
        r.kinds();
        r.tap(9000, 9000, kEraser);
        assert(r.events[2].clicks == 1 && r.kinds() == "LEdu");
        r.tap(9000, 9000, kEraser | kBarrel);
        assert(r.events[0].clicks == 1 && r.kinds() == "DU");
        // The double-click speed is the user's.
        Rig slow;
        slow.frame(1, 1, 1, 0, 4);
        slow.frame(1, 1, 0, 0, 4);
        slow.frame(1, 1, 1, 0, 4);
        assert(slow.events[3].kind == PenEvent::Down && slow.events[3].clicks == 1);
    }
    // The eraser is another tool: the tip leaves, up first when it was down, before the eraser comes.
    {
        Rig r;
        r.frame(100, 100, 0);
        r.frame(100, 100, 0, kEraser);
        assert(!r.events[2].eraser && r.events[3].eraser && r.kinds() == "EmLEm");
        r.frame(100, 100, 50, kEraser);
        r.frame(120, 100, 50);
        assert(r.events[1].eraser && r.events[2].eraser && !r.events[3].eraser);
        assert(r.events[1].sample.point.x == 100 && r.events[4].sample.point.x == 120);
        assert(r.kinds() == "duLEd");
    }
    // The side button alone is only reported; held at the down it makes the press a right one, to its end.
    {
        Rig r;
        r.frame(100, 100, 0, kBarrel);
        assert((r.events[1].sample.axes.flags & kBarrel) && r.kinds() == "Em");
        r.frame(100, 100, 50, kBarrel);
        r.frame(200, 100, 50);
        r.frame(200, 100, 0);
        assert(r.kinds() == "DGU");
        r.frame(200, 100, 50);
        r.frame(300, 100, 50, kBarrel);
        r.frame(300, 100, 0, kBarrel);
        assert(r.kinds() == "dgu");
    }
    // Leaving while pressed, or frames that stop, which ends in the same call: the press ends where the pen was last seen.
    {
        Rig r;
        PenRange range;
        r.frame(100, 100, 50, kBarrel);
        range.frame(r.now);
        r.frame(700, 800, 60, kBarrel);
        range.frame(r.now);
        r.kinds();
        assert(!range.expire(r.now + kPenGoneMs - 1) && range.expire(r.now + kPenGoneMs) && r.leave());
        assert(r.events[0].sample.point.x == 700 && !r.events[0].sample.axes.pressure && !r.events[0].sample.axes.flags);
        assert(r.kinds() == "UL" && !r.leave());
        r.frame(100, 100, 0);
        assert(r.kinds() == "Em");
    }
    // A press number is never 0 and fits the event's signed 16 bits.
    {
        Rig r;
        for (unsigned i = 0; i < 32769; ++i) {
            r.events.clear();
            r.frame(int32_t(i % 2 * 1000), 0, 1);
            assert(r.events.back().kind == PenEvent::Down && r.events.back().press > 0 && r.events.back().press <= INT16_MAX);
            r.frame(int32_t(i % 2 * 1000), 0, 0);
        }
    }
    // Even at both sensor limits, a diagonal stays below NX full scale on each axis.
    {
        assert(tabletTilt(0) == 0);
        assert(tabletTilt(45) == 16383 && tabletTilt(-45) == -16384);
        const PenAxes axes = mapPen({{}, {kTip, 1, -60, 60}}, 0).axes;
        assert(tabletTilt(axes.tiltX) == 21844 && tabletTilt(-axes.tiltY) == -21845);
    }
    assert(unitFloat(0, kXMax) == 0 && asFloat(unitFloat(kXMax, kXMax)) == 1.0f);
    for (uint32_t v = 1; v < uint32_t(kXMax); ++v) {
        const double error = asFloat(unitFloat(v, kXMax)) - double(v) / kXMax;
        assert(error <= 0 && error > -1.0 / (1 << 23));
    }

    // Kernel-native pressure curve: exact identity at defaults, monotonic for soft/firm curves, safe clamping.
    {
        PenFeelConfig linear{};
        linear.pressureMin = 0;
        linear.pressureMax = kPressureMax;
        linear.pressureGamma = 100;
        assert(shapePressure16(0, linear, false) == 0);
        assert(shapePressure16(1000, linear, false) == 0);
        for (int32_t p = 1; p <= kPressureMax; p += 137) {
            assert(shapePressure16(p, linear, true) == uint16_t(p * 65535 / kPressureMax));
        }
        assert(shapePressure16(kPressureMax, linear, true) == 65535);

        PenFeelConfig soft = linear; soft.pressureGamma = 55;
        PenFeelConfig firm = linear; firm.pressureGamma = 180;
        const int32_t mid = kPressureMax / 2;
        assert(shapePressure16(mid, soft, true) > shapePressure16(mid, linear, true));
        assert(shapePressure16(mid, firm, true) < shapePressure16(mid, linear, true));
        assert(shapePressure16(kPressureMax, soft, true) == 65535);
        assert(shapePressure16(kPressureMax, firm, true) == 65535);

        // Strict non-decreasing monotonicity across full range with custom min/max.
        PenFeelConfig tuned{};
        tuned.pressureMin = 60;
        tuned.pressureMax = 14000;
        tuned.pressureGamma = 75;
        uint16_t prev = 0;
        for (int32_t p = 30; p <= kPressureMax; p += 17) {
            const uint16_t cur = shapePressure16(p, tuned, true);
            assert(cur >= prev);
            prev = cur;
        }
        assert(shapePressure16(14000, tuned, true) == 65535);
        assert(shapePressure16(16384, tuned, true) == 65535);
    }

    // Tip-down / tip-up hysteresis gate blocks micro-touch noise while preserving smooth lift-off.
    {
        PenFeelConfig cfg{};
        cfg.pressureMin = 40; // down > 40, up <= 20
        PenTipGate gate;
        PenSample s{{100, 200}, {kTip, 35, 0, 0}};
        gate.apply(s, cfg);
        assert(!gate.active && !(s.axes.flags & kTip) && s.axes.pressure == 0);
        s = {{100, 200}, {kTip, 41, 0, 0}};
        gate.apply(s, cfg);
        assert(gate.active && (s.axes.flags & kTip) && s.axes.pressure == 41);
        // Dipping between upThresh (20) and downThresh (40) stays down (hysteresis).
        s = {{100, 200}, {kTip, 25, 0, 0}};
        gate.apply(s, cfg);
        assert(gate.active && (s.axes.flags & kTip) && s.axes.pressure == 25);
        // Dropping to <= 20 releases cleanly.
        s = {{100, 200}, {kTip, 20, 0, 0}};
        gate.apply(s, cfg);
        assert(!gate.active && !(s.axes.flags & kTip) && s.axes.pressure == 0);
    }

    // Tilt full-range scaling & sub-degree IIR convergence.
    {
        assert(tabletTiltScaled(60, 60) == INT16_MAX);
        assert(tabletTiltScaled(-60, 60) == -INT16_MAX);
        assert(tabletTiltScaled(60, 45) == INT16_MAX);
        assert(tabletTiltScaled(-60, 45) == -INT16_MAX);
        assert(tabletTiltScaled(45, 90) == 16383);

        PenTiltFilter f;
        int32_t fx = 0, fy = 0;
        f.update(10, -20, 3, fx, fy);
        assert(fx == (10 << 8) && fy == -(20 << 8)); // First sample snaps with zero lag
        f.update(14, -24, 3, fx, fy);
        assert(fx > (10 << 8) && fx < (14 << 8));
        assert(fy < -(20 << 8) && fy > -(24 << 8));
        for (int i = 0; i < 64; ++i) f.update(14, -24, 3, fx, fy);
        assert(fx == (14 << 8) && fy == -(24 << 8)); // Exact zero steady-state error
        f.update(30, -10, 0, fx, fy);
        assert(fx == (30 << 8) && fy == -(10 << 8)); // smooth=0 bypasses filter
        f.reset();
        f.update(-5, 5, 4, fx, fy);
        assert(fx == -(5 << 8) && fy == (5 << 8));
    }

    puts("pen events PASS");
}
