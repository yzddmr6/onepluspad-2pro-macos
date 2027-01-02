// SPDX-License-Identifier: GPL-2.0-only
#include "PrecisionInput.h"
#include "PrecisionContacts.h"
#include "precision-fixture.h"
#include <cstdio>

using namespace erhaiptp;
using namespace fixture;

// Queue the whole swipe before the worker runs. The final lift used to
// discard all fourteen positions even though the reports fit in 2 KiB.
static void swipe(const Layout &l) {
    Inbox q{};
    Packet packet{};
    Stream stream{};
    erhaimt::Trackpad pad{};
    std::vector<Bytes> frames;
    for (unsigned i = 0; i <= 14; ++i) {
        q.push(l, 6, 10, i, [&](uint8_t *p) {
            const uint8_t r[] = {6, uint8_t(i == 14 ? 1 : 3), uint8_t(50 + i), 0, 60, 0, 0, 0, 1, 0};
            __builtin_memcpy(p, r, sizeof r);
            return true;
        });
    }
    assert(!q.lift);
    while (q.pop(packet)) {
        assert(stream.receive(l, packet.bytes, packet.size, packet.stamp, pad,
                              [&](const erhaiwire::Contacts &a, const erhaiwire::Contacts &b) {
            erhaimt::InputReport r;
            r.encode(a, b, surface(l), stream.clock.next());
            frames.emplace_back(r.bytes, r.bytes + r.length);
            return true;
        }));
    }
    assert(frames.size() == 15 && !pad.occupied());
    for (unsigned i = 0; i < frames.size(); ++i) {
        const auto &r = frames[i];
        assert(r.size() == 21 && (r[15] >> 5) == (i == 0 ? 3 : i == 14 ? 7 : 4));
        if (i < 14) assert((r[12] | (r[13] & 31) << 8) == ((50 + int(i) - 4095 / 2) & 8191));
    }
}

static void boundaries(Layout l) {
    Inbox q{};
    Packet p{};
    l.input[4] = 128;
    l.input[5] = 106;
    auto push = [&](uint8_t id, uint64_t t) {
        q.push(l, id, l.input[id], t, [&](uint8_t *dst) {
            dst[0] = id;
            for (unsigned i = 1; i < l.input[id]; ++i) dst[i] = uint8_t(t + i);
            return true;
        });
    };
    auto expect = [&](uint8_t id, uint64_t t) {
        assert(q.pop(p) && p.size == l.input[id] && p.stamp == t && p.bytes[0] == id);
        for (unsigned i = 1; i < p.size; ++i) assert(p.bytes[i] == uint8_t(t + i));
    };
    // 14 * (128 + 10) + (106 + 10) fills the ring exactly.
    for (unsigned i = 0; i < 14; ++i) push(4, i);
    push(5, 14);
    for (unsigned i = 0; i < 14; ++i) expect(4, i);
    expect(5, 14);
    assert(!q.pop(p));
    // Rotate a mixed FIFO by a non-divisor of its size. Both metadata and
    // payload must survive wrap-around, including the high timestamp bits.
    for (uint64_t i = 0; i < 2048; ++i) {
        const uint64_t t = (i << 32) + i;
        push(1, t); push(6, t + 1); push(4, t + 2); push(3, t + 3);
        expect(1, t); expect(6, t + 1); expect(4, t + 2); expect(3, t + 3);
    }
    push(4, 1);
    q.push(l, 4, 128, 2, [](uint8_t *) { return false; });
    assert(q.keyLift && !q.pop(p));
    q.keyLift = false;
    assert(!q.pop(p));
    // A short record must request a release without exposing the stale payload.
    push(4, 1);
    --q.keys.used;
    assert(!q.pop(p) && q.keyLift && q.empty());
    swipe(l);
}

