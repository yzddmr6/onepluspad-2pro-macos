// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared types, USB HID Usage codes, packet encoder, and HID->CGKeyCode map
// for ErhaiVKeyboard. Pure C/C++ so host tests can include this directly.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Matches Opd2515TouchHid (vendor-only control) and Opd2515VirtualKeyboardHid.
#define VKEY_CTRL_VID 0x27c6u
#define VKEY_CTRL_PID 0x9969u
#define VKEY_CTRL_REPORT_INJECT 7u
#define VKEY_KBD_VID 0x0627u
#define VKEY_KBD_PID 0x0001u

// USB HID modifier bitmap (byte 0 of boot keyboard report).
#define VKEY_MOD_LCTRL  (1u << 0)
#define VKEY_MOD_LSHIFT (1u << 1)
#define VKEY_MOD_LALT   (1u << 2)
#define VKEY_MOD_LGUI   (1u << 3)
#define VKEY_MOD_RCTRL  (1u << 4)
#define VKEY_MOD_RSHIFT (1u << 5)
#define VKEY_MOD_RALT   (1u << 6)
#define VKEY_MOD_RGUI   (1u << 7)

// USB HID Usage Page 0x07 (Keyboard/Keypad) codes.
enum {
    VHID_NONE = 0x00,
    VHID_A = 0x04, VHID_B, VHID_C, VHID_D, VHID_E, VHID_F, VHID_G, VHID_H,
    VHID_I, VHID_J, VHID_K, VHID_L, VHID_M, VHID_N, VHID_O, VHID_P,
    VHID_Q, VHID_R, VHID_S, VHID_T, VHID_U, VHID_V, VHID_W, VHID_X,
    VHID_Y, VHID_Z,
    VHID_1 = 0x1e, VHID_2, VHID_3, VHID_4, VHID_5, VHID_6, VHID_7, VHID_8,
    VHID_9, VHID_0,
    VHID_RETURN = 0x28,
    VHID_ESC = 0x29,
    VHID_BACKSPACE = 0x2a,
    VHID_TAB = 0x2b,
    VHID_SPACE = 0x2c,
    VHID_MINUS = 0x2d,      // - _
    VHID_EQUAL = 0x2e,      // = +
    VHID_LBRACKET = 0x2f,   // [ {
    VHID_RBRACKET = 0x30,   // ] }
    VHID_BACKSLASH = 0x31,  // \ |
    VHID_SEMICOLON = 0x33,  // ; :
    VHID_QUOTE = 0x34,      // ' "
    VHID_GRAVE = 0x35,      // ` ~
    VHID_COMMA = 0x36,      // , <
    VHID_DOT = 0x37,        // . >
    VHID_SLASH = 0x38,      // / ?
    VHID_CAPSLOCK = 0x39,
    VHID_F1 = 0x3a, VHID_F2, VHID_F3, VHID_F4, VHID_F5, VHID_F6,
    VHID_F7, VHID_F8, VHID_F9, VHID_F10, VHID_F11, VHID_F12,
    VHID_HOME = 0x4a,
    VHID_PGUP = 0x4b,
    VHID_DELETE = 0x4c,
    VHID_END = 0x4d,
    VHID_PGDN = 0x4e,
    VHID_RIGHT = 0x4f,
    VHID_LEFT = 0x50,
    VHID_DOWN = 0x51,
    VHID_UP = 0x52,
};

// USB HID Consumer Page (0x0C) usages.
enum {
    VCON_BRI_UP = 0x006f,
    VCON_BRI_DN = 0x0070,
    VCON_NEXT = 0x00b5,
    VCON_PREV = 0x00b6,
    VCON_PLAY = 0x00cd,
    VCON_MUTE = 0x00e2,
    VCON_VOL_UP = 0x00e9,
    VCON_VOL_DN = 0x00ea,
};

typedef enum {
    VKeyModeDocked = 0,
    VKeyModeFloating = 1,
    VKeyModeSplit = 2,
} VKeyMode;

typedef enum {
    VKeyLayerABC = 0,
    VKeyLayer123 = 1,
    VKeyLayerSym = 2,
} VKeyLayer;

typedef enum {
    VKeyThemeAuto = 0,
    VKeyThemeLight = 1,
    VKeyThemeDark = 2,
} VKeyTheme;

typedef enum {
    VKeyShortcutEdit = 0,
    VKeyShortcutTerm = 1,
    VKeyShortcutFn = 2,
} VKeyShortcutPage;

typedef enum {
    VKeyShiftOff = 0,
    VKeyShiftOnce = 1,    // one-shot shift for next key
    VKeyShiftLocked = 2,  // caps-lock style (uppercases letters only)
} VKeyShiftState;

static inline bool vkey_is_letter(uint8_t hid) {
    return hid >= VHID_A && hid <= VHID_Z;
}

typedef enum {
    VKeyKindChar = 0,      // normal letter/symbol key (optional hid + mods + flick)
    VKeyKindAction = 1,    // non-character action key (Return, Backspace, Tab, Esc, Arrows)
    VKeyKindSpace = 2,     // spacebar (supports long-press 2D trackpad cursor)
    VKeyKindModifier = 3,  // Shift, Ctrl, Opt, Cmd (one-shot latch or hold chord)
    VKeyKindCaps = 4,      // Caps Lock toggle
    VKeyKindLayer = 5,     // switch layer (tag = target VKeyLayer)
    VKeyKindGlobe = 6,     // switch input source
    VKeyKindShortcut = 7,  // top shortcut bar button (mods + hid, or consumer)
    VKeyKindPage = 8,      // switch shortcut bar page (tag = target VKeyShortcutPage)
    VKeyKindMode = 9,      // cycle Docked / Floating / Split
    VKeyKindDismiss = 10,  // hide keyboard
    VKeyKindSpacer = 11,   // invisible layout gap
} VKeyKind;

