// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the choice of the on-screen keyboard and HID keyboard classification.
#include "../OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <vector>

static void testDeviceClassification() {
    // Non-keyboard HID devices and boundary usages are ignored.
    assert(!erhai_osk_is_external_keyboard(false, 0x046d, 0xc52b, "USB", 1u, 2u, true));
    assert(!erhai_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 0u, 0u, true));
    assert(!erhai_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 0u, 6u, true));
    assert(!erhai_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 1u, 0u, true));
    assert(!erhai_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 1u, 7u, true));   // Keypad (not Keyboard)
    assert(!erhai_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 2u, 6u, true));   // Non-Generic-Desktop page
    assert(!erhai_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 6u, 1u, true));   // Swapped page/usage

    // The tablet's own HID services (cover, buttons, USB debug HID, touch screen, stylus) publish Built-In.
    assert(!erhai_osk_is_external_keyboard(true, 0x22d9, 0x3869, "Serial", 1u, 6u, true));
    assert(!erhai_osk_is_external_keyboard(true, 0x1af4, 0x5055, "USB", 1u, 6u, true));
    assert(!erhai_osk_is_external_keyboard(true, 0x1234, 0x5678, "SPI", 1u, 6u, true));
    // Built-In wins over transport and vendor.
    assert(!erhai_osk_is_external_keyboard(true, 0x05ac, 0x029c, "Bluetooth", 1u, 6u, true));
    // A program's keyboard is not one to type on: an IOHIDUserDevice, and Karabiner's DriverKit one, which has no transport (#1133).
    assert(!erhai_osk_is_external_keyboard(false, 0x05ac, 0x024f, "Virtual", 1u, 6u, true));
    assert(!erhai_osk_is_external_keyboard(false, 0x16c0, 0x27db, "", 1u, 6u, true));
    assert(!erhai_osk_is_external_keyboard(false, 0x16c0, 0x27db, nullptr, 1u, 6u, true));

    // Non-keyboard PrimaryUsage values (e.g. BLE styluses, mice, pointers, gamepads,
    // consumer remotes, and digitizers) are rejected by the primary-usage gate.
    assert(!erhai_osk_is_external_keyboard(false, 0x22d9, 0x386a, "Bluetooth Low Energy", 1u, 2u, true));  // OnePlus Pencil Pro
    assert(!erhai_osk_is_external_keyboard(false, 0x046d, 0xb034, "Bluetooth Low Energy", 1u, 2u, true));  // BLE Mouse
    assert(!erhai_osk_is_external_keyboard(false, 0x046d, 0xb034, "Bluetooth Low Energy", 1u, 1u, true));  // Pointer
    assert(!erhai_osk_is_external_keyboard(false, 0x054c, 0x0ce6, "Bluetooth", 1u, 5u, true));             // Gamepad
    assert(!erhai_osk_is_external_keyboard(false, 0x0000, 0x0000, "Bluetooth Low Energy", 12u, 1u, true)); // Consumer Control
    assert(!erhai_osk_is_external_keyboard(false, 0x056a, 0x037a, "USB", 13u, 2u, true));                  // Digitizer / Pen

    // Real external USB and Bluetooth keyboards with primary usage (1, 6) count, whatever their vendor.
    assert(erhai_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 1u, 6u, true));
    assert(erhai_osk_is_external_keyboard(false, 0x3434, 0x0404, "Bluetooth Low Energy", 1u, 6u, true));   // BLE keyboard
    assert(erhai_osk_is_external_keyboard(false, 0x046d, 0xb35b, "BluetoothLowEnergy", 1u, 6u, true));
    assert(erhai_osk_is_external_keyboard(false, 0x1af4, 0x0001, "USB", 1u, 6u, true));
    assert(erhai_osk_is_external_keyboard(false, 0x05ac, 0x029c, "Bluetooth", 1u, 6u, true));
    // The cover, attached or over Bluetooth, is ErhaiKeyboard's to report.
    for (const char *transport : {"Serial", "Bluetooth", "Bluetooth Low Energy"})
        assert(!erhai_osk_is_external_keyboard(false, 0x22d9, 0x3869, transport, 1u, 6u, true));
    // The first OnePlus Pencil calls itself a keyboard.
    assert(!erhai_osk_is_external_keyboard(false, 0x330a, 0x0001, "Bluetooth Low Energy", 1u, 6u, false));
}

