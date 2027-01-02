// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PenFrame.h"
#include <cassert>
#include <cstdio>
using namespace erhaitouch::stylus;
int main(){
    uint8_t frame[120]={};auto *p=frame+65;p[0]=1;p[1]=0x42;p[2]=0x40;p[3]=0x2e;p[4]=0xe0;
    p[5]=0x40;p[7]=uint8_t(-30);p[8]=45;p[11]=3;
    for(unsigned i=0;i<13;++i)p[13]-=p[i];
    PenSample sample;
    assert(checksum(frame,65) && decodePen(frame,120,sample)==PenDecode::Sample);
    assert(sample.point.x==16960 && sample.point.y==12000 && sample.axes.pressure==16384);
    assert(sample.axes.flags==(kTip|kBarrel|kEraser) && sample.axes.tiltX==-30 && sample.axes.tiltY==45);
    for(unsigned angle=0;angle<360;angle+=90){
        PenSample corner{{0,0},{kTip,10,20,-30}};
        auto mapped=mapPen(corner,angle);
        int tx[]={-30,20,30,-20},ty[]={-20,-30,20,30};
        assert(mapped.point.x==0 && mapped.point.y==23999);
        assert(mapped.axes.tiltX==tx[angle/90] && mapped.axes.tiltY==ty[angle/90]);
    }
    auto opposite=mapPen({{23999,33919},{0,0,-80,75}},0);
    assert(opposite.point.x==33919 && opposite.point.y==0);
    assert(opposite.axes.tiltX==60 && opposite.axes.tiltY==60);
    // decodePen validates only the 14-byte pen block; ErhaiTouchHID::report gates the full
    // frame on checksum(frame, 65) first (linux-sm8750 nt36536.c:892-898).
    frame[0]=1;assert(!checksum(frame,65) && decodePen(frame,120,sample)==PenDecode::Sample);
    p[13]^=1;assert(decodePen(frame,120,sample)==PenDecode::Ignore);p[13]^=1;
    // 0xf0 Pen-ID, 0x00 finger-only and unknown IDs with valid 14-byte checksums must be ignored, not taken as a release.
    auto setPenId = [&](uint8_t id) {
        p[0] = id;
        p[13] = 0;
        for (unsigned i = 0; i < 13; ++i) p[13] -= p[i];
        assert(checksum(p, 14));
    };
    setPenId(0xf0);assert(decodePen(frame,120,sample)==PenDecode::Ignore);
    setPenId(0x00);assert(decodePen(frame,120,sample)==PenDecode::Ignore);
    setPenId(0x02);assert(decodePen(frame,120,sample)==PenDecode::Ignore);
    p[0]=0xff;assert(decodePen(frame,120,sample)==PenDecode::Release);
    assert(decodePen(frame,119,sample)==PenDecode::Ignore);

    auto makePenFrame=[&](uint16_t x,uint16_t y,uint16_t press,uint16_t dist){
        for(unsigned i=0;i<14;++i)p[i]=0;
        p[0]=1;p[1]=uint8_t(x>>8);p[2]=uint8_t(x);p[3]=uint8_t(y>>8);p[4]=uint8_t(y);
        p[5]=uint8_t(press>>8);p[6]=uint8_t(press);p[9]=uint8_t(dist>>8);p[10]=uint8_t(dist);
        for(unsigned i=0;i<13;++i)p[13]-=p[i];
    };
    // Hover frame (pressure == 0, distance > 0) lifts tip immediately while staying in range.
    makePenFrame(1000,2000,120,5);
    assert(decodePen(frame,120,sample)==PenDecode::Sample && sample.axes.pressure==120 && (sample.axes.flags&kTip));
    makePenFrame(1010,2010,0,5);
    assert(decodePen(frame,120,sample)==PenDecode::Sample && sample.axes.pressure==0 &&
           !sample.axes.flags && sample.point.x==1010 && sample.point.y==2010);
    // Zero distance + zero pressure releases immediately.
    makePenFrame(1025,2025,0,0);
    assert(decodePen(frame,120,sample)==PenDecode::Release);

    const uint16_t expectedCmds[]={0x117f,0x107f,0x127f,0x137f,0x157f,0x187f,0x197f};
    for(uint8_t mode=0;mode<=kPenTypeMax;++mode){unsigned writes=0,reads=0;
        assert(scanModeCommand(mode,[&](uint16_t c){assert(c==expectedCmds[mode]);++writes;},
                               [&](){return ++reads==2?0:0x7f;},[](unsigned ms){assert(ms==20);}));
        assert(writes==1 && reads==2);
    }
    assert(!scanModeCommand(kPenTypeMax+1,[](uint16_t){assert(false);},[](){return uint8_t(0);},[](unsigned){}));
    {
        // Rewrite when firmware has not latched 0x7f yet (read returns non-0, non-0x7f).
        unsigned writes=0,reads=0;
        const uint8_t seq[]={0x01,0x7f,0x00};
        assert(scanModeCommand(3,[&](uint16_t c){assert(c==0x137f);++writes;},
                               [&](){return seq[reads++];},[](unsigned ms){assert(ms==20);}));
        assert(writes==2 && reads==3);
    }
    {
        // One lost frame changes nothing; frames that stop end the pen once, and the wait before that is bounded.
        PenRange range;
        assert(!range.expire(5000) && range.waitMs(5000,60000)==60000);
        assert(!range.palmBlocked(50, 180)); // never seen yet -> must not block
        range.frame(1000);range.frame(1008);range.frame(1024);
        assert(range.palmBlocked(1024, 0));
        assert(range.longestGapMs==16 && !range.expire(1123) && range.waitMs(1100,60000)==24 && range.waitMs(1100,2)==2);
        assert(range.expire(1124) && !range.near && !range.expire(9000) && range.lost==1);
        // Post-lift palm cooldown holds for holdMs after lastMs (1024), then clears.
        assert(range.palmBlocked(1203, 180) && !range.palmBlocked(1204, 180));
        assert(!range.palmBlocked(1100, 0));
        range.clearPalmHold();
        assert(!range.palmBlocked(1100, 180));
        range.frame(9000);
        assert(range.near && range.longestGapMs==16);
    }
    unsigned polls=0;assert(!scanModeCommand(1,[](uint16_t){},[&](){++polls;return 0x7f;},[](unsigned){}));assert(polls==5);

    // Direct haptic feedback gate commands (50 7F 16 / 50 7F 17, no ACK poll).
    {
        unsigned writes = 0;
        uint16_t got = 0;
        hapticControlCommand(true, [&](uint16_t c){ got = c; ++writes; });
        assert(writes == 1 && got == 0x167f);
        hapticControlCommand(false, [&](uint16_t c){ got = c; ++writes; });
        assert(writes == 2 && got == 0x177f);
    }

    // nvt_cmd_store mirror (game mode 0x7E / 0x7D).
    {
        unsigned writes = 0, reads = 0;
        const uint8_t seq[] = {0x01, 0x7e, 0x00};
        assert(hostCommand(kCmdGameModeOn,
                           [&](uint8_t c){ assert(c == 0x7e); ++writes; },
                           [&](){ return seq[reads++]; },
                           [](unsigned ms){ assert(ms == 20); }));
        assert(writes == 2 && reads == 3);
        writes = 0; reads = 0;
        assert(hostCommand(kCmdGameModeOff,
                           [&](uint8_t c){ assert(c == 0x7d); ++writes; },
                           [&](){ return ++reads == 1 ? uint8_t(0) : uint8_t(0x7d); },
                           [](unsigned ms){ assert(ms == 20); }));
        assert(writes == 1 && reads == 1);
        assert(!hostCommand(0, [](uint8_t){ assert(false); }, [](){ return uint8_t(0); }, [](unsigned){}));
        polls = 0;
        assert(!hostCommand(kCmdGameModeOn, [](uint8_t){}, [&](){ ++polls; return uint8_t(0x7e); }, [](unsigned){}));
        assert(polls == 5);
    }

    // nvt_extend_cmd2_store mirror (sensitivity 0x0C, smooth 0x0D, pen jitter 0x25).
    {
        const struct { uint8_t sub, val; uint32_t word; } cases[] = {
            {kExt2SensLevel, 3, 0x00030c7fu},
            {kExt2SmoothLevel, 5, 0x00050d7fu},
            {kExt2PenJitter, 2, 0x0002257fu},
        };
        for (const auto &tc : cases) {
            unsigned writes = 0, reads = 0;
            const uint8_t seq[] = {0x02, 0x7f, 0x00};
            assert(extendCmd2Command(tc.sub, tc.val,
                                     [&](uint32_t w){ assert(w == tc.word); ++writes; },
                                     [&](){ return seq[reads++]; },
                                     [](unsigned ms){ assert(ms == 20); }));
            assert(writes == 2 && reads == 3);
        }
        polls = 0;
        assert(!extendCmd2Command(kExt2SensLevel, 3, [](uint32_t){}, [&](){ ++polls; return uint8_t(0x7f); }, [](unsigned){}));
        assert(polls == 5);
    }
    puts("stylus frame, rotation, scan, haptic and tuning command PASS");
}
