// SPDX-License-Identifier: GPL-2.0-only
// drivers/input/keyboard/oneplus-pogo-keyboard.c, linux-sm8750 658c139dd9f3.
#pragma once
#include "PogoProtocol.h"

namespace erhaiwire {
struct Contact {
    uint16_t x, y;
    uint8_t flags;
    bool down() const { return flags & 2; }
    // Linux drivers/input/keyboard/oneplus-pogo-keyboard.c (pogo_kb_report_touchpad):
    // bit 0 is set for a confident finger (MT_TOOL_FINGER) and cleared for a palm (MT_TOOL_PALM).
    bool palm() const { return (flags & 3) == 2; }
};
struct Contacts {
    static constexpr unsigned slotCount = 5;
    Contact slots[slotCount];
    uint8_t buttons;

    Contacts released() const {
        Contacts result = *this;
        result.buttons = 0;
        for (auto &s : result.slots) s.flags = 0;
        return result;
    }

    bool occupied() const {
        for (const auto &s : slots)
            if (s.down()) return true;
        return buttons & 3;
    }

    template<class Publish>
    bool update(const uint8_t *p, unsigned length, Publish publish) {
        if (length < 2) return false;
        unsigned records = p[length - 2];
        if (records > slotCount || length < 5 * records + 2) return false;
        buttons = p[length - 1];
        unsigned transitions = 0;
        for (unsigned i = 0; i < records; ++i, p += 5) {
            unsigned id = p[0] >> 4;
            if (id >= slotCount) continue;
            auto &s = slots[id];
            bool down = p[0] & 2;
            if (s.down() != down) {
                // A second transition on this slot needs a separate HID frame.
                if (transitions & (1u << id)) {
                    publish(*this);
                    transitions = 0;
                }
                transitions |= 1u << id;
            }
            if (down) {
                s.x = little16(p + 1);
                s.y = little16(p + 3);
            }
            s.flags = p[0] & 15;
        }
        publish(*this);
        return true;
    }
};
}
