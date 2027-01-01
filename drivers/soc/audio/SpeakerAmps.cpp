// SPDX-License-Identifier: GPL-2.0-only
// Register and power sequences adapted from sound/soc/codecs/aw88261.c,
// linux-sm8750 658c139dd9f3f51acd019545febb65f7a7956be2.
// Copyright (c) 2023 awinic Technology CO., LTD
// Original authors: Jimmy Zhang and Weidong Wang.
// The board's Awinic speaker amplifiers: their buses, reset lines and power sequence. What the chips do differently is in AmpChip.h.
#include "Hardware.h"
#include "ErhaiAudioBoard.h"
#include "AmpChip.h"
#include "Sm8750BitI2c.h"
namespace erhai {
namespace {
constexpr unsigned kBuses=sizeof(erhai_i2c_pins)/sizeof(*erhai_i2c_pins)/2;
constexpr unsigned kNoPin=~0u;
struct Pin { Mmio reg; uint32_t ctl, io; };
struct Bus { Pin sda,scl; sm8750i2c::BitI2c io; };
Bus buses[kBuses];
Pin link[4];
Pin resets[kAmps];
const AmpChip *const chips[]={&aw88261,&aw88461};
const AmpChip *chip;   // the board has one kind; its id says which
bool busMuxed;
unsigned identified;
int32_t offsets[ERHAI_AUDIO_LINK_SLOTS];   // by channel
bool foreign(uint32_t ctl) {
    return (ctl & (1u << 11)) && !(ctl & (1u << 12));
}
uint32_t i2cCtl(uint32_t found, bool low) {
    return (found & ~0x23fu) | 3u | (low ? 0x200u : 0u);
}
void delayUs(void *, unsigned us) {
    uint64_t interval = 0;
    nanoseconds_to_absolutetime(uint64_t(us) * 1000, &interval);
    const uint64_t start = mach_absolute_time();
    while (mach_absolute_time() - start < interval) asm volatile("yield");
}
bool mapPin(Pin &pin, unsigned number) {
    if (pin.reg.map) return true;
    if (!pin.reg.open(ERHAI_AUDIO_TLMM+number*0x1000,4096)) return false;
    pin.ctl=pin.reg.read(0); pin.io=pin.reg.read(4);
    if (foreign(pin.ctl)) {
        IOLog("ErhaiAudio: gpio%u is routed to island TLMM (ctl %#x), refusing\n", number, pin.ctl);
        pin.reg.close();
        return false;
    }
    return true;
}
void restore(Pin &pin) {
    if (!pin.reg.map) return;
    pin.reg.write(4,pin.io&2); pin.reg.write(0,pin.ctl); pin.reg.close();
}
void line(Pin &pin,bool high) {
    pin.reg.write(0, i2cCtl(pin.ctl, !high));
}
// Shared i2c_master_hub_0 (0x9c0000) also carries charger_pd's sc8547a and backlight buses;
// mux GPIO 72/73 and 80/81 only during an I2C burst and restore i2chub0_se4/se9 immediately after.
void ensureMuxed() {
    if (busMuxed) return;
    for (auto &b : buses) {
        b.sda.reg.write(4, 0);
        b.scl.reg.write(4, 0);
        line(b.sda, true);
        line(b.scl, true);
    }
    busMuxed = true;
    delayUs(nullptr, 12);
}
void finishBurst() {
    if (!busMuxed) return;
    for (auto &b : buses) {
        b.sda.reg.write(4, b.sda.io & 2u);
        b.sda.reg.write(0, b.sda.ctl);
        b.scl.reg.write(4, b.scl.io & 2u);
        b.scl.reg.write(0, b.scl.ctl);
    }
    busMuxed = false;
}
// The reset line, active low. A pin the audio island could own is taken for this processor first (bit 12).
bool resetPin(unsigned n,bool release) {
    Pin &pin=resets[n];
    if(!pin.reg.map && !pin.reg.open(ERHAI_AUDIO_TLMM+erhai_amps[n].reset*0x1000,4096)) return false;
    const uint32_t found=pin.reg.read(0), owned=found&(1u<<11) ? found|(1u<<12) : found;
    pin.reg.write(4,release?2u:0u);
    pin.reg.write(0,(owned&~0x3ffu)|0x200u);
    return pin.reg.read(0)==((owned&~0x3ffu)|0x200u);
}
bool resetAll() {
    if(erhai_amps[0].reset==kNoPin) return true;
    bool ok=true;
    for(unsigned n=0;n<kAmps;++n) ok=resetPin(n,false)&&ok;
    IOSleep(1);
    for(unsigned n=0;n<kAmps;++n) ok=ok&&resetPin(n,true);
    IOSleep(2);
    return ok;
}
// Checked only while starting, as Linux does.
bool ready(unsigned n,unsigned mask) {
    unsigned value=0;
    for(unsigned i=0; i<chip->reads; ++i) {
        if(!ampRead(n,kAmpStatus,value)) return false;
        if(ampReady(value,mask)) return true;
        IOSleep(2);
    }
    IOLog("ErhaiAudio: amp %u status %#x, wanted %#x\n",erhai_amps[n].channel,value,mask);
    return false;
}
bool feedback(unsigned n,bool on) {
    return !chip->feedback || ampUpdate(n,chip->feedbackRegister,~chip->feedback,on?chip->feedback:0);
}
bool identify(unsigned n) {
    unsigned id=0;
    const bool answered=ampRead(n,kAmpId,id);
    for(auto *known:chips) if(answered && known->id==id && (!chip || chip==known)) { chip=known; return true; }
    IOLog("ErhaiAudio: amp probe bus %u address %#x id %#x\n",erhai_amps[n].bus,erhai_amps[n].address,id);
    return false;
}
}
bool ampRead(unsigned n, unsigned reg, unsigned &value) {
    ensureMuxed();
    uint8_t cmd=reg, bytes[2]={};
    if(buses[erhai_amps[n].bus].io.writeRead(erhai_amps[n].address,&cmd,1,bytes,2)!=sm8750i2c::I2c::ok) return false;
    value=(unsigned(bytes[0])<<8)|bytes[1]; return true;
}
bool ampWrite(unsigned n,unsigned reg,unsigned value) {
    ensureMuxed();
    uint8_t bytes[3]={uint8_t(reg),uint8_t(value>>8),uint8_t(value)};
    return buses[erhai_amps[n].bus].io.write(erhai_amps[n].address,bytes,3)==sm8750i2c::I2c::ok;
}
bool ampUpdate(unsigned n,unsigned reg,unsigned keep,unsigned value) {
    unsigned cur=0;
    return ampRead(n,reg,cur) && ampWrite(n,reg,(cur&keep)|value);
}
bool linkPins(bool enable) {
    if(!enable) { for(auto &pin:link) restore(pin); return true; }
    for(unsigned i=0; i<4; ++i) {
        Pin &pin=link[i];
        if(!mapPin(pin,erhai_link_pins[i])) { linkPins(false); return false; }
        unsigned cfg=(pin.ctl&~0x3ffu)|(2u<<6)|(1u<<2)|(i==3?1u:0u);
        pin.reg.write(0,cfg);
        if(pin.reg.read(0)!=cfg) { linkPins(false); return false; }
    }
    return true;
}
bool ampsProbe() {
    identified=0; chip=nullptr;
    bool programmed=false;
    for(unsigned i=0;i<kBuses;++i) {
        auto &b=buses[i];
        if(!mapPin(b.sda,erhai_i2c_pins[2*i])||!mapPin(b.scl,erhai_i2c_pins[2*i+1])) goto failed;
        b.io.configure({&b,[](void *p,bool h){line(static_cast<Bus*>(p)->sda,h);},
            [](void *p,bool h){line(static_cast<Bus*>(p)->scl,h);},
            [](void *p){return bool(static_cast<Bus*>(p)->sda.reg.read(4)&1);},
            [](void *p){return bool(static_cast<Bus*>(p)->scl.reg.read(4)&1);},
            delayUs},3,2000);
    }
    if(!resetAll()) { IOLog("ErhaiAudio: amplifier reset pins refused\n"); goto failed; }
    for(unsigned n=0;n<kAmps;++n) {
        if(!identify(n)) goto failed;
        ++identified;
    }
    programmed=true;
    for(unsigned n=0;n<kAmps;++n) {
        if(!ampWrite(n,kAmpId,0x55aa)) goto failed;   // soft reset
        IOSleep(2);
        unsigned offset=0;
        if(!chip->preset(n) || (chip->voltageOffset && !ampRead(n,chip->voltageOffset,offset))) goto failed;
        offsets[erhai_amps[n].channel]=2*int8_t(offset);
    }
    finishBurst();
    IOLog("ErhaiAudio: %u amplifiers %#x identified, Music profile loaded, I2C hub pins restored\n",kAmps,chip->id);
    return true;
failed:
    if(programmed) ampsOff(nullptr);
    finishBurst();
    for(auto &b:buses) { restore(b.sda); restore(b.scl); }
    if(erhai_amps[0].reset!=kNoPin) for(unsigned n=0;n<kAmps;++n) resetPin(n,false);
    identified=0;
    return false;
}
int32_t ampVoltageOffset(unsigned channel) { return channel<ERHAI_AUDIO_LINK_SLOTS?offsets[channel]:0; }
int ampsOff(void *) {
    bool ok=true;
    for(unsigned n=0;n<identified;++n) {
        bool muted=ampUpdate(n,kAmpControl,~chip->mute,chip->mute);
        bool quiet=feedback(n,false);
        IOSleep(1);
        bool off=ampUpdate(n,kAmpControl,~(kAmpPowerDown|kAmpStageDown),kAmpPowerDown|kAmpStageDown);
        ok=ok && muted && quiet && off;
    }
    finishBurst();
    return ok?0:-1;
}
int ampsOn(void *) {
    if(identified!=kAmps) return -1;
    for(unsigned n=0;n<identified;++n) {
        if(!ampUpdate(n,kAmpControl,~kAmpPowerDown,0)) goto failure;
        IOSleep(2);
        if((chip->configure&&!chip->configure(n))||!ready(n,chip->ready)||!ampUpdate(n,kAmpControl,~kAmpStageDown,0)) goto failure;
        IOSleep(1);
        if(!ready(n,chip->boosted)||(chip->started&&!chip->started(n))||!feedback(n,true)) goto failure;
    }
    for(unsigned n=0;n<identified;++n) if(!ampUpdate(n,kAmpControl,~chip->mute,0)) goto failure;
    finishBurst();
    return 0;
failure:
    ampsOff(nullptr); return -1;
}
}
