// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for where the touch keyboard's keys and the parts of its trackpad are, and what fingers on them send.
#include "../TouchPad.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <set>
#include <vector>

enum : unsigned { kA = 0x04, kB = 0x05, kControl = 0xe0, kShift = 0xe1, kRightShift = 0xe5, kOption = 0xe2, kCommand = 0xe3 };

static unsigned keyOf(unsigned usage) {
    for (unsigned key = 0; key < kTouchKeyCount; ++key)
        if (kTouchKeys[key].usage == usage) return key;
    assert(!"no such key");
    return 0;
}

static void testLayout() {
    unsigned quarters[kTouchRows] = {}, row = 0;
    std::set<unsigned> usages;
    for (const TouchKey &key : kTouchKeys) {
        assert(key.row == row || key.row == row + 1);  // touch_rect takes a row's keys to be neighbours in the table
        row = key.row;
        quarters[row] += key.quarters;
        assert(usages.insert(key.usage).second);
        assert((key.name == nullptr) == (key.mac != kTouchNoCode));
    }
    for (unsigned sum : quarters) assert(sum == kTouchRowQuarters);

    const float screens[][2] = {{1696, 1200}, {1200, 1696}, {3392, 2400}, {2400, 3392}, {1132, 800}, {800, 1132}};
    for (const auto &screen : screens) {
        const float w = screen[0], h = touch_height(w, screen[1]);
        assert(h > 0 && h <= screen[1] * 0.4f);
        // In portrait there is room for square keys.
        if (w < screen[1]) assert(std::fabs(h / kTouchRows - w * 4 / kTouchRowQuarters) < 0.01f);
        double area = 0;
        for (unsigned a = 0; a < kTouchKeyCount; ++a) {
            const TouchRect r = touch_rect(a, kTouchWhole, w, h);
            assert(r.x >= 0 && r.y >= 0 && r.x + r.w <= w + 0.01f && r.y + r.h <= h + 0.01f);
            area += double(r.w) * r.h;
            assert(touch_hit(r.x + r.w / 2, r.y + r.h / 2, kTouchWhole, w, h) == a);
            for (unsigned b = 0; b < a; ++b) {
                const TouchRect o = touch_rect(b, kTouchWhole, w, h);
                assert(r.x + 0.01f >= o.x + o.w || o.x + 0.01f >= r.x + r.w || r.y + 0.01f >= o.y + o.h || o.y + 0.01f >= r.y + r.h);
            }
        }
        // As much as the keyboard and no overlap: no gap either.
        assert(std::fabs(area / (double(w) * h) - 1) < 1e-4);
        assert(touch_hit(-1, h / 2, kTouchWhole, w, h) == kTouchKeyCount && touch_hit(w / 2, h, kTouchWhole, w, h) == kTouchKeyCount);
    }
}

// The halves have every key of the whole between them and only the space bar twice, each as large as every other.
static void testHalves() {
    const float cell = 1200.f / kTouchRowQuarters, h = touch_height(1200, 1200);
    assert(h == 375);
    unsigned both = 0;
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        const TouchRect whole = touch_rect(key, kTouchWhole, 1200, h);
        float width = 0;
        unsigned parts = 0;
        for (const TouchPart part : {kTouchLeftHalf, kTouchRightHalf}) {
            const float w = cell * kTouchPartQuarters[part];
            const TouchRect r = touch_rect(key, part, w, h);
            if (!r.w) continue;
            ++parts;
            width += r.w;
            assert(r.x > -0.01f && r.x + r.w < w + 0.01f && r.y == whole.y && r.h == whole.h);
            assert(touch_hit(r.x + r.w / 2, r.y + r.h / 2, part, w, h) == key);
        }
        assert(std::fabs(width - whole.w) < 0.01f);
        both += parts == 2;
        assert(parts == 1 || (parts == 2 && kTouchKeys[key].usage == kTouchSpace));
    }
    assert(both == 1);
    // Left and right edges are straight, the inner ones follow the keys: past them is nothing.
    const float left = cell * kTouchPartQuarters[kTouchLeftHalf], right = cell * kTouchPartQuarters[kTouchRightHalf];
    const unsigned leftOf[] = {0x23, 0x17, 0x0a, 0x05, kTouchSpace}, rightOf[] = {0x24, 0x1c, 0x0b, 0x11, kTouchSpace};
    for (unsigned row = 0; row < kTouchRows; ++row) {
        const float y = h * (row + 0.5f) / kTouchRows;
        assert(kTouchKeys[touch_hit(0, y, kTouchLeftHalf, left, h)].row == row);
        assert(kTouchKeys[touch_hit(right - 1, y, kTouchRightHalf, right, h)].row == row);
        assert(touch_hit(cell * kTouchCut[row] - 1, y, kTouchLeftHalf, left, h) == keyOf(leftOf[row]));
        assert(touch_hit(cell * (kTouchCut[row] - kTouchPartStart[kTouchRightHalf]) + 1, y, kTouchRightHalf, right, h) == keyOf(rightOf[row]));
    }
    assert(touch_hit(left - 1, h * 0.3f, kTouchLeftHalf, left, h) == kTouchKeyCount);
}