static void testLetters() {
    const auto types = [](std::initializer_list<uint8_t> d) { return erhai_osk_types_letters(d.begin(), d.size()); };
    // The first OnePlus Pencil: five slots for F21 alone (#669).
    assert(!types({0x05, 1, 0x09, 6, 0xa1, 1, 0x85, 2, 0x95, 5, 0x75, 8, 0x15, 0, 0x25, 0x70, 0x05, 7, 0x19, 0x70, 0x29, 0x70, 0x81, 0, 0xc0}));
    // The boot keyboard of HID 1.11, appendix E.6: modifiers, LEDs, then six slots for the keys 0 to 101.
    assert(types({0x05, 1, 0x09, 6, 0xa1, 1, 0x05, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2,
                  0x95, 5, 0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2, 0x95, 6, 0x75, 8, 0x25, 0x65, 0x05, 7, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xc0}));
    assert(types({0x05, 7, 0x19, 4, 0x2a, 0xff, 0, 0x81, 2}));     // a bit for each key, two-byte maximum
    assert(types({0x05, 7, 0x09, 4, 0x81, 2}));
    assert(!types({0x05, 7, 0x19, 0, 0x29, 0x65, 0x91, 0}));       // an output is not a key
    assert(!types({0x05, 9, 0x19, 1, 0x29, 5, 0x81, 2}));          // mouse buttons 1 to 5
    assert(!types({0x05, 7, 0x19, 0, 0x2a, 0xff}));                // cut short
    assert(!types({}));
    // Logitech's M585 mouse (#831): keys 0 to 164 and no light. With lights it is a keyboard that has a touchpad.
    std::vector<uint8_t> m585 = {
        5, 1, 9, 6, 0xa1, 1, 0x85, 1, 5, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1,
        0x95, 8, 0x81, 2, 0x95, 6, 0x75, 8, 0x15, 0, 0x26, 0xa4, 0, 5, 7, 0x19, 0, 0x2a, 0xa4, 0,
        0x81, 0, 0xc0, 5, 1, 9, 2, 0xa1, 1, 0x85, 2, 9, 1, 0xa1, 0, 0x95, 0x10, 0x75, 1, 0x15,
        0, 0x25, 1, 5, 9, 0x19, 1, 0x29, 0x10, 0x81, 2, 5, 1, 0x16, 1, 0xf8, 0x26, 0xff, 7, 0x75,
        0x0c, 0x95, 2, 9, 0x30, 9, 0x31, 0x81, 6, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 1, 9, 0x38, 0x81,
        6, 0x95, 1, 5, 0x0c, 0x0a, 0x38, 2, 0x81, 6, 0xc0, 0xc0, 6, 0x43, 0xff, 0x0a, 2, 2, 0xa1, 1,
        0x85, 0x11, 0x75, 8, 0x95, 0x13, 0x15, 0, 0x26, 0xff, 0, 9, 2, 0x81, 0, 9, 2, 0x91, 0, 0xc0};
    assert(!erhai_osk_types_letters(m585.data(), m585.size()));
    for (const uint8_t b : {0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2}) m585.push_back(b);
    assert(erhai_osk_types_letters(m585.data(), m585.size()));
}

// On a desktop: ours, and the system's when that is not there and there is nothing else to type on.
static void testDesktop() {
    for (unsigned bits = 0; bits < 256; ++bits) {
        const bool switchControl = bits & 1, cover = bits & 2, keyboard = cover || bits & 4, unknown = bits & 8, device = bits & 16;
        const bool seen = bits & 32, waiting = bits & 64;
        const ErhaiOskFacts now = {switchControl, cover, keyboard, unknown, false, device, seen, waiting, bits & 128 ? ERHAI_OSK_SYSTEM : ERHAI_OSK_NOTHING};
        const ErhaiOskTarget target = erhai_osk_target(now);
        if (switchControl || (unknown && !keyboard)) assert(target.touch == ERHAI_OSK_AWAY && target.system == ERHAI_OSK_LEAVE);
        else {
            assert(target.touch == (cover ? ERHAI_OSK_COVERED : keyboard ? ERHAI_OSK_BESIDE : ERHAI_OSK_AUTO));
            assert(target.system == (keyboard || device || waiting ? ERHAI_OSK_OFF : ERHAI_OSK_ON));
        }
        assert(erhai_osk_still_asked(now, ERHAI_OSK_ALWAYS, true) == ERHAI_OSK_NOTHING);
    }
}

