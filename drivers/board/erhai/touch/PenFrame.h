// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// Pen axes adapted for NT36536.
#ifndef ERHAI_TOUCH_PEN_FRAME_H
#define ERHAI_TOUCH_PEN_FRAME_H

#include <stdint.h>
#include <stddef.h>

namespace erhaitouch::stylus {
constexpr int32_t kPanelW=33920,kPanelH=24000;
template<class T> constexpr T clamp(T x,T lo,T hi){return x<lo?lo:x>hi?hi:x;}

constexpr uint8_t kTip = 1u << 0, kBarrel = 1u << 1, kEraser = 1u << 2;
constexpr int32_t kXMax = kPanelW - 1, kYMax = kPanelH - 1;
constexpr int32_t kPressureMax = 16384, kTiltMax = 60;

struct PenAxes {
  uint8_t flags = 0;
  int32_t pressure = 0, tiltX = 0, tiltY = 0;
};

struct PanelPoint { int32_t x = 0, y = 0; };

struct PenSample {
  PanelPoint point;
  PenAxes axes;
};

// NT36536 landscape sensor axes to the displayed panel; fingers use (y, width-1-x). WindowServer turns the position of a pen with
// the display (SkyLight, WSHIDUpdateCursorLocationToDeviceScaledPoint) and passes the tilt on as it is, so the position stays in the
// panel's axes and only the tilt turns here, clockwise.
inline PenSample mapPen(PenSample sample, uint32_t degrees)
{
  PenAxes &a = sample.axes;
  sample.point = {clamp(sample.point.y, int32_t{0}, kXMax), kYMax - clamp(sample.point.x, int32_t{0}, kYMax)};
  const int32_t tx = clamp(a.tiltY, -kTiltMax, kTiltMax);
  const int32_t ty = clamp(-a.tiltX, -kTiltMax, kTiltMax);
  switch (degrees) {
  case 90:  a.tiltX = -ty; a.tiltY = tx; break;
  case 180: a.tiltX = -tx; a.tiltY = -ty; break;
  case 270: a.tiltX = ty; a.tiltY = -tx; break;
  default:  a.tiltX = tx; a.tiltY = ty; break;
  }
  return sample;
}

// SPI read() strips the address slot: Linux point_data[66] is payload[65].
// The 14-byte pen block contains 13 data bytes and its additive checksum.
inline bool checksum(const uint8_t *p,unsigned n){uint8_t sum=0;while(n--)sum+=*p++;return sum==0;}
enum class PenDecode : uint8_t { Ignore, Sample, Release };
inline PenDecode decodePen(const uint8_t *payload, size_t length, PenSample &sample) {
    if (length != 120) return PenDecode::Ignore;
    const uint8_t *p = payload + 65;
    if (p[0] == 0xff) return PenDecode::Release;
    // Per yzddmr6/linux-sm8750@e87020348141 drivers/input/touchscreen/nt36536/nt36536.c:1008-1046,
    // only format ID 0x01 carries pen coordinates while 0xf0 (Pen ID), 0x00 and unknown IDs leave
    // the active stroke unchanged. Also ignore frames that fail the existing 14-byte pen checksum.
    if (p[0] != 1 || !checksum(p, 14)) return PenDecode::Ignore;
    auto be = [](const uint8_t *v) { return int32_t(v[0]) * 256 + v[1]; };
    const int pressure = clamp(be(p + 5), 0, kPressureMax);
    const int distance = be(p + 9);
    if (!pressure && !distance) return PenDecode::Release;
    sample.point = {be(p + 1), be(p + 3)};
    sample.axes = {uint8_t((pressure ? kTip : 0) | ((p[11] & 1) ? kBarrel : 0) | ((p[11] & 2) ? kEraser : 0)),
                   pressure, int8_t(p[7]), int8_t(p[8])};
    return PenDecode::Sample;
}

// Without a frame for this long the pen is gone: the frame of its leaving was lost. Linux gives a tablet that never reports the
// leaving the same time (drivers/hid/hid-uclogic-core.c, inrange_timer).
constexpr uint32_t kPenGoneMs = 100;

struct PenRange {
    bool near = false;
    bool hasSeen = false;
    uint64_t lastMs = 0;
    uint32_t longestGapMs = 0, lost = 0;

