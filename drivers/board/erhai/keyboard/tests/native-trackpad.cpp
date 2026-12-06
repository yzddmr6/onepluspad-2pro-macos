// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../TrackpadFeatures.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using erhaiwire::Contacts;
using namespace erhaimt;
constexpr auto &cover = erhaimt::surface;
constexpr int midX = cover.maxX / 2, midY = cover.maxY / 2;

// Read the little-endian bit stream independently of the byte-oriented encoder.
static unsigned bits(const uint8_t *p, unsigned first, unsigned width) {
    unsigned value = 0;
    for (unsigned i = 0; i < width; ++i) {
        unsigned bit = first + i;
        value |= ((p[bit / 8] >> (bit % 8)) & 1u) << i;
    }
    return value;
}
static int signed13(unsigned v) { return (int(v) ^ 4096) - 4096; }
struct Finger { int x, y; unsigned state, id; };
static std::vector<Finger> decode(const InputReport &r, unsigned count, unsigned ms, bool click) {
    assert(r.length == 12 + 9 * count && r.bytes[0] == 2 && r.bytes[1] == click);
    for (unsigned i = 2; i < 7; ++i) assert(!r.bytes[i]);
    assert(r.bytes[8] == 0x31 && bits(r.bytes + 9, 0, 3) == unsigned(click));
    assert(bits(r.bytes + 9, 3, 21) == (ms & 0x1fffff));
    std::vector<Finger> fingers;
    bool active = click;
    for (unsigned n = 12; n < r.length; n += 9) {
        const uint8_t *p = r.bytes + n;
        Finger f = {signed13(bits(p, 0, 13)), signed13(bits(p, 13, 13)),
                    bits(p, 29, 3), bits(p, 64, 4)};
        assert(f.id >= 1 && f.id <= 5);
        assert(bits(p, 26, 3) == fingerIdentity[f.id - 1] && bits(p, 68, 4) == 8);
        assert(f.state == 3 || f.state == 4 || f.state == 7);
        bool down = f.state != 7;
        active |= down;
        assert(p[4] == (down ? 20 : 0) && p[5] == p[4]);
        assert(p[6] == (down ? 10 : 0) && p[7] == (down ? 5 : 0));
        fingers.push_back(f);
    }
    assert(r.bytes[7] == (active ? 3 : 2));
    return fingers;
}

static void input() {
    Contacts raw{}, last{};
    unsigned ms = 0x1ffffe;
    std::vector<InputReport> frames;
    auto feed = [&](std::vector<uint8_t> p) {
        frames.clear();
        return raw.update(p.data(), p.size(), [&](const Contacts &now) {
            InputReport r{};
            r.encode(last, now, cover, ms);
            frames.push_back(r);
            last = now;
        });
    };
    assert(feed({0,2}));
    decode(frames.at(0), 0, ms, true);
    for (unsigned i = 0; i < 5; ++i) {
        ++ms;
        assert(feed({uint8_t(16*i+3),uint8_t(i),0,uint8_t(i*2),0,0xab,0xcd,1,0}));
        assert(frames.size() == 1 && raw.slots[i].flags == 3);
        auto fingers = decode(frames[0], i+1, ms, false);
        for (unsigned j = 0; j <= i; ++j) {
            assert(fingers[j].id == j+1 && fingers[j].state == (i == j ? 3u : 4u));
            assert(fingers[j].x == int(j)-midX && fingers[j].y == midY-int(2*j));
        }
    }
    // Release, reuse and move slot 1 in one packet (other slots stay down).
    assert(feed({0x10,0xff,0xff,0xff,0xff, 0x12,10,0,9,0, 0x12,15,0,12,0,3,2}));
    assert(frames.size() == 2);
    auto old = decode(frames[0], 5, ms, true)[1];
    auto fresh = decode(frames[1], 5, ms, true)[1];
    assert(old.state == 7 && old.id == 2 && old.x == 1-midX && old.y == midY-2);
    assert(fresh.state == 3 && fresh.id == 2 && fresh.x == 15-midX && fresh.y == midY-12);
    // A final move preceding an up in the same packet supplies its stop position.
    assert(feed({0x12,60,0,70,0, 0x10,0,0,0,0,2,0}));
    auto finalPoint = decode(frames.at(0),5,ms,false)[1];
    assert(finalPoint.state == 7 && finalPoint.x == 60-midX && finalPoint.y == midY-70);
    assert(feed({0x12,15,0,12,0,1,0}));
    const int xs[] = {0, cover.maxX, 65535};
    const int ys[] = {0, cover.maxY, 65535};
    for (int x : xs) for (int y : ys) {
        assert(feed({2,uint8_t(x),uint8_t(x >> 8),uint8_t(y),uint8_t(y >> 8),1,0}));
        auto f = decode(frames[0],5,ms,false)[0];
        assert(f.x == std::min(x, cover.maxX) - midX && f.y == midY - std::min(y, cover.maxY));
    }
    assert(!feed({}) && !feed({1}) && !feed({2,0,0,0,1,0}));
    assert(!feed(std::vector<uint8_t>(32,6)) && frames.empty());
    InputReport released{};
    released.encode(last, last.released(), cover, ++ms);
    auto stopped = decode(released,5,ms,false);
    for (const auto &f : stopped) assert(f.state == 7);
    assert(stopped.front().x == cover.maxX-midX && stopped.front().y == midY-cover.maxY);
}