// The bits a descriptor declares.
template <size_t N> static void checkBits(const uint8_t (&descriptor)[N], unsigned inputs, unsigned outputs) {
    unsigned size = 0, count = 0, input = 0, output = 0;
    for (unsigned i = 0; i < N;) {
        const uint8_t item = descriptor[i], length = item & 3;
        const uint8_t value = length ? descriptor[i + 1] : 0;
        if ((item & 0xfc) == 0x74) size = value;
        if ((item & 0xfc) == 0x94) count = value;
        if ((item & 0xfc) == 0x80) input += size * count;
        if ((item & 0xfc) == 0x90) output += size * count;
        i += 1 + length;
    }
    assert(input == inputs && output == outputs);
}

static void testDescriptor() {
    checkBits(kTouchDescriptor, 8 * 13, 8);
    checkBits(kPadDescriptor, 8 * 5, 0);
    assert(sizeof(TouchReport) == 13 && sizeof(PadReport) == 5);
    for (const TouchKey &key : kTouchKeys)
        assert(key.usage < 8 * sizeof(TouchReport::keys) || (key.usage >= kTouchModifiers && key.usage < kTouchModifiers + 8) ||
               key.usage >= kTouchGlobe);
}

// Fingers on the keys, and the reports they sent.
struct Hands {
    TouchState state = {};
    std::vector<TouchReport> sent;

    void take(TouchReports out) {
        assert(out.count <= 3);
        for (unsigned i = 0; i < out.count; ++i) {
            // A modifier and a key never change together: which came first would be the system's guess.
            const TouchReport before = sent.empty() ? TouchReport{} : sent.back(), &after = out.report[i];
            const bool keys = memcmp(before.keys, after.keys, sizeof(after.keys)) || before.fn != after.fn;
            assert(keys != (before.modifiers != after.modifiers));
            sent.push_back(after);
        }
        assert(sent.empty() || !memcmp(&sent.back(), &state.now, sizeof(state.now)));
    }
    void down(unsigned usage) { take(touch_down(&state, keyOf(usage))); }
    void up(unsigned usage, bool tapped = true) { take(touch_up(&state, keyOf(usage), tapped)); }
    void tap(unsigned usage) { down(usage), up(usage); }
    bool has(unsigned usage) const {
        const TouchReport &r = state.now;
        return usage >= kTouchModifiers ? r.modifiers >> (usage - kTouchModifiers) & 1 : r.keys[usage / 8] >> usage % 8 & 1;
    }
    bool idle() const { return !state.now.modifiers && !state.now.fn && !memcmp(state.now.keys, TouchReport{}.keys, 11); }
};

static void testKeys() {
    Hands h;
    // The second key goes down before the first lifts, as in fast typing.
    h.down(kA), h.down(kB);
    assert(h.has(kA) && h.has(kB));
    h.up(kA);
    assert(!h.has(kA) && h.has(kB));
    h.up(kB);
    assert(h.idle() && h.sent.size() == 4);

    // A second finger on a key that is down types it again, and the key is up when both have lifted.
    h.sent.clear();
    h.down(kA), h.down(kA);
    assert(h.sent.size() == 3 && h.has(kA));
    h.up(kA);
    assert(h.has(kA));
    h.up(kA);
    assert(h.idle());

    h.down(kTouchGlobe);
    assert(h.state.now.fn == 1);
    h.up(kTouchGlobe);
    assert(h.idle());
}

