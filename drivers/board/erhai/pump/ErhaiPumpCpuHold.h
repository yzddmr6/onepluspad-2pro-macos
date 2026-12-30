// SPDX-License-Identifier: BSD-2-Clause-Patent
// State-tracked CPU idle exit-latency hold while a SUPERVOOC pump session is
// active (handshake or fast-charge delivery). SM8750 PSCI idle states in
// sm8750.dtsi have exit latencies ret = 129 us and cl5 = 1983 us
// (sm8750_pm.c, Sm8750CpuQos.h); holding 44 us keeps CPUs in WFI so DarkWake
// never pays cl5 cluster power-down latency on GPIO163 VOOC frames.
#pragma once
#include <stdint.h>
#include "ChargePump.h"

namespace erhaipump {

// Below SM8750 ret exit latency (129 us in sm8750.dtsi; Sm8750CpuQos.h kSm8750CpuQosLimitUs).
static constexpr uint32_t kSvoocCpuLatencyLimitUs = 44u;

struct CpuLatencyHold {
    uint32_t limitUs = kSvoocCpuLatencyLimitUs;
    int handle = -1;
    uint64_t holds = 0;
    uint64_t releases = 0;

    bool active() const { return handle >= 0; }

    static bool shouldHold(bool usable, bool sleepHeld, const erhaipower::PumpStatus &status,
                           erhaipower::PumpWant::Kind runningKind, bool preStepOpeningSvooc = false)
    {
        if (!usable || sleepHeld) return false;
        if (preStepOpeningSvooc) return true;
        return status.end == erhaipower::PumpStatus::Running && runningKind == erhaipower::PumpWant::Svooc;
    }

    template <class Port>
    void sync(Port &port, bool wanted)
    {
        if (wanted) {
            if (handle >= 0 || !limitUs) return;
            const int h = port.hold(limitUs);
            if (h >= 0) {
                handle = h;
                ++holds;
            }
            return;
        }
        release(port);
    }

    template <class Port>
    void release(Port &port)
    {
        if (handle < 0) return;
        const int h = handle;
        handle = -1;
        port.release(h);
        ++releases;
    }
};

}  // namespace erhaipump