static bool byTap(ErhaiOskRise &k) {
    erhai_osk_put(&k, false, false);
    erhai_osk_touched(&k, true);
    erhai_osk_tapped(&k, k.finger);
    return k.up;
}

// Who types on what, by what they do (#704, #1037).
static void testHands() {
    ErhaiOskRise k = {};
    erhai_osk_set_mode(&k, ERHAI_OSK_AUTO);
    assert(byTap(k));
    // A keyboard that only connects changes nothing, until a key of it is typed. When it is gone, there is the glass again.
    erhai_osk_set_mode(&k, ERHAI_OSK_BESIDE);
    assert(k.up && byTap(k));
    erhai_osk_typed(&k);
    assert(!k.up && !byTap(k));
    erhai_osk_set_mode(&k, ERHAI_OSK_AUTO);
    assert(!k.up && byTap(k));
    // The cover lowers it. From its icon on a tap raises it there too, until a key of the cover is typed or the icon lowers it.
    for (const auto real : {ERHAI_OSK_COVERED, ERHAI_OSK_BESIDE}) {
        erhai_osk_set_mode(&k, ERHAI_OSK_AUTO);
        assert(byTap(k));
        erhai_osk_set_mode(&k, ERHAI_OSK_COVERED);
        assert(!k.up && !byTap(k));
        erhai_osk_set_mode(&k, real);
        assert(!k.up && !byTap(k));
        erhai_osk_toggle(&k, true);
        assert(k.up && byTap(k));
        erhai_osk_typed(&k);
        assert(!k.up && !byTap(k));
        erhai_osk_toggle(&k, true);
        assert(k.up);
        erhai_osk_toggle(&k, true);
        assert(!k.up && !byTap(k));
    }
    // The screen locks and unlocks: that does not tell.
    erhai_osk_toggle(&k, true);
    erhai_osk_set_mode(&k, ERHAI_OSK_FINGER);
    erhai_osk_typed(&k);
    erhai_osk_set_mode(&k, ERHAI_OSK_BESIDE);
    assert(!k.up && byTap(k));
    // Without a real keyboard the icon only shows and hides it, and a key is a program's.
    erhai_osk_set_mode(&k, ERHAI_OSK_AUTO);
    erhai_osk_put(&k, true, true);
    erhai_osk_typed(&k);
    assert(k.up);
    erhai_osk_toggle(&k, true);
    assert(!k.up && byTap(k));
}

// erhai-osk, ErhaiTouchKeyboard and the two numbers between them, from the locking of the screen on.
struct Tablet {
    bool shows;    // ErhaiTouchKeyboard's window comes before the lock screen
    bool answers;  // its process is not stuck
    bool hidden = false;  // by its hide key, and no finger came since
    bool locked = true, word = true, session = false;  // the session says so later than loginwindow
    ErhaiOskFacts facts = {};
    uint64_t mode = 0, answer = 0, time = 0;
    ErhaiOskRise ours = {};
    ErhaiOskState system = ERHAI_OSK_LEAVE;

    void decide() {
        facts.loginOrLocked = erhai_osk_is_locked(word, session);
        facts.touchSeen = mode && answer == mode;
        facts.asked = erhai_osk_still_asked(facts, mode, true);
        const ErhaiOskMode touch = erhai_osk_target(facts).touch;
        if (!mode || (mode & ERHAI_OSK_MODE_BITS) != touch) {
            mode = ++time * 1000000000ULL | touch;  // requests a second apart, in uptime nanoseconds as in setMode
            facts.touchSeen = false;
            if (facts.touchDevice) facts.waiting = true;
        }
        system = erhai_osk_target(facts).system;
    }

    void tell() {
        if (!facts.touchDevice || !answers) return;
        const uint64_t said = erhai_osk_answer(&ours, mode, ours.up && shows);
        if (!said) return;
        facts.asked = erhai_osk_heard(facts.asked, mode, said, &answer);
    }

