// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only input tap policy and HAL/tap client refcounting for Sm8750AudioDevice.
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum : uint32_t {
    SM8750_AUDIO_CLIENT_TYPE_HAL = 0,
    SM8750_AUDIO_CLIENT_TYPE_INPUT_TAP = 1,
    SM8750_AUDIO_STATUS_INPUT_WRITE_FRAME_OFFSET = 0x28,
    SM8750_AUDIO_STATUS_INPUT_WRITE_HOST_OFFSET = 0x30,
};

struct Sm8750AudioRefTransition {
    bool startEngine;
    bool stopEngine;
    bool halRunningChanged;
    bool halRunning;
};

struct Sm8750AudioClientRefs {
    uint32_t hal = 0;
    uint32_t tap = 0;

    bool active() const { return hal > 0 || tap > 0; }
    bool halRunning() const { return hal > 0; }

    Sm8750AudioRefTransition acquire(bool isTap) {
        const bool wasActive = active();
        const bool wasHalRunning = halRunning();
        if (isTap) ++tap;
        else ++hal;
        return {!wasActive && active(), false, halRunning() != wasHalRunning, halRunning()};
    }

    Sm8750AudioRefTransition release(bool isTap) {
        const bool wasActive = active();
        const bool wasHalRunning = halRunning();
        if (isTap) {
            if (tap > 0) --tap;
        } else {
            if (hal > 0) --hal;
        }
        return {false, wasActive && !active(), halRunning() != wasHalRunning, halRunning()};
    }

    Sm8750AudioRefTransition reset() {
        const bool wasActive = active();
        const bool wasHalRunning = halRunning();
        hal = 0;
        tap = 0;
        return {false, wasActive, wasHalRunning, false};
    }
};

inline bool sm8750_audio_client_type_allowed(uint32_t type, bool isInput) {
    return type == SM8750_AUDIO_CLIENT_TYPE_HAL || (type == SM8750_AUDIO_CLIENT_TYPE_INPUT_TAP && isInput);
}

inline bool sm8750_audio_tap_selector_allowed(uint32_t selector) {
    return selector == 0 || selector == 1 || selector == 10 || selector == 11;
}
