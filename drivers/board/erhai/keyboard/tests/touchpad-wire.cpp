// SPDX-License-Identifier: GPL-2.0-only
// Protocol layout: Linux oneplus-pogo-keyboard.c, erhai-v0.12.2,
// pogo_kb_report_touchpad and pogo_kb_rx_frame.
#include "../PogoContacts.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <vector>

static std::vector<uint8_t> wire(std::initializer_list<uint8_t> payload) {
    std::vector<uint8_t> f={0xf1,0xa1,0xa2,3,uint8_t(payload.size())};
    f.insert(f.end(),payload);
    auto crc=erhaiwire::crc16(f.data(),f.size());
    f.insert(f.end(),{uint8_t(crc>>8),uint8_t(crc),0xfe,0xaa,0xaa,0xaa,0xaa});
    f.insert(f.begin(),8,0x55);
    return f;
}
int main() {
    erhaiwire::Parser parser{};
    erhaiwire::Contacts contacts{};
    auto feed=[&](const std::vector<uint8_t> &f) {
        unsigned received=0;
        unsigned snapshots=0;
        for(auto b:f)if(parser.push(b)) {
            ++received;
            assert(parser.frame[3]==3);
            assert(contacts.update(parser.frame+5,parser.frame[4],[&](const auto &) {++snapshots;}));
        }
        assert(received==1 && snapshots==1);
    };
    // One changed slot, not a full five-slot snapshot; x=500, y=500.
    auto first=wire({0x02,0xf4,1,0xf4,1,1,0});
    auto moved=wire({0x02,0x58,2,0x08,2,1,0}); // x=600, y=520
    feed(first);
    assert(contacts.slots[0].down() && contacts.slots[0].x==500 && contacts.slots[0].y==500);
    feed(moved);
    assert(contacts.slots[0].x==600 && contacts.slots[0].y==520);
    feed(wire({0,2}));assert(contacts.buttons==2 && contacts.slots[0].down());
    feed(wire({0,0}));assert(!contacts.buttons && contacts.slots[0].down());
    // ID 15 is ignored, and the second update to ID 0 wins.
    feed(wire({0xf2,0,0,0,0, 0x02,0x26,2,0xf4,1, 0x03,0x58,2,0x08,2,3,1}));
    assert(contacts.buttons==1 && contacts.slots[0].x==600 && contacts.slots[0].flags==3 && !contacts.slots[0].palm());
    // Bit 1 set with bit 0 cleared is a hardware-classified palm (MT_TOOL_PALM).
    feed(wire({0x02,0x58,2,0x08,2,1,0}));
    assert(contacts.slots[0].down() && contacts.slots[0].palm());
    auto broken=moved;broken[broken.size()-7]^=1;
    for(auto b:broken)assert(!parser.push(b));
    assert(parser.touchCrcErrors==1);
    broken=moved;broken[broken.size()-5]=0;
    for(auto b:broken)assert(!parser.push(b));
    assert(parser.touchBadTail==1);
    unsigned before=parser.touchHeaders;feed(first);
    assert(parser.touchHeaders==before+1);
    // Invalid length/count must be distinguishable from a stationary contact.
    uint8_t shortPayload[]={2,0};
    assert(!contacts.update(shortPayload,2,[](const auto &) {assert(false);}));
    assert(!contacts.buttons && contacts.slots[0].down() && contacts.slots[0].x==500);
    puts("touchpad wire, absolute slots, button and CRC/trailer diagnostics PASS");
}