    // Until nobody has anything left to say and nothing is waited for: the cover, and then a mode that comes of it.
    void settle() {
        for (;;) {
            for (unsigned i = 0; i < 3; ++i) {
                decide();
                if (facts.touchDevice && answers) erhai_osk_set_mode(&ours, mode);
                tell();
            }
            decide();
            if (!facts.waiting && !facts.coverUnknown) return;
            facts.waiting = facts.coverUnknown = false;
        }
    }

    void finger() {
        if (facts.touchDevice && answers) {
            hidden = false;
            erhai_osk_touched(&ours, true);
        }
        tell();
        settle();
    }

    // There is a keyboard on the screen: the system's is on, or the window of ours is seen.
    bool typing() const {
        return system == ERHAI_OSK_ON || (facts.touchDevice && answers && ours.up && shows);
    }

    void check() const {
        if (locked && system == ERHAI_OSK_ON && facts.touchDevice && answers) assert(!ours.up);
        // Without a real keyboard there is one, unless it was hidden just now. Beside one it stays out of the way.
        if (locked && !facts.keyboard && !hidden) assert(typing());
        // With one, or hidden: a finger brings it.
        Tablet touched = *this;
        touched.finger();
        if (locked) assert(touched.typing());
    }

    void step(unsigned what) {
        switch (what) {
            case 0: finger(); break;
            case 1:  // the hide key
                if (!(ours.up && shows && facts.touchDevice && answers && locked)) return;
                hidden = true;
                erhai_osk_put(&ours, false, false);
                tell();
                break;
            case 2:  // the screenshot keys
                hidden = false;
                facts.asked = facts.asked == ERHAI_OSK_SYSTEM ? ERHAI_OSK_UP : ERHAI_OSK_SYSTEM;
                break;
            case 3:  // a keyboard comes or goes
                hidden = false;
                facts.keyboard = !facts.keyboard;
                facts.cover = false;
                break;
            case 4:  // ErhaiTouchKeyboard ends, or starts
                facts.touchDevice = !facts.touchDevice;
                facts.waiting = false;
                if (facts.touchDevice) mode = 0, ours = {};
                break;
            case 5:  // the display wakes, and the window comes before the lock screen no more, or again
                shows = !shows;
                tell();
                break;
            case 6:  // unlocked, with the focus in a text, and locked again
                hidden = false;
                locked = word = !locked;
                session = false;
                break;
            case 7:  // another user's session was in front, which ends with loginwindow's word that this one is unlocked
                word = false;
                session = locked;
                break;
        }
        const bool up = ours.up;
        settle();
        // A keyboard that connects by itself does not take away what is typed on.
        if (what == 3 && locked && up && facts.keyboard && facts.touchDevice && answers && shows) assert(ours.up);
        // Unlocking raises nothing.
        if (what == 6 && !locked && facts.touchDevice && answers) assert(!ours.up);
    }

    void explore(unsigned depth) const {
        check();
        for (unsigned what = 0; depth && what < 8; ++what) {
            Tablet next = *this;
            next.step(what);
            next.explore(depth - 1);
        }
    }
};

// Nobody is locked out (#1138): through every order of what can happen at a locked screen, whatever is believed of a real keyboard.
static void testLocked() {
    for (unsigned bits = 0; bits < 64; ++bits) {
        Tablet tablet = {bool(bits & 1), bool(bits & 2)};
        // As the desktop left it.
        tablet.ours.mode = ERHAI_OSK_AUTO;
        tablet.ours.up = tablet.ours.text = bits & 4;
        tablet.facts.keyboard = tablet.facts.cover = bits & 8;
        tablet.facts.coverUnknown = bits & 16;
        tablet.facts.touchDevice = bits & 32;
        tablet.settle();
        // A keyboard that is there keeps ours down, and the system's too while ours waits for a finger.
        if (tablet.facts.keyboard && tablet.facts.touchDevice && tablet.answers) assert(!tablet.ours.up && tablet.system == ERHAI_OSK_OFF);
        tablet.explore(4);
    }
    // The window goes behind the lock screen without anything else happening: the next finger finds out.
    Tablet tablet = {true, true};
    tablet.facts.touchDevice = true;
    tablet.settle();
    assert(tablet.system == ERHAI_OSK_OFF && tablet.typing());
    tablet.shows = false;
    tablet.finger();
    assert(tablet.system == ERHAI_OSK_ON);
    // An answer to an earlier mode asks for nothing.
    uint64_t seen = 16 | ERHAI_OSK_FINGER;
    assert(erhai_osk_heard(ERHAI_OSK_NOTHING, seen, 8 | ERHAI_OSK_ALWAYS, &seen) == ERHAI_OSK_NOTHING);
    assert(seen == (16 | ERHAI_OSK_FINGER));
}

