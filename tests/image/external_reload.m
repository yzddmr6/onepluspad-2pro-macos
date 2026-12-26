// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the agent's choice of head without reconfiguring the host.
#import <CoreGraphics/CoreGraphics.h>
#include <assert.h>

enum { Panel = 1, Monitor = 2 };
static unsigned online = 2, primary = Monitor, inactive, sleeping, mirrored;
static CGError displays(uint32_t capacity, CGDirectDisplayID *list, uint32_t *count) {
    *count = online;
    if (list) {
        assert(capacity >= online);
        list[0] = primary;
        if (online == 2) list[1] = primary == Panel ? Monitor : Panel;
    }
    return kCGErrorSuccess;
}

#define CGGetOnlineDisplayList displays
#define CGDisplayIsBuiltin(d) ((d) == Panel)
#define CGDisplayIsMain(d) ((d) == primary)
#define CGDisplayIsActive(d) ((d) != inactive)
#define CGDisplayIsAsleep(d) ((d) == sleeping)
#define CGDisplayIsInMirrorSet(d) ((d) == mirrored)
#define CGDisplayVendorNumber(d) (d)
#define CGDisplayModelNumber(d) (d)
#import "refresh.m"

int main(void) {
    for (primary = Panel; primary <= Monitor; ++primary) {
        assert(display(YES) == Monitor);
        for (unsigned d = Panel; d <= Monitor; ++d) {
            sleeping = d;
            assert(!display(YES));
            sleeping = 0;
            mirrored = d;
            assert(!display(YES));
            mirrored = 0;
            inactive = d;
            assert(!display(YES));
            inactive = 0;
        }
    }
    primary = Monitor;
    online = 1;
    assert(!display(YES) && display(NO) == Monitor);
    online = 3;
    assert(!display(YES));
    return 0;
}
