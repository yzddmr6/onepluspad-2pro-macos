// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Sm8750Audio/AudioInputTap.h"
#include <stdio.h>
#include <stdlib.h>

static int failures;

static void check(const char *what, bool cond) {
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

int main() {
    // 1. Client type policy: HAL allowed on both input and output; tap only on input; unknown types refused.
    check("HAL on input", sm8750_audio_client_type_allowed(SM8750_AUDIO_CLIENT_TYPE_HAL, true));
    check("HAL on output", sm8750_audio_client_type_allowed(SM8750_AUDIO_CLIENT_TYPE_HAL, false));
    check("tap on input", sm8750_audio_client_type_allowed(SM8750_AUDIO_CLIENT_TYPE_INPUT_TAP, true));
    check("tap refused on output", !sm8750_audio_client_type_allowed(SM8750_AUDIO_CLIENT_TYPE_INPUT_TAP, false));
    check("unknown type refused", !sm8750_audio_client_type_allowed(2, true));

    // 2. Tap selector policy: only StartIO/StopIO (0, 1, 10, 11); control/format mutations refused.
    for (uint32_t sel = 0; sel <= 15; ++sel) {
        const bool want = (sel == 0 || sel == 1 || sel == 10 || sel == 11);
        check("tap selector policy", sm8750_audio_tap_selector_allowed(sel) == want);
    }

    // 3. Tap-only start/stop starts/stops engine while keeping HAL "is running" false (no orange indicator).
    Sm8750AudioClientRefs r;
    Sm8750AudioRefTransition t = r.acquire(true);
    check("tap start starts engine", t.startEngine && !t.stopEngine);
    check("tap start does not mark HAL running", !t.halRunningChanged && !t.halRunning && !r.halRunning());
    check("tap active", r.active() && r.tap == 1 && r.hal == 0);

    // 4. Concurrent HAL client starts while tap is already running: engine already active, HAL running flips true.
    t = r.acquire(false);
    check("HAL start while tap active does not restart engine", !t.startEngine && !t.stopEngine);
    check("HAL start sets HAL running", t.halRunningChanged && t.halRunning && r.halRunning());

    // 5. HAL client stops while tap remains active: HAL running flips false, engine stays active.
    t = r.release(false);
    check("HAL stop while tap active keeps engine running", !t.stopEngine && r.active());
    check("HAL stop clears HAL running", t.halRunningChanged && !t.halRunning && !r.halRunning());

    // 6. Tap client stops last: engine stops, HAL running unchanged (already false).
    t = r.release(true);
    check("last tap stop stops engine", t.stopEngine && !r.active());
    check("last tap stop leaves HAL running unchanged", !t.halRunningChanged && !t.halRunning);

    // 7. Extra release saturates cleanly at 0 without underflow.
    t = r.release(true);
    check("extra tap release safe", !t.stopEngine && !t.halRunningChanged && r.tap == 0);
    t = r.release(false);
    check("extra HAL release safe", !t.stopEngine && !t.halRunningChanged && r.hal == 0);

    // 8. Reverse overlap: HAL starts first, tap joins, tap leaves, HAL leaves last.
    t = r.acquire(false);
    check("HAL first starts engine & running", t.startEngine && t.halRunningChanged && t.halRunning);
    t = r.acquire(true);
    check("tap join no engine/running change", !t.startEngine && !t.halRunningChanged && r.halRunning());
    t = r.release(true);
    check("tap leave keeps engine & HAL running", !t.stopEngine && !t.halRunningChanged && r.halRunning());
    t = r.release(false);
    check("HAL leave last stops engine & clears running", t.stopEngine && t.halRunningChanged && !t.halRunning);

    // 9. Force reset on device stop clears both counters and reports both transitions.
    r.acquire(false);
    r.acquire(true);
    t = r.reset();
    check("reset stops engine & clears HAL running", t.stopEngine && t.halRunningChanged && !t.halRunning && !r.active());

    if (failures) return EXIT_FAILURE;
    printf("audio input tap: ok\n");
    return 0;
}
