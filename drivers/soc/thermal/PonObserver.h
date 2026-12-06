// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "ErhaiPonBoard.h"
#include "PmicAdc.h"
#include "PonLog.h"

namespace ponlog {
// Use only the existing EE0 observer mappings. No owner channel is mapped
// here. The ADC and the PON reader serialize commands with PianoSpmi's lock.
inline const char *captureSpmi(const pianothermal::adc::Io &io, Snapshot &out)
{
    using namespace pianothermal::adc;
    const Arbiter arbiter = readArbiter(io);
    if (!arbiter.v7) {
        out = {};
        return "unsupported SPMI arbiter";
    }
    static_assert(sizeof(erhai::ponLogBases) / sizeof(uint16_t) == maxBlocks, "board PON SDAM count");
    int apids[maxBlocks];
    for (unsigned block = 0; block < maxBlocks; ++block) {
        const uint16_t ppid = (erhai::ponLogSid << 8) | (erhai::ponLogBases[block] >> 8);
        apids[block] = findApid(io, arbiter, ppid).apid;
    }

    Bus bus{io};
    return capture([&](unsigned block, unsigned reg, uint8_t *value, unsigned n) -> const char * {
        if (apids[block] < 0) return "PON SDAM missing from APID map";
        const Err err = bus.readApid(apids[block], reg, value, n);
        return err == Err::none ? nullptr : errName(err);
    }, out);
}
} // namespace ponlog
