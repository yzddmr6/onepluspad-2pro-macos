// SPDX-License-Identifier: BSD-2-Clause-Patent
// Key layout definitions for Docked, Floating, and Split modes across ABC, 123,
// and #+= layers, plus 3 shortcut bar pages (Edit, Terminal, Fn).
#include "VKeyLayout.h"
#include <string.h>

typedef struct {
    VKeySpec keys[VKEY_MAX_COLS];
    size_t count;
    float heightWeight;
} RowBuf;

static void row_push(RowBuf *r, VKeySpec s) {
    if (r->count < VKEY_MAX_COLS) r->keys[r->count++] = s;
}

static const char *symbol_for_hid(uint8_t hid) {
    switch (hid) {
    case VHID_BACKSPACE: return "delete.left";
    case VHID_DELETE: return "delete.right";
    case VHID_RETURN: return "return";
    case VHID_TAB: return "arrow.right.to.line";
    case VHID_ESC: return "escape";
    case VHID_LEFT: return "chevron.left";
    case VHID_RIGHT: return "chevron.right";
    case VHID_UP: return "chevron.up";
    case VHID_DOWN: return "chevron.down";
    case VHID_CAPSLOCK: return "capslock";
    default: return NULL;
    }
}

static const char *symbol_for_mod(uint8_t modBit) {
    if (modBit & (VKEY_MOD_LSHIFT | VKEY_MOD_RSHIFT)) return "shift";
    if (modBit & (VKEY_MOD_LCTRL | VKEY_MOD_RCTRL)) return "control";
    if (modBit & (VKEY_MOD_LALT | VKEY_MOD_RALT)) return "option";
    if (modBit & (VKEY_MOD_LGUI | VKEY_MOD_RGUI)) return "command";
    return NULL;
}

static const char *symbol_for_consumer(uint16_t usage) {
    switch (usage) {
    case VCON_MUTE: return "speaker.slash.fill";
    case VCON_VOL_DN: return "speaker.wave.1.fill";
    case VCON_VOL_UP: return "speaker.wave.3.fill";
    case VCON_PLAY: return "playpause.fill";
    case VCON_PREV: return "backward.fill";
    case VCON_NEXT: return "forward.fill";
    case VCON_BRI_DN: return "sun.min.fill";
    case VCON_BRI_UP: return "sun.max.fill";
    default: return NULL;
    }
}

static VKeySpec K_CH(const char *lo, const char *hi, const char *fl,
                     uint8_t hid, uint8_t mods, uint8_t fhid, uint8_t fmods, float w) {
    VKeySpec s = {lo, hi, fl, NULL, VKeyKindChar, hid, mods, fhid, fmods, 0, 0, false, w};
    return s;
}

static VKeySpec K_ACT(const char *lbl, uint8_t hid, uint8_t mods, bool rep, float w) {
    VKeySpec s = {lbl, NULL, NULL, symbol_for_hid(hid), VKeyKindAction, hid, mods, 0, 0, 0, 0, rep, w};
    return s;
}

static VKeySpec K_SPC(float w) {
    VKeySpec s = {"space", NULL, NULL, NULL, VKeyKindSpace, VHID_SPACE, 0, 0, 0, 0, 0, true, w};
    return s;
}

static VKeySpec K_MOD(const char *lbl, uint8_t modBit, float w) {
    VKeySpec s = {lbl, NULL, NULL, symbol_for_mod(modBit), VKeyKindModifier, 0, 0, 0, 0, 0, modBit, false, w};
    return s;
}

static VKeySpec K_CAPS(float w) {
    VKeySpec s = {"Caps", NULL, NULL, "capslock", VKeyKindCaps, VHID_CAPSLOCK, 0, 0, 0, 0, 0, false, w};
    return s;
}

static VKeySpec K_LAY(const char *lbl, VKeyLayer target, float w) {
    VKeySpec s = {lbl, NULL, NULL, NULL, VKeyKindLayer, 0, 0, 0, 0, 0, (uint8_t)target, false, w};
    return s;
}

static VKeySpec K_GLOBE(float w) {
    VKeySpec s = {"EN", NULL, NULL, "globe", VKeyKindGlobe, 0, 0, 0, 0, 0, 0, false, w};
    return s;
}

static VKeySpec K_SC(const char *lbl, uint8_t hid, uint8_t mods, float w) {
    VKeySpec s = {lbl, NULL, NULL, symbol_for_hid(hid), VKeyKindShortcut, hid, mods, 0, 0, 0, 0, false, w};
    return s;
}

static VKeySpec K_SCS(const char *lbl, const char *sym, uint8_t hid, uint8_t mods, float w) {
    VKeySpec s = {lbl, NULL, NULL, sym, VKeyKindShortcut, hid, mods, 0, 0, 0, 0, false, w};
    return s;
}

static VKeySpec K_CON(const char *lbl, uint16_t usage, float w) {
    VKeySpec s = {lbl, NULL, NULL, symbol_for_consumer(usage), VKeyKindShortcut, 0, 0, 0, 0, usage, 0, false, w};
    return s;
}

static VKeySpec K_PAGE(VKeyShortcutPage cur, float w) {
    const char *lbl = cur == VKeyShortcutEdit ? "编辑" : cur == VKeyShortcutTerm ? "终端" : "Fn";
    const char *sym = cur == VKeyShortcutEdit ? "slider.horizontal.3"
                    : cur == VKeyShortcutTerm ? "terminal" : "function";
    VKeyShortcutPage next = (VKeyShortcutPage)((cur + 1) % 3);
    VKeySpec s = {lbl, NULL, NULL, sym, VKeyKindPage, 0, 0, 0, 0, 0, (uint8_t)next, false, w};
    return s;
}

