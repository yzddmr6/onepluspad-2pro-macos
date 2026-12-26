// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ERHAI_VOLUME_HUD_H
#define ERHAI_VOLUME_HUD_H
#include <stdbool.h>
#include <math.h>

// Coordinates are AppKit points. The panel's physical top edge becomes right,
// bottom and left at 90, 180 and 270 degrees (TouchRotation.h:7-25).
typedef struct { double x, y, w, h; } HUDRect;

static inline bool hudAngle(int degrees)
{
    return degrees == 0 || degrees == 90 || degrees == 180 || degrees == 270;
}

static inline double hudPosition(double requested)
{
    // UI fraction along the long edge, starting at the power key end.
    return requested > 0 && requested <= 0.5 ? requested : 0.1;
}

static inline HUDRect hudFrame(HUDRect screen, HUDRect visible, int angle, double fraction)
{
    const double margin = 12;
    bool vertical = angle == 90 || angle == 270;
    double w = vertical ? 36 : 178, h = vertical ? 178 : 36;
    double x, y;
    if (vertical) {
        x = angle == 90 ? visible.x + visible.w - margin - w : visible.x + margin;
        y = screen.y + screen.h * (angle == 90 ? 1 - fraction : fraction) - h / 2;
    } else {
        x = screen.x + screen.w * (angle == 0 ? fraction : 1 - fraction) - w / 2;
        y = angle == 0 ? visible.y + visible.h - margin - h : visible.y + margin;
    }
    x = fmin(visible.x + visible.w - w - margin, fmax(visible.x + margin, x));
    y = fmin(visible.y + visible.h - h - margin, fmax(visible.y + margin, y));
    return (HUDRect){round(x), round(y), w, h};
}

// Consumer HID usages from ErhaiButtons/HidReports.h. The driver owns direction.
enum { VolumeUp = 0xe9, VolumeDown = 0xea };
static inline int deltaForUsage(unsigned usage)
{
    return usage == VolumeUp ? 1 : usage == VolumeDown ? -1 : 0;
}

static inline float nextLevel(float before, int direction)
{
    // The prototype uses sixteen steps across the normalized CoreAudio range.
    return fminf(1, fmaxf(0, before + direction / 16.f));
}

typedef struct { unsigned held, repeat; } Press;
typedef enum { Ignore, First, Release, Overlap, Clear } Edge;

static inline Edge handleEdge(Press *p, unsigned usage, bool down)
{
    unsigned bit = usage == VolumeUp ? 1 : usage == VolumeDown ? 2 : 0;
    if (!bit || !!(p->held & bit) == down) return Ignore;
    p->repeat = 0;
    if (!down) {
        p->held &= ~bit;
        return p->held ? Release : Clear;
    }
    p->held |= bit;
    if (p->held == 3) return Overlap;
    p->repeat = usage;
    return First;
}
#endif
