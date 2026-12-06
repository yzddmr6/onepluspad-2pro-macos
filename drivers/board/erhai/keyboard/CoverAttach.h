// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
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

// Bounded awake/version handshake retry and user touchpad-toggle memory across cover sleep/wake cycles.
struct ControlPolicy {
    // 3 retries spaced by ErhaiKeyboard.cpp's 500 ms link-drop window (commit b24c691, oneplus-pogo-keyboard.c).
    static constexpr unsigned maxAttempts = 3;
    static constexpr uint64_t retryIntervalMs = 500;

    unsigned attempts = 0;
    uint64_t nextRetryMs = 0;
    bool userDisabledTouchpad = false;

    void resetHandshake() {
        attempts = 0;
        nextRetryMs = 0;
    }

    void onDisconnect() {
        resetHandshake();
        userDisabledTouchpad = false;
    }

    bool shouldQuery(bool synced, bool chargerReady, bool complete, uint64_t nowMs) const {
        if (!synced || !chargerReady || complete || attempts >= maxAttempts) return false;
        return attempts == 0 || nowMs >= nextRetryMs;
    }

    void noteQueryResult(bool complete, uint64_t nowMs) {
        if (complete) {
            attempts = maxAttempts;
            nextRetryMs = 0;
            return;
        }
        if (attempts < maxAttempts) ++attempts;
        nextRetryMs = attempts < maxAttempts ? nowMs + retryIntervalMs : 0;
    }

    // 0x3b/0x0c reports come from the cover's physical touchpad toggle key (1 = disabled, 0 = enabled).
    void onUserTouchpadToggle(int disabledState) {
        if (disabledState == 0 || disabledState == 1)
            userDisabledTouchpad = (disabledState == 1);
    }

    bool shouldAutoEnableTouchpad(bool knownAwake, bool alreadySent) const {
        return knownAwake && !alreadySent && !userDisabledTouchpad;
    }
};
}
