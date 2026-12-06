// SPDX-License-Identifier: GPL-2.0-only
// Touchpad switch layout: vendor pogo_keyboard_core.c (OnePlusOSS
// android_kernel_modules_and_devicetree_oneplus_sm8750 cc463675855a),
// pogo_keyboard_mod_data_process and pogo_keyboard_set_touch_status.
#include "../PogoProtocol.h"
#include "../CoverAttach.h"
#include "../CoverPower.h"
#include "../HallSwitch.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <vector>

static std::vector<uint8_t> wire(uint8_t src,uint8_t dst,uint8_t cmd,std::initializer_list<uint8_t> payload) {
    std::vector<uint8_t> f={0xf1,src,dst,cmd,uint8_t(payload.size())};
    f.insert(f.end(),payload);
    auto crc=erhaiwire::crc16(f.data(),f.size());
    f.insert(f.end(),{uint8_t(crc>>8),uint8_t(crc),0xfe,0xaa,0xaa,0xaa,0xaa});
    f.insert(f.begin(),8,0x55);
    return f;
}
static std::vector<uint8_t> cover(uint8_t cmd,std::initializer_list<uint8_t> payload) {
    return wire(erhaiwire::cover,erhaiwire::host,cmd,payload);
}
int main() {
    for (bool fault : {false, true}) {
        erhaiwire::CoverPower pm;
        int holds = 0;
        auto hold = [&] { ++holds; return true; };
        auto release = [&] { --holds; };
        assert(pm.enter(hold));
        pm.sleeping = true;
        if (fault) pm.parked(false, release); // otherwise the worker has not answered
        assert(pm.owned && holds == 1 && !pm.enter(hold));
        pm.sleeping = false;
        assert(pm.enter(hold) == !fault && holds == 1); // no new owner on resume
        pm.parked(true, release);
        assert(pm.owned == fault && holds == int(fault));
    }
    erhaiwire::HallSwitch hall{5};
    assert(!hall.update(1, 0));        // Boot closed with an initial transient open.
    assert(!hall.update(0, 1));
    assert(!hall.update(0, 5));
    assert(hall.update(0, 6) && hall.published == 0);
    assert(!hall.update(1, 10));
    assert(!hall.update(0, 11));       // One open sample cannot wake the display.
    assert(!hall.update(1, 12));
    assert(!hall.update(-1, 13));      // Losing the reading breaks the observation.
    assert(!hall.update(1, 20));
    assert(!hall.update(1, 24));
    assert(hall.update(1, 25) && hall.published == 1);
    assert(!hall.update(1, 26));
    assert(!hall.update(0, 30));
    hall.discardPending();             // Time parked in sleep cannot qualify an edge.
    assert(!hall.update(0, 100));
    assert(hall.update(0, 105) && hall.published == 0);

    erhaiwire::Parser parser{};
    unsigned frames=0;
    auto feed=[&](const std::vector<uint8_t> &f){for(auto b:f)if(parser.push(b))++frames;};
    // Heartbeat with the 13-byte payload seen on the line (33-byte DMA completions):
    // 05 02 status brand mac[6] state, then two bytes the vendor does not read.
    auto heartbeat=cover(0x2f,{5,2,0,2, 1,2,3,4,5,6, 1, 0x40,0});
    assert(heartbeat.size()==33);
    feed(heartbeat);
    assert(frames==1 && parser.junk==0);
    assert(erhaiwire::touchpadDisabled(parser.frame+5,parser.frame[4])==1);
    // Power-on sync: 01 02 brand mac[6] state.
    feed(cover(0x2f,{1,2,2, 1,2,3,4,5,6, 0, 0x40,0}));
    assert(frames==2 && erhaiwire::touchpadDisabled(parser.frame+5,parser.frame[4])==0);
    // Too short to carry the state, and other sync sub-commands.
    uint8_t shortBeat[]={5,2,0,2,1,2,3,4,5,6};
    assert(erhaiwire::touchpadDisabled(shortBeat,sizeof(shortBeat))==-1);
    uint8_t nfc[]={7,0xe0,0,0,0,0,0,0,0,0,0};
    assert(erhaiwire::touchpadDisabled(nfc,sizeof(nfc))==-1);
    // General report 3b 03 0c 01 state, and the unrelated battery report 0x0e.
    uint8_t status[]={0x0c,1,1}, battery[]={0x0e,2,80,0};
    assert(erhaiwire::touchpadStatus(status,3)==1 && erhaiwire::touchpadStatus(battery,4)==-1);
    // The host command is the vendor's 3a 03 11 01 00 in the standard frame.
    uint8_t tx[32];uint16_t crc;
    const unsigned size=erhaiwire::emit(tx,0x3a,erhaiwire::touchpadOn,sizeof(erhaiwire::touchpadOn),crc);
    const uint8_t header[]={0xf1,erhaiwire::host,erhaiwire::cover,0x3a,3,0x11,1,0};
    assert(size==23);
    for(unsigned i=0;i<8;++i)assert(tx[i]==0x55 && tx[8+i]==header[i]);
    for(unsigned i=0;i<size;++i)if(parser.push(tx[i]))++frames;
    assert(frames==3 && parser.frame[1]==erhaiwire::host && parser.frame[3]==0x3a);
    // A touchpad frame whose start code was hit is not a frame: every
    // non-fill byte is counted and the last 16 are kept.
    auto touch=cover(3,{0x02,0xf4,1,0xf4,1,1,0});
    auto damaged=touch;damaged[8]=0x71;
    feed(damaged);
    assert(frames==3 && parser.touchHeaders==0);
    unsigned expected=0;for(unsigned i=8;i<damaged.size();++i)expected+=damaged[i]!=0x55 && damaged[i]!=0xaa;
    assert(parser.junk==expected && parser.junkTail[(parser.junk-1)%16]==0xfe);
    feed(touch);
    assert(frames==4 && parser.touchHeaders==1 && parser.junk==expected);

    // Cover attach state machine + development-only simulation override (-1 hardware, 0 detached, 1 attached).
    erhaiwire::AttachState attach{};
    assert(attach.setHardware(false) && !attach.published);
    assert(!attach.setHardware(false)); // duplicate state deduplicated
    assert(attach.setHardware(true) && attach.published);
    assert(!attach.setHardware(true));
    // Invalid override values are rejected.
    assert(!attach.setOverride(-2) && !attach.setOverride(2));
    // Simulate detach while hardware stays attached.
    assert(attach.setOverride(0) && attach.consumeChange() && !attach.published);
    assert(!attach.consumeChange());
    // Hardware changes while overridden do not leak until override clears.
    assert(!attach.setHardware(false));
    assert(!attach.setHardware(true));
    // Restoring hardware mode (-1) re-exposes live hardware state (attached).
    assert(attach.setOverride(-1) && attach.consumeChange() && attach.published);
    // Simulate attach while hardware is detached.
    assert(attach.setHardware(false) && !attach.published);
    assert(attach.setOverride(1) && attach.consumeChange() && attach.published);
    assert(attach.setOverride(-1) && attach.consumeChange() && !attach.published);

    puts("cover state PASS");
}