static void testLoginKeyboards() {
    for (const bool cover : {false, true}) {
        Tablet tablet = {true, true};
        tablet.facts.touchDevice = true;
        tablet.settle();
        assert(tablet.ours.up);
        erhai_osk_typed(&tablet.ours);  // only a program can have typed
        assert(tablet.ours.up);
        // Do not reset the window or release a finger holding Shift as the keyboard comes or goes.
        const unsigned finger = tablet.ours.finger;
        tablet.facts.keyboard = true;
        tablet.facts.cover = cover;
        tablet.decide();
        assert(!erhai_osk_set_mode(&tablet.ours, tablet.mode));
        assert(tablet.ours.finger == finger);
        tablet.settle();
        assert(tablet.ours.up && tablet.ours.mode == ERHAI_OSK_UNTIL_KEY && tablet.system == ERHAI_OSK_OFF);
        tablet.ours.real = cover;  // the desktop may already have seen a real key
        // A key from before the lock, our own report, then the key that told the Bluetooth cover it was in use.
        const double key = tablet.time - 0.5;
        assert(!erhai_osk_real_key(&tablet.ours, key - 1, 0, 0));
        assert(!erhai_osk_real_key(&tablet.ours, key, key, 0));
        assert(erhai_osk_real_key(&tablet.ours, key, 0, 0));
        erhai_osk_typed(&tablet.ours);
        assert(!tablet.ours.up && tablet.ours.real == cover);
        tablet.tell();
        tablet.settle();
        assert(!tablet.ours.up && tablet.system == ERHAI_OSK_OFF);
        // Disconnect and reconnect. Neither that key nor one typed while ours was down should lower it again.
        Tablet again = tablet;
        again.step(3);
        again.step(3);
        assert(again.ours.up && !erhai_osk_real_key(&again.ours, key, 0, 0));
        assert(!erhai_osk_real_key(&again.ours, tablet.time + 0.5, 0, 0));
        assert(erhai_osk_real_key(&again.ours, again.time + 0.5, 0, 0));
        tablet.finger();
        assert(tablet.ours.up && tablet.system == ERHAI_OSK_OFF);
        // The hide request has reached erhai-osk, but the finger beats the reply back to us.
        assert(erhai_osk_real_key(&tablet.ours, tablet.time - 0.1, 0, tablet.time - 0.2));
        erhai_osk_typed(&tablet.ours);
        tablet.tell();
        tablet.decide();
        assert((tablet.mode & ERHAI_OSK_MODE_BITS) == ERHAI_OSK_FINGER);
        erhai_osk_touched(&tablet.ours, true);
        tablet.tell();
        tablet.settle();
        assert(tablet.ours.up && tablet.system == ERHAI_OSK_OFF);
        // A finger immediately after the key: only the last answer may reach erhai-osk.
        erhai_osk_typed(&tablet.ours);
        erhai_osk_touched(&tablet.ours, true);
        tablet.tell();
        assert(!erhai_osk_real_key(&tablet.ours, tablet.time, 0, tablet.time + 0.1));
        tablet.facts.cover = tablet.facts.keyboard = false;
        tablet.decide();
        assert(!erhai_osk_set_mode(&tablet.ours, tablet.mode));
        tablet.settle();
        assert(tablet.ours.up && tablet.ours.mode == ERHAI_OSK_ALWAYS);
    }

    Tablet starting = {true, true};
    starting.facts.waiting = true;
    starting.decide();
    assert(starting.system == ERHAI_OSK_LEAVE);
    starting.settle();
    assert(starting.system == ERHAI_OSK_ON);
    starting.step(4);  // the device comes late
    assert(starting.ours.up && starting.system == ERHAI_OSK_OFF);
    starting.facts.switchControl = true;
    starting.settle();
    assert(!starting.ours.up && starting.system == ERHAI_OSK_LEAVE);

    Tablet late = {true, false};
    late.facts.touchDevice = true;
    late.decide();
    const uint64_t first = late.mode;
    assert(late.facts.waiting && late.system == ERHAI_OSK_OFF);
    late.facts.waiting = false;
    assert(erhai_osk_still_asked(late.facts, first, false) == ERHAI_OSK_NOTHING);  // no substitute available
    late.settle();
    assert(late.system == ERHAI_OSK_ON && (late.mode & ERHAI_OSK_MODE_BITS) == ERHAI_OSK_AWAY);
    late.answers = true;
    late.step(4);
    late.step(4);  // a replacement cannot come up beside the system keyboard either
    late.settle();
    assert(!late.ours.up && late.system == ERHAI_OSK_ON);
    late.step(2);
    assert(late.ours.up && late.system == ERHAI_OSK_OFF && late.mode != first);
    late.facts.asked = erhai_osk_heard(late.facts.asked, late.mode, first, &late.answer);
    late.decide();
    assert(late.facts.touchSeen && late.system == ERHAI_OSK_OFF);
    late.shows = false;  // a report about this window does count
    late.tell();
    late.settle();
    assert(!late.ours.up && late.system == ERHAI_OSK_ON);
}

