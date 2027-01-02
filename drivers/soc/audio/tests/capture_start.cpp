// SPDX-License-Identifier: BSD-2-Clause-Patent
// Capture start readiness gate and #1252 startup-silence replay.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "CaptureStart.h"
#include "Sm8750Audio/AudioTiming.h"

static int failures;
static void expect(bool ok, const char *what, int line) {
    if (ok) return;
    fprintf(stderr, "FAIL capture_start.cpp:%d: %s\n", line, what);
    ++failures;
}
#define CHECK(x) expect((x), #x, __LINE__)

// Mirrors Sm8750AudioDevice::run()'s input loop against a capture backend that delivers its first
// 240-frame DSP period after startupMs (300 ms decimator HPF delay + WCD/SoundWire/PRM/Graph bring-up).
static unsigned replayLeadingZerosAt16k(bool gateOnReady, unsigned startupMs) {
    constexpr unsigned rate = SM8750_AUDIO_RATE;
    constexpr unsigned period = SM8750_AUDIO_PERIOD_FRAMES;
    constexpr unsigned periodMs = (period * 1000u) / rate;
    const unsigned readyAtMs = startupMs;

    CaptureStartGate gate;
    gate.request(true);
    gate.begin();

    bool engineStarted = !gateOnReady;
    unsigned dspBuffered = 0;
    unsigned leadingZeros48k = 0;
    bool sawSound = false;
    unsigned totalPeriodsRun = 0;

    for (unsigned ms = periodMs; ms <= startupMs + 100u; ms += periodMs) {
        if (ms >= readyAtMs) dspBuffered += period;
        if (!engineStarted && gateOnReady && gate.onFrames(dspBuffered, period)) {
            engineStarted = true;
            // StartIO returns now and anchors frame 0 at the first ready DSP period.
        }
        if (!engineStarted) continue;
        unsigned got = dspBuffered < period ? dspBuffered : period;
        dspBuffered -= got;
        ++totalPeriodsRun;
        if (!sawSound) {
            if (got == 0) leadingZeros48k += period;
            else sawSound = true;
        }
    }
    CHECK(engineStarted && sawSound && totalPeriodsRun > 0);
    return leadingZeros48k / 3u; // 48 kHz -> 16 kHz, matching Siri enrollment
}

static void testGateTransitions() {
    CaptureStartGate gate;
    CHECK(!gate.want);
    CHECK(!gate.needsStart());
    CHECK(!gate.current());
    CHECK(!gate.onFrames(240, 240));
    CHECK(!gate.onFail());
    CHECK(!gate.onUnavailable());

    // Normal open: short packets and zero-byte packets do not release StartIO until one full period is buffered.
    gate.request(true);
    CHECK(gate.needsStart());
    CHECK(!gate.current());
    gate.begin();
    CHECK(!gate.needsStart());
    CHECK(gate.current());
    CHECK(!gate.onFrames(0, 240));
    CHECK(!gate.onFrames(60, 240));
    CHECK(!gate.onFrames(239, 240));
    CHECK(gate.onFrames(240, 240));
    // Fires once per open even as more periods arrive.
    CHECK(!gate.onFrames(480, 240));
    // Once StartIO has already been released, late errors/unavailability do not fire stopped().
    CHECK(!gate.onFail());
    CHECK(!gate.onUnavailable());

    // Close and reopen starts a new epoch and waits again.
    gate.request(false);
    CHECK(!gate.want && !gate.needsStart() && !gate.current());
    CHECK(!gate.onFrames(240, 240));
    CHECK(!gate.onFail());
    CHECK(!gate.onUnavailable());

    // Failure before first full period notifies stopped() exactly once.
    gate.request(true);
    CHECK(gate.needsStart());
    gate.begin();
    CHECK(gate.onFail());
    CHECK(!gate.onFail());
    CHECK(!gate.onUnavailable());

    // Close while unwinding then reopen: stale epoch failure is suppressed, new epoch needs start.
    gate.request(true); // no-op when already wanted
    CHECK(!gate.needsStart());
    gate.request(false);
    gate.request(true);
    CHECK(gate.needsStart());
    CHECK(!gate.onFail());
    CHECK(!gate.onFrames(240, 240));
    gate.begin();
    CHECK(gate.onFrames(240, 240));

    // Cancel before ready suppresses both ready and fail notifications for the abandoned epoch.
    gate.request(false);
    gate.request(true);
    gate.begin();
    gate.request(false);
    CHECK(!gate.onFrames(240, 240));
    CHECK(!gate.onFail());

    // DSP unavailable before begin() notifies once; reconnect clears attempted so open proceeds.
    gate.request(true);
    CHECK(gate.onUnavailable());
    CHECK(!gate.onUnavailable());
    gate.resetAttempt();
    CHECK(gate.needsStart());
    gate.begin();
    CHECK(gate.onFrames(240, 240));

    // Muted or quiet capture still delivers buffered raw frames, so readiness never waits on non-zero PCM.
    gate.request(false);
    gate.request(true);
    gate.begin();
    CHECK(gate.onFrames(240, 240));
}

int main() {
    testGateTransitions();
    // #1252: Siri enrollment failed with maxZeros 6145 (limit 1600 at 16 kHz, ~100 ms).
    // Current hardware + graph bring-up is ~385 ms (77 periods of 240 frames at 48 kHz = 6160 samples at 16 kHz).
    const unsigned unpatchedZeros16k = replayLeadingZerosAt16k(false, 385);
    const unsigned gatedZeros16k = replayLeadingZerosAt16k(true, 385);
    CHECK(unpatchedZeros16k > 1600u);
    CHECK(gatedZeros16k == 0u);
    if (failures) return EXIT_FAILURE;
    printf("capture start: ok (unpatched=%u zeros@16k, gated=%u zeros@16k)\n",
           unpatchedZeros16k, gatedZeros16k);
    return 0;
}
