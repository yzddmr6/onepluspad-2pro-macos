// SPDX-License-Identifier: BSD-2-Clause-Patent
// The adsp_apps worker's failure handling, host-tested: a failure is cleared by the next new link or the next open, never kept for the boot.
#pragma once
#include <stdint.h>
#include "AudioSequence.h"

namespace erhai {

// A full queue drops and counts: the DSP is still there, and the exchange that lost its answer times out like any other.
template<typename T, unsigned N> struct RxRing {
    T items[N];
    unsigned head = 0, count = 0;
    uint64_t dropped = 0;
    T *reserve() {
        if (count == N) { ++dropped; return nullptr; }
        return &items[(head + count) % N];
    }
    void commit() { ++count; }
    bool pop(T &out) {
        if (!count) return false;
        out = items[head];
        head = (head + 1) % N;
        --count;
        return true;
    }
};

struct DspLink {
    bool up = false;
    uint32_t downs = 0;
    bool state(bool nowUp) {
        const bool changed = up != nowUp;
        if (up && !nowUp) ++downs;
        up = nowUp;
        return changed;
    }
};

// Lost: the channel went down, or the DSP reported a fatal error (its state is gone though the channel may still read up).
// Back: the channel is up after that with no fatal error showing; the first link at boot is a Back too.
struct DspSession {
    enum : unsigned { None = 0, Lost = 1, Back = 2 };
    bool down = true;
    bool waitLink = false;   // after a fatal report only a channel that went down and up again is a new DSP
    bool primed = false;
    uint32_t downs = 0, fatals = 0;
    unsigned observe(const DspLink &link, uint32_t fatalReports, bool fatalNow) {
        if (!primed) { primed = true; downs = link.downs; fatals = fatalReports; }
        bool lost = fatalNow;
        if (fatalReports != fatals) { fatals = fatalReports; waitLink = true; lost = true; }
        if (link.downs != downs) { downs = link.downs; waitLink = false; lost = true; }
        unsigned events = None;
        if (lost && !down) { down = true; events |= Lost; }
        if (down && link.up && !waitLink && !fatalNow) { down = false; events |= Back; }
        return events;
    }
};

// An undo the DSP refused or never answered leaves its state unknown: the next open first undoes the whole plan.
// A run unwound without the DSP leaves nothing; the lost link took the DSP's state with it.
struct GraphLeftovers {
    bool uncertain = false;
    uint32_t handle = 0;
    void closed(const ArSeq &s) {
        if (s.dsp_down) return;
        uncertain = s.undo_errors != 0;
        handle = uncertain ? s.handle : 0;
    }
    void cleaned(const ArSeq &s) {
        if (s.dsp_down) { reset(); return; }
        uncertain = s.timeouts != 0;
        if (!uncertain) handle = 0;
    }
    void reset() { uncertain = false; handle = 0; }
};

// Probed again at the next open after a failed probe, start or shutdown.
struct Amplifiers {
    bool ready = false;
    bool probeAtOpen() const { return !ready; }
    void probed(bool ok) { ready = ok; }
    void closed(const ArSeq &s) {
        if (s.error == ArSeqErrLocal || s.undo_errors) ready = false;
    }
};

}