static void testRise() {
    ErhaiOskRise k = {};
    // Nothing but a finger raises it on a desktop: not the cover coming off, a Bluetooth keyboard going to sleep, or the unlocking
    // of the screen.
    for (const auto before : {ERHAI_OSK_AWAY, ERHAI_OSK_COVERED, ERHAI_OSK_BESIDE, ERHAI_OSK_FINGER, ERHAI_OSK_ALWAYS}) {
        erhai_osk_set_mode(&k, before);
        erhai_osk_set_mode(&k, ERHAI_OSK_AUTO);
        assert(!k.up);
    }
    // For a text it goes with the text. Without one, by its icon, it stays until there was one.
    erhai_osk_put(&k, true, true);
    erhai_osk_left(&k);
    assert(!k.up);
    erhai_osk_put(&k, true, false);
    erhai_osk_left(&k);
    assert(k.up);
    erhai_osk_touched(&k, true);
    erhai_osk_tapped(&k, k.finger);
    erhai_osk_left(&k);
    assert(!k.up);
    // The hide key is the last word on its finger (#1160), as are the next finger and a real keyboard. An answer may come late.
    for (const auto after : {+[](ErhaiOskRise *r) { erhai_osk_touched(r, true); }, +[](ErhaiOskRise *r) { erhai_osk_put(r, false, false); },
                             +[](ErhaiOskRise *r) { erhai_osk_set_mode(r, ERHAI_OSK_COVERED); }, +[](ErhaiOskRise *r) { erhai_osk_unwatch(r, r->finger); }}) {
        erhai_osk_set_mode(&k, ERHAI_OSK_AUTO);
        erhai_osk_put(&k, false, false);
        erhai_osk_touched(&k, true);
        const unsigned finger = k.finger;
        after(&k);
        const bool same = k.finger == finger;
        erhai_osk_tapped(&k, finger);
        assert(k.up == same);
    }
    // The end of an earlier finger's time is not that of the last one.
    erhai_osk_touched(&k, true);
    erhai_osk_unwatch(&k, k.finger - 1);
    assert(k.watched);
    erhai_osk_touched(&k, false);   // two of them, or the preference is off
    assert(!k.watched);
}

// A tap on a line of a field whose box, caret and window the application tells, to change one thing of.
static ErhaiOskLook tapped() {
    ErhaiOskLook now = {};
    now.fingers = 1;
    now.x = 300;
    now.y = 115;
    now.after = 0.25;
    now.text = now.same = now.here = true;
    now.caret = now.before = {110, 107, 1, 16};
    now.focus = ERHAI_OSK_FIELD;
    now.box = {100, 100, 400, 30};
    return now;
}

