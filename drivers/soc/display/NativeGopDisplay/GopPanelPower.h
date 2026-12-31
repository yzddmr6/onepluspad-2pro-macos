// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace gopcompose {

// Used under the copy lock. A request can supersede the one in flight. Only the
// work loop publishes a completed wake, so a stale completion cannot light the panel.
struct PanelPower {
    bool wantedOn = true;
    bool pending = false;
    bool ready = true;
    bool wakeComplete = false;

    bool request(bool on)
    {
        if (on == wantedOn)
            return false;
        wantedOn = on;
        pending = true;
        wakeComplete = false;
        return true;
    }

    bool begin(bool &on)
    {
        if (!pending)
            return false;
        on = wantedOn;
        pending = false;
        ready = false;
        return true;
    }

    // Both outcomes reach the work loop. Only a successful wake releases presentation.
    void finish(bool on, bool ok)
    {
        ready = on && ok;
        wakeComplete = on && wantedOn && !pending;
    }

    bool canPresent() const { return wantedOn && !pending && ready; }
};

} // namespace gopcompose