static void features() {
    Features state = {0,true};
    FeatureReport r{}, db{};
    auto get = [&](unsigned id, unsigned cap) { return state.get(id,cover,cap,r); };
    auto set = [&](unsigned id, std::initializer_list<uint8_t> bytes) {
        return state.set(id,bytes.begin(),bytes.size(),cover);
    };
    using R = GetResult;
    assert(get(1,5) == R::unknown);
    assert(get(0,2) == R::success && r.bytes[0] == 0 && r.bytes[1] == 1);
    assert(get(0,1) == R::shortBuffer);
    assert(get(0xdb,74) == R::success && r.length == 74 && r.bytes[1] == 1);
    db = r;
    unsigned offset = 2;
    const unsigned ids[] = {0xd1,0xd3,0xd0,0xa1,0xd9,0x7f,0xc8,2,0xdb};
    const unsigned sizes[] = {2,13,16,7,17,5,2,2,74};
    for (unsigned i = 0; i < 9; ++i) {
        uint8_t id = ids[i];
        assert(set(0xb001,{1,id}));
        assert(get(1,4) == R::shortBuffer && get(0xa001,5) == R::success);
        assert(r.length == 5 && r.bytes[0] == 1 && r.bytes[1] == id && !r.bytes[2]);
        assert(bits(r.bytes+3,0,16)+1 == sizes[i]);
        assert(get(id,sizes[i]-1) == R::shortBuffer);
        assert(get(id,100) == R::success && r.length == sizes[i] && r.bytes[0] == id);
        if (i < 6) {
            assert(bits(db.bytes + offset,0,16) == r.length);
            offset += 2;
            assert(offset + r.length <= db.length && !memcmp(db.bytes+offset,r.bytes,r.length));
            offset += r.length;
        }
        if (id == 0xd1) assert(r.bytes[1] == 0x81);
        if (id == 0xd9) {
            assert(bits(r.bytes + 1,0,32)==cover.width && bits(r.bytes + 5,0,32)==cover.height);
            const int bounds[] = {-2*midX,5000+2*(midY-cover.maxY),2*(cover.maxX-midX),5000+2*midY};
            for (int j=0;j<4;++j) assert(int16_t(bits(r.bytes+9+2*j,0,16))==bounds[j]);
        }
    }
    assert(offset == db.length);
    for (unsigned id=0;id<256;++id) {
        if (id<2 || std::find(std::begin(ids),std::end(ids),id)!=std::end(ids)) continue;
        assert(get(id,100) == R::unknown && !set(1,{1,uint8_t(id)}));
    }
    assert(!set(1,{}) && !set(1,{0xd9}) && !set(1,{2,0xd9}));
    assert(!set(1,{1,0xd9,0}) && !set(1,{1,1}) && !set(0xd9,{0xd9,0}));
    assert(get(1,5)==R::success && r.bytes[1]==0xdb);
    assert(!set(2,{2,2}) && !set(2,{1,0}) && !set(2,{0}));
    assert(set(2,{2,0}) && get(2,2)==R::success && !r.bytes[1]);
    assert(!set(0,{0}) && !set(0,{1}) && !set(0,{0,2}));
    assert(get(0,2)==R::success && !r.bytes[1]);
    assert(set(0,{0,1}) && get(2,2)==R::success && r.bytes[1]);
    assert(set(0,{0,0}) && get(0,2)==R::success && !r.bytes[1]);

    // A D9 dimension larger than 64 Ki units must survive all four bytes.
    Surface wide = cover;
    wide.width = 0x123456;
    wide.height = 0xabcdef;
    assert(state.get(0xd9, wide, 17, r) == R::success);
    assert(bits(r.bytes + 1,0,32)==wide.width && bits(r.bytes + 5,0,32)==wide.height);
}