static bool raises(const ErhaiOskLook &now) {
    return erhai_osk_tap(&now) == ERHAI_OSK_TAPS && erhai_osk_in_text(&now);
}

static void testLook() {
    const auto with = [](auto change) { ErhaiOskLook now = tapped(); change(now); return raises(now); };
    assert(raises(tapped()));
    // A tap: one finger, lifted where it came down (#1129), and not a press.
    assert(!with([](auto &n) { n.fingers = 2; }) && !with([](auto &n) { n.fingers = 0; }));
    assert(!with([](auto &n) { n.moved = 11; }) && !with([](auto &n) { n.down = true; }));
    ErhaiOskLook held = tapped();
    held.down = true;
    assert(erhai_osk_tap(&held) == ERHAI_OSK_NOT_YET);
    held.after = 0.6;
    assert(erhai_osk_tap(&held) == ERHAI_OSK_NO_TAP);
    // In what takes text, on the window of the field, and on nothing over it.
    assert(!with([](auto &n) { n.text = false; }) && !with([](auto &n) { n.here = false; }) && !with([](auto &n) { n.covered = true; }));
    // Beside a field, however near the caret: its label, the title above a page. A low field has the room of a finger.
    for (double y = 0; y < 300; ++y) {
        assert(with([y](auto &n) { n.y = y; }) == (y >= 93 && y <= 137));
        assert(with([y](auto &n) { n.y = y; n.box.height = 100; }) == (y >= 100 && y <= 200));
    }
    assert(!with([](auto &n) { n.x = 99; }) && !with([](auto &n) { n.x = 501; }));
    // The caret is not told by some password fields.
    assert(with([](auto &n) { n.caret = n.before = {}; }));

    // The boxes of xterm.js and Monaco, which draw the text themselves, and no box: by the caret, once it is where the tap put it.
    const auto untold = [](auto &n) { n.focus = ERHAI_OSK_UNTOLD; n.box = {}; };
    for (const ErhaiOskRect box : {ErhaiOskRect{}, ErhaiOskRect{300, 110, 1, 16}, ErhaiOskRect{300, 110, 300, 1}})
        assert(with([box](auto &n) { n.box = box; n.x = 112; }) && !with([box](auto &n) { n.box = box; }));
    assert(with([&](auto &n) { untold(n); n.x = 112; }) && !with([&](auto &n) { untold(n); n.x = 112; n.after = 0.1; }));
    // The tap brought the caret to its line, or the focus to this text; or changed nothing with the pointer for text there (#1142).
    assert(with([&](auto &n) { untold(n); n.before.y = 300; }) && with([&](auto &n) { untold(n); n.same = false; }));
    assert(!with([&](auto &n) { untold(n); n.before.y = 300; n.y = 200; n.beam = true; }));
    assert(!with(untold) && with([&](auto &n) { untold(n); n.beam = true; n.y = 600; }));
    assert(!with([&](auto &n) { untold(n); n.same = false; n.caret = {}; }));
    assert(with([&](auto &n) { untold(n); n.same = false; n.y = 600; n.beam = true; }));
    // A page that has the focus itself may not have told yet that nothing in it takes text.
    const auto page = [](auto &n) { n.focus = ERHAI_OSK_PAGE; n.x = 112; };
    assert(!with(page) && with([&](auto &n) { page(n); n.after = 0.6; }));
}

// The recorded taps, each judged at the times it was looked at.
static void testTaps(const char *path) {
    std::ifstream file(path);
    std::string line, name;
    ErhaiOskRise k = {};
    double x = 0, y = 0;
    bool wanted = false;
    unsigned taps = 0;
    const auto end = [&] {
        if (!name.empty() && k.up != wanted) {
            fprintf(stderr, "%s: %s\n", name.c_str(), k.up ? "raises the keyboard" : "does not raise the keyboard");
            assert(false);
        }
    };
    erhai_osk_set_mode(&k, ERHAI_OSK_AUTO);
    while (std::getline(file, line)) {
        std::istringstream in(line);
        std::string word;
        if (line[0] == '#') continue;
        if (line[0] == 't') {
            end();
            in >> word >> wanted >> x >> y;
            std::getline(in, name);
            erhai_osk_put(&k, false, false);
            erhai_osk_touched(&k, true);
            ++taps;
            continue;
        }
        ErhaiOskLook now = {};
        now.fingers = 1;
        now.x = x;
        now.y = y;
        ErhaiOskRect &c = now.caret, &b = now.box;
        in >> now.after >> now.down >> now.text >> now.same >> c.x >> c.y >> c.width >> c.height >> now.beam >> word >>
            b.x >> b.y >> b.width >> b.height >> now.here >> now.covered;
        assert(in);
        static ErhaiOskRect before;
        if (now.after == 0) before = c;
        now.before = before;
        now.focus = word == "field" ? ERHAI_OSK_FIELD : word == "page" ? ERHAI_OSK_PAGE : ERHAI_OSK_UNTOLD;
        if (raises(now)) erhai_osk_tapped(&k, k.finger);
    }
    end();
    assert(taps == 63);
}

