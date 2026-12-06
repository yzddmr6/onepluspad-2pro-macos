// SPDX-License-Identifier: BSD-2-Clause-Patent
// Typing and edge-zone palm suppression for the cover trackpad.
// The pogo UART wire carries only (id, flags, x, y) with no contact area or
// pressure, and the trackpad binds as an external MT2 device (Built-In=false)
// so macOS does not pair it with the cover keyboard for disable-while-typing.
// Policies follow Linux libinput (src/evdev-mt-touchpad.c, tp_palm_detect_dwt
// and tp_init_palmdetect_edge).
#pragma once
#include "TrackpadMT.h"

namespace erhaimt {

struct PalmFilter {
    // Linux libinput evdev-mt-touchpad.c: DEFAULT_KEYBOARD_ACTIVITY_TIMEOUT_1 (150 ms).
    static constexpr uint64_t kDwtTimeoutMs = 150;
    // Linux libinput evdev-mt-touchpad.c: side palm edge zone (~8% width, top 25% exempt),
    // 200 ms stationary hold classifies as palm, 4 mm movement escapes to active touch.
    static constexpr uint64_t kEdgeHoldMs = 200;
    static constexpr int kEdgePercent = 8;
    static constexpr int kTopExemptPercent = 25;
    static constexpr int kEscapeMm = 4;

    enum class SlotState : uint8_t { Free, Active, DwtSuppressed, EdgePending, EdgePalm };

    SlotState state[erhaiwire::Contacts::slotCount]{};
    int startX[erhaiwire::Contacts::slotCount]{};
    int startY[erhaiwire::Contacts::slotCount]{};
    uint64_t startMs[erhaiwire::Contacts::slotCount]{};
    uint8_t prevKeys[6]{};
    uint64_t lastTypingMs = 0;
    bool hasTyped = false;

    void resetContacts() {
        for (unsigned i = 0; i < erhaiwire::Contacts::slotCount; ++i) {
            state[i] = SlotState::Free;
            startX[i] = 0;
            startY[i] = 0;
            startMs[i] = 0;
        }
    }

    void resetAll() {
        resetContacts();
        for (auto &k : prevKeys) k = 0;
        lastTypingMs = 0;
        hasTyped = false;
    }

    // Track newly pressed non-modifier, non-Fn keys from boot keyboard report (cmd 1).
    // Pure modifier changes (Command/Shift/Option/Control) never trigger DWT so
    // Cmd+Click, Shift+Drag and Opt+Scroll remain immediate.
    void noteKeyboard(const uint8_t report[8], uint64_t nowMs) {
        bool pressed = false;
        for (unsigned i = 2; i < 8; ++i) {
            const uint8_t key = report[i];
            if (!key || key == erhaiboard::fn_key) continue;
            bool held = false;
            for (unsigned j = 0; j < 6; ++j) held |= (key == prevKeys[j]);
            if (!held) pressed = true;
        }
        for (unsigned j = 0; j < 6; ++j) prevKeys[j] = report[2 + j];
        if (pressed) {
            lastTypingMs = nowMs;
            hasTyped = true;
        }
    }

    bool typingActive(uint64_t nowMs) const {
        return hasTyped && nowMs >= lastTypingMs && (nowMs - lastTypingMs) < kDwtTimeoutMs;
    }

    erhaiwire::Contacts filter(const erhaiwire::Contacts &raw, Surface s, uint64_t nowMs) {
        const bool typing = typingActive(nowMs);
        const bool clicked = (raw.buttons & 3) != 0;
        const int edgeMargin = (s.maxX * kEdgePercent) / 100;
        const int topExempt = (s.maxY * kTopExemptPercent) / 100;
        const int64_t escapeCounts = int64_t(kEscapeMm) * erhaiboard::touchpad_counts_per_mm;
        const int64_t escapeSq = escapeCounts * escapeCounts;

        erhaiwire::Contacts out = raw;
        for (unsigned i = 0; i < erhaiwire::Contacts::slotCount; ++i) {
            const auto &c = raw.slots[i];
            if (!c.down()) {
                state[i] = SlotState::Free;
                out.slots[i].flags = 0;
                continue;
            }
            const int x = c.x > unsigned(s.maxX) ? s.maxX : int(c.x);
            const int y = c.y > unsigned(s.maxY) ? s.maxY : int(c.y);
            const bool inEdge = (x < edgeMargin || x > s.maxX - edgeMargin) && y >= topExempt;

            switch (state[i]) {
            case SlotState::Free:
                if (clicked) state[i] = SlotState::Active;
                else if (typing) state[i] = SlotState::DwtSuppressed;
                else if (inEdge) {
                    state[i] = SlotState::EdgePending;
                    startX[i] = x;
                    startY[i] = y;
                    startMs[i] = nowMs;
                } else {
                    state[i] = SlotState::Active;
                }
                break;
            case SlotState::DwtSuppressed:
                if (clicked) state[i] = SlotState::Active;
                break;
            case SlotState::EdgePending: {
                const int64_t dx = int64_t(x) - startX[i];
                const int64_t dy = int64_t(y) - startY[i];
                if (clicked || !inEdge || dx * dx + dy * dy >= escapeSq)
                    state[i] = SlotState::Active;
                else if (typing || (nowMs >= startMs[i] && nowMs - startMs[i] >= kEdgeHoldMs))
                    state[i] = SlotState::EdgePalm;
                break;
            }
            case SlotState::EdgePalm:
                if (clicked) state[i] = SlotState::Active;
                break;
            case SlotState::Active:
                break;
            }
            if (state[i] != SlotState::Active) out.slots[i].flags = 0;
        }
        return out;
    }
};

}