// Exercise the report 31 decoder and the negotiated D9 rectangle together.
// HSTFrameParser doubles signed report coordinates and biases Y by 5000.
static void surfaceCorners() {
    Features features{};
    FeatureReport descriptor{};
    assert(features.get(0xd9, cover, 17, descriptor) == GetResult::success);
    auto bound = [&](unsigned index) {
        return int16_t(bits(descriptor.bytes + 9 + 2 * index, 0, 16));
    };
    for (int x : {0, cover.maxX}) for (int y : {0, cover.maxY}) {
        Contacts previous{}, current{};
        current.slots[0] = {uint16_t(x), uint16_t(y), 2};
        InputReport report{};
        report.encode(previous, current, cover, 0);
        auto finger = decode(report, 1, 0, false).at(0);
        assert(2 * finger.x == bound(x ? 2 : 0));
        assert(2 * finger.y + 5000 == bound(y ? 1 : 3));
    }
}

static void descriptor() {
    unsigned depth=0, page=0, usage=0, size=0, count=0, id=0;
    unsigned app=0, inputBits[256]={}, featureBits[256]={};
    const unsigned usages[] = {0x10002,0xd0005,0xff00000c};
    const auto &d = kTrackpadDescriptor;
    for (unsigned i=0; i<sizeof(d);) {
        unsigned tag=d[i++], n=tag&3, value=0;
        if (n==3) n=4;
        assert(i+n <= sizeof(d));
        for(unsigned j=0;j<n;++j) value |= unsigned(d[i++]) << (8*j);
        switch (tag & ~3u) {
        case 0x04: page=value; break;
        case 0x08: usage=value; break;
        case 0xa0:
            if (!depth) {assert(app<3 && value==1 && usages[app++]==(page<<16 | usage));}
            ++depth; break;
        case 0xc0: assert(depth); --depth; break;
        case 0x74: size=value; break;
        case 0x94: count=value; break;
        case 0x84: id=value; break;
        case 0x80: inputBits[id]+=size*count; break;
        case 0xb0: featureBits[id]+=size*count; break;
        }
    }
    Features state{0,true};
    FeatureReport report{};
    const uint8_t select[] = {1,0xdb};
    assert(state.set(1,select,sizeof(select),cover));
    for (unsigned page=1; page<256; ++page) {
        if (!featureBits[page]) {
            assert(state.get(page,cover,sizeof(report.bytes),report) == GetResult::unknown);
            continue;
        }
        assert(state.get(page,cover,sizeof(report.bytes),report) == GetResult::success);
        assert((report.length-1)*8 == featureBits[page] && report.bytes[0] == page);
    }
    assert(!depth && app==3 && inputBits[2]==7*8 && inputBits[0x3f]==16*8);
    assert(1+inputBits[0x44]/8 >= 57 && 1+featureBits[0xdb]/8 == 74);
}
static void lifecycle() {
    Trackpad input{};
    auto &host = input.features;
    const uint8_t select[] = {1,0xdb}, disable[] = {2,0};
    unsigned calls = 0;
    bool success = false;
    auto send = [&](const Contacts &, const Contacts &) { ++calls; return success; };
    Contacts contact{};
    contact.slots[0] = {20,40,2};
    contact.buttons = 1;
    input.publish(contact,send);  // Initial down failed. No path needs a stop.
    assert(calls == 1 && input.resync && !input.delivered.occupied());
    success = true;
    input.publish(contact,send);
    assert(calls == 2 && !input.resync && input.delivered.occupied());

    assert(host.set(1,select,sizeof(select),cover) && host.set(2,disable,sizeof(disable),cover));
    input.raw = contact;
    success = false;
    input.release(send);  // Sleep or MCU restart with the HID child still attached.
    assert(calls == 3 && !input.raw.occupied() && input.delivered.occupied() && input.resync);
    input.publish(contact,send);  // Failed release blocks the following contact.
    assert(calls == 4 && input.resync);
    FeatureReport r{};
    assert(host.get(1,cover,5,r) == GetResult::success && r.bytes[1] == 0xdb);
    assert(host.get(2,cover,2,r) == GetResult::success && r.bytes[1] == 0);
    success = true;
    input.release(send);
    input.release(send);
    assert(calls == 5 && !input.resync && !input.delivered.occupied());
    assert(host.get(0,cover,2,r) == GetResult::success && r.bytes[1] == 0);

    const uint8_t enable[] = {2,1};
    assert(host.set(2,enable,sizeof(enable),cover));
    input.publish(contact,send);
    success = false;
    input.publish(contact.released(),send);
    std::vector<bool> recovery;
    input.publish(contact,[&](const Contacts &last, const Contacts &now) {
        assert(last.occupied() != now.occupied());
        recovery.push_back(now.occupied());
        return true;
    });
    assert((recovery == std::vector<bool>{false,true}));
    assert(input.delivered.occupied() && !input.resync);
}

