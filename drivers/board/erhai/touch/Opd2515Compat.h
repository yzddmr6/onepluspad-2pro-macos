// SPDX-License-Identifier: BSD-2-Clause-Patent
// Split-device HID protocol for virtual keyboard injection (compatible with
// OPD2515 / OPDTouchControl and ErhaiVKeyboard):
//   1. Control device (VID 0x27c6, PID 0x9969, Vendor Page 0xff00, Usage 1):
//      Accepts output Report IDs 6 (config) and 7 (key injection) from any
//      userspace app without TCC Input Monitoring prompts and without triggering
//      Keyboard Setup Assistant.
//   2. Virtual keyboard device (VID 0x0627, PID 0x0001, Generic Desktop /
//      Keyboard, Built-In = true):
//      Exposes standard 6KRO keyboard (Report ID 1) and consumer (Report ID 2)
//      input collections bound to IOHIDEventDriver.
// Pure C++/integer code so host tests exercise the same descriptors and parser.
#ifndef ERHAI_TOUCH_OPD2515_COMPAT_H
#define ERHAI_TOUCH_OPD2515_COMPAT_H

#include <stdint.h>
#include <stddef.h>

namespace erhaiopd {

constexpr uint32_t kVendorId = 0x27c6;
constexpr uint32_t kProductId = 0x9969;

constexpr uint32_t kKbdVendorId = 0x0627;
constexpr uint32_t kKbdProductId = 0x0001;

constexpr uint8_t kReportKeyboard = 1;   // standard 6KRO keyboard input report
constexpr uint8_t kReportConsumer = 2;   // two 16-bit consumer usages input report
constexpr uint8_t kReportConfig = 6;     // 15-byte configuration output report (+ report ID)
constexpr uint8_t kReportInject = 7;     // 11-byte control/injection output report (+ report ID)

// Vendor-only control descriptor (Report IDs 6 and 7 output, with explicit usages
// for strict HID 1.11 / macOS IOHIDDevice element parsing).
inline constexpr uint8_t kControlDescriptor[] = {
    0x06, 0x00, 0xff,       // Usage Page (Vendor Defined 0xFF00)
    0x09, 0x01,             // Usage (0x01)
    0xa1, 0x01,             // Collection (Application)
    0x85, 0x06,             //   Report ID (6)
    0x09, 0x02,             //   Usage (0x02)
    0x15, 0x00,             //   Logical Minimum (0)
    0x26, 0xff, 0x00,       //   Logical Maximum (255)
    0x75, 0x08,             //   Report Size (8)
    0x95, 0x0f,             //   Report Count (15)
    0x91, 0x02,             //   Output (Data, Var, Abs)
    0x85, 0x07,             //   Report ID (7)
    0x09, 0x03,             //   Usage (0x03)
    0x75, 0x08,             //   Report Size (8)
    0x95, 0x0b,             //   Report Count (11)
    0x91, 0x02,             //   Output (Data, Var, Abs)
    0xc0,                   // End Collection
};

// Standard 6KRO keyboard (ID 1) + Consumer Control (ID 2) descriptor.
inline constexpr uint8_t kKeyboardDescriptor[] = {
    0x05, 0x01,             // Usage Page (Generic Desktop)
    0x09, 0x06,             // Usage (Keyboard)
    0xa1, 0x01,             // Collection (Application)
    0x85, 0x01,             //   Report ID (1)
    0x05, 0x07,             //   Usage Page (Keyboard/Keypad)
    0x19, 0xe0,             //   Usage Minimum (Left Control)
    0x29, 0xe7,             //   Usage Maximum (Right GUI)
    0x15, 0x00,             //   Logical Minimum (0)
    0x25, 0x01,             //   Logical Maximum (1)
    0x75, 0x01,             //   Report Size (1)
    0x95, 0x08,             //   Report Count (8)
    0x81, 0x02,             //   Input (Data, Var, Abs): modifiers
    0x75, 0x08,             //   Report Size (8)
    0x95, 0x01,             //   Report Count (1)
    0x81, 0x01,             //   Input (Const): reserved
    0x05, 0x08,             //   Usage Page (LEDs)
    0x19, 0x01,             //   Usage Minimum (Num Lock)
    0x29, 0x05,             //   Usage Maximum (Kana)
    0x75, 0x01,             //   Report Size (1)
    0x95, 0x05,             //   Report Count (5)
    0x91, 0x02,             //   Output (Data, Var, Abs)
    0x75, 0x03,             //   Report Size (3)
    0x95, 0x01,             //   Report Count (1)
    0x91, 0x01,             //   Output (Const): padding
    0x05, 0x07,             //   Usage Page (Keyboard/Keypad)
    0x19, 0x00,             //   Usage Minimum (0)
    0x2a, 0xff, 0x00,       //   Usage Maximum (255)
    0x15, 0x00,             //   Logical Minimum (0)
    0x26, 0xff, 0x00,       //   Logical Maximum (255)
    0x75, 0x08,             //   Report Size (8)
    0x95, 0x06,             //   Report Count (6)
    0x81, 0x00,             //   Input (Data, Array): keys
    0xc0,                   // End Collection
    0x05, 0x0c,             // Usage Page (Consumer)
    0x09, 0x01,             // Usage (Consumer Control)
    0xa1, 0x01,             // Collection (Application)
    0x85, 0x02,             //   Report ID (2)
    0x19, 0x00,             //   Usage Minimum (0)
    0x2a, 0xff, 0x03,       //   Usage Maximum (0x3ff)
    0x15, 0x00,             //   Logical Minimum (0)
    0x26, 0xff, 0x03,       //   Logical Maximum (0x3ff)
    0x75, 0x10,             //   Report Size (16)
    0x95, 0x02,             //   Report Count (2)
    0x81, 0x00,             //   Input (Data, Array)
    0xc0,                   // End Collection
};

enum class InjectKind : uint8_t { None, Keys, Consumer, Clear, Rect, Config };

struct InjectPacket {
    InjectKind kind = InjectKind::None;
    uint8_t mods = 0;
    uint8_t keys[6] = {};
    uint16_t consumer = 0;
    uint16_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint8_t flags = 0;
};

// Accept both forms used by IOHIDDeviceSetReport callers:
//   [07, cmd, ...]            12-byte buffer including report ID
//   [cmd, ...]                11-byte fallback buffer without report ID
// and config report ID 6 in either 16-byte or 15-byte form.
inline InjectPacket parseOutput(const uint8_t *p, size_t n, uint8_t optionsReportId = 0)
{
    InjectPacket out;
    if (!p || !n) return out;
    if (p[0] == kReportConfig || optionsReportId == kReportConfig) {
        out.kind = InjectKind::Config;
        return out;
    }
    uint8_t cmd = 0;
    const uint8_t *body = nullptr;
    size_t len = 0;
    if (p[0] == kReportInject && n >= 2) {
        cmd = p[1];
        body = p + 2;
        len = n - 2;
    } else if (p[0] >= 0x11 && p[0] <= 0x14) {
        cmd = p[0];
        body = p + 1;
        len = n - 1;
    } else {
        return out;
    }
    switch (cmd) {
    case 0x11:
        if (len < 7) return out;
        out.kind = InjectKind::Keys;
        out.mods = body[0];
        for (unsigned i = 0; i < 6; ++i) out.keys[i] = body[1 + i];
        return out;
    case 0x12:
        if (len < 9) return out;
        out.kind = InjectKind::Consumer;
        out.consumer = uint16_t(body[len - 3]) | uint16_t(uint16_t(body[len - 2]) << 8);
        return out;
    case 0x13:
        out.kind = InjectKind::Clear;
        return out;
    case 0x14:
        if (len < 9) return out;
        out.kind = InjectKind::Rect;
        out.x0 = uint16_t(body[0]) | uint16_t(uint16_t(body[1]) << 8);
        out.y0 = uint16_t(body[2]) | uint16_t(uint16_t(body[3]) << 8);
        out.x1 = uint16_t(body[4]) | uint16_t(uint16_t(body[5]) << 8);
        out.y1 = uint16_t(body[6]) | uint16_t(uint16_t(body[7]) << 8);
        out.flags = body[8];
        return out;
    default:
        return out;
    }
}

}  // namespace erhaiopd

#endif
