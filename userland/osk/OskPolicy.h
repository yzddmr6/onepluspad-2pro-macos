// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool erhai_osk_streq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

// USB HID Usage Tables 1.4: Generic Desktop Page (0x01), Keyboard (0x06); Keyboard Page (0x07), "a" (0x04).
#define ERHAI_OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define ERHAI_OSK_HID_USAGE_GD_MOUSE 0x02u
#define ERHAI_OSK_HID_USAGE_GD_KEYBOARD 0x06u
#define ERHAI_OSK_HID_PAGE_KEYBOARD 0x07u
#define ERHAI_OSK_HID_PAGE_LED 0x08u
#define ERHAI_OSK_HID_USAGE_A 0x04u

// Whether a report descriptor (HID 1.11, 6.2.2) is that of a keyboard one types on: it has an input for the letter "a". A pen's
// button is sent as a key of a keyboard that has no other. A mouse whose buttons can send any key (Logitech's M585) has a whole
// keyboard beside its pointer, but not the lock lights of a real one.
static inline bool erhai_osk_types_letters(const uint8_t *d, size_t length) {
    uint32_t page = 0, first = 0, usage = 0;
    bool letter = false, letters = false, lights = false, mouse = false;
    for (size_t i = 0; i < length;) {
        const uint8_t item = d[i++];
        const size_t size = (item & 3u) == 3u ? 4u : item & 3u;
        if (size > length - i) return false;
        uint32_t value = 0;
        for (size_t k = 0; k < size; ++k) value |= (uint32_t)d[i + k] << 8 * k;
        i += size;
        switch (item & 0xfcu) {
            case 0x04: page = value; continue;
            case 0x08: usage = value; letter |= value == ERHAI_OSK_HID_USAGE_A; continue;
            case 0x18: first = value; continue;
            case 0x28: letter |= first <= ERHAI_OSK_HID_USAGE_A && value >= ERHAI_OSK_HID_USAGE_A; continue;
            case 0x80: letters |= letter && page == ERHAI_OSK_HID_PAGE_KEYBOARD; break;
            case 0x90: lights |= page == ERHAI_OSK_HID_PAGE_LED; break;
            case 0xa0: mouse |= page == ERHAI_OSK_HID_PAGE_GENERIC_DESKTOP && usage == ERHAI_OSK_HID_USAGE_GD_MOUSE; break;
            case 0xb0: case 0xc0: break;
            default: continue;
        }
        letter = false;   // a main item ends the local ones
        first = usage = 0;
    }
    return letters && (lights || !mouse);
}

// Classify an IOHIDDevice as an external physical keyboard. The tablet's own HID services publish Built-In, software
// keyboards must not hide the on-screen keyboard, and composite non-keyboard HID devices (such as BLE
// styluses, mice, gamepads, or consumer remotes whose PrimaryUsage is not Generic Desktop / Keyboard) must
// not suppress OSK merely because they expose a secondary keyboard shortcut collection in DeviceUsagePairs.
static inline bool erhai_osk_is_external_keyboard(bool builtIn,
                                                  uint32_t vendorId,
                                                  uint32_t productId,
                                                  const char *transport,
                                                  uint32_t primaryUsagePage,
                                                  uint32_t primaryUsage,
                                                  bool typesLetters) {
    if (builtIn || !typesLetters) return false;
    if (primaryUsagePage != ERHAI_OSK_HID_PAGE_GENERIC_DESKTOP ||
        primaryUsage != ERHAI_OSK_HID_USAGE_GD_KEYBOARD) {
        return false;
    }
    // ErhaiKeyboard says whether the cover is in use, attached or over Bluetooth.
    if (vendorId == 0x22d9u && productId == 0x3869u) return false;
    // A real keyboard has the transport of its bus, its own or its parent's. A program's is "Virtual" (IOHIDUserDevice) or has
    // none (a DriverKit one below IOUserResources, as Karabiner's).
    return transport && *transport && !erhai_osk_streq(transport, "Virtual");
}

enum ErhaiOskState { ERHAI_OSK_LEAVE, ERHAI_OSK_ON, ERHAI_OSK_OFF };

