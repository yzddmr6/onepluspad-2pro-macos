// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the desktop gets of the pen: one frame in, the tablet and mouse events of it out. Kernel independent, so that
// tests/pen-events.cpp runs it on the host; ErhaiPenService packs and dispatches the events.
#ifndef ERHAI_TOUCH_PEN_EVENTS_H
#define ERHAI_TOUCH_PEN_EVENTS_H

#include "PenFrame.h"

namespace erhaitouch::stylus {

// How far a tap wanders, and the next of a double-click lands beside it: 8 dp of 1/160 inch (Android ViewConfiguration.java,
// TOUCH_SLOP), 1.27 mm, on a panel of 33920 units over 274 mm.
constexpr int32_t kTapSlop = 157;

struct PenEvent {
    enum Kind : uint8_t { Enter, Leave, Move, Down, Drag, Up } kind;
    bool eraser, right;
    uint16_t press;     // the number a down shares with its drags and its up
    int32_t clicks;     // 0 once the press wandered: a stroke, not a click
    PenSample sample;   // in the panel's axes
};

class PenTracker {
    PenSample last{};
    PanelPoint tap{};
    uint64_t tapMs = 0;
    int32_t clicks = 0;
    uint16_t press = 0;
    bool near = false, down = false, eraser = false, right = false;

    PenEvent event(PenEvent::Kind kind) const { return {kind, eraser, right, press, clicks, last}; }
    bool beside() const {
        const int32_t dx = last.point.x - tap.x, dy = last.point.y - tap.y;
        return dx <= kTapSlop && dx >= -kTapSlop && dy <= kTapSlop && dy >= -kTapSlop;
    }

public:
    template<class Emit> void frame(const PenSample &sample, uint64_t nowMs, uint32_t clickMs, Emit emit) {
        const bool tip = sample.axes.flags & kTip, barrel = sample.axes.flags & kBarrel;
        const bool rubber = sample.axes.flags & kEraser;
        if (rubber != eraser) {
            leave(emit);
            clicks = 0;
        }
        last = sample;
        if (!near) {
            near = true;
            eraser = rubber;
            emit(event(PenEvent::Enter));
        }
        if (down) {
            down = tip;
            if (!beside()) clicks = 0;
            emit(event(tip ? PenEvent::Drag : PenEvent::Up));
        } else if (tip) {
            clicks = clicks && barrel == right && nowMs - tapMs < clickMs && beside() ? clicks + 1 : 1;
            down = true;
            right = barrel;
            press = press % INT16_MAX + 1;
            tap = last.point;
            tapMs = nowMs;
            emit(event(PenEvent::Down));
        } else {
            emit(event(PenEvent::Move));
        }
    }

