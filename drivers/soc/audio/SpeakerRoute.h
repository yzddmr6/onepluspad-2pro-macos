/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The built-in speakers' stereo routing by the orientation sm8750-rotated confirms (CGDisplayRotation
 * degrees, TouchRotation.h): the four MFC input channels are the corner speakers FL (top-left),
 * FR (top-right), LS (bottom-left) and RS (bottom-right) (board.toml speaker_mix, Ubuntu Speaker.conf). */
#ifndef ERHAI_AUDIO_SPEAKER_ROUTE_H
#define ERHAI_AUDIO_SPEAKER_ROUTE_H

#include <stdint.h>
#include "ErhaiAudioBoard.h"
#include "TouchRotation.h"

/* The route row of degrees (0, 90, 180, 270): four entries, 0 left and 1 right, in PCM channel order
 * FL, FR, LS, RS. Other angles follow pat_valid's rule in TouchRotation.h and count as 0. */
static inline const unsigned *erhai_speaker_route_for(unsigned degrees)
{
    return &erhai_speaker_route[(pat_valid(degrees) ? degrees : 0u) / 90u * 4u];
}

static inline void erhai_speaker_frame(int16_t *dst, int left, int right, const unsigned *route)
{
    dst[0] = route[0] ? right : left;
    dst[1] = route[1] ? right : left;
    dst[2] = route[2] ? right : left;
    dst[3] = route[3] ? right : left;
}

#endif