    void frame(uint64_t nowMs) {
        if (near && nowMs - lastMs > longestGapMs) longestGapMs = uint32_t(nowMs - lastMs);
        near = true;
        hasSeen = true;
        lastMs = nowMs;
    }
    // True once, when the frames stopped.
    bool expire(uint64_t nowMs) {
        if (!near || nowMs - lastMs < kPenGoneMs) return false;
        near = false;
        ++lost;
        return true;
    }
    // True while the pen is in range or within post-lift palm cooldown.
    bool palmBlocked(uint64_t nowMs, uint32_t holdMs) const {
        if (near) return true;
        if (!hasSeen || !holdMs || nowMs < lastMs) return false;
        return (nowMs - lastMs) < holdMs;
    }
    void clearPalmHold() {
        near = false;
        hasSeen = false;
    }
    // The wait for the next frame, at most `idleMs`.
    uint32_t waitMs(uint64_t nowMs, uint32_t idleMs) const {
        if (!near) return idleMs;
        const uint64_t past = nowMs - lastMs, left = past < kPenGoneMs ? kPenGoneMs - past : 1;
        return left < idleMs ? uint32_t(left) : idleMs;
    }
};

constexpr uint8_t kPenTypeOff = 0;
constexpr uint8_t kPenTypeMax = 6;

// Extended 0x7f pen-scan sub-commands from stock ColorOS 17 OPD2413_11.F.33
// oplus_bsp_tp_nt36536_noflash.ko nvt_enable_pen_mode (0x7874..0x793c):
// 0=0x11 (off), 1=0x10 (default/4857), 2=0x12 (4D45), 3=0x13 (4D45.03 / OnePlus Pencil Pro),
// 4=0x15 (5357.01), 5=0x18 (4D45.04), 6=0x19 (4D45.05).
constexpr uint8_t penScanSubcmd(uint8_t penType) {
    switch (penType) {
    case 0: return 0x11;
    case 1: return 0x10;
    case 2: return 0x12;
    case 3: return 0x13;
    case 4: return 0x15;
    case 5: return 0x18;
    case 6: return 0x19;
    default: return 0;
    }
}

// Mirrors nvt_ext_cmd (yzddmr6/linux-sm8750@e87020348141 nt36536.c:1257-1290): 5 x 20 ms polls.
template<class Write,class Read,class Sleep>
bool scanModeCommand(uint8_t penType,Write write,Read read,Sleep sleep){
    const uint8_t sub=penScanSubcmd(penType);
    if(!sub)return false;
    uint8_t state=0;
    for(unsigned i=0;i<5;++i){
        if(state!=0x7f)write(uint16_t(0x7f)|(uint16_t(sub)<<8));
        sleep(20);state=read();if(!state)return true;
    }
    return false;
}

// Stock ColorOS OPD2413 oplus_bsp_tp_nt36536_noflash.ko nvt_mode_switch (mode=13):
// direct 3-byte SPI write [0x50, 0x7F, sub] with NO ACK poll.
// Node 38 = "3" (startFeedBackVibration) -> 0x16, "2" (stopFeedBackVibration) -> 0x17.
constexpr uint8_t kPenHapticOn = 0x16;
constexpr uint8_t kPenHapticOff = 0x17;

template<class Write>
void hapticControlCommand(bool enable, Write write) {
    const uint8_t sub = enable ? kPenHapticOn : kPenHapticOff;
    write(uint16_t(0x7f) | (uint16_t(sub) << 8));
}

// Stock host command constants from oplus_bsp_tp_nt36536_noflash.ko:
// - nvt_enable_game_mode (nvt_mode_switch mode=7): 0x7E on / 0x7D off (nvt_cmd_store).
// - nvt_sensitive_lv_set:  0x7F 0x0C <lv> (drawing = 3, default = 254).
// - nvt_smooth_lv_set:     0x7F 0x0D <lv>.
// - nvt_set_pen_jitter_para: 0x7F 0x25 <lv>.
constexpr uint8_t kCmdGameModeOff = 0x7d;
constexpr uint8_t kCmdGameModeOn = 0x7e;
constexpr uint8_t kExt2SensLevel = 0x0c;
constexpr uint8_t kExt2SmoothLevel = 0x0d;
constexpr uint8_t kExt2PenJitter = 0x25;

// Mirrors nvt_cmd_store (.text+0x2b90): 5 x 20 ms polls, rewriting cmd if state != cmd.
template<class Write, class Read, class Sleep>
bool hostCommand(uint8_t cmd, Write write, Read read, Sleep sleep) {
    if (!cmd) return false;
    uint8_t state = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (state != cmd) write(cmd);
        sleep(20);
        state = read();
        if (!state) return true;
    }
    return false;
}

// Mirrors nvt_extend_cmd2_store (.text+0x73e8): writes [0x50, 0x7F, sub, value], 5 x 20 ms polls.
template<class Write, class Read, class Sleep>
bool extendCmd2Command(uint8_t sub, uint8_t value, Write write, Read read, Sleep sleep) {
    const uint32_t word = uint32_t(0x7f) | (uint32_t(sub) << 8) | (uint32_t(value) << 16);
    uint8_t state = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (state != 0x7f) write(word);
        sleep(20);
        state = read();
        if (!state) return true;
    }
    return false;
}
} // namespace erhaitouch::stylus
#endif
