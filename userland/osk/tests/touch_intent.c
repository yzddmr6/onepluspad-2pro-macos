// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include "TouchIntent.h"

static int checks;
#define CHECK(x) do { ++checks; assert(x); } while (0)

int main(void) {
    TouchIntent p = {0};

    // Launch focus or a remote mouse click with no finger contact never auto-raises.
    intent_focus(&p, true);
    CHECK(!intent_show(&p, true, false, false, false));
    intent_mouse(&p);
    intent_focus(&p, true);
    CHECK(!intent_show(&p, true, false, false, false));

    // Regression 1: finger on blank area, then a real mouse click on a text
    // field 200 ms later must not raise the panel. The decision is event-sourced,
    // so the outcome does not depend on the 200 ms gap.
    CHECK(!intent_touch(&p, false));
    intent_mouse(&p);
    intent_focus(&p, true);
    CHECK(!intent_show(&p, true, false, false, false));

    // Regression 3: AppKit's companion mouse-down arrives 350 ms after the
    // finger. Its touch subtype keeps it from cancelling the touch input.
    CHECK(!intent_touch(&p, false));
    intent_focus(&p, true);
    CHECK(intent_show(&p, true, false, false, false));
    intent_focus(&p, true);
    CHECK(!intent_show(&p, true, false, false, false));  // one contact, one focus
    CHECK(!intent_touch(&p, false));
    intent_focus(&p, true);
    CHECK(intent_show(&p, true, false, false, false));
    CHECK(!intent_show(&p, true, true, false, false));
    CHECK(!intent_show(&p, true, false, false, true));
    CHECK(!intent_show(&p, false, false, false, false));

    // Regression 2: mouse focused a field, then the finger taps the same field
    // with no new activateServer:. The touch itself grants permission.
    intent_mouse(&p);
    CHECK(!intent_show(&p, true, false, false, false));
    CHECK(intent_touch(&p, true));
    CHECK(intent_show(&p, true, false, false, false));

    // A real mouse click after the touch cancels the permission.
    intent_mouse(&p);
    CHECK(!intent_show(&p, true, false, false, false));

    // A finger tap that lands on no text field grants nothing without focus.
    CHECK(!intent_touch(&p, false));
    intent_focus(&p, false);
    CHECK(!intent_show(&p, true, false, false, false));

    // Manual show works without a finger; manual hide and lock always win.
    intent_cancel(&p);
    CHECK(intent_show(&p, false, false, true, false));
    CHECK(!intent_show(&p, true, true, true, false));
    CHECK(intent_touch(&p, true));
    intent_cancel(&p);
    CHECK(!intent_show(&p, true, false, false, false));

    printf("TouchIntent: %d checks passed\n", checks);
    return 0;
}
