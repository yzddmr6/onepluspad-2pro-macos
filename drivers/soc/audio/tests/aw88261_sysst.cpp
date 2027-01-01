// SPDX-License-Identifier: GPL-2.0-only
#include "AmpChip.h"
#include "AwSysst.h"

#include <cstdio>
#include <cstdlib>

#define CHECK(expr)                                                                       \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expr); \
            std::exit(1);                                                                 \
        }                                                                                 \
    } while (0)

int main() {
    // #171: amplifier 3 read SYSST 0x0811 (PLL locked, clock stable, boost over-current) before AMPPD was released.
    CHECK(erhai::ampReady(0x0811, aw88261_ready));
    CHECK(erhai::ampReady(0x0011, aw88261_ready));
    CHECK(erhai::ampReady(0x4019, aw88261_ready));   // UVLS, OCDS also set: Linux still counts the amplifier as ready
    CHECK(!erhai::ampReady(0x0000, aw88261_ready));
    CHECK(!erhai::ampReady(0x0001, aw88261_ready));  // PLL locked, clock not yet stable
    CHECK(!erhai::ampReady(0x0810, aw88261_ready));  // clock stable, PLL not locked
    static_assert(sizeof(erhai_amp_attenuation) / sizeof(*erhai_amp_attenuation) == ERHAI_AUDIO_LINK_SLOTS,
                  "amp attenuation table must be indexed by slot");
    std::puts("aw88261 sysst: 6 checks");
    return 0;
}
