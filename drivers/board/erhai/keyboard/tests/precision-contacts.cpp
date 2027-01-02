// SPDX-License-Identifier: GPL-2.0-only
#include "PrecisionContacts.h"
#include "precision-fixture.h"
#include <cstdio>

using namespace fixture;
using erhaiwire::Contacts;
using erhaiptp::Stream;

// A missing packet must not let the continuation of a different scan
// complete the previous frame. A complete single packet needs no clock.
static void hybridWithoutClock(uint8_t usage, uint8_t exponent) {
    auto map = pad();
    for (unsigned i = 0; i + 1 < map.size(); ++i) {
        if (map[i] == 9 && map[i+1] == 0x56) map[i+1] = usage;
        if (map[i] == 0x55 && map[i+1] == 12) map[i+1] = exponent;
    }
    const Parsed p(map + config);
    assert(p.ok && !p.layout.scan);
    Stream stream{};
    erhaimt::Trackpad t{};
    unsigned frames = 0;
    auto send = [&](const Contacts &, const Contacts &) { ++frames; return true; };
    uint8_t first[] = {6,3,10,0,20,0,100,0,2,0};
    uint8_t orphan[] = {6,7,30,0,40,0,110,0,0,0};
    const bool accepted = stream.receive(p.layout,first,sizeof first,10,t,send);
    stream.receive(p.layout,orphan,sizeof orphan,11,t,send);
    assert(!accepted && !frames && !stream.expected && !t.occupied());
    first[8] = 1;
    assert(stream.receive(p.layout,first,sizeof first,12,t,send));
    assert(frames == 1 && t.delivered.slots[0].down());
    first[8] = 2;
    assert(!stream.receive(p.layout,first,sizeof first,13,t,send));
    assert(frames == 2 && !t.occupied());
}

int main() {
    hybridWithoutClock(0,12);
    hybridWithoutClock(0x56,13);
    const Parsed p(pad() + config);
    assert(p.ok);
    erhaimt::Trackpad t{};
    Stream stream{};
    std::vector<Contacts> sent;
    auto send = [&](const Contacts &, const Contacts &now) {
        sent.push_back(now);
        return true;
    };
    auto feed = [&](uint8_t flags, uint8_t n, unsigned y, uint16_t time, uint8_t click = 0) {
        uint8_t r[] = {6,flags,0,0,uint8_t(y),uint8_t(y>>8),uint8_t(time),uint8_t(time>>8),n,click};
        return stream.receive(p.layout, r, sizeof r, 100, t, send);
    };
    assert(feed(3,2,0,65530) && sent.empty());
    assert(feed(7,0,3000,65530) && sent.size() == 1 && sent.back().thumb == 2);
    assert(feed(3,1,0,24) && !sent.back().slots[1].down());
    assert(stream.clock.ahead == 30);
    assert(feed(3,2,0,40) && feed(11,0,30,40) && sent.back().thumb == 0);
    assert(feed(11,2,30,60) && feed(3,0,0,60) && sent.back().slots[1].y == 30);
    assert(feed(3,2,1,80) && !feed(3,0,2,80) && !sent.back().occupied());
    assert(feed(2,1,1,81) && !sent.back().occupied()); // palm
    assert(!feed(3,6,0,90) && !feed(3,1,4096,100));
    assert(feed(3,2,1,90) && !feed(7,0,2,91)); // mismatched continuation
    assert(feed(0,0,0,100,1) && sent.back().buttons == 1);
    stream.release(t,send);
    assert(!sent.back().occupied() && !stream.expected);
    for (int frame = 0; frame < 2; ++frame)
        for (int i = 0; i < 5; ++i) assert(feed(3+4*(i+5*frame),i ? 0 : 5,2,110+frame));
    assert(sent.back().slots[4].down() && !sent[sent.size()-2].occupied());
    const uint8_t shortReport[] = {6,3};
    assert(!stream.receive(p.layout,shortReport,2,100,t,send) && !sent.back().occupied());
    assert(feed(3,2,1,120));
    stream.release(t,send);
    assert(feed(7,0,2,120) && !sent.back().occupied());
    puts("Precision contacts passed (hybrid, wrap, slot replacement, palm, thumb, releases)");
}