static void testTappedModifiers() {
    Hands h;
    // For one key, up to its lift.
    h.tap(kShift);
    assert(h.has(kShift));
    h.down(kA);
    assert(h.has(kShift));
    h.up(kA);
    assert(h.idle());

    // The next key goes down first: without the shift.
    h.tap(kShift), h.down(kA), h.down(kB);
    assert(!h.has(kShift) && h.has(kA) && h.has(kB));
    h.up(kA), h.up(kB);
    assert(h.idle());

    // Two of them for the same key.
    h.tap(kCommand), h.tap(kShift);
    assert(h.has(kCommand) && h.has(kShift));
    h.tap(kA);
    assert(h.idle());

    // Tapped again: not for the next key, and an application that counts presses sees two.
    h.sent.clear();
    h.tap(kShift), h.tap(kShift);
    assert(h.idle() && h.sent.size() == 4);
    for (unsigned i = 0; i < 4; ++i) assert(h.sent[i].modifiers == (i % 2 ? 0 : 2));
    // A tapped one that is then held belongs to the finger.
    h = Hands{};
    h.tap(kShift);
    assert(h.has(kShift));
    h.down(kShift), h.tap(kA), h.tap(kB);
    assert(h.has(kShift));
    h.up(kShift);
    assert(h.idle());

    // The Globe key and caps lock are not the next key.
    h.tap(kShift), h.tap(kTouchGlobe), h.tap(kTouchCapsLock);
    assert(h.has(kShift));
    h.tap(kA);
    assert(h.idle());
}

static void testRepeatedTaps() {
    // Start Dictation, stop it, and either switch input sources or start it again.
    for (bool restart : {false, true}) {
        Hands h;
        h.tap(kControl), h.tap(kControl), h.tap(kControl);
        assert(h.idle());
        if (restart) h.tap(kControl), h.tap(kControl);
        const unsigned reports = restart ? 10 : 6;
        assert(h.idle() && h.sent.size() == reports);
        for (unsigned i = 0; i < reports; ++i) assert(h.sent[i].modifiers == (i % 2 ? 0 : 1));
        h.down(kTouchGlobe);
        assert(h.state.now.fn && !h.has(kControl));
        h.up(kTouchGlobe);
        h.tap(kControl), h.down(kA);
        assert(h.has(kControl) && h.has(kA));
        h.up(kA);
        assert(h.idle());
    }

    // These keys keep the latch but interrupt the taps. Cancel it, then start a fresh shortcut.
    for (unsigned key : {unsigned(kTouchGlobe), unsigned(kCommand)}) {
        Hands h;
        h.tap(kShift), h.tap(key), h.tap(kShift);
        assert(!h.has(kShift));
        h.tap(kShift), h.down(kA);
        assert(h.has(kShift));
        h.up(kA);
        assert(h.idle());
    }

    Hands h;
    h.tap(kControl), h.tap(kControl), h.down(kControl), h.tap(kA);
    assert(h.has(kControl));
    h.up(kControl);
    h.tap(kControl);
    assert(h.has(kControl));
    h.tap(kControl), h.down(kControl), h.up(kControl, false);
    h.tap(kControl);
    assert(h.has(kControl));
    h.tap(kControl);
    assert(touch_release(&h.state).count == 0);
    h.tap(kControl);
    assert(h.has(kControl));
}

static void testHeldModifiers() {
    Hands h;
    h.down(kShift), h.tap(kA), h.tap(kB);
    assert(h.has(kShift));
    h.up(kShift);  // short, but a key went down with it
    assert(h.idle());

    h.down(kShift), h.up(kShift, false);
    assert(h.idle());

    // Each shift is its own.
    h.down(kShift), h.down(kRightShift), h.up(kShift, false);
    assert(!h.has(kShift) && h.has(kRightShift));
    h.up(kRightShift, false);
    assert(h.idle());

    // One held, one tapped: the tapped one goes with the key, the held one stays.
    h.down(kOption), h.tap(kShift), h.tap(kA);
    assert(h.has(kOption) && !h.has(kShift));
    h.up(kOption);
    assert(h.idle());
}

static void testRelease() {
    Hands h;
    h.down(kShift);
    assert(!touch_holds(&h.state));  // it does not repeat
    h.down(kA);
    assert(touch_holds(&h.state));
    const TouchReport none = {};
    TouchReports out = touch_release(&h.state);
    assert(out.count == 1 && !memcmp(&out.report[0], &none, sizeof(none)) && h.idle());
    // Nothing more to say, also when the fingers that were on the keys lift.
    assert(touch_release(&h.state).count == 0);
    assert(touch_up(&h.state, keyOf(kA), true).count == 0 && touch_up(&h.state, keyOf(kShift), true).count == 0 && h.idle());
}

