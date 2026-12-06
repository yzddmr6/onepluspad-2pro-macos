// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "GopRefresh.h"
#include <cstdint>
#include <cstdio>

using namespace goprefresh;

static unsigned checks = 0;
static unsigned failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++checks;                                               \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++failures;                                         \
        }                                                       \
    } while (0)

static_assert(lateFrameUs(0, 120) == 0);
static_assert(lateFrameUs(9333333ull, 120) == 0);
static_assert(lateFrameUs(9333334ull, 120) == 1000u);
static_assert(lateFrameUs(20000000ull, 0) == 0);

static void testZeroAndInvalidHz()
{
    CHECK(lateFrameUs(0, 0) == 0);
    CHECK(lateFrameUs(100000000ull, 0) == 0);
    CHECK(lateFrameUs(UINT64_MAX, 0) == 0);
    // Refresh rates above 1 GHz yield periodNs == 0 and must not underflow or divide by zero.
    CHECK(lateFrameUs(100000000ull, 2000000000u) == 0);
}

static void test120Hz()
{
    constexpr uint64_t period = periodNs(120);   // 8,333,333 ns
    constexpr uint64_t margin = 1000000ull;      // 1 ms jitter margin
    static_assert(period == 8333333ull);

    // Sub-budget and exact-budget frames are on time.
    CHECK(lateFrameUs(0, 120) == 0);
    CHECK(lateFrameUs(1, 120) == 0);
    CHECK(lateFrameUs(4000000ull, 120) == 0);
    CHECK(lateFrameUs(period - 1, 120) == 0);
    CHECK(lateFrameUs(period, 120) == 0);

    // Frames within or exactly at the 1 ms jitter margin are not counted late.
    CHECK(lateFrameUs(period + 500000ull, 120) == 0);
    CHECK(lateFrameUs(period + margin - 1, 120) == 0);
    CHECK(lateFrameUs(period + margin, 120) == 0);

    // 1 ns past the jitter margin reports lateness relative to the frame period in microseconds.
    CHECK(lateFrameUs(period + margin + 1, 120) == 1000u);
    CHECK(lateFrameUs(period + margin + 999, 120) == 1000u);
    CHECK(lateFrameUs(period + margin + 1000, 120) == 1001u);

    // Typical missed 120 Hz frames (e.g. 12.333 ms -> 4000 us late; 2x period -> 8333 us late).
    CHECK(lateFrameUs(period + 4000000ull, 120) == 4000u);
    CHECK(lateFrameUs(2 * period, 120) == 8333u);
    CHECK(lateFrameUs(100000000ull, 120) == static_cast<uint32_t>((100000000ull - period) / 1000ull));
}

static void test60Hz()
{
    constexpr uint64_t period = periodNs(60);   // 16,666,666 ns
    constexpr uint64_t margin = 1000000ull;
    static_assert(period == 16666666ull);

    // Sub-budget and within-margin frames at 60 Hz.
    CHECK(lateFrameUs(0, 60) == 0);
    CHECK(lateFrameUs(8333333ull, 60) == 0);
    CHECK(lateFrameUs(period, 60) == 0);
    CHECK(lateFrameUs(period + margin, 60) == 0);

    // Past the margin at 60 Hz.
    CHECK(lateFrameUs(period + margin + 1, 60) == 1000u);
    CHECK(lateFrameUs(period + 5500000ull, 60) == 5500u);
    CHECK(lateFrameUs(2 * period, 60) == 16666u);
}

static void testOtherRatesAndClamp()
{
    // 1 Hz: period == 1,000,000,000 ns (largest valid period, no overflow in period + margin).
    constexpr uint64_t p1 = periodNs(1);
    CHECK(p1 == 1000000000ull);
    CHECK(lateFrameUs(p1 + 1000000ull, 1) == 0);
    CHECK(lateFrameUs(p1 + 2500000ull, 1) == 2500u);

    // 240 Hz: period == 4,166,666 ns.
    constexpr uint64_t p240 = periodNs(240);
    CHECK(lateFrameUs(p240 + 1000000ull, 240) == 0);
    CHECK(lateFrameUs(p240 + 1000001ull, 240) == 1000u);

    // Clamp boundaries around UINT32_MAX microseconds.
    constexpr uint64_t p120 = periodNs(120);
    const uint64_t belowMax = p120 + uint64_t(UINT32_MAX - 1u) * 1000ull;
    const uint64_t exactMax = p120 + uint64_t(UINT32_MAX) * 1000ull;
    const uint64_t aboveMax = p120 + (uint64_t(UINT32_MAX) + 1ull) * 1000ull;
    CHECK(lateFrameUs(belowMax, 120) == UINT32_MAX - 1u);
    CHECK(lateFrameUs(exactMax, 120) == UINT32_MAX);
    CHECK(lateFrameUs(exactMax + 999ull, 120) == UINT32_MAX);
    CHECK(lateFrameUs(aboveMax, 120) == UINT32_MAX);
    CHECK(lateFrameUs(UINT64_MAX, 120) == UINT32_MAX);
    CHECK(lateFrameUs(UINT64_MAX, 60) == UINT32_MAX);
    CHECK(lateFrameUs(UINT64_MAX, 1) == UINT32_MAX);
}

int main()
{
    testZeroAndInvalidHz();
    test120Hz();
    test60Hz();
    testOtherRatesAndClamp();
    std::printf("Display DCVS late-frame feedback: %u checks, %u failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
