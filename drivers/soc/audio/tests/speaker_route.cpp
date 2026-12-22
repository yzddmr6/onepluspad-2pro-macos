// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "SpeakerRoute.h"

#include <cstdio>
#include <cstdlib>

static unsigned gChecks;
#define CHECK(expr)                                                                                 \
    do {                                                                                            \
        if (!(expr)) {                                                                              \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expr);           \
            std::exit(1);                                                                           \
        }                                                                                           \
        ++gChecks;                                                                                  \
    } while (0)

namespace {

// CGDisplayRotation degrees (TouchRotation.h: 90 = the panel's physical bottom edge is the viewer's
// left side, 180 the panel's right side, 270 the top edge) against the four playback PCM channels
// FL, FR, LS, RS, the corner speakers top-left, top-right, bottom-left, bottom-right. Values: 0 left,
// 1 right. These expectations are written out here, not read from the generated board header.
const unsigned kDegrees[4] = {0, 90, 180, 270};
const unsigned kExpected[4][4] = {
    {0, 1, 0, 1},
    {1, 1, 0, 0},
    {1, 0, 1, 0},
    {0, 0, 1, 1},
};
const int kLeft = 1234, kRight = -2345;

// The old fill() wrote L, R, L, R in every orientation; it must match only at 0 degrees.
void oldFixedMapping(int16_t out[4], int left, int right)
{
    out[0] = int16_t(left);
    out[1] = int16_t(right);
    out[2] = int16_t(left);
    out[3] = int16_t(right);
}

} // namespace

int main()
{
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned *route = erhai_speaker_route_for(kDegrees[i]);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(route[c] == kExpected[i][c]);

        int16_t leftOnly[4];
        erhai_speaker_frame(leftOnly, kLeft, 0, route);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(leftOnly[c] == (kExpected[i][c] ? 0 : kLeft));

        int16_t rightOnly[4];
        erhai_speaker_frame(rightOnly, 0, kRight, route);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(rightOnly[c] == (kExpected[i][c] ? kRight : 0));

        int16_t old[4];
        oldFixedMapping(old, kLeft, kRight);
        bool oldMatches = true;
        for (unsigned c = 0; c < 4; ++c)
            if (old[c] != (kExpected[i][c] ? kRight : kLeft))
                oldMatches = false;
        CHECK(oldMatches == (kDegrees[i] == 0));
    }

    // Invalid angles follow TouchRotation.h's pat_valid rule: they select the 0-degree row.
    const unsigned invalid[] = {1, 45, 89, 359, 360};
    for (unsigned degrees : invalid) {
        const unsigned *route = erhai_speaker_route_for(degrees);
        for (unsigned c = 0; c < 4; ++c)
            CHECK(route[c] == kExpected[0][c]);
    }

    std::printf("audio speaker route host: %u checks (four orientations, left/right only, old fixed mapping, invalid angles)\n", gChecks);
    return 0;
}