static void palmSuppression() {
    Trackpad pad{};
    unsigned sent = 0;
    Contacts lastDelivered{};
    auto send = [&](const Contacts &, const Contacts &now) {
        ++sent;
        lastDelivered = now;
        return true;
    };

    // Pure modifiers and Fn key never trigger DWT (Cmd+Click / Shift+Drag stay immediate).
    const uint8_t modOnly[8] = {0x06, 0, 0, 0, 0, 0, 0, 0};
    const uint8_t fnOnly[8] = {0, 0, erhaiboard::fn_key, 0, 0, 0, 0, 0};
    pad.noteKeyboard(modOnly, 1000);
    assert(!pad.palm.typingActive(1000));
    pad.noteKeyboard(fnOnly, 1010);
    assert(!pad.palm.typingActive(1010));

    Contacts center{};
    center.slots[0] = {1380, 800, 2};
    pad.publishFiltered(center, cover, 1020, send);
    assert(sent == 1 && lastDelivered.slots[0].down());

    // An active contact already down is never interrupted by subsequent typing.
    const uint8_t keyA[8] = {0, 0, 0x04, 0, 0, 0, 0, 0};
    const uint8_t keyUp[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    pad.noteKeyboard(keyA, 1030);
    assert(pad.palm.typingActive(1030));
    center.slots[0] = {1400, 800, 2};
    pad.publishFiltered(center, cover, 1040, send);
    assert(sent == 2 && lastDelivered.slots[0].down());
    pad.publishFiltered(center.released(), cover, 1050, send);
    assert(sent == 3 && !lastDelivered.occupied());

    // New touch landing within 150 ms of typing is suppressed until lifted (no ghost lift frame).
    pad.noteKeyboard(keyUp, 1060);
    pad.noteKeyboard(keyA, 1100);
    Contacts palm{};
    palm.slots[0] = {1380, 900, 2};
    pad.publishFiltered(palm, cover, 1150, send);
    assert(sent == 3 && !pad.delivered.occupied());
    // Still suppressed even after 150 ms expires until finger lifts.
    pad.publishFiltered(palm, cover, 1400, send);
    assert(sent == 3 && !pad.delivered.occupied());
    pad.publishFiltered(palm.released(), cover, 1450, send);
    assert(sent == 3 && !pad.delivered.occupied());

    // After DWT expires and finger re-lands, normal contact passes through.
    pad.publishFiltered(palm, cover, 1460, send);
    assert(sent == 4 && lastDelivered.slots[0].down());
    pad.publishFiltered(palm.released(), cover, 1480, send);
    assert(sent == 5 && !lastDelivered.occupied());

    // Mechanical click overrides DWT immediately.
    pad.noteKeyboard(keyUp, 1490);
    pad.noteKeyboard(keyA, 1500);
    Contacts clickTouch{};
    clickTouch.slots[0] = {1380, 900, 2};
    clickTouch.buttons = 1;
    pad.publishFiltered(clickTouch, cover, 1520, send);
    assert(sent == 6 && lastDelivered.slots[0].down() && lastDelivered.buttons == 1);
    pad.publishFiltered(clickTouch.released(), cover, 1550, send);
    assert(sent == 7 && !lastDelivered.occupied());

    // Side 8% edge zone (left/right, y >= 25%): stationary hold >= 200 ms classifies as palm.
    Contacts leftEdge{};
    leftEdge.slots[0] = {100, 1000, 2};
    pad.publishFiltered(leftEdge, cover, 2000, send);
    assert(sent == 7);
    pad.publishFiltered(leftEdge, cover, 2200, send);
    assert(sent == 7);
    // Simultaneous central finger works while edge palm stays suppressed.
    leftEdge.slots[1] = {1380, 800, 2};
    pad.publishFiltered(leftEdge, cover, 2250, send);
    assert(sent == 8 && !lastDelivered.slots[0].down() && lastDelivered.slots[1].down());
    pad.publishFiltered(leftEdge.released(), cover, 2300, send);
    assert(sent == 9 && !lastDelivered.occupied());

    // Intentional inward swipe from right edge (>= 4 mm or leaving edge) promotes to active.
    Contacts rightSwipe{};
    rightSwipe.slots[0] = {2700, 1000, 2};
    pad.publishFiltered(rightSwipe, cover, 3000, send);
    assert(sent == 9);
    rightSwipe.slots[0] = {2500, 1000, 2};
    pad.publishFiltered(rightSwipe, cover, 3040, send);
    assert(sent == 10 && lastDelivered.slots[0].down());
    pad.publishFiltered(rightSwipe.released(), cover, 3080, send);
    assert(sent == 11 && !lastDelivered.occupied());

    // Top 25% of pad is exempt from side palm edge zones.
    Contacts topCorner{};
    topCorner.slots[0] = {100, 100, 2};
    pad.publishFiltered(topCorner, cover, 3500, send);
    assert(sent == 12 && lastDelivered.slots[0].down());
    pad.release(send);
    assert(sent == 13 && !lastDelivered.occupied());
}

int main() {
    static_assert(Surface::hundredthsOfMillimetre(1,3) == 33);
    static_assert(Surface::hundredthsOfMillimetre(2,3) == 67);
    lifecycle();
    input();
    features();
    surfaceCorners();
    descriptor();
    palmSuppression();
    puts("MT2 five-slot input, USB descriptor, feature handshake, bounds and palm suppression PASS");
}
