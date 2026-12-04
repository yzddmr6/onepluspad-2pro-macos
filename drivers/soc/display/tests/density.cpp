// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "GopDensity.h"
#include <cassert>
#include <cstdio>
int main()
{
    // Known inch/mm pairs, including integer rounding on either side of 0.5.
    assert(gopdisplay::dotsPerInch(1920, 508) == 96);
    assert(gopdisplay::dotsPerInch(2540, 254) == 254);
    assert(gopdisplay::dotsPerInch(100, 254) == 10);
    assert(gopdisplay::dotsPerInch(104, 254) == 10);
    assert(gopdisplay::dotsPerInch(105, 254) == 11);
    assert(gopdisplay::dotsPerInch(3392, 274) == 314);
    assert(gopdisplay::dotsPerInch(3392, 0) == 0);
    std::puts("Display DPI unit conversion: passed");
}
