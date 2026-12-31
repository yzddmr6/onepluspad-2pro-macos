/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, Leo Zhang. All rights reserved. */
/* Piano's sensor policies: see SensorsPolicy.h. */
#include "SensorsPolicy.h"

const PsRange ps_reserved[] = {
    PS_RESERVED_RANGES,
};
const unsigned ps_reserved_count = sizeof ps_reserved / sizeof ps_reserved[0];

int ps_arena_check(uint64_t pa, uint64_t bytes, const char **why)
{
    const char *reason = 0;
    if (!bytes || (pa & 0xfff) || (bytes & 0xfff)) reason = "not whole 4 KiB pages";
    else if (pa < 0x80000000ull) reason = "below DRAM";
    else if (pa + bytes < pa || pa + bytes > (1ull << 36)) reason = "outside 36-bit Apps SMMU output range";
    for (unsigned i = 0; !reason && i < ps_reserved_count; ++i)
        if (pa < ps_reserved[i].base + ps_reserved[i].bytes && ps_reserved[i].base < pa + bytes) reason = ps_reserved[i].owner;
    if (why) *why = reason;
    return reason ? -1 : 0;
}

int ps_iova_check(uint64_t iova, uint64_t bytes, const char **why)
{
    const char *reason = 0;
    if (!bytes || (iova & 0x1fffffull) || (bytes & 0x1fffffull)) reason = "not 2 MiB aligned";
    else if (!iova) reason = "zero IOVA";
    else if (iova + bytes < iova || iova + bytes > 0x100000000ull) reason = "not below 4 GiB (the DSP takes 32-bit addresses)";
    else if ((iova >> 30) != ((iova + bytes - 1) >> 30)) reason = "crosses 1 GiB level-1 boundary";
    if (why) *why = reason;
    return reason ? -1 : 0;
}

int ps_edge_of(int sno_state)
{
    switch (sno_state) {
    case SNO_PORTRAIT: return PS_EDGE_TOP;            /* in the panel frame: gravity along -y, the camera edge up (docked) */
    case SNO_LANDSCAPE_LEFT: return PS_EDGE_LEFT;
    case SNO_UPSIDE_DOWN: return PS_EDGE_BOTTOM;
    case SNO_LANDSCAPE_RIGHT: return PS_EDGE_RIGHT;
    }
    return PS_EDGE_NONE;
}

const char *ps_edge_name(int edge)
{
    switch (edge) {
    case PS_EDGE_TOP: return "top";
    case PS_EDGE_LEFT: return "left";
    case PS_EDGE_BOTTOM: return "bottom";
    case PS_EDGE_RIGHT: return "right";
    }
    return "none";
}

int ps_accel_sample(SnoState *s, const SfxAxes *axes, const uint32_t bits[3], uint64_t now_ms)
{
    int32_t in[3], out[3];
    for (unsigned i = 0; i < 3; ++i) in[i] = sfx_accel_ios(bits[i]);
    sfx_axes_apply(axes, in, out);
    return sno_update(s, out[0], out[1], out[2], now_ms);
}

void ps_rotation_defaults(PsRotationConfig *c)
{
    c->degrees[PS_EDGE_TOP] = 0;
    c->degrees[PS_EDGE_LEFT] = 90;
    c->degrees[PS_EDGE_BOTTOM] = 180;
    c->degrees[PS_EDGE_RIGHT] = 270;
    c->settle_ms = 600;
    c->min_interval_ms = 1000;
}

void ps_rotation_init(PsRotation *r)
{
    r->rotation = -1;
    r->edge = PS_EDGE_NONE;
    r->edge_since = r->changed_ms = 0;
}

int ps_rotation_step(PsRotation *r, const PsRotationConfig *c, int edge, int attached, int locked, uint64_t now_ms)
{
    if (attached) {
        r->edge = PS_EDGE_NONE;          /* after a detach the edge must settle afresh */
        if (r->rotation == 0) return -1;
        r->rotation = 0;
        r->changed_ms = now_ms;
        return 0;
    }
    if (edge < PS_EDGE_TOP || edge > PS_EDGE_RIGHT) {r->edge = PS_EDGE_NONE; return -1;}
    if (edge != r->edge) {
        r->edge = edge;
        r->edge_since = now_ms;
        return -1;
    }
    if (locked || now_ms - r->edge_since < c->settle_ms) return -1;
    const int want = c->degrees[edge];
    if (want == r->rotation) return -1;
    if (r->rotation >= 0 && now_ms - r->changed_ms < c->min_interval_ms) return -1;
    r->rotation = want;
    r->changed_ms = now_ms;
    return want;
}