    // False when the pen was not near.
    template<class Emit> bool leave(Emit emit) {
        if (!near) return false;
        last.axes.flags = 0;
        last.axes.pressure = 0;
        if (down) emit(event(PenEvent::Up));
        emit(event(PenEvent::Leave));
        near = down = false;
        return true;
    }
};

// IOHIDFamily@777ccd969884 IOHIDEventService.cpp:2006-2007 scales 16.16 degrees over +/-90.
// Keep the final arithmetic shift so negative fractions round down.
constexpr int16_t tabletTilt(int32_t degrees) {
    const int64_t fixed = int64_t(degrees) * (1 << 16);
    return int16_t((fixed * INT16_MAX / 90) >> 16);
}

// Kernel-native stylus feel tuning bounds (pure integer / fixed-point, zero floating point).
constexpr uint32_t kPressureMinMax = 4096;
constexpr uint32_t kPressureMaxMin = 4096;
constexpr uint32_t kPressureGammaMin = 35;
constexpr uint32_t kPressureGammaMax = 300;
constexpr uint32_t kTiltMaxDegMin = 30;
constexpr uint32_t kTiltMaxDegMax = 90;
constexpr uint32_t kTiltSmoothMax = 8;
constexpr uint32_t kTiltInvertMask = 3;
constexpr uint32_t kPalmHoldMaxMs = 600;

struct PenFeelConfig {
    uint32_t pressureMin = 0;            // 0..4096: tip-down threshold (tip-up hysteresis = pressureMin / 2)
    uint32_t pressureMax = kPressureMax; // 4096..16384: raw pressure mapped to full 100% output
    uint32_t pressureGamma = 100;        // 35..300: rational curve (100=linear, <100=soft, >100=firm)
    uint32_t tiltMaxDeg = kTiltMax;      // 30..90: degrees mapped to +/-1.0 NX tilt (60 = full NT36536 range)
    uint32_t tiltSmooth = 3;             // 0..8: sub-degree IIR smoothing on tilt ONLY (never XY/pressure)
    uint32_t tiltInvert = 0;             // bit 0: invert X, bit 1: invert Y
    uint32_t palmHoldMs = 180;           // 0..600: post-lift palm rejection cooldown in ms
};

inline PenFeelConfig clampFeelConfig(PenFeelConfig cfg) {
    cfg.pressureMin = clamp(cfg.pressureMin, uint32_t{0}, kPressureMinMax);
    cfg.pressureMax = clamp(cfg.pressureMax, kPressureMaxMin, uint32_t(kPressureMax));
    if (cfg.pressureMax <= cfg.pressureMin) cfg.pressureMax = cfg.pressureMin + 1;
    cfg.pressureGamma = clamp(cfg.pressureGamma, kPressureGammaMin, kPressureGammaMax);
    cfg.tiltMaxDeg = clamp(cfg.tiltMaxDeg, kTiltMaxDegMin, kTiltMaxDegMax);
    cfg.tiltSmooth = clamp(cfg.tiltSmooth, uint32_t{0}, kTiltSmoothMax);
    cfg.tiltInvert &= kTiltInvertMask;
    cfg.palmHoldMs = clamp(cfg.palmHoldMs, uint32_t{0}, kPalmHoldMaxMs);
    return cfg;
}

// Converts 8.8 fixed-point degrees to NX signed 16-bit tilt over +/-maxDeg, clamped to [-INT16_MAX, INT16_MAX].
constexpr int16_t tabletTiltFixed(int32_t degFixed8, uint32_t maxDeg) {
    const uint32_t scale = clamp(maxDeg, kTiltMaxDegMin, kTiltMaxDegMax);
    const int64_t scaled = (int64_t(degFixed8) * INT16_MAX) / (int64_t(scale) << 8);
    return int16_t(clamp(scaled, int64_t(-INT16_MAX), int64_t(INT16_MAX)));
}

constexpr int16_t tabletTiltScaled(int32_t degrees, uint32_t maxDeg) {
    return tabletTiltFixed(degrees << 8, maxDeg);
}

// Pure-integer monotonic rational pressure curve:
//   t in [0, span], y = (65535 * 100 * t) / (100 * t + gamma * (span - t))
// Exact identity (raw * 65535 / 16384) when pressureMin==0, pressureMax==16384, pressureGamma==100.
inline uint16_t shapePressure16(int32_t rawPressure, const PenFeelConfig &rawCfg, bool tipActive) {
    if (!tipActive || rawPressure <= 0) return 0;
    const PenFeelConfig cfg = clampFeelConfig(rawCfg);
    const uint32_t floorRaw = cfg.pressureMin / 2u;
    const uint32_t clamped = uint32_t(clamp(rawPressure, int32_t(floorRaw), int32_t(cfg.pressureMax)));
    const uint64_t t = uint64_t(clamped - floorRaw);
    const uint64_t span = uint64_t(cfg.pressureMax - floorRaw);
    if (!span) return 65535u;
    const uint64_t num = 65535ULL * 100ULL * t;
    const uint64_t den = 100ULL * t + uint64_t(cfg.pressureGamma) * (span - t);
    const uint32_t out = den ? uint32_t(num / den) : 0u;
    if (!out) return 1u;
    return uint16_t(out > 65535u ? 65535u : out);
}

// Sub-degree 8.8 fixed-point IIR filter for tilt ONLY (eliminates 1-degree int8 steps without adding XY latency).
struct PenTiltFilter {
    bool active = false;
    int32_t xFixed = 0;
    int32_t yFixed = 0;

    void reset() {
        active = false;
        xFixed = 0;
        yFixed = 0;
    }

    void update(int32_t degX, int32_t degY, uint32_t smooth, int32_t &outXFixed, int32_t &outYFixed) {
        const uint32_t s = clamp(smooth, uint32_t{0}, kTiltSmoothMax);
        const int32_t tx = degX * 256;
        const int32_t ty = degY * 256;
        if (!active || s == 0) {
            xFixed = tx;
            yFixed = ty;
            active = true;
        } else {
            const int32_t div = int32_t(s + 1);
            auto step = [div](int32_t cur, int32_t target) -> int32_t {
                const int32_t diff = target - cur;
                if (!diff) return cur;
                int32_t delta = diff / div;
                if (!delta) delta = diff > 0 ? 1 : -1;
                return cur + delta;
            };
            xFixed = step(xFixed, tx);
            yFixed = step(yFixed, ty);
        }
        outXFixed = xFixed;
        outYFixed = yFixed;
    }
};

// Tip-down/tip-up hysteresis gate applied before PenTracker so micro-touch noise never emits phantom clicks.
struct PenTipGate {
    bool active = false;

    void reset() { active = false; }

    void apply(PenSample &sample, const PenFeelConfig &rawCfg) {
        const PenFeelConfig cfg = clampFeelConfig(rawCfg);
        const int32_t downThresh = int32_t(cfg.pressureMin);
        const int32_t upThresh = int32_t(cfg.pressureMin / 2u);
        const int32_t p = clamp(sample.axes.pressure, int32_t{0}, kPressureMax);
        if (!active) {
            active = (p > downThresh);
        } else {
            active = (p > upThresh);
        }
        if (active) {
            sample.axes.flags |= kTip;
            sample.axes.pressure = p;
        } else {
            sample.axes.flags &= uint8_t(~kTip);
            sample.axes.pressure = 0;
        }
    }
};

// The bits of the float value/max, 0..1: the kernel is built without floating point.
constexpr uint32_t unitFloat(uint32_t value, uint32_t max) {
    if (!value) return 0;
    if (value >= max) return 0x3f800000;
    unsigned shift = 23;
    while (((uint64_t(value) << shift) / max) >> 23 == 0) ++shift;
    return ((150 - shift) << 23) | (uint32_t((uint64_t(value) << shift) / max) & 0x7fffff);
}

}  // namespace erhaitouch::stylus
#endif