typedef struct {
    const char *label;       // primary label (fallback when sfSymbol is NULL)
    const char *shiftLabel;  // optional uppercase/shifted label
    const char *flickLabel;  // optional secondary label shown top-right (swipe up)
    const char *sfSymbol;    // optional SF Symbol name (preferred over label, no emoji)
    VKeyKind kind;
    uint8_t hid;             // USB HID usage (0x07)
    uint8_t mods;            // extra modifier bits for chord keys (e.g. Shift for '!')
    uint8_t flickHid;        // USB HID usage on swipe-up
    uint8_t flickMods;       // modifier bits on swipe-up
    uint16_t consumer;       // Consumer usage (0x0C) if nonzero
    uint8_t tag;             // target layer/page or modifier bit
    bool repeatable;         // repeat when held (backspace, arrows, space)
    float weight;            // relative width within row
} VKeySpec;

// Encode a 12-byte Report ID 7 key state packet (subcommand 0x11, XOR 0x4c).
static inline void vkey_encode_keys(uint8_t mods, const uint8_t keys[6], uint8_t out[12]) {
    out[0] = VKEY_CTRL_REPORT_INJECT;
    out[1] = 0x11;
    out[2] = mods;
    uint8_t x = (uint8_t)(mods ^ 0x4cu);
    for (unsigned i = 0; i < 6; ++i) {
        uint8_t k = keys ? keys[i] : 0;
        out[3 + i] = k;
        x ^= k;
    }
    out[9] = 0;
    out[10] = 0;
    out[11] = x;
}

// Encode a 12-byte Report ID 7 consumer tap packet (subcommand 0x12, XOR 0x4f).
static inline void vkey_encode_consumer(uint16_t usage, uint8_t out[12]) {
    for (unsigned i = 0; i < 12; ++i) out[i] = 0;
    out[0] = VKEY_CTRL_REPORT_INJECT;
    out[1] = 0x12;
    out[9] = (uint8_t)(usage & 0xffu);
    out[10] = (uint8_t)(usage >> 8);
    out[11] = (uint8_t)(out[9] ^ out[10] ^ 0x4fu);
}

// Encode a 12-byte Report ID 7 clear-all-keys packet (subcommand 0x13).
static inline void vkey_encode_clear(uint8_t out[12]) {
    for (unsigned i = 0; i < 12; ++i) out[i] = 0;
    out[0] = VKEY_CTRL_REPORT_INJECT;
    out[1] = 0x13;
    out[11] = 0x4e;
}

// Map USB HID Usage Page 0x07 code to macOS ANSI virtual keycode (CGKeyCode).
// Returns 0xffff if unmapped.
static inline uint16_t vkey_hid_to_cgkeycode(uint8_t hid) {
    switch (hid) {
    case VHID_A: return 0x00; case VHID_S: return 0x01; case VHID_D: return 0x02;
    case VHID_F: return 0x03; case VHID_H: return 0x04; case VHID_G: return 0x05;
    case VHID_Z: return 0x06; case VHID_X: return 0x07; case VHID_C: return 0x08;
    case VHID_V: return 0x09; case VHID_B: return 0x0b; case VHID_Q: return 0x0c;
    case VHID_W: return 0x0d; case VHID_E: return 0x0e; case VHID_R: return 0x0f;
    case VHID_Y: return 0x10; case VHID_T: return 0x11; case VHID_1: return 0x12;
    case VHID_2: return 0x13; case VHID_3: return 0x14; case VHID_4: return 0x15;
    case VHID_6: return 0x16; case VHID_5: return 0x17; case VHID_EQUAL: return 0x18;
    case VHID_9: return 0x19; case VHID_7: return 0x1a; case VHID_MINUS: return 0x1b;
    case VHID_8: return 0x1c; case VHID_0: return 0x1d; case VHID_RBRACKET: return 0x1e;
    case VHID_O: return 0x1f; case VHID_U: return 0x20; case VHID_LBRACKET: return 0x21;
    case VHID_I: return 0x22; case VHID_P: return 0x23; case VHID_RETURN: return 0x24;
    case VHID_L: return 0x25; case VHID_J: return 0x26; case VHID_QUOTE: return 0x27;
    case VHID_K: return 0x28; case VHID_SEMICOLON: return 0x29; case VHID_BACKSLASH: return 0x2a;
    case VHID_COMMA: return 0x2b; case VHID_SLASH: return 0x2c; case VHID_N: return 0x2d;
    case VHID_M: return 0x2e; case VHID_DOT: return 0x2f; case VHID_TAB: return 0x30;
    case VHID_SPACE: return 0x31; case VHID_GRAVE: return 0x32; case VHID_BACKSPACE: return 0x33;
    case VHID_ESC: return 0x35; case VHID_CAPSLOCK: return 0x39;
    case VHID_F1: return 0x7a; case VHID_F2: return 0x78; case VHID_F3: return 0x63;
    case VHID_F4: return 0x76; case VHID_F5: return 0x60; case VHID_F6: return 0x61;
    case VHID_F7: return 0x62; case VHID_F8: return 0x64; case VHID_F9: return 0x65;
    case VHID_F10: return 0x6d; case VHID_F11: return 0x67; case VHID_F12: return 0x6f;
    case VHID_HOME: return 0x73; case VHID_PGUP: return 0x74; case VHID_DELETE: return 0x75;
    case VHID_END: return 0x77; case VHID_PGDN: return 0x79;
    case VHID_LEFT: return 0x7b; case VHID_RIGHT: return 0x7c;
    case VHID_DOWN: return 0x7d; case VHID_UP: return 0x7e;
    default: return 0xffffu;
    }
}

#ifdef __cplusplus
}
#endif
