// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
namespace erhaiwire {
// Combines live pogo attach state with an optional development-only override (-1 hardware, 0 detached, 1 attached).
struct AttachState {
    bool hardware = false;
    int overrideState = -1;
    bool publishedKnown = false;
    bool published = false;

    bool effective() const { return overrideState >= 0 ? (overrideState != 0) : hardware; }

    bool setHardware(bool attached) {
        hardware = attached;
        return consumeChange();
    }

    bool setOverride(int sim) {
        if (sim < -1 || sim > 1) return false;
        overrideState = sim;
        return true;
    }

    bool consumeChange() {
        const bool now = effective();
        if (publishedKnown && now == published) return false;
        publishedKnown = true;
        published = now;
        return true;
    }
};

// Remembers an explicit user touchpad toggle-off (0x3b/0x0c) across cover sleep/wake cycles;
// cleared on physical disconnect so a newly attached cover defaults to enabled.
struct TouchpadPolicy {
    bool userDisabled = false;

    void onDisconnect() { userDisabled = false; }

    // 0x3b/0x0c reports come from the cover's physical touchpad toggle key (1 = disabled, 0 = enabled).
    void onUserToggle(int disabledState) {
        if (disabledState == 0 || disabledState == 1)
            userDisabled = (disabledState == 1);
    }

    bool shouldAutoEnable(bool knownAwake, bool alreadySent) const {
        return knownAwake && !alreadySent && !userDisabled;
    }
};
}
