// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host checks for ErhaiVKeyboard packet encoding, keycode mapping, and layouts.
#include "../VKeyLayout.h"
#include "../VKeyTypes.h"
#include <assert.h>
#include <stdio.h>

static void testPackets(void) {
    uint8_t pkt[12];
    const uint8_t keys[6] = {VHID_A, VHID_B, 0, 0, 0, 0};
    vkey_encode_keys(VKEY_MOD_LSHIFT, keys, pkt);
    assert(pkt[0] == 0x07 && pkt[1] == 0x11 && pkt[2] == VKEY_MOD_LSHIFT);
    assert(pkt[3] == VHID_A && pkt[4] == VHID_B);
    assert(pkt[11] == (uint8_t)(VKEY_MOD_LSHIFT ^ VHID_A ^ VHID_B ^ 0x4cu));

    vkey_encode_consumer(VCON_VOL_UP, pkt);
    assert(pkt[0] == 0x07 && pkt[1] == 0x12 && pkt[9] == 0xe9 && pkt[10] == 0x00);
    assert(pkt[11] == (uint8_t)(0xe9u ^ 0x4fu));

    vkey_encode_clear(pkt);
    assert(pkt[0] == 0x07 && pkt[1] == 0x13 && pkt[11] == 0x4e);

    assert(vkey_hid_to_cgkeycode(VHID_A) == 0x00);
    assert(vkey_hid_to_cgkeycode(VHID_RETURN) == 0x24);
    assert(vkey_hid_to_cgkeycode(VHID_TAB) == 0x30);
    assert(vkey_hid_to_cgkeycode(VHID_SPACE) == 0x31);
    assert(vkey_hid_to_cgkeycode(VHID_BACKSPACE) == 0x33);
}

static void testLayouts(void) {
    VKeyLayout l;
    const VKeyMode modes[3] = {VKeyModeDocked, VKeyModeFloating, VKeyModeSplit};
    const VKeyLayer layers[3] = {VKeyLayerABC, VKeyLayer123, VKeyLayerSym};
    const VKeyShortcutPage pages[3] = {VKeyShortcutEdit, VKeyShortcutTerm, VKeyShortcutFn};

    for (int m = 0; m < 3; ++m) {
        int sides = modes[m] == VKeyModeSplit ? 2 : 1;
        float w = modes[m] == VKeyModeDocked ? 1200.0f : modes[m] == VKeyModeFloating ? 600.0f : 400.0f;
        float h = 280.0f;
        for (int s = 0; s < sides; ++s) {
            for (int ly = 0; ly < 3; ++ly) {
                for (int pg = 0; pg < 3; ++pg) {
                    vkey_build_layout(modes[m], s, layers[ly], pages[pg],
                                      w, h, 8.0f, 6.0f, 5.0f, 5.0f, &l);
                    assert(l.count > 10 && l.count <= VKEY_MAX_KEYS);
                    assert(l.rowCount == 5);
                    for (size_t i = 0; i < l.count; ++i) {
                        const VKeyItem *it = &l.items[i];
                        assert(it->w > 5.0f && it->h > 5.0f);
                        assert(it->x >= 0.0f && it->x + it->w <= w + 0.5f);
                        assert(it->y >= 0.0f && it->y + it->h <= h + 0.5f);
                        int hit = vkey_hit_test(&l, it->x + it->w * 0.5f, it->y + it->h * 0.5f);
                        assert(hit == (int)i);
                    }
                }
            }
        }
    }

    // Every mode/layer must expose an actionable Tab key.
    for (int m = 0; m < 3; ++m) {
        int sides = modes[m] == VKeyModeSplit ? 2 : 1;
        float w = modes[m] == VKeyModeDocked ? 1200.0f : modes[m] == VKeyModeFloating ? 600.0f : 400.0f;
        for (int ly = 0; ly < 3; ++ly) {
            int found = 0;
            for (int s = 0; s < sides; ++s) {
                vkey_build_layout(modes[m], s, layers[ly], VKeyShortcutEdit,
                                  w, 280.0f, 8.0f, 6.0f, 5.0f, 5.0f, &l);
                for (size_t i = 0; i < l.count; ++i) {
                    const VKeySpec *sp = &l.items[i].spec;
                    if ((sp->kind == VKeyKindAction || sp->kind == VKeyKindShortcut) &&
                        sp->hid == VHID_TAB) {
                        assert(sp->kind == VKeyKindAction && sp->sfSymbol != NULL);
                        found++;
                    }
                }
            }
            assert(found >= 1);
        }
    }
}

int main(void) {
    testPackets();
    testLayouts();
    puts("vkeyboard packets and layouts PASS");
    return 0;
}
