// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the range CoreBrightness gets: the generated calibration against the stock table it comes from.

#include "BacklightLogic.h"
#include "ErhaiBacklightBoard.h"

#include <cstdint>
#include <cstdio>

using namespace erhaibacklight;

static unsigned gChecks = 0;
static unsigned gFailures = 0;

#define CHECK(cond)                                                                                   \
  do {                                                                                                \
    ++gChecks;                                                                                        \
    if (!(cond)) {                                                                                    \
      ++gFailures;                                                                                    \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
    }                                                                                                 \
  } while (0)

static uint32_t fixed(double nits) { return uint32_t(nits * 65536 + 0.5); }
static unsigned level(uint32_t nits) { return nearestPoint(kPanel, kMinLevel, kLastLevel, nits, false); }

// display_brightness_config_P_D.xml: <brightness_table max="1745" min="2">; level 1745 is 614.83 nits, 2047 is 930.00.
static void testSliderEndsAtTheTablesMax()
{
  constexpr unsigned kCount = sizeof kPanel / sizeof kPanel[0];
  CHECK(kCount == 2048u && kMinLevel == 2u && kLastLevel == 1745u);
  CHECK(kPanel[kLastLevel].nits == fixed(614.83));
  CHECK(kPanel[kCount - 1].nits == fixed(930.00));
  // What Backlight.cpp publishes as the top of "brightness", BrightnessMilliNits and lMaxProduct.
  CHECK(kPanel[kLastLevel].nits < kPanel[kCount - 1].nits && kPanel[kLastLevel].code < kPanel[kCount - 1].code);
}

static void testRequestsClampToTheRange()
{
  CHECK(level(fixed(930.00)) == kLastLevel);
  CHECK(level(UINT32_MAX) == kLastLevel);
  CHECK(level(fixed(614.83)) == kLastLevel);
  CHECK(level(fixed(615.34)) == kLastLevel);   // level 1746
  CHECK(level(0) == kMinLevel && level(fixed(2.19)) == kMinLevel);
  CHECK(level(kPanel[1000].nits) == 1000u || kPanel[level(kPanel[1000].nits)].nits == kPanel[1000].nits);
  // The readback of a lamp the boot loader left above the range is published as the range's top.
  CHECK(nearestPoint(kPanel, kMinLevel, kLastLevel, kPanel[2047].code, true) == kLastLevel);
  bool rising = true;
  for (unsigned n = kMinLevel + 1; n <= kLastLevel; ++n) rising = rising && kPanel[n].nits >= kPanel[n - 1].nits;
  CHECK(rising);
}

int main()
{
  testSliderEndsAtTheTablesMax();
  testRequestsClampToTheRange();
  if (gFailures) {
    std::fprintf(stderr, "erhai-backlight calibration: %u failures in %u checks\n", gFailures, gChecks);
    return 1;
  }
  std::printf("erhai-backlight calibration: ok (%u checks, 0 failures)\n", gChecks);
  return 0;
}
