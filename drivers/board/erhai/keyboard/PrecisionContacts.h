// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "PrecisionDescriptor.h"
#include "TrackpadFeatures.h"

namespace erhaiptp {
// Frame 31 has signed 13-bit centred coordinates (TrackpadMT.h). Scale both axes
// from each finger's logical range, keeping the physical dimensions for D9.
inline erhaimt::Surface surface(const Layout &l) {
    auto limit = [](uint32_t n) { return int(n > 8190 ? 8190 : n); };
    return {limit(l.finger->x.max), limit(l.finger->y.max), l.width, l.height};
}

struct Stream {
    static constexpr unsigned slots = erhaiwire::Contacts::slotCount;
    struct Tip { uint32_t id; erhaiwire::Contact point; };
    Tip tips[slots]{};
    uint32_t ids[slots]{};
    unsigned received = 0, expected = 0, down = 0;
    uint16_t scan = 0;
    bool button = false;
    erhaiwire::Contacts state{};
    erhaimt::FrameClock clock{};

    // PTP hybrid reports count all records on the first packet, zero on continuations.
    // The scan time and button state belong to the first packet of a frame.
    bool read(const Layout &l, const uint8_t *p) {
        const auto count = l.count.value(p);
        const auto time = uint16_t(l.scan.value(p));
        // Microsoft Precision Touchpad Collection: packets in one hybrid
        // frame must share Scan Time. With no usable clock only accept a
        // complete packet, never treat two missing timestamps as a match.
        if (count > slots || count > l.count.max || (count > l.fingers && !l.scan)) return false;
        if (count || !expected) {
            expected = count;
            received = down = 0;
            scan = time;
            button = l.button.value(p) || l.external.value(p);
        } else if (scan != time) return false;
        auto panel = surface(l);
        for (unsigned i = 0; i < l.fingers && received < expected; ++i, ++received) {
            const Finger &f = l.finger[i];
            if (!f.tip.value(p)) continue;
            auto id = f.id.value(p), x = f.x.value(p), y = f.y.value(p);
            if (id > f.id.max || x > f.x.max || y > f.y.max) return false;
            for (unsigned j = 0; j < down; ++j) if (tips[j].id == id) return false;
            const bool finger = !f.confidence || f.confidence.value(p);
            tips[down++] = {id, {uint16_t(uint64_t(x) * panel.maxX / f.x.max),
                                 uint16_t(uint64_t(y) * panel.maxY / f.y.max), uint8_t(2 | finger)}};
        }
        return true;
    }
    void clear() {
        received = down = expected = 0;
        state = {};
        clock.clearScan();
    }
    template<class Send>
    void release(erhaimt::Trackpad &pad, Send send) {
        clear();
        pad.release(send);
    }

    template<class Send>
    bool receive(const Layout &l, const uint8_t *report, unsigned size, uint64_t ms,
                 erhaimt::Trackpad &pad, Send send) {
        if (size != l.input[l.touchId] || report[0] != l.touchId || !read(l, report + 1)) {
            release(pad, send);
            return false;
        }
        if (received < expected) return true;
        expected = 0;
        if (l.scan) clock.sampledScan(ms, state.occupied(), scan);
        else clock.sampled(ms, 0);
        auto next = state.released(), mid = state;
        next.buttons = button;
        bool placed[slots] = {}, split = false;
        for (unsigned i = 0; i < down; ++i)
            for (unsigned j = 0; j < slots; ++j)
                if (state.slots[j].down() && ids[j] == tips[i].id) {
                    next.slots[j] = tips[i].point;
                    placed[i] = true;
                    break;
                }
        // Keep continuing IDs. As in BleContacts, lift a slot before it changes owner.
        for (unsigned pass = 0; pass < 2; ++pass)
            for (unsigned i = 0; i < down; ++i)
                for (unsigned j = 0; j < slots && !placed[i]; ++j) {
                    if (next.slots[j].down() || (!pass && state.slots[j].down())) continue;
                    if (state.slots[j].down()) { mid.slots[j].flags = 0; split = true; }
                    next.slots[j] = tips[i].point;
                    ids[j] = tips[i].id;
                    placed[i] = true;
                }
        const uint64_t gap = uint64_t(erhaimt::thumbApartMM) * 100 * surface(l).maxY;
        const int apart = int((gap + l.height - 1) / l.height);
        auto publish = [&](const erhaiwire::Contacts &contacts) {
            // findThumb retains the last slot number. A new contact must not inherit a lifted thumb.
            auto &old = pad.delivered;
            if (old.thumb && !old.slots[old.thumb - 1].down()) old.thumb = 0;
            pad.publish(contacts, send, apart);
        };
        if (split) publish(mid);
        state = next;
        publish(state);
        return true;
    }
};
}
