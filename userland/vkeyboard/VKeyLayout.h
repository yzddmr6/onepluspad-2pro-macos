// SPDX-License-Identifier: BSD-2-Clause-Patent
// Key layout definitions and row geometry computation for ErhaiVKeyboard.
#pragma once
#include "VKeyTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VKEY_MAX_ROWS 6
#define VKEY_MAX_COLS 16
#define VKEY_MAX_KEYS (VKEY_MAX_ROWS * VKEY_MAX_COLS)

typedef struct {
    float x, y, w, h;
    VKeySpec spec;
} VKeyItem;

typedef struct {
    VKeyItem items[VKEY_MAX_KEYS];
    size_t count;
    size_t rowCount;
} VKeyLayout;

// side: 0 for full/left half, 1 for right half (split mode only).
// width/height are in points of the drawable keyboard area (excluding top drag
// handle if any). Coordinates use top-left origin (y=0 is top, matching
// isFlipped = YES NSView).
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
                       VKeyLayout *out);

// Hit-test a point (top-left origin). Returns index or -1 if none.
int vkey_hit_test(const VKeyLayout *layout, float x, float y);

#ifdef __cplusplus
}
#endif
