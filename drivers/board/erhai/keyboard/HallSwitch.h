// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace erhaiwire {
struct HallSwitch {
    uint64_t interval;
    int published = -1;
    int candidate = -1;
    uint64_t since = 0;

    void discardPending() { candidate = -1; }

    bool update(int open, uint64_t now) {
        if (open < 0 || open == published) {
            discardPending();
            return false;
        }
        if (open != candidate) {
            candidate = open;
            since = now;
            return false;
        }
        if (now - since < interval) return false;
        published = open;
        discardPending();
        return true;
    }
};
}
