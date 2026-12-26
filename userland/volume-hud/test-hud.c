// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "VolumeHUD.h"
#include <assert.h>
#include <stdio.h>

static void orientation(void)
{
    // Independent expectations for a nonzero screen origin and asymmetric insets.
    const HUDRect wide = {-80, 30, 1600, 1000}, tall = {10, -10, 1000, 1600};
    const HUDRect wideArea = {-60, 100, 1550, 900}, tallArea = {40, 60, 950, 1500};
    const HUDRect expected[] = {
        {31, 952, 178, 36}, {942, 1301, 36, 178}, {1231, 112, 178, 36}, {52, 101, 36, 178},
    };
    for (int i = 0; i < 4; ++i) {
        const int angle = 90 * i;
        const HUDRect screen = i % 2 ? tall : wide, visible = i % 2 ? tallArea : wideArea;
        const HUDRect r = hudFrame(screen, visible, angle, 0.125);
        assert(hudAngle(angle));
        assert(r.x == expected[i].x && r.y == expected[i].y && r.w == expected[i].w && r.h == expected[i].h);
        for (int p = 1; p <= 50; ++p) {
            HUDRect rect = hudFrame(screen, visible, angle, hudPosition(p / 100.0));
            assert(rect.x >= visible.x && rect.y >= visible.y);
            assert(rect.x + rect.w <= visible.x + visible.w);
            assert(rect.y + rect.h <= visible.y + visible.h);
        }
    }
    assert(!hudAngle(-1) && !hudAngle(45) && !hudAngle(360));
    assert(hudPosition(NAN) == hudPosition(0) && hudPosition(1) == hudPosition(0));
}

static void keys(void)
{
    assert(deltaForUsage(0xe9) == 1 && deltaForUsage(0xea) == -1);
    assert(deltaForUsage(0x30) == 0);
    assert(nextLevel(0.99f, 1) == 1 && nextLevel(0.01f, -1) == 0);
    for (int i = 1; i < 16; ++i) {
        assert(nextLevel(i / 16.f, 1) == (i + 1) / 16.f);
        assert(nextLevel(i / 16.f, -1) == (i - 1) / 16.f);
    }
    for (unsigned first = 0xe9; first <= 0xea; ++first) {
        const unsigned second = first == 0xe9 ? 0xea : 0xe9;
        Press p = {0};
        assert(handleEdge(&p, 0x30, true) == Ignore && !p.held);
        assert(handleEdge(&p, first, true) == First && p.repeat == first);
        assert(handleEdge(&p, first, true) == Ignore && p.repeat == first);
        assert(handleEdge(&p, second, true) == Overlap && !p.repeat);
        assert(handleEdge(&p, first, false) == Release && !p.repeat);
        assert(handleEdge(&p, second, false) == Clear && !p.held);
        assert(handleEdge(&p, second, true) == First && p.repeat == second);
        assert(handleEdge(&p, second, false) == Clear && !p.repeat);
    }
}

int main(void)
{
    orientation();
    keys();
    puts("PASS volume HUD placement, clipping, usage direction, bounds, repeats, overlap and power isolation");
    return 0;
}