// What raises ErhaiTouchKeyboard. On a desktop its menu bar icon, alone while nothing is known yet (AWAY), and a tap in a text if one
// types on the glass (ErhaiOskRise): the cover is on (COVERED), an external keyboard is connected (BESIDE), or there is no real one
// (AUTO). At the login window and on the lock screen, which have neither the icon nor a focus to follow, any finger (FINGER), or
// nothing has to (ALWAYS), or it is up until a key of a real keyboard is typed (UNTIL_KEY).
enum ErhaiOskMode { ERHAI_OSK_AWAY, ERHAI_OSK_COVERED, ERHAI_OSK_BESIDE, ERHAI_OSK_AUTO,
                    ERHAI_OSK_FINGER, ERHAI_OSK_ALWAYS, ERHAI_OSK_UNTIL_KEY };
enum { ERHAI_OSK_MODE_BITS = 7 };

static inline bool erhai_osk_raised(enum ErhaiOskMode mode) {
    return mode == ERHAI_OSK_ALWAYS || mode == ERHAI_OSK_UNTIL_KEY;
}

static inline bool erhai_osk_locked_mode(enum ErhaiOskMode mode) {
    return mode >= ERHAI_OSK_FINGER;
}

static inline bool erhai_osk_desktop_mode(enum ErhaiOskMode mode) {
    return mode != ERHAI_OSK_AWAY && !erhai_osk_locked_mode(mode);
}

// The two notifications between erhai-osk and ErhaiTouchKeyboard, of one login session. The state of the first is the mode in the
// low bits of the time it was set at, that of the second ErhaiTouchKeyboard's answer to it.
#define ERHAI_OSK_MODE_FORMAT "user.uid.%u.org.erhai.osk.mode"
#define ERHAI_OSK_SEEN_FORMAT "user.uid.%u.org.erhai.osk.seen"

// What was asked for on a locked screen.
enum ErhaiOskAsked {
    ERHAI_OSK_NOTHING,
    ERHAI_OSK_DOWN,    // by the hide key or typing on a real keyboard
    ERHAI_OSK_UP,      // by a finger
    ERHAI_OSK_SYSTEM,  // the system's keyboard, by the screenshot keys or when ours did not answer
};

// loginwindow's word that the screen locks is enough, the SESSION may say so later. Its word that it unlocks only ends that: it also
// comes at the end of a fast user switch, the screen still locked.
static inline bool erhai_osk_is_locked(bool word, bool session) {
    return word || session;
}

typedef struct {
    bool switchControl;  // it draws a keyboard of its own
    bool cover;          // it is on
    bool keyboard;       // the cover's or an external one, which may be out of reach: only its connection is known
    bool coverUnknown;   // ErhaiKeyboard has not said yet whether the cover is there
    bool loginOrLocked;
    bool touchDevice;    // ErhaiTouchKeyboard's HID device is there
    bool touchSeen;      // it answered that it is in the present mode
    bool waiting;        // it still has time to
    enum ErhaiOskAsked asked;
} ErhaiOskFacts;

typedef struct {
    enum ErhaiOskMode touch;    // ErhaiTouchKeyboard
    enum ErhaiOskState system;  // the Accessibility Keyboard
} ErhaiOskTarget;

// How ErhaiTouchKeyboard is on a locked screen before anybody asks.
static inline enum ErhaiOskAsked erhai_osk_unasked(ErhaiOskFacts now) {
    return now.keyboard || now.coverUnknown ? ERHAI_OSK_DOWN : ERHAI_OSK_UP;
}

// Who cannot type on a locked screen stays locked out. So a keyboard that is believed to be there only lowers ours until a finger
// comes, and only an answer keeps the system's away: that ours waits for that finger, or that its window shows.
static inline ErhaiOskTarget erhai_osk_target(ErhaiOskFacts now) {
    ErhaiOskTarget target = {ERHAI_OSK_AWAY, ERHAI_OSK_LEAVE};
    if (now.switchControl) return target;
    bool works = now.touchDevice;
    if (now.loginOrLocked) {
        const enum ErhaiOskAsked asked = now.asked ? now.asked : erhai_osk_unasked(now);
        if (asked == ERHAI_OSK_SYSTEM) {
            target.system = ERHAI_OSK_ON;
            return target;
        }
        target.touch = asked == ERHAI_OSK_DOWN ? ERHAI_OSK_FINGER : now.keyboard ? ERHAI_OSK_UNTIL_KEY : ERHAI_OSK_ALWAYS;
        if (!now.touchDevice && now.waiting) return target;  // leave the only keyboard alone while ours starts
        works = works && now.touchSeen;
    } else {
        if (now.coverUnknown && !now.keyboard) return target;
        target.touch = now.cover ? ERHAI_OSK_COVERED : now.keyboard ? ERHAI_OSK_BESIDE : ERHAI_OSK_AUTO;
        works = works || now.keyboard;
    }
    target.system = works || now.waiting ? ERHAI_OSK_OFF : ERHAI_OSK_ON;
    return target;
}

