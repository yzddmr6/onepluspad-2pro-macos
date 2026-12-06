// SPDX-License-Identifier: GPL-2.0-only
#pragma once

namespace erhaiwire {
// Access is serialized with the PM callback. Failure keeps the original
// hold for subsequent transitions, even if IOKit omits the next kOff.
struct CoverPower {
    bool sleeping = false, owned = false, fault = false;

    template<class Hold> bool enter(Hold hold) {
        if (!owned && !sleeping && !fault) owned = hold();
        return owned && !sleeping && !fault;
    }
    template<class Release> void parked(bool stopped, Release release) {
        if (!stopped) fault = true;
        if (owned && stopped && !fault) {
            release();
            owned = false;
        }
    }
};
}
