// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <IOKit/IOService.h>
#include <array>

struct OSData : OSObject {
    std::array<unsigned char, 24> bytes{};
};