int main() {
    const Device generic{1,2};
    for (Device d : {Device{0x22d9,0x3869},Device{0x05ac,0x0265},Device{0x4c,1}}) {
        assert(!accepts(true,d,generic,false,13,5));
        assert(!accepts(true,generic,d,false,13,5));
    }
    assert(!accepts(false,generic,generic,false,13,5));
    assert(!accepts(true,generic,generic,true,1,6));
    assert(accepts(true,generic,generic,true,13,5));
    assert(accepts(true,generic,generic,false,1,6));

    const Parsed parsed(keys + pad() + config);
    assert(parsed.ok);
    const auto &l = parsed.layout;
    boundaries(l);
    Inbox q{};
    Packet packet{};
    uint64_t stamp = 0;
    auto type = [&](uint8_t id, uint8_t value) {
        q.push(l,id,l.input[id],++stamp,[&](uint8_t *p) {
            __builtin_memset(p, 0, l.input[id]);
            p[0] = id;
            p[1] = value;
            return true;
        });
    };
    type(1,8); type(6,3); type(1,0); type(2,1); type(3,2);
    for (int id : {1,6,1,2,3}) assert(q.pop(packet) && packet.bytes[0] == id);
    assert(!q.pop(packet));
    for (bool pad : {false,true}) {
        type(1,8); type(6,3); type(1,0); type(6,4);
        q.isolate(pad);
        type(6,5); type(1,9);
        (pad ? q.touchMissing : q.keysMissing) = false;
        type(6,6); type(1,10);
        for (int value : (pad ? std::vector<int>{8,0,9,6,10} : std::vector<int>{3,4,5,6,10}))
            assert(q.pop(packet) && packet.bytes[1] == value);
        assert(!q.pop(packet));
    }
    for (uint8_t id : {1,2,3}) {
        type(id,2);
        assert(q.pop(packet));
        unsigned calls = 0;
        const bool ok = erhaiptp::forward(l, packet, [&](const uint8_t *p, unsigned size) {
            assert(size == l.input[id] && p[0] == id && p[1] == 2);
            return ++calls == 2;
        });
        assert(ok == (id != 3) && calls == (id == 3 ? 1u : 2u));
    }
    // Two buttons followed by unaligned X/Y deltas. On failure only
    // the right button should remain down, with no repeated motion.
    auto mixed = keys;
    mixed.insert(mixed.end()-15, {5,9,9,1,9,2,0x15,0,0x25,1,0x75,1,0x95,2,0x81,2,5,1});
    const Parsed mouse(mixed + pad() + config);
    assert(mouse.ok && mouse.layout.input[3] == 4);
    Packet move{0,4,{3,0xfe,0xff,3}};
    unsigned tries = 0;
    assert(erhaiptp::forward(mouse.layout, move, [&](const uint8_t *p, unsigned n) {
        assert(n == 4 && p[0] == 3);
        if (!tries++) { assert(p[1] == 0xfe && p[2] == 0xff && p[3] == 3); return false; }
        assert(p[1] == 2 && !p[2] && !p[3]);
        return true;
    }));
    assert(tries == 2);
    const auto original = q.touchEpoch;
    type(1,8); type(6,3); type(1,0);
    q.setTouch(false);
    assert(q.touchLift && !q.mayDeliverTouch(original));
    type(6,3);
    q.setTouch(true);
    q.touchLift = false;
    assert(!q.mayDeliverTouch(original) && q.mayDeliverTouch(q.touchEpoch));
    type(6,7);
    assert(q.pop(packet) && packet.bytes[0] == 1 && packet.bytes[1] == 8);
    assert(q.pop(packet) && packet.bytes[0] == 1 && packet.bytes[1] == 0);
    assert(q.pop(packet) && packet.bytes[0] == 6 && packet.bytes[1] == 7);
    assert(!q.pop(packet));
    type(6,3);
    q.power(false);
    type(1,4);
    assert(q.lift && q.empty() && !q.request);
    q.power(true);
    assert(q.request && q.lift && q.empty());
    q.request = q.lift = false;
    q.power(true);
    assert(!q.request);
    // A two-byte key report and its ten-byte header occupy 12 bytes.
    for (unsigned i = 0; i < 2048 / 12; ++i) type(1,1);
    assert(!q.lift && !q.keyLift);
    type(6,9);
    type(1,2);
    assert(q.keyLift && !q.pop(packet));
    q.keyLift = false;
    assert(q.pop(packet) && packet.bytes[0] == 6 && packet.bytes[1] == 9);
    assert(q.pop(packet) && packet.bytes[1] == 2 && !q.pop(packet));
    // An unready endpoint cannot starve an open sibling in either direction.
    type(6,3); type(1,8); type(1,0);
    assert(q.pop(packet,true,false) && packet.bytes[1] == 8);
    assert(q.pop(packet,true,false) && packet.bytes[1] == 0);
    assert(!q.pop(packet,true,false));
    assert(q.pop(packet) && packet.bytes[1] == 3);
    type(1,7); type(6,4);
    assert(q.pop(packet,false,true) && packet.bytes[1] == 4);
    assert(q.pop(packet) && packet.bytes[1] == 7);
    type(1,1);
    for (unsigned i = 0; i <= 2048 / 20; ++i) type(6,2);
    assert(q.touchLift && !q.keyLift);
    q.touchLift = false;
    assert(q.pop(packet) && packet.bytes[0] == 1);
    assert(q.pop(packet) && packet.bytes[0] == 6 && !q.pop(packet));
    type(1,1);
    q.push(l,6,1,0,[](uint8_t *){ assert(false); return true; });
    assert(!q.empty() && q.touchLift && !q.keyLift);
    q.touchLift = false;
    assert(q.pop(packet) && packet.bytes[0] == 1 && packet.bytes[1] == 1);
    type(6,3);
    q.push(l,1,2,0,[](uint8_t *p){p[0] = 2; return true;});
    assert(!q.empty() && q.keyLift && !q.touchLift);
    q.keyLift = false;
    assert(q.pop(packet) && packet.bytes[0] == 6 && packet.bytes[1] == 3);
    type(1,4);
    const unsigned old = q.epoch;
    assert(q.pop(packet)); // interrupted after dequeue, before delivery
    q.power(false);
    assert(!q.current(old) && !q.reserve(old) && !q.takeAck());
    q.lift = false;
    assert(!q.takeAck());
    q.release = Release::neutral;
    assert(q.takeAck() && !q.takeAck());
    q.power(true);
    assert(!q.current(old) && !q.reserve(old));
    assert(q.reserve(q.epoch)); // sleep while setReport is in flight
    q.power(false);
    q.lift = false;
    assert(!q.takeAck());
    --q.writes;
    assert(!q.takeAck());
    q.release = Release::isolated;
    assert(q.takeAck());
    q.power(true);
    const auto last = q.epoch;
    q.close(); type(1,1); q.power(true);
    assert(!q.current(last) && !q.reserve(last));
    assert(q.empty() && !q.request);
    assert(!q.handoffReady());
    q.lift = false;
    assert(!q.handoffReady());
    q.release = Release::neutral;
    q.writes = 1;
    assert(!q.handoffReady());
    --q.writes;
    assert(q.handoffReady());
    for (bool close : {false,true}) {
        for (unsigned failures : {0u,1u,2u}) {
            Inbox barrier{};
            if (close) barrier.close(); else barrier.power(false);
            barrier.lift = false;
            unsigned tries = 0, isolated = 0;
            auto lift = [&] {
                assert(!barrier.takeAck() && !barrier.handoffReady());
                return tries++ >= failures;
            };
            barrier.release = settle(lift, [&] {
                assert(!barrier.takeAck() && !barrier.handoffReady());
                ++isolated;
            });
            assert(tries == (failures ? 2 : 1) && isolated == (failures == 2));
            assert((barrier.release == Release::isolated) == (failures == 2));
            assert(barrier.takeAck() == !close && !barrier.takeAck());
            assert(barrier.handoffReady() == close);
            barrier.restoringKeys = true;
            assert(!barrier.canRestore());
            barrier.power(true);
            assert(barrier.canRestore() == !close);
            barrier.writes = 1;
            assert(!barrier.canRestore());
            barrier.restoringTouch = true;
            assert(barrier.canRestore() == !close);
        }
    }
    puts("Precision input passed (interface ownership, swipe, wrap, ordering, overflow, power, close)");
}