static VKeySpec K_MODE(VKeyMode cur, float w) {
    const char *lbl = cur == VKeyModeDocked ? "悬浮" : cur == VKeyModeFloating ? "分隔" : "停靠";
    const char *sym = cur == VKeyModeDocked ? "pip"
                    : cur == VKeyModeFloating ? "rectangle.split.2x1" : "dock.rectangle";
    VKeySpec s = {lbl, NULL, NULL, sym, VKeyKindMode, 0, 0, 0, 0, 0, 0, false, w};
    return s;
}

static VKeySpec K_HIDE(float w) {
    VKeySpec s = {"隐藏", NULL, NULL, "keyboard.chevron.compact.down", VKeyKindDismiss, 0, 0, 0, 0, 0, 0, false, w};
    return s;
}

static VKeySpec K_GAP(float w) {
    VKeySpec s = {NULL, NULL, NULL, NULL, VKeyKindSpacer, 0, 0, 0, 0, 0, 0, false, w};
    return s;
}

static void build_shortcut_row(RowBuf *r, VKeyMode mode, VKeyShortcutPage page, bool compact) {
    r->heightWeight = 0.68f;
    row_push(r, K_PAGE(page, 1.15f));
    if (page == VKeyShortcutEdit) {
        row_push(r, K_SC("esc", VHID_ESC, 0, 0.9f));
        row_push(r, K_SCS("撤销", "arrow.uturn.backward", VHID_Z, VKEY_MOD_LGUI, 0.95f));
        row_push(r, K_SCS("重做", "arrow.uturn.forward", VHID_Z, VKEY_MOD_LGUI | VKEY_MOD_LSHIFT, 0.95f));
        row_push(r, K_SCS("剪切", "scissors", VHID_X, VKEY_MOD_LGUI, 0.95f));
        row_push(r, K_SCS("复制", "doc.on.doc", VHID_C, VKEY_MOD_LGUI, 0.95f));
        row_push(r, K_SCS("粘贴", "doc.on.clipboard", VHID_V, VKEY_MOD_LGUI, 0.95f));
        if (!compact) {
            row_push(r, K_SCS("全选", "selection.pin.in.out", VHID_A, VKEY_MOD_LGUI, 0.95f));
            row_push(r, K_SCS("查找", "magnifyingglass", VHID_F, VKEY_MOD_LGUI, 0.95f));
            row_push(r, K_SCS("保存", "square.and.arrow.down", VHID_S, VKEY_MOD_LGUI, 0.95f));
            row_push(r, K_SCS("截图", "camera.viewfinder", VHID_4, VKEY_MOD_LGUI | VKEY_MOD_LSHIFT, 0.95f));
        }
    } else if (page == VKeyShortcutTerm) {
        row_push(r, K_SC("esc", VHID_ESC, 0, 0.85f));
        row_push(r, K_SC("^C", VHID_C, VKEY_MOD_LCTRL, 0.85f));
        row_push(r, K_SC("^D", VHID_D, VKEY_MOD_LCTRL, 0.85f));
        row_push(r, K_SC("^L", VHID_L, VKEY_MOD_LCTRL, 0.85f));
        row_push(r, K_SC("^R", VHID_R, VKEY_MOD_LCTRL, 0.85f));
        row_push(r, K_SC("|", VHID_BACKSLASH, VKEY_MOD_LSHIFT, 0.7f));
        row_push(r, K_SC("~", VHID_GRAVE, VKEY_MOD_LSHIFT, 0.7f));
        row_push(r, K_SC("/", VHID_SLASH, 0, 0.7f));
        row_push(r, K_SC("-", VHID_MINUS, 0, 0.7f));
        if (!compact) {
            row_push(r, K_SC("^A", VHID_A, VKEY_MOD_LCTRL, 0.8f));
            row_push(r, K_SC("^E", VHID_E, VKEY_MOD_LCTRL, 0.8f));
            row_push(r, K_SC("Home", VHID_HOME, 0, 1.0f));
            row_push(r, K_SC("End", VHID_END, 0, 0.9f));
        }
    } else {
        if (compact) {
            row_push(r, K_SC("F1", VHID_F1, 0, 0.8f));
            row_push(r, K_SC("F2", VHID_F2, 0, 0.8f));
            row_push(r, K_SC("F5", VHID_F5, 0, 0.8f));
            row_push(r, K_SC("F12", VHID_F12, 0, 0.85f));
            row_push(r, K_SC("Del", VHID_DELETE, 0, 0.9f));
            row_push(r, K_CON("🔉", VCON_VOL_DN, 0.85f));
            row_push(r, K_CON("🔊", VCON_VOL_UP, 0.85f));
        } else {
            static const char *fn[12] = {"F1","F2","F3","F4","F5","F6","F7","F8","F9","F10","F11","F12"};
            for (unsigned i = 0; i < 12; ++i) row_push(r, K_SC(fn[i], (uint8_t)(VHID_F1 + i), 0, 0.78f));
            row_push(r, K_SC("Del", VHID_DELETE, 0, 0.9f));
        }
    }
    row_push(r, K_GLOBE(1.05f));
    row_push(r, K_MODE(mode, 1.0f));
    row_push(r, K_HIDE(0.95f));
}

