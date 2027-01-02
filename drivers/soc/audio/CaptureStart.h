// SPDX-License-Identifier: BSD-2-Clause-Patent
// Readiness state for holding Mic StartIO until the DSP capture graph buffers a full period.
#pragma once
#include <stdint.h>

struct CaptureStartGate {
    bool want = false;
    bool attempted = false;
    bool readyNotified = false;
    uint32_t epoch = 0;
    uint32_t openedEpoch = 0;
    uint32_t failedEpoch = 0;

    void request(bool input) {
        if (want == input) return;
        want = input;
        ++epoch;
    }
    void resetAttempt() { attempted = false; }
    bool needsStart() const { return want && (!attempted || openedEpoch != epoch); }
    bool current() const { return want && epoch == openedEpoch; }
    void begin() {
        openedEpoch = epoch;
        attempted = true;
        readyNotified = false;
    }
    bool onFrames(unsigned bufferedFrames, unsigned periodFrames) {
        if (!current() || readyNotified || bufferedFrames < periodFrames) return false;
        readyNotified = true;
        return true;
    }
    bool onFail() {
        if (!current() || readyNotified || failedEpoch == openedEpoch) return false;
        failedEpoch = openedEpoch;
        return true;
    }
    bool onUnavailable() {
        if (!want || (current() && readyNotified) || failedEpoch == epoch) return false;
        failedEpoch = epoch;
        return true;
    }
};