// The system's keyboard through SEQUENCE: what is wanted, whether the preference is on, whether Assistive Control is
// running, and whether UAVirtualKeyboardSetEnabled has to be called.
struct Step {
    ErhaiOskState wanted;
    bool enabled, running, switches;
};

static void testSystemKeyboard() {
    const Step sequence[] = {
        {ERHAI_OSK_OFF, true, true, true},     // at startup with a keyboard attached, still on from the last session
        {ERHAI_OSK_OFF, true, true, false},    // the user opened it
        {ERHAI_OSK_OFF, false, false, false},  // and closed it
        {ERHAI_OSK_ON, false, false, true},    // the only way to type: neither preference nor process is on
        {ERHAI_OSK_ON, true, true, false},     // both preference and Assistive Control are now on
        {ERHAI_OSK_ON, true, false, true},     // virtualKeyboardOnOff is true (seeded or process exited), Assistive Control not running
        {ERHAI_OSK_ON, false, true, true},     // preference cleared while process still lingers
        {ERHAI_OSK_ON, false, false, true},    // the user closed it: it comes back
        {ERHAI_OSK_OFF, true, false, true},    // touch or physical keyboard arrives while preference is true and process not running
        {ERHAI_OSK_ON, true, true, false},     // back to system keyboard already running
        {ERHAI_OSK_OFF, false, true, true},    // touch or physical keyboard arrives while process lingers with preference already false
        {ERHAI_OSK_LEAVE, false, false, false},// Switch Control is on
        {ERHAI_OSK_LEAVE, true, false, false},
        {ERHAI_OSK_LEAVE, false, true, false},
        {ERHAI_OSK_LEAVE, true, true, false},
        {ERHAI_OSK_ON, false, false, true},
    };
    ErhaiOskState last = ERHAI_OSK_LEAVE;
    for (const Step &step : sequence)
        assert(erhai_osk_switches(&last, step.wanted, step.enabled, step.running, false) == step.switches);

    // At login the setting or process may come late even though we already asked for OFF.
    for (const auto prev : {ERHAI_OSK_LEAVE, ERHAI_OSK_ON, ERHAI_OSK_OFF}) {
        for (const auto wanted : {ERHAI_OSK_LEAVE, ERHAI_OSK_ON, ERHAI_OSK_OFF}) {
            for (const bool enabled : {false, true}) {
                for (const bool running : {false, true}) {
                    ErhaiOskState st = prev;
                    const bool wantSwitch = wanted == ERHAI_OSK_ON
                                                ? !(enabled && running)
                                                : (wanted == ERHAI_OSK_OFF && prev != ERHAI_OSK_OFF && (enabled || running));
                    assert(erhai_osk_switches(&st, wanted, enabled, running, false) == wantSwitch);
                    assert(st == wanted);
                    st = prev;
                    const bool late = wanted == ERHAI_OSK_OFF && (enabled || running);
                    assert(erhai_osk_switches(&st, wanted, enabled, running, true) == (late || wantSwitch));
                    assert(st == wanted);
                }
            }
        }
    }
}

int main(int, char **argv) {
    testDeviceClassification();
    testLetters();
    testDesktop();
    testLocked();
    testLoginKeyboards();
    testHands();
    testRise();
    testLook();
    testTaps(argv[1]);
    testSystemKeyboard();
    std::puts("osk policy PASS");
    return 0;
}
