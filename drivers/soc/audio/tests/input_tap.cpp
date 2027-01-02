// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Sm8750Audio/AudioInputTap.h"
#include <initializer_list>
#include <stdio.h>
#include <stdlib.h>

static int failures;
static void expect(const char *what, bool ok) {
    if (ok) return;
    printf("FAIL %s\n", what);
    failures++;
}

int main() {
    constexpr uint32_t Hal = SM8750_AUDIO_CLIENT_HAL, Tap = SM8750_AUDIO_CLIENT_INPUT_TAP;
    expect("the HAL opens the Mic", sm8750_audio_client_type_allowed(Hal, true));
    expect("the HAL opens an output", sm8750_audio_client_type_allowed(Hal, false));
    expect("a tap opens the Mic", sm8750_audio_client_type_allowed(Tap, true));
    expect("a tap of an output is refused", !sm8750_audio_client_type_allowed(Tap, false));
    expect("another type is refused", !sm8750_audio_client_type_allowed(2, true));

    // The selectors are listed at the top of Sm8750AudioDevice.cpp.
    for (uint32_t selector : {0, 1, 10, 11}) expect("a tap starts and stops", sm8750_audio_tap_selector_allowed(selector));
    for (uint32_t selector : {2, 3, 4, 5, 6, 7, 12}) expect("a tap changes nothing", !sm8750_audio_tap_selector_allowed(selector));

    Sm8750AudioClients clients;
    clients.add(true);
    expect("a tap alone needs the engine and is not the HAL's", clients.any() && !clients.hal);
    clients.add(false);
    clients.remove(true);
    expect("recording goes on when the tap closes", clients.any() && clients.hal);
    clients.add(true);
    clients.remove(false);
    expect("the tap goes on when recording stops", clients.any() && !clients.hal);
    clients.remove(true);
    expect("the last one stops the engine", !clients.any());

    // Sm8750InputGate: cold start, queued join, attempt correlation, cancellation, and stop().
    {
        Sm8750InputGate g;
        Sm8750InputClient hal, tap;
        Sm8750InputStartStep step = Sm8750InputStartStep::FailNoDevice;
        expect("hal enters start", g.enterStart(hal, step) && g.hasInStart() && !g.runningForHal());
        expect("hal becomes starter", g.pollStart(hal, false) == Sm8750InputStartStep::BecomeStarter && g.activeAttempt == 1);
        expect("tap enters start while hal starts", g.enterStart(tap, step));
        expect("tap waits in queue", g.pollStart(tap, true) == Sm8750InputStartStep::WaitQueue);
        expect("starter waits before ready", g.starterShouldWait(hal) && !g.starterReadyToLaunch(hal));
        expect("wrong attempt ready ignored", !g.onReady(99));
        expect("matching attempt ready wakes starter", g.onReady(1) && !g.starterShouldWait(hal) && g.starterReadyToLaunch(hal));
        expect("starter launches atomically",
               g.finishStarter(hal, false, true) == Sm8750InputFinish::Launched &&
               g.isRunning() && g.runningForHal() && g.clients.hal == 1 && !g.clients.taps && g.starter == nullptr);
        expect("queued tap joins running",
               g.pollStart(tap, true) == Sm8750InputStartStep::JoinedRunning &&
               g.clients.hal == 1 && g.clients.taps == 1 && !g.hasInStart());
        expect("duplicate start on started client succeeds", !g.enterStart(hal, step) && step == Sm8750InputStartStep::DoneSuccess);
    }

    // Stale callback rejection and UBSan-safe unsigned wrap at 0x7fffffff.
    {
        Sm8750InputGate g;
        Sm8750InputClient c;
        Sm8750InputStartStep step = Sm8750InputStartStep::FailNoDevice;
        expect("attempt 1 begins", g.enterStart(c, step) && g.pollStart(c, false) == Sm8750InputStartStep::BecomeStarter && g.activeAttempt == 1);
        expect("attempt 1 times out cleanly",
               g.finishStarter(c, false, false) == Sm8750InputFinish::NotReady && !g.isRunning() && !g.clients.any() && !g.hasInStart());
        expect("attempt 2 begins", g.enterStart(c, step) && g.pollStart(c, false) == Sm8750InputStartStep::BecomeStarter && g.activeAttempt == 2);
        expect("stale ready(1) ignored", !g.onReady(1) && g.startResult == 0);
        expect("stale stopped(1) ignored", !g.onStopped(1) && g.startResult == 0);
        expect("matching stopped(2) sets failure", g.onStopped(2) && !g.starterShouldWait(c) && !g.starterReadyToLaunch(c));
        expect("stopped attempt finishes NotReady", g.finishStarter(c, false, false) == Sm8750InputFinish::NotReady);
        g.nextAttempt = 0x7fffffffu;
        expect("attempt wraps 0x7fffffff -> 1",
               g.enterStart(c, step) && g.pollStart(c, false) == Sm8750InputStartStep::BecomeStarter &&
               g.activeAttempt == 1u && g.nextAttempt == 1u);
        expect("wrapped attempt ready(1) accepted", g.onReady(1u) && g.starterReadyToLaunch(c));
        expect("wrapped attempt launches", g.finishStarter(c, false, true) == Sm8750InputFinish::Launched);
    }

    // Non-starter cancellation preserves starter; starter cancellation hands off to queued client.
    {
        Sm8750InputGate g;
        Sm8750InputClient tap, hal;
        Sm8750InputStartStep step = Sm8750InputStartStep::FailNoDevice;
        expect("tap becomes starter", g.enterStart(tap, step) && g.pollStart(tap, true) == Sm8750InputStartStep::BecomeStarter && g.activeAttempt == 1);
        expect("hal enters queue", g.enterStart(hal, step) && g.pollStart(hal, false) == Sm8750InputStartStep::WaitQueue);
        const Sm8750InputStopPlan cancelHal = g.beginClientStop(hal, false, false);
        expect("cancelling queued hal leaves tap starter untouched",
               !cancelHal.wakeResult && cancelHal.wakeQueue && cancelHal.waitInStart && !tap.cancel && g.starterShouldWait(tap));
        expect("cancelled hal aborts cleanly", g.pollStart(hal, false) == Sm8750InputStartStep::FailAborted && !hal.inStart && g.hasInStart());
        expect("tap starter completes uninterrupted",
               g.onReady(1) && g.finishStarter(tap, true, true) == Sm8750InputFinish::Launched && !g.runningForHal() && g.clients.taps == 1);
        const Sm8750InputStopPlan stopTap = g.beginClientStop(tap, true, false);
        expect("stopping sole tap stops transport", stopTap.stopTransport && stopTap.waitStopping && g.isStopping());
        g.finishEngineStop();
        expect("engine stop clears stopping", !g.isStopping());

        expect("tap starts again", g.enterStart(tap, step) && g.pollStart(tap, true) == Sm8750InputStartStep::BecomeStarter && g.activeAttempt == 2);
        expect("hal queues behind tap", g.enterStart(hal, step) && g.pollStart(hal, false) == Sm8750InputStartStep::WaitQueue);
        const Sm8750InputStopPlan cancelTap = g.beginClientStop(tap, true, false);
        expect("cancelling starter wakes result and queue", cancelTap.wakeResult && cancelTap.wakeQueue && cancelTap.waitInStart);
        expect("cancelled starter finishes Aborted",
               g.finishStarter(tap, true, false) == Sm8750InputFinish::Aborted && g.starter == nullptr);
        expect("queued hal becomes next starter", g.pollStart(hal, false) == Sm8750InputStartStep::BecomeStarter && g.activeAttempt == 3);
        expect("hal launches", g.onReady(3) && g.finishStarter(hal, false, true) == Sm8750InputFinish::Launched);
    }

    // Same-client concurrent StartIO returns FailBusy; close during start leaks no client count.
    {
        Sm8750InputGate g;
        Sm8750InputClient c;
        Sm8750InputStartStep step = Sm8750InputStartStep::FailNoDevice;
        expect("client enters start", g.enterStart(c, step));
        expect("concurrent enterStart fails busy", !g.enterStart(c, step) && step == Sm8750InputStartStep::FailBusy);
        const Sm8750InputStopPlan closing = g.beginClientStop(c, false, true);
        expect("closing in-start client waits", closing.waitInStart && c.closed && c.cancel);
        expect("pollStart exits FailAborted", g.pollStart(c, false) == Sm8750InputStartStep::FailAborted && !c.inStart && !g.hasInStart());
        const Sm8750InputStopPlan afterExit = g.beginClientStop(c, false, true);
        expect("re-running beginClientStop after exit is a no-op",
               !afterExit.waitInStart && !afterExit.updateRunning && !afterExit.stopTransport && !g.clients.any());
        expect("closed client cannot re-enter start", !g.enterStart(c, step) && step == Sm8750InputStartStep::FailNoDevice);
    }

    // Device stop() with HAL+Tap running and closing Tap before HAL never flips runningForHal() true.
    {
        Sm8750InputGate g;
        Sm8750InputClient hal, tap;
        Sm8750InputStartStep step = Sm8750InputStartStep::FailNoDevice;
        expect("hal starts", g.enterStart(hal, step) && g.pollStart(hal, false) == Sm8750InputStartStep::BecomeStarter &&
                             g.onReady(1) && g.finishStarter(hal, false, true) == Sm8750InputFinish::Launched);
        expect("tap joins", g.enterStart(tap, step) && g.pollStart(tap, true) == Sm8750InputStartStep::JoinedRunning);
        g.beginDeviceStop();
        expect("stopRunningOnDeviceStop stops running", g.stopRunningOnDeviceStop() && !g.isRunning() && g.isStopping() && !g.runningForHal());
        expect("second stopRunningOnDeviceStop is false while still stopping", !g.stopRunningOnDeviceStop() && g.isStopping());
        const Sm8750InputStopPlan tapClose = g.beginClientStop(tap, true, true);
        expect("tap close after stop keeps runningForHal false",
               tapClose.updateRunning && !tapClose.stopTransport && !g.runningForHal() && g.clients.hal == 1);
        const Sm8750InputStopPlan halClose = g.beginClientStop(hal, false, true);
        expect("hal close after stop requests no second stop but waits for stopping",
               halClose.updateRunning && !halClose.stopTransport && halClose.waitStopping && !g.clients.any());
        g.finishEngineStop();
        expect("engine finished stopping", !g.isStopping() && !g.runningForHal());
    }

    if (failures) return EXIT_FAILURE;
    printf("audio input tap: ok\n");
    return 0;
}