// A cover or external keyboard that connects by itself must not interrupt a password. Only give up on the very mode we waited
// for: a new one gets its own wait. Hand over as with the screenshot keys so ours cannot come up late beside the system's.
static inline enum ErhaiOskAsked erhai_osk_still_asked(ErhaiOskFacts now, uint64_t mode, bool canSwitch) {
    if (!now.loginOrLocked) return ERHAI_OSK_NOTHING;
    const enum ErhaiOskMode before = (enum ErhaiOskMode)(mode & ERHAI_OSK_MODE_BITS);
    if (!now.asked && now.keyboard && erhai_osk_raised(before)) now.asked = ERHAI_OSK_UP;
    if (canSwitch && now.touchDevice && !now.waiting && !now.touchSeen && erhai_osk_locked_mode(before) &&
        erhai_osk_target(now).touch == before) return ERHAI_OSK_SYSTEM;
    return now.asked == erhai_osk_unasked(now) ? ERHAI_OSK_NOTHING : now.asked;
}

// When ErhaiTouchKeyboard is up. On a desktop a tap in a text raises it, and it goes with the text; but not for who types on a real
// keyboard. That one is connected does not tell: it may be the next room's, or a mouse's receiver. That its cover was put on does, or
// that a key of it was typed, until ours is raised by its icon.
typedef struct {
    enum ErhaiOskMode mode;
    bool up;
    bool text;        // for a text. By its icon it also comes where nothing takes one, and stays: a game, a remote desktop
    bool real;        // one types on a real keyboard
    unsigned finger;  // the number of the last one; the pen counts as one
    bool watched;     // it may have tapped in a text
    double raisedAt;  // system uptime in seconds, for keys at the lock screen
} ErhaiOskRise;

// Whether the window and the fingers on it have to be reset. A keyboard coming or going changes neither while ours is up.
static inline bool erhai_osk_set_mode(ErhaiOskRise *k, uint64_t asked) {
    const enum ErhaiOskMode mode = (enum ErhaiOskMode)(asked & ERHAI_OSK_MODE_BITS);
    if (mode == k->mode) return false;
    // setMode stamps requests in CLOCK_UPTIME_RAW nanoseconds. Ignore keys from before locking or before a keyboard left.
    // Do not advance this on connection: the Bluetooth cover's first key itself tells ErhaiKeyboard it is in use.
    if (mode == ERHAI_OSK_ALWAYS || !erhai_osk_locked_mode(k->mode))
        k->raisedAt = (asked & ~(uint64_t)ERHAI_OSK_MODE_BITS) / 1e9;
    // A finger can also beat the reply to a hide key back to us. Answer with what that finger did.
    if (erhai_osk_locked_mode(k->mode) && erhai_osk_locked_mode(mode) && (k->up || erhai_osk_raised(k->mode))) {
        k->mode = mode;
        return false;
    }
    if (mode == ERHAI_OSK_COVERED || mode == ERHAI_OSK_AUTO) k->real = mode == ERHAI_OSK_COVERED;
    k->up = erhai_osk_raised(mode) || (k->up && !k->real && erhai_osk_desktop_mode(k->mode) && erhai_osk_desktop_mode(mode));
    k->mode = mode;
    k->watched = false;
    ++k->finger;
    return true;
}

// By its hide key or its icon, which overrule the last finger; the icon for a TEXT or without one.
static inline void erhai_osk_put(ErhaiOskRise *k, bool up, bool text) {
    k->up = up;
    k->text = text;
    k->watched = false;
    ++k->finger;
}

// Beside a real keyboard the icon also switches between the two.
static inline void erhai_osk_toggle(ErhaiOskRise *k, bool text) {
    erhai_osk_put(k, !k->up, text);
    k->real = !k->up && k->mode != ERHAI_OSK_AUTO;
}