static void build_docked(RowBuf rows[VKEY_MAX_ROWS], size_t *rc, VKeyLayer layer, VKeyShortcutPage page) {
    *rc = 5;
    for (size_t i = 0; i < 5; ++i) rows[i].heightWeight = 1.0f;
    build_shortcut_row(&rows[0], VKeyModeDocked, page, false);

    if (layer == VKeyLayerABC) {
        row_push(&rows[1], K_ACT("tab", VHID_TAB, 0, false, 1.3f));
        row_push(&rows[1], K_CH("q","Q","1", VHID_Q,0, VHID_1,0, 1.0f));
        row_push(&rows[1], K_CH("w","W","2", VHID_W,0, VHID_2,0, 1.0f));
        row_push(&rows[1], K_CH("e","E","3", VHID_E,0, VHID_3,0, 1.0f));
        row_push(&rows[1], K_CH("r","R","4", VHID_R,0, VHID_4,0, 1.0f));
        row_push(&rows[1], K_CH("t","T","5", VHID_T,0, VHID_5,0, 1.0f));
        row_push(&rows[1], K_CH("y","Y","6", VHID_Y,0, VHID_6,0, 1.0f));
        row_push(&rows[1], K_CH("u","U","7", VHID_U,0, VHID_7,0, 1.0f));
        row_push(&rows[1], K_CH("i","I","8", VHID_I,0, VHID_8,0, 1.0f));
        row_push(&rows[1], K_CH("o","O","9", VHID_O,0, VHID_9,0, 1.0f));
        row_push(&rows[1], K_CH("p","P","0", VHID_P,0, VHID_0,0, 1.0f));
        row_push(&rows[1], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.5f));

        row_push(&rows[2], K_CAPS(1.6f));
        row_push(&rows[2], K_CH("a","A","@", VHID_A,0, VHID_2,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("s","S","#", VHID_S,0, VHID_3,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("d","D","$", VHID_D,0, VHID_4,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("f","F","&", VHID_F,0, VHID_7,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("g","G","*", VHID_G,0, VHID_8,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("h","H","(", VHID_H,0, VHID_9,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("j","J",")", VHID_J,0, VHID_0,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("k","K","'", VHID_K,0, VHID_QUOTE,0, 1.0f));
        row_push(&rows[2], K_CH("l","L","\"", VHID_L,0, VHID_QUOTE,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH(";",":",":", VHID_SEMICOLON,0, VHID_SEMICOLON,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_ACT("return", VHID_RETURN, 0, false, 1.85f));

        row_push(&rows[3], K_MOD("⇧", VKEY_MOD_LSHIFT, 1.9f));
        row_push(&rows[3], K_CH("z","Z","%", VHID_Z,0, VHID_5,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_CH("x","X","-", VHID_X,0, VHID_MINUS,0, 1.0f));
        row_push(&rows[3], K_CH("c","C","+", VHID_C,0, VHID_EQUAL,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_CH("v","V","=", VHID_V,0, VHID_EQUAL,0, 1.0f));
        row_push(&rows[3], K_CH("b","B","/", VHID_B,0, VHID_SLASH,0, 1.0f));
        row_push(&rows[3], K_CH("n","N","_", VHID_N,0, VHID_MINUS,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_CH("m","M",":", VHID_M,0, VHID_SEMICOLON,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_CH(",","<","!", VHID_COMMA,0, VHID_1,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_CH(".",">","?", VHID_DOT,0, VHID_SLASH,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_CH("'","\"","~", VHID_QUOTE,0, VHID_GRAVE,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_MOD("⇧", VKEY_MOD_RSHIFT, 1.9f));
    } else if (layer == VKeyLayer123) {
        row_push(&rows[1], K_ACT("tab", VHID_TAB, 0, false, 1.3f));
        static const char *nums[10] = {"1","2","3","4","5","6","7","8","9","0"};
        static const char *sh[10] = {"!","@","#","$","%","^","&","*","(",")"};
        for (unsigned i = 0; i < 10; ++i)
            row_push(&rows[1], K_CH(nums[i], sh[i], sh[i], (uint8_t)(VHID_1 + i), 0,
                                    (uint8_t)(VHID_1 + i), VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[1], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.5f));

        row_push(&rows[2], K_LAY("#+=", VKeyLayerSym, 1.6f));
        row_push(&rows[2], K_CH("@",NULL,NULL, VHID_2,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("#",NULL,NULL, VHID_3,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("$",NULL,NULL, VHID_4,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("&",NULL,NULL, VHID_7,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("*",NULL,NULL, VHID_8,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("(",NULL,NULL, VHID_9,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH(")",NULL,NULL, VHID_0,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("'",NULL,NULL, VHID_QUOTE,0, 0,0, 1.0f));
        row_push(&rows[2], K_CH("\"",NULL,NULL, VHID_QUOTE,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("-",NULL,"_", VHID_MINUS,0, VHID_MINUS,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_ACT("return", VHID_RETURN, 0, false, 1.85f));

        row_push(&rows[3], K_LAY("#+=", VKeyLayerSym, 1.9f));
        row_push(&rows[3], K_CH("%",NULL,NULL, VHID_5,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH("_",NULL,NULL, VHID_MINUS,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH("+",NULL,NULL, VHID_EQUAL,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH("=",NULL,NULL, VHID_EQUAL,0, 0,0, 1.0f));
        row_push(&rows[3], K_CH("/",NULL,"\\", VHID_SLASH,0, VHID_BACKSLASH,0, 1.0f));
        row_push(&rows[3], K_CH(":",NULL,NULL, VHID_SEMICOLON,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH(";",NULL,NULL, VHID_SEMICOLON,0, 0,0, 1.0f));
        row_push(&rows[3], K_CH("!",NULL,NULL, VHID_1,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH("?",NULL,NULL, VHID_SLASH,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH(",",NULL,NULL, VHID_COMMA,0, 0,0, 1.0f));
        row_push(&rows[3], K_CH(".",NULL,NULL, VHID_DOT,0, 0,0, 1.9f));
    } else {
        row_push(&rows[1], K_ACT("tab", VHID_TAB, 0, false, 1.3f));
        row_push(&rows[1], K_CH("[",NULL,NULL, VHID_LBRACKET,0, 0,0, 1.0f));
        row_push(&rows[1], K_CH("]",NULL,NULL, VHID_RBRACKET,0, 0,0, 1.0f));
        row_push(&rows[1], K_CH("{",NULL,NULL, VHID_LBRACKET,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("}",NULL,NULL, VHID_RBRACKET,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("#",NULL,NULL, VHID_3,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("%",NULL,NULL, VHID_5,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("^",NULL,NULL, VHID_6,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("*",NULL,NULL, VHID_8,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("+",NULL,NULL, VHID_EQUAL,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("=",NULL,NULL, VHID_EQUAL,0, 0,0, 1.0f));
        row_push(&rows[1], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.5f));

        row_push(&rows[2], K_LAY("123", VKeyLayer123, 1.6f));
        row_push(&rows[2], K_CH("_",NULL,NULL, VHID_MINUS,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("\\",NULL,NULL, VHID_BACKSLASH,0, 0,0, 1.0f));
        row_push(&rows[2], K_CH("|",NULL,NULL, VHID_BACKSLASH,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("~",NULL,NULL, VHID_GRAVE,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("`",NULL,NULL, VHID_GRAVE,0, 0,0, 1.0f));
        row_push(&rows[2], K_CH("<",NULL,NULL, VHID_COMMA,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH(">",NULL,NULL, VHID_DOT,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("(",NULL,NULL, VHID_9,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH(")",NULL,NULL, VHID_0,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("&",NULL,NULL, VHID_7,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_ACT("return", VHID_RETURN, 0, false, 1.85f));

        row_push(&rows[3], K_LAY("123", VKeyLayer123, 1.9f));
        row_push(&rows[3], K_CH("PgUp",NULL,NULL, VHID_PGUP,0, 0,0, 1.4f));
        row_push(&rows[3], K_CH("PgDn",NULL,NULL, VHID_PGDN,0, 0,0, 1.4f));
        row_push(&rows[3], K_CH("Home",NULL,NULL, VHID_HOME,0, 0,0, 1.4f));
        row_push(&rows[3], K_CH("End",NULL,NULL, VHID_END,0, 0,0, 1.4f));
        row_push(&rows[3], K_CON("🔇", VCON_MUTE, 1.1f));
        row_push(&rows[3], K_CON("🔉", VCON_VOL_DN, 1.1f));
        row_push(&rows[3], K_CON("🔊", VCON_VOL_UP, 1.1f));
        row_push(&rows[3], K_CON("⏯", VCON_PLAY, 1.1f));
        row_push(&rows[3], K_LAY("ABC", VKeyLayerABC, 1.7f));
    }

    row_push(&rows[4], K_LAY(layer == VKeyLayerABC ? "123" : "ABC",
                             layer == VKeyLayerABC ? VKeyLayer123 : VKeyLayerABC, 1.25f));
    row_push(&rows[4], K_GLOBE(1.0f));
    row_push(&rows[4], K_MOD("⌃", VKEY_MOD_LCTRL, 0.95f));
    row_push(&rows[4], K_MOD("⌥", VKEY_MOD_LALT, 0.95f));
    row_push(&rows[4], K_MOD("⌘", VKEY_MOD_LGUI, 1.15f));
    row_push(&rows[4], K_SPC(4.6f));
    row_push(&rows[4], K_MOD("⌘", VKEY_MOD_RGUI, 1.0f));
    row_push(&rows[4], K_ACT("←", VHID_LEFT, 0, true, 0.85f));
    row_push(&rows[4], K_ACT("↑", VHID_UP, 0, true, 0.85f));
    row_push(&rows[4], K_ACT("↓", VHID_DOWN, 0, true, 0.85f));
    row_push(&rows[4], K_ACT("→", VHID_RIGHT, 0, true, 0.85f));
}

static void build_floating(RowBuf rows[VKEY_MAX_ROWS], size_t *rc, VKeyLayer layer, VKeyShortcutPage page) {
    *rc = 5;
    for (size_t i = 0; i < 5; ++i) rows[i].heightWeight = 1.0f;
    build_shortcut_row(&rows[0], VKeyModeFloating, page, true);

    if (layer == VKeyLayerABC) {
        row_push(&rows[1], K_CH("q","Q","1", VHID_Q,0, VHID_1,0, 1.0f));
        row_push(&rows[1], K_CH("w","W","2", VHID_W,0, VHID_2,0, 1.0f));
        row_push(&rows[1], K_CH("e","E","3", VHID_E,0, VHID_3,0, 1.0f));
        row_push(&rows[1], K_CH("r","R","4", VHID_R,0, VHID_4,0, 1.0f));
        row_push(&rows[1], K_CH("t","T","5", VHID_T,0, VHID_5,0, 1.0f));
        row_push(&rows[1], K_CH("y","Y","6", VHID_Y,0, VHID_6,0, 1.0f));
        row_push(&rows[1], K_CH("u","U","7", VHID_U,0, VHID_7,0, 1.0f));
        row_push(&rows[1], K_CH("i","I","8", VHID_I,0, VHID_8,0, 1.0f));
        row_push(&rows[1], K_CH("o","O","9", VHID_O,0, VHID_9,0, 1.0f));
        row_push(&rows[1], K_CH("p","P","0", VHID_P,0, VHID_0,0, 1.0f));

        row_push(&rows[2], K_GAP(0.45f));
        row_push(&rows[2], K_CH("a","A","@", VHID_A,0, VHID_2,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("s","S","#", VHID_S,0, VHID_3,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("d","D","$", VHID_D,0, VHID_4,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("f","F","&", VHID_F,0, VHID_7,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("g","G","*", VHID_G,0, VHID_8,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("h","H","(", VHID_H,0, VHID_9,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("j","J",")", VHID_J,0, VHID_0,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("k","K","'", VHID_K,0, VHID_QUOTE,0, 1.0f));
        row_push(&rows[2], K_CH("l","L","\"", VHID_L,0, VHID_QUOTE,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_GAP(0.45f));

        row_push(&rows[3], K_ACT("tab", VHID_TAB, 0, false, 1.05f));
        row_push(&rows[3], K_MOD("⇧", VKEY_MOD_LSHIFT, 1.45f));
        row_push(&rows[3], K_CH("z","Z","%", VHID_Z,0, VHID_5,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_CH("x","X","-", VHID_X,0, VHID_MINUS,0, 1.0f));
        row_push(&rows[3], K_CH("c","C","+", VHID_C,0, VHID_EQUAL,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[3], K_CH("v","V","=", VHID_V,0, VHID_EQUAL,0, 1.0f));
        row_push(&rows[3], K_CH("b","B","/", VHID_B,0, VHID_SLASH,0, 1.0f));
        row_push(&rows[3], K_CH("n","N",",", VHID_N,0, VHID_COMMA,0, 1.0f));
        row_push(&rows[3], K_CH("m","M",".", VHID_M,0, VHID_DOT,0, 1.0f));
        row_push(&rows[3], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.45f));
    } else if (layer == VKeyLayer123) {
        static const char *nums[10] = {"1","2","3","4","5","6","7","8","9","0"};
        static const char *sh[10] = {"!","@","#","$","%","^","&","*","(",")"};
        for (unsigned i = 0; i < 10; ++i)
            row_push(&rows[1], K_CH(nums[i], sh[i], sh[i], (uint8_t)(VHID_1 + i), 0,
                                    (uint8_t)(VHID_1 + i), VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("-",NULL,"_", VHID_MINUS,0, VHID_MINUS,VKEY_MOD_LSHIFT, 1.0f));
        row_push(&rows[2], K_CH("/",NULL,"\\", VHID_SLASH,0, VHID_BACKSLASH,0, 1.0f));
        row_push(&rows[2], K_CH(":",NULL,NULL, VHID_SEMICOLON,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH(";",NULL,NULL, VHID_SEMICOLON,0, 0,0, 1.0f));
        row_push(&rows[2], K_CH("(",NULL,NULL, VHID_9,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH(")",NULL,NULL, VHID_0,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("$",NULL,NULL, VHID_4,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("&",NULL,NULL, VHID_7,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("@",NULL,NULL, VHID_2,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("\"",NULL,NULL, VHID_QUOTE,VKEY_MOD_LSHIFT, 0,0, 1.0f));

        row_push(&rows[3], K_ACT("tab", VHID_TAB, 0, false, 1.05f));
        row_push(&rows[3], K_LAY("#+=", VKeyLayerSym, 1.45f));
        row_push(&rows[3], K_CH(".",NULL,NULL, VHID_DOT,0, 0,0, 1.0f));
        row_push(&rows[3], K_CH(",",NULL,NULL, VHID_COMMA,0, 0,0, 1.0f));
        row_push(&rows[3], K_CH("?",NULL,NULL, VHID_SLASH,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH("!",NULL,NULL, VHID_1,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH("'",NULL,NULL, VHID_QUOTE,0, 0,0, 1.0f));
        row_push(&rows[3], K_CH("_",NULL,NULL, VHID_MINUS,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[3], K_CH("=",NULL,NULL, VHID_EQUAL,0, 0,0, 1.0f));
        row_push(&rows[3], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.45f));
    } else {
        row_push(&rows[1], K_CH("[",NULL,NULL, VHID_LBRACKET,0, 0,0, 1.0f));
        row_push(&rows[1], K_CH("]",NULL,NULL, VHID_RBRACKET,0, 0,0, 1.0f));
        row_push(&rows[1], K_CH("{",NULL,NULL, VHID_LBRACKET,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("}",NULL,NULL, VHID_RBRACKET,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("#",NULL,NULL, VHID_3,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("%",NULL,NULL, VHID_5,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("^",NULL,NULL, VHID_6,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("*",NULL,NULL, VHID_8,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("+",NULL,NULL, VHID_EQUAL,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[1], K_CH("=",NULL,NULL, VHID_EQUAL,0, 0,0, 1.0f));

        row_push(&rows[2], K_CH("\\",NULL,NULL, VHID_BACKSLASH,0, 0,0, 1.0f));
        row_push(&rows[2], K_CH("|",NULL,NULL, VHID_BACKSLASH,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("~",NULL,NULL, VHID_GRAVE,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH("`",NULL,NULL, VHID_GRAVE,0, 0,0, 1.0f));
        row_push(&rows[2], K_CH("<",NULL,NULL, VHID_COMMA,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_CH(">",NULL,NULL, VHID_DOT,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        row_push(&rows[2], K_ACT("←", VHID_LEFT, 0, true, 1.0f));
        row_push(&rows[2], K_ACT("↑", VHID_UP, 0, true, 1.0f));
        row_push(&rows[2], K_ACT("↓", VHID_DOWN, 0, true, 1.0f));
        row_push(&rows[2], K_ACT("→", VHID_RIGHT, 0, true, 1.0f));

        row_push(&rows[3], K_LAY("123", VKeyLayer123, 1.45f));
        row_push(&rows[3], K_ACT("tab", VHID_TAB, 0, false, 1.2f));
        row_push(&rows[3], K_MOD("⌃", VKEY_MOD_LCTRL, 1.15f));
        row_push(&rows[3], K_MOD("⌥", VKEY_MOD_LALT, 1.15f));
        row_push(&rows[3], K_CAPS(1.15f));
        row_push(&rows[3], K_SC("Home", VHID_HOME, 0, 1.2f));
        row_push(&rows[3], K_SC("End", VHID_END, 0, 1.2f));
        row_push(&rows[3], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.45f));
    }

    row_push(&rows[4], K_LAY(layer == VKeyLayerABC ? "123" : "ABC",
                             layer == VKeyLayerABC ? VKeyLayer123 : VKeyLayerABC, 1.3f));
    row_push(&rows[4], K_GLOBE(1.0f));
    row_push(&rows[4], K_MOD("⌘", VKEY_MOD_LGUI, 0.95f));
    row_push(&rows[4], K_SPC(3.75f));
    row_push(&rows[4], K_CH(".",">","?", VHID_DOT,0, VHID_SLASH,VKEY_MOD_LSHIFT, 1.0f));
    row_push(&rows[4], K_ACT("return", VHID_RETURN, 0, false, 1.75f));
}

static void build_split(RowBuf rows[VKEY_MAX_ROWS], size_t *rc, int side, VKeyLayer layer, VKeyShortcutPage page) {
    *rc = 5;
    for (size_t i = 0; i < 5; ++i) rows[i].heightWeight = 1.0f;
    rows[0].heightWeight = 0.72f;

    if (side == 0) {
        row_push(&rows[0], K_PAGE(page, 1.15f));
        if (page == VKeyShortcutEdit) {
            row_push(&rows[0], K_SC("esc", VHID_ESC, 0, 0.85f));
            row_push(&rows[0], K_SCS("撤销", "arrow.uturn.backward", VHID_Z, VKEY_MOD_LGUI, 0.95f));
            row_push(&rows[0], K_SCS("复制", "doc.on.doc", VHID_C, VKEY_MOD_LGUI, 0.95f));
            row_push(&rows[0], K_SCS("粘贴", "doc.on.clipboard", VHID_V, VKEY_MOD_LGUI, 0.95f));
        } else if (page == VKeyShortcutTerm) {
            row_push(&rows[0], K_SC("^C", VHID_C, VKEY_MOD_LCTRL, 0.95f));
            row_push(&rows[0], K_SC("^D", VHID_D, VKEY_MOD_LCTRL, 0.95f));
            row_push(&rows[0], K_SC("^L", VHID_L, VKEY_MOD_LCTRL, 0.95f));
            row_push(&rows[0], K_SC("tab", VHID_TAB, 0, 0.95f));
        } else {
            row_push(&rows[0], K_SC("F1", VHID_F1, 0, 0.9f));
            row_push(&rows[0], K_SC("F2", VHID_F2, 0, 0.9f));
            row_push(&rows[0], K_SC("F5", VHID_F5, 0, 0.9f));
            row_push(&rows[0], K_SC("F12", VHID_F12, 0, 0.95f));
        }

        if (layer == VKeyLayerABC) {
            row_push(&rows[1], K_CH("q","Q","1", VHID_Q,0, VHID_1,0, 1.0f));
            row_push(&rows[1], K_CH("w","W","2", VHID_W,0, VHID_2,0, 1.0f));
            row_push(&rows[1], K_CH("e","E","3", VHID_E,0, VHID_3,0, 1.0f));
            row_push(&rows[1], K_CH("r","R","4", VHID_R,0, VHID_4,0, 1.0f));
            row_push(&rows[1], K_CH("t","T","5", VHID_T,0, VHID_5,0, 1.0f));

            row_push(&rows[2], K_CH("a","A","@", VHID_A,0, VHID_2,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[2], K_CH("s","S","#", VHID_S,0, VHID_3,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[2], K_CH("d","D","$", VHID_D,0, VHID_4,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[2], K_CH("f","F","&", VHID_F,0, VHID_7,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[2], K_CH("g","G","*", VHID_G,0, VHID_8,VKEY_MOD_LSHIFT, 1.0f));

            row_push(&rows[3], K_MOD("⇧", VKEY_MOD_LSHIFT, 1.15f));
            row_push(&rows[3], K_CH("z","Z","%", VHID_Z,0, VHID_5,VKEY_MOD_LSHIFT, 0.95f));
            row_push(&rows[3], K_CH("x","X","-", VHID_X,0, VHID_MINUS,0, 0.95f));
            row_push(&rows[3], K_CH("c","C","+", VHID_C,0, VHID_EQUAL,VKEY_MOD_LSHIFT, 0.95f));
            row_push(&rows[3], K_CH("v","V","=", VHID_V,0, VHID_EQUAL,0, 0.95f));
            row_push(&rows[3], K_CH("b","B","/", VHID_B,0, VHID_SLASH,0, 0.95f));
        } else if (layer == VKeyLayer123) {
            row_push(&rows[1], K_CH("1","!","!", VHID_1,0, VHID_1,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[1], K_CH("2","@","@", VHID_2,0, VHID_2,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[1], K_CH("3","#","#", VHID_3,0, VHID_3,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[1], K_CH("4","$","$", VHID_4,0, VHID_4,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[1], K_CH("5","%","%", VHID_5,0, VHID_5,VKEY_MOD_LSHIFT, 1.0f));

            row_push(&rows[2], K_CH("-",NULL,NULL, VHID_MINUS,0, 0,0, 1.0f));
            row_push(&rows[2], K_CH("/",NULL,NULL, VHID_SLASH,0, 0,0, 1.0f));
            row_push(&rows[2], K_CH(":",NULL,NULL, VHID_SEMICOLON,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[2], K_CH(";",NULL,NULL, VHID_SEMICOLON,0, 0,0, 1.0f));
            row_push(&rows[2], K_CH("(",NULL,NULL, VHID_9,VKEY_MOD_LSHIFT, 0,0, 1.0f));

            row_push(&rows[3], K_LAY("#+=", VKeyLayerSym, 1.3f));
            row_push(&rows[3], K_CH("$",NULL,NULL, VHID_4,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[3], K_CH("&",NULL,NULL, VHID_7,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[3], K_CH("@",NULL,NULL, VHID_2,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[3], K_CH("_",NULL,NULL, VHID_MINUS,VKEY_MOD_LSHIFT, 0,0, 1.0f));
        } else {
            row_push(&rows[1], K_CH("[",NULL,NULL, VHID_LBRACKET,0, 0,0, 1.0f));
            row_push(&rows[1], K_CH("]",NULL,NULL, VHID_RBRACKET,0, 0,0, 1.0f));
            row_push(&rows[1], K_CH("{",NULL,NULL, VHID_LBRACKET,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[1], K_CH("}",NULL,NULL, VHID_RBRACKET,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[1], K_CH("#",NULL,NULL, VHID_3,VKEY_MOD_LSHIFT, 0,0, 1.0f));

            row_push(&rows[2], K_CH("\\",NULL,NULL, VHID_BACKSLASH,0, 0,0, 1.0f));
            row_push(&rows[2], K_CH("|",NULL,NULL, VHID_BACKSLASH,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[2], K_CH("~",NULL,NULL, VHID_GRAVE,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[2], K_CH("`",NULL,NULL, VHID_GRAVE,0, 0,0, 1.0f));
            row_push(&rows[2], K_CH("<",NULL,NULL, VHID_COMMA,VKEY_MOD_LSHIFT, 0,0, 1.0f));

            row_push(&rows[3], K_LAY("123", VKeyLayer123, 1.3f));
            row_push(&rows[3], K_CAPS(1.0f));
            row_push(&rows[3], K_ACT("tab", VHID_TAB, 0, false, 1.0f));
            row_push(&rows[3], K_SC("Home", VHID_HOME, 0, 1.0f));
            row_push(&rows[3], K_SC("End", VHID_END, 0, 1.0f));
        }

        row_push(&rows[4], K_LAY(layer == VKeyLayerABC ? "123" : "ABC",
                                 layer == VKeyLayerABC ? VKeyLayer123 : VKeyLayerABC, 1.25f));
        row_push(&rows[4], K_GLOBE(0.95f));
        row_push(&rows[4], K_MOD("⌃", VKEY_MOD_LCTRL, 0.85f));
        row_push(&rows[4], K_MOD("⌘", VKEY_MOD_LGUI, 0.9f));
        row_push(&rows[4], K_SPC(2.0f));
    } else {
        row_push(&rows[0], K_ACT("←", VHID_LEFT, 0, true, 0.75f));
        row_push(&rows[0], K_ACT("↑", VHID_UP, 0, true, 0.75f));
        row_push(&rows[0], K_ACT("↓", VHID_DOWN, 0, true, 0.75f));
        row_push(&rows[0], K_ACT("→", VHID_RIGHT, 0, true, 0.75f));
        row_push(&rows[0], K_GLOBE(0.95f));
        row_push(&rows[0], K_MODE(VKeyModeSplit, 0.9f));
        row_push(&rows[0], K_HIDE(0.85f));

        if (layer == VKeyLayerABC) {
            row_push(&rows[1], K_CH("y","Y","6", VHID_Y,0, VHID_6,0, 1.0f));
            row_push(&rows[1], K_CH("u","U","7", VHID_U,0, VHID_7,0, 1.0f));
            row_push(&rows[1], K_CH("i","I","8", VHID_I,0, VHID_8,0, 1.0f));
            row_push(&rows[1], K_CH("o","O","9", VHID_O,0, VHID_9,0, 1.0f));
            row_push(&rows[1], K_CH("p","P","0", VHID_P,0, VHID_0,0, 1.0f));

            row_push(&rows[2], K_CH("h","H","(", VHID_H,0, VHID_9,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[2], K_CH("j","J",")", VHID_J,0, VHID_0,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[2], K_CH("k","K","'", VHID_K,0, VHID_QUOTE,0, 1.0f));
            row_push(&rows[2], K_CH("l","L","\"", VHID_L,0, VHID_QUOTE,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[2], K_ACT("return", VHID_RETURN, 0, false, 1.35f));

            row_push(&rows[3], K_ACT("tab", VHID_TAB, 0, false, 1.05f));
            row_push(&rows[3], K_CH("n","N","_", VHID_N,0, VHID_MINUS,VKEY_MOD_LSHIFT, 0.95f));
            row_push(&rows[3], K_CH("m","M",":", VHID_M,0, VHID_SEMICOLON,VKEY_MOD_LSHIFT, 0.95f));
            row_push(&rows[3], K_CH(",","<","!", VHID_COMMA,0, VHID_1,VKEY_MOD_LSHIFT, 0.95f));
            row_push(&rows[3], K_CH(".",">","?", VHID_DOT,0, VHID_SLASH,VKEY_MOD_LSHIFT, 0.95f));
            row_push(&rows[3], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.4f));
        } else if (layer == VKeyLayer123) {
            row_push(&rows[1], K_CH("6","^","^", VHID_6,0, VHID_6,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[1], K_CH("7","&","&", VHID_7,0, VHID_7,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[1], K_CH("8","*","*", VHID_8,0, VHID_8,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[1], K_CH("9","(","(", VHID_9,0, VHID_9,VKEY_MOD_LSHIFT, 1.0f));
            row_push(&rows[1], K_CH("0",")",")", VHID_0,0, VHID_0,VKEY_MOD_LSHIFT, 1.0f));

            row_push(&rows[2], K_CH(")",NULL,NULL, VHID_0,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[2], K_CH("'",NULL,NULL, VHID_QUOTE,0, 0,0, 1.0f));
            row_push(&rows[2], K_CH("\"",NULL,NULL, VHID_QUOTE,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[2], K_CH("=",NULL,NULL, VHID_EQUAL,0, 0,0, 1.0f));
            row_push(&rows[2], K_ACT("return", VHID_RETURN, 0, false, 1.35f));

            row_push(&rows[3], K_ACT("tab", VHID_TAB, 0, false, 1.05f));
            row_push(&rows[3], K_CH("+",NULL,NULL, VHID_EQUAL,VKEY_MOD_LSHIFT, 0,0, 0.95f));
            row_push(&rows[3], K_CH("!",NULL,NULL, VHID_1,VKEY_MOD_LSHIFT, 0,0, 0.95f));
            row_push(&rows[3], K_CH("?",NULL,NULL, VHID_SLASH,VKEY_MOD_LSHIFT, 0,0, 0.95f));
            row_push(&rows[3], K_CH(".",NULL,NULL, VHID_DOT,0, 0,0, 0.95f));
            row_push(&rows[3], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.4f));
        } else {
            row_push(&rows[1], K_CH("%",NULL,NULL, VHID_5,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[1], K_CH("^",NULL,NULL, VHID_6,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[1], K_CH("*",NULL,NULL, VHID_8,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[1], K_CH("+",NULL,NULL, VHID_EQUAL,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[1], K_CH("=",NULL,NULL, VHID_EQUAL,0, 0,0, 1.0f));

            row_push(&rows[2], K_CH(">",NULL,NULL, VHID_DOT,VKEY_MOD_LSHIFT, 0,0, 1.0f));
            row_push(&rows[2], K_SC("Del", VHID_DELETE, 0, 1.0f));
            row_push(&rows[2], K_CON("🔉", VCON_VOL_DN, 1.0f));
            row_push(&rows[2], K_CON("🔊", VCON_VOL_UP, 1.0f));
            row_push(&rows[2], K_ACT("return", VHID_RETURN, 0, false, 1.35f));

            row_push(&rows[3], K_SC("PgUp", VHID_PGUP, 0, 1.0f));
            row_push(&rows[3], K_SC("PgDn", VHID_PGDN, 0, 1.0f));
            row_push(&rows[3], K_CON("🔇", VCON_MUTE, 0.9f));
            row_push(&rows[3], K_CON("⏯", VCON_PLAY, 0.9f));
            row_push(&rows[3], K_ACT("⌫", VHID_BACKSPACE, 0, true, 1.4f));
        }

        row_push(&rows[4], K_SPC(2.15f));
        row_push(&rows[4], K_MOD("⌥", VKEY_MOD_RALT, 0.85f));
        row_push(&rows[4], K_MOD("⇧", VKEY_MOD_RSHIFT, 1.15f));
        row_push(&rows[4], K_LAY(layer == VKeyLayerABC ? "123" : "ABC",
                                 layer == VKeyLayerABC ? VKeyLayer123 : VKeyLayerABC, 1.25f));
    }
}

void vkey_build_layout(VKeyMode mode,
                       int side,
                       VKeyLayer layer,
                       VKeyShortcutPage page,
                       float width,
                       float height,
                       float padX,
                       float padY,
                       float gapX,
                       float gapY,
                       VKeyLayout *out) {
    memset(out, 0, sizeof(*out));
    RowBuf rows[VKEY_MAX_ROWS];
    memset(rows, 0, sizeof(rows));
    size_t rc = 0;

    if (mode == VKeyModeDocked) build_docked(rows, &rc, layer, page);
    else if (mode == VKeyModeFloating) build_floating(rows, &rc, layer, page);
    else build_split(rows, &rc, side, layer, page);

    if (!rc) return;
    float totalHW = 0.0f;
    for (size_t r = 0; r < rc; ++r) totalHW += rows[r].heightWeight;
    float availW = width - 2.0f * padX;
    float availH = height - 2.0f * padY - gapY * (float)(rc - 1);
    if (availW < 10.0f) availW = 10.0f;
    if (availH < 10.0f) availH = 10.0f;

    float curY = padY;
    for (size_t r = 0; r < rc; ++r) {
        const RowBuf *rb = &rows[r];
        float rh = availH * (rb->heightWeight / totalHW);
        float totalW = 0.0f;
        for (size_t c = 0; c < rb->count; ++c) totalW += rb->keys[c].weight;
        if (totalW > 0.0f && rb->count > 0) {
            float rowAvailW = availW - gapX * (float)(rb->count - 1);
            if (rowAvailW < 10.0f) rowAvailW = 10.0f;
            float curX = padX;
            for (size_t c = 0; c < rb->count; ++c) {
                float kw = rowAvailW * (rb->keys[c].weight / totalW);
                if (rb->keys[c].kind != VKeyKindSpacer && out->count < VKEY_MAX_KEYS) {
                    out->items[out->count++] = (VKeyItem){curX, curY, kw, rh, rb->keys[c]};
                }
                curX += kw + gapX;
            }
        }
        curY += rh + gapY;
    }
    out->rowCount = rc;
}

int vkey_hit_test(const VKeyLayout *layout, float x, float y) {
    if (!layout) return -1;
    // Slight tolerance (3 pt) for easier touch hitting on edges/gaps.
    int best = -1;
    float bestDist = 1e9f;
    for (size_t i = 0; i < layout->count; ++i) {
        const VKeyItem *it = &layout->items[i];
        if (x >= it->x && x <= it->x + it->w && y >= it->y && y <= it->y + it->h) {
            return (int)i;
        }
        if (x >= it->x - 3.0f && x <= it->x + it->w + 3.0f &&
            y >= it->y - 3.0f && y <= it->y + it->h + 3.0f) {
            float cx = it->x + it->w * 0.5f;
            float cy = it->y + it->h * 0.5f;
            float d = (x - cx) * (x - cx) + (y - cy) * (y - cy);
            if (d < bestDist) {
                bestDist = d;
                best = (int)i;
            }
        }
    }
    return best;
}
