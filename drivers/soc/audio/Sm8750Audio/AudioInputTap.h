// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Mic's second type of user client, beside the HAL's: it starts the engine and reads the ring, and can change nothing.
#pragma once
#include <stdint.h>

enum : uint32_t { SM8750_AUDIO_CLIENT_HAL = 0, SM8750_AUDIO_CLIENT_INPUT_TAP = 1 };

// The connections that started the engine. Only the HAL's make the device "is running".
struct Sm8750AudioClients {
    uint32_t hal = 0, taps = 0;
    void add(bool tap) { ++(tap ? taps : hal); }
    void remove(bool tap) { --(tap ? taps : hal); }
    bool any() const { return hal || taps; }
};

inline bool sm8750_audio_client_type_allowed(uint32_t type, bool isInput) {
    return type == SM8750_AUDIO_CLIENT_HAL || (type == SM8750_AUDIO_CLIENT_INPUT_TAP && isInput);
}

// StartIO and StopIO, without and with flags.
inline bool sm8750_audio_tap_selector_allowed(uint32_t selector) {
    return selector == 0 || selector == 1 || selector == 10 || selector == 11;
}

// Per-client input StartIO/StopIO state guarded by the device lock.
struct Sm8750InputClient {
    bool started = false, inStart = false, cancel = false, closed = false;
};
enum class Sm8750InputStartStep : uint8_t {
    DoneSuccess, JoinedRunning, BecomeStarter, WaitQueue, FailBusy, FailAborted, FailNoDevice
};
enum class Sm8750InputFinish : uint8_t { Launched, NoDevice, Aborted, NotReady };
struct Sm8750InputStopPlan {
    bool wakeResult = false, wakeQueue = false, waitInStart = false;
    bool updateRunning = false, stopTransport = false, waitStopping = false;
};
// Input StartIO gate: holds the first starter until the DSP captures a full period, queues concurrent starters.
struct Sm8750InputGate {
    Sm8750AudioClients clients;
    Sm8750InputClient *starter = nullptr;
    uint32_t inStartCount = 0;
    uint32_t activeAttempt = 0, nextAttempt = 0;
    int startResult = 0;
    bool running = false, stopping = false, gone = false;

    bool runningForHal() const { return running && clients.hal != 0; }
    bool hasInStart() const { return inStartCount != 0; }
    bool isStopping() const { return stopping; }
    bool isRunning() const { return running; }

    bool enterStart(Sm8750InputClient &c, Sm8750InputStartStep &step) {
        if (c.closed || gone) { step = Sm8750InputStartStep::FailNoDevice; return false; }
        if (c.started) { step = Sm8750InputStartStep::DoneSuccess; return false; }
        if (c.inStart) { step = Sm8750InputStartStep::FailBusy; return false; }
        c.inStart = true; c.cancel = false; ++inStartCount;
        return true;
    }
    Sm8750InputStartStep pollStart(Sm8750InputClient &c, bool tap) {
        if (c.cancel || c.closed || gone) {
            c.inStart = false; --inStartCount;
            return gone ? Sm8750InputStartStep::FailNoDevice : Sm8750InputStartStep::FailAborted;
        }
        if (starter || stopping) return Sm8750InputStartStep::WaitQueue;
        if (running) {
            c.inStart = false; --inStartCount; c.started = true; clients.add(tap);
            return Sm8750InputStartStep::JoinedRunning;
        }
        starter = &c; startResult = 0;
        nextAttempt = nextAttempt >= 0x7fffffffu ? 1u : nextAttempt + 1u;
        activeAttempt = nextAttempt;
        return Sm8750InputStartStep::BecomeStarter;
    }
    bool starterShouldWait(const Sm8750InputClient &c) const {
        return starter == &c && startResult == 0 && !c.cancel && !c.closed && !gone;
    }
    bool starterReadyToLaunch(const Sm8750InputClient &c) const {
        return starter == &c && startResult > 0 && !c.cancel && !c.closed && !gone;
    }
    Sm8750InputFinish finishStarter(Sm8750InputClient &c, bool tap, bool launched) {
        const Sm8750InputFinish out = launched ? Sm8750InputFinish::Launched
            : gone ? Sm8750InputFinish::NoDevice
            : (c.cancel || c.closed) ? Sm8750InputFinish::Aborted
            : Sm8750InputFinish::NotReady;
        if (launched) { running = true; activeAttempt = 0; c.started = true; clients.add(tap); }
        else { running = false; activeAttempt = 0; }
        c.inStart = false; --inStartCount; starter = nullptr;
        return out;
    }
    bool onReady(uint32_t attempt) {
        if (!running && starter && activeAttempt != 0 && activeAttempt == attempt && startResult == 0) {
            startResult = 1; return true;
        }
        return false;
    }
    bool onStopped(uint32_t attempt) {
        if (!running && starter && activeAttempt != 0 && activeAttempt == attempt && startResult == 0) {
            startResult = -1; return true;
        }
        return false;
    }
    Sm8750InputStopPlan beginClientStop(Sm8750InputClient &c, bool tap, bool closing) {
        Sm8750InputStopPlan p;
        if (closing) c.closed = true;
        if (c.inStart) {
            c.cancel = true;
            p.wakeResult = (starter == &c);
            p.wakeQueue = true;
            p.waitInStart = true;
            return p;
        }
        if (!c.started) return p;
        c.started = false; clients.remove(tap); p.updateRunning = true;
        if (!clients.any()) {
            if (running) { running = false; stopping = true; p.stopTransport = true; }
            p.waitStopping = stopping;
        }
        return p;
    }
    void beginDeviceStop() { gone = true; }
    bool stopRunningOnDeviceStop() {
        if (!running) return false;
        running = false; stopping = true;
        return true;
    }
    void finishEngineStop() { stopping = false; }
};