// On a locked screen only a key after both the last rise and the last finger lowers ours. OURS includes the time it takes
// for a report we sent to become a key. On the desktop a key may count even while the window is down.
static inline bool erhai_osk_real_key(const ErhaiOskRise *k, double key, double ours, double pressed) {
    if (key <= ours) return false;
    if (erhai_osk_locked_mode(k->mode)) return k->mode == ERHAI_OSK_UNTIL_KEY && k->up && key > k->raisedAt && key > pressed;
    return !k->real;
}

// A key came from a real keyboard. In AUTO that is a program's.
static inline void erhai_osk_typed(ErhaiOskRise *k) {
    if (k->mode == ERHAI_OSK_UNTIL_KEY) {
        erhai_osk_put(k, false, false);
        return;
    }
    if (k->real || !erhai_osk_desktop_mode(k->mode) || k->mode == ERHAI_OSK_AUTO) return;
    erhai_osk_put(k, false, false);
    k->real = true;
}

static inline bool erhai_osk_by_tap(const ErhaiOskRise *k) {
    return erhai_osk_desktop_mode(k->mode) && !k->real;
}

// A finger came down outside of the keyboard, one that is to RAISE it when it taps in a text.
static inline void erhai_osk_touched(ErhaiOskRise *k, bool raise) {
    ++k->finger;
    k->watched = erhai_osk_by_tap(k) && raise;
    if (erhai_osk_locked_mode(k->mode)) k->up = true;
}

// What comes to the focus from now on was not tapped.
static inline void erhai_osk_unwatch(ErhaiOskRise *k, unsigned finger) {
    if (finger == k->finger) k->watched = false;
}

// FINGER tapped in a text, which may be known only when the next one is there.
static inline void erhai_osk_tapped(ErhaiOskRise *k, unsigned finger) {
    if (finger != k->finger || !erhai_osk_by_tap(k)) return;
    k->up = k->text = true;
    k->watched = false;
}

// Nothing has taken text for longer than it takes from one field to the next.
static inline void erhai_osk_left(ErhaiOskRise *k) {
    if (!erhai_osk_locked_mode(k->mode) && k->text) k->up = false;
}

// ErhaiTouchKeyboard's answer to the mode ASKED for on a locked screen, 0 for none: how it is there, up only if its window SHOWS.
// When a finger or its hide key has changed that, the answer asks for the other mode, which is then answered like any.
static inline uint64_t erhai_osk_answer(const ErhaiOskRise *k, uint64_t asked, bool shows) {
    const enum ErhaiOskMode mode = (enum ErhaiOskMode)(asked & ERHAI_OSK_MODE_BITS);
    if (mode != k->mode || !erhai_osk_locked_mode(mode)) return 0;
    const enum ErhaiOskMode is = !k->up ? ERHAI_OSK_FINGER : mode == ERHAI_OSK_FINGER ? ERHAI_OSK_ALWAYS :
                                 shows ? mode : ERHAI_OSK_AWAY;
    return (asked & ~(uint64_t)ERHAI_OSK_MODE_BITS) | is;
}

// What is asked for after that ANSWER to MODE. One to an earlier mode does not count.
static inline enum ErhaiOskAsked erhai_osk_heard(enum ErhaiOskAsked before, uint64_t mode, uint64_t answer, uint64_t *seen) {
    if ((mode ^ answer) & ~(uint64_t)ERHAI_OSK_MODE_BITS) return before;
    *seen = answer;
    if (mode == answer) return before;
    const enum ErhaiOskMode is = (enum ErhaiOskMode)(answer & ERHAI_OSK_MODE_BITS);
    return is == ERHAI_OSK_ALWAYS ? ERHAI_OSK_UP : is == ERHAI_OSK_FINGER ? ERHAI_OSK_DOWN : before;
}

// Points, from the top left corner of the main display.
typedef struct {
    double x, y, width, height;
} ErhaiOskRect;

// Points a finger may move and still have tapped, AppKit's own (NSPressGestureRecognizer, _defaultTouchAllowableMovement).
#define ERHAI_OSK_TAP 10.0
// The least a finger is given to aim at, in points: Apple's Human Interface Guidelines.
#define ERHAI_OSK_TARGET 44.0
// Seconds after which a finger that is still down does more than tap: past the press gesture's, NSEvent.doubleClickInterval. By then
// a web page that has the focus has also told that nothing in it takes text.
#define ERHAI_OSK_HOLD 0.6
// Seconds until an application that tells nothing of its focus has the caret where the finger put it (0.1 is too early).
#define ERHAI_OSK_CARET 0.25