static void testShortcut() {
    TouchReport out[4];
    touch_shortcut(0x0a, 0x20, out);   // Shift, Command and 3
    Hands h;
    for (const TouchReport &report : out) {
        h.state.now = report;
        h.take({{report}, 1});
        assert(h.has(0x20) == (&report == &out[1]));
        assert((h.has(kShift) && h.has(kCommand)) == (&report != &out[3]));
    }
    assert(h.idle());
}

static void testPadParts() {
    const float w = 1696, h = 480;
    double area = 0;
    for (unsigned part = 0; part < kPadParts; ++part) {
        const TouchRect r = pad_rect(PadPart(part), w, h);
        area += double(r.w) * r.h;
        assert(pad_hit(r.x, r.y, w, h) == part && pad_hit(r.x + r.w - 0.1f, r.y + r.h - 0.1f, w, h) == part);
    }
    assert(std::fabs(area / (double(w) * h) - 1) < 1e-4 && pad_hit(w, h / 2, w, h) == kPadParts);
    // The hide key is the keyboard's.
    const TouchRect hide = pad_rect(kPadHide, w, h), key = touch_rect(keyOf(kTouchHide), kTouchWhole, w, h);
    assert(hide.x == key.x && hide.y == key.y && hide.w == key.w);
}

// Fingers on the trackpad.
struct Pad {
    PadState state = {};
    double now = 10;
    float x = 0, y = 0, scrolled = 0;  // the steps taken

    void move(unsigned fingers, float dx, float dy, double seconds = 0.01) {
        now += seconds;
        for (unsigned i = 0; i < fingers; ++i) pad_move(&state, dx, dy, now);
        const PadSteps one = pad_take(&state, 1, kPadCounts), two = pad_take(&state, 2, 1);
        x += one.x, y += one.y, scrolled += two.y;
    }
    void down(unsigned fingers = 1) {
        while (fingers--) pad_down(&state, kPadSurface, now);
    }
    unsigned up(unsigned fingers = 1) {
        unsigned tapped = 0;
        while (fingers--) tapped = pad_up(&state, kPadSurface, now);
        return tapped;
    }
};

static void testPad() {
    Pad p;
    for (unsigned fingers = 1; fingers <= 3; ++fingers) {
        p.down(fingers);
        p.move(fingers, 3, 3);  // a finger is not still
        assert(p.up(fingers) == (fingers < 3 ? fingers : 0) && !p.x && !p.y && !p.scrolled);
    }
    p.down();
    p.now += 2 * kPadTapTime;
    assert(!p.up());

    // Past a tap the pointer follows, without a leap for the way there and without losing the fractions.
    p.down();
    p.move(1, kPadTap, 0);
    assert(!p.x);
    for (unsigned i = 0; i < 100; ++i) p.move(1, 0.25f, -0.5f);
    assert(std::fabs(p.x - 25 * kPadCounts) <= 1 && std::fabs(p.y + 50 * kPadCounts) <= 1 && !p.up());

    // A finger that has rested moves it by less than that.
    p = {};
    p.down();
    p.move(1, 0, 0, 2 * kPadTapTime);
    p.move(1, 1, 0);
    assert(p.x == 2 && !p.up());

    // Two fingers scroll as far as they go. The one that is left moves nothing.
    p = {};
    p.down(2);
    p.move(2, 0, kPadTap);
    for (unsigned i = 0; i < 10; ++i) p.move(2, 0, 3);
    assert(std::fabs(p.scrolled - 30) <= 1);
    assert(!p.up());
    for (unsigned i = 0; i < 10; ++i) p.move(1, 5, 5);
    assert(!p.up() && std::fabs(p.scrolled - 30) <= 1 && !p.x && !p.y);

    // A finger on a button, and another on the surface: it drags, and the button stays down until its finger lifts.
    p = {};
    pad_down(&p.state, kPadLeft, p.now);
    assert(p.state.held == 1);
    p.down();
    p.move(1, 20, 0), p.move(1, 20, 0);
    assert(p.x == 20 * kPadCounts && p.state.held == 1 && !p.up());
    assert(!pad_up(&p.state, kPadLeft, p.now) && !p.state.held);
    pad_down(&p.state, kPadRight, p.now);
    assert(p.state.held == 2);
}

int main() {
    testLayout();
    testHalves();
    testDescriptor();
    testKeys();
    testTappedModifiers();
    testRepeatedTaps();
    testHeldModifiers();
    testRelease();
    testShortcut();
    testPadParts();
    testPad();
    std::puts("touch keys PASS");
    return 0;
}
