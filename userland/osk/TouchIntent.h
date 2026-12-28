// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>

// NSEventSubtypeTouch (NSEvent.h, macOS 10.6+) marks mouse events that come from
// a touch on a touch-sensitive surface, so a real mouse event needs no timing
// heuristic to be told apart from the companion mouse-down of a finger.
typedef struct {
    bool touched;  // a finger contact has not yet been consumed by a focus change
    bool allowed;  // that contact may raise the panel for the current text focus
} TouchIntent;

static inline void intent_cancel(TouchIntent *p) {
    p->touched = p->allowed = false;
}

// A tap on an already focused text field grants permission here because IMK
// sends no second activateServer:. Returns whether the panel should settle.
static inline bool intent_touch(TouchIntent *p, bool textFocused) {
    p->touched = true;
    p->allowed = textFocused;
    return textFocused;
}

// A real mouse event ends any finger permission and lowers the panel.
static inline void intent_mouse(TouchIntent *p) {
    intent_cancel(p);
}

static inline void intent_focus(TouchIntent *p, bool text) {
    p->allowed = text && p->touched;
    p->touched = false;  // one focus transition consumes one finger contact
}

static inline bool intent_show(const TouchIntent *p, bool text, bool locked,
                               bool manualShow, bool manualHide) {
    return !locked && !manualHide && (manualShow || (text && p->allowed));
}