// What has the focus, as its application tells an assistive tool.
enum ErhaiOskFocus { ERHAI_OSK_UNTOLD, ERHAI_OSK_PAGE, ERHAI_OSK_FIELD };

// What there is to see of the last finger, some time after it came down.
typedef struct {
    unsigned fingers;    // on the glass, or the one that was there last
    double x, y;         // where it came down
    double moved;        // points from there
    double after;        // seconds since
    bool down;           // still
    bool text;           // what is typed now goes into a text
    bool same;           // and did into this one when the finger came
    ErhaiOskRect caret;  // narrow and as high as its line; empty when the client has none to tell
    ErhaiOskRect before; // where it was when the finger came
    bool beam;           // the pointer is the one over a text
    // Of the focus:
    enum ErhaiOskFocus focus;
    ErhaiOskRect box;    // what is seen of the field
    bool here;           // the finger came down on a window of its application
    bool covered;        // on something else to press: a button or a menu over it
} ErhaiOskLook;

enum ErhaiOskTap { ERHAI_OSK_NO_TAP, ERHAI_OSK_NOT_YET, ERHAI_OSK_TAPS };

// Whether the finger taps while something takes text. The application is asked for the rest only then.
static inline enum ErhaiOskTap erhai_osk_tap(const ErhaiOskLook *now) {
    if (now->fingers != 1 || now->moved > ERHAI_OSK_TAP || (now->down && now->after >= ERHAI_OSK_HOLD)) return ERHAI_OSK_NO_TAP;
    return now->down || !now->text ? ERHAI_OSK_NOT_YET : ERHAI_OSK_TAPS;
}

// Whether a point is in a box, or no further from it than ASIDE and ABOVE.
static inline bool erhai_osk_in(ErhaiOskRect r, double x, double y, double aside, double above) {
    return r.height > 0 && x >= r.x - aside && x <= r.x + r.width + aside && y >= r.y - above && y <= r.y + r.height + above;
}

// How much more a finger has than a box of this size.
static inline double erhai_osk_room(double size) {
    return size < ERHAI_OSK_TARGET ? (ERHAI_OSK_TARGET - size) / 2 : 0;
}

// Whether the box of the focus can be that of the text one sees. An editor that draws its text itself has the focus in a small or
// hidden one of its own.
static inline bool erhai_osk_holds(ErhaiOskRect box, ErhaiOskRect caret) {
    return box.width > 0 && box.height > 0 && box.width >= caret.height && box.height >= caret.height;
}

// Whether the tap was in the text. Where the field is told, it was if the finger is in it. Where it is not (Electron), by what the
// tap did: the caret is at the finger, or came to the finger's line. Below the end of a text it stays, or is at that end when the
// text has just got the focus: there the pointer tells.
static inline bool erhai_osk_in_text(const ErhaiOskLook *now) {
    const ErhaiOskRect box = now->box, caret = now->caret, before = now->before;
    if (now->focus == ERHAI_OSK_FIELD && erhai_osk_holds(box, caret))
        return now->here && !now->covered &&
               erhai_osk_in(box, now->x, now->y, erhai_osk_room(box.width), erhai_osk_room(box.height));
    if (now->after < (now->focus == ERHAI_OSK_PAGE ? ERHAI_OSK_HOLD : ERHAI_OSK_CARET)) return false;
    if (erhai_osk_in(caret, now->x, now->y, ERHAI_OSK_TAP, ERHAI_OSK_TAP)) return true;
    if (now->same && caret.x == before.x && caret.y == before.y) return now->beam;
    return (!now->same && now->beam) || erhai_osk_in(caret, now->x, now->y, INFINITY, ERHAI_OSK_TARGET / 2);
}

// Whether the system's keyboard has to be switched. ENABLED is the setting, RUNNING its process: one can be there without the
// other. Where it is the only way to type it comes back whenever it is closed. Only on the desktop is it the user's to open
// after we close it once. At login it can start after that, from an earlier installation's settings.
static inline bool erhai_osk_switches(enum ErhaiOskState *last, enum ErhaiOskState wanted, bool enabled, bool running, bool locked) {
    const bool changed = wanted != *last;
    *last = wanted;
    return wanted == ERHAI_OSK_ON ? !(enabled && running) : wanted == ERHAI_OSK_OFF && (enabled || running) && (changed || locked);
}

#ifdef __cplusplus
}
#endif
