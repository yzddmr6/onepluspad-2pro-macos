// SPDX-License-Identifier: BSD-2-Clause-Patent
// ErhaiGauge.h: the bq27z561 words in the battery manager's units and signs, and the sweep that reads them.
#include "ErhaiGauge.h"
#include <cassert>
#include <cstdio>

using namespace erhaipower;

// A gauge that answers each command with a fixed word, until the transfer numbered failAt.
struct SweepGauge {
    unsigned reads = 0, attempts = 0;
    int failAt = -1;
    uint8_t regs[16];
    int read(uint8_t address, uint8_t reg, uint8_t *data, unsigned n)
    {
        assert(address == 0x55 && n == 2 && reads < sizeof regs);
        ++attempts;
        if (int(reads) == failAt) return -5;
        regs[reads++] = reg;
        data[0] = 0x2c;   // 300: a valid word for every field
        data[1] = 0x01;
        return 0;
    }
};

static int32_t value(int field, uint16_t word)
{
    int32_t v = 0x5a5a5a5a;
    assert(gaugeValue(field, word, &v));
    return v;
}

int main()
{
    assert(value(PbmCapacity, 87) == 8700);
    assert(value(PbmCapacity, 100) == 10000);
    assert(value(PbmVoltage, 3952) == 3952000);
    // Charging positive on the gauge, discharge positive in the battery manager.
    assert(value(PbmCurrent, 1500) == -1500000);
    assert(value(PbmCurrent, uint16_t(-812)) == 812000);
    // 0.1 K: 298.2 K is 25.1 C.
    assert(value(PbmTemperature, 2982) == 2510);
    assert(value(PbmTemperature, 2700) == -310);
    assert(value(PbmChargeCounter, 6070) == 6070000);
    assert(value(PbmDesign, 12140) == 12140000);
    assert(value(PbmFull, 11800) == 11800000);
    assert(value(PbmCycles, 37) == 37);
    assert(value(PbmTimeToEmpty, 360) == 21600);
    int32_t v = 7;
    assert(!gaugeValue(PbmTimeToFull, 65535, &v) && v == 7);

    PbmState b = {};
    b.value[PbmVoltage] = 4000000;
    b.valid = pagani_bm_bit(PbmVoltage) | pagani_bm_bit(PbmStatus);
    const uint8_t mv[2] = {0x70, 0x0f};   // 3952
    assert(gaugeStore(b, PbmVoltage, true, mv));
    assert(b.value[PbmVoltage] == 3952000 && pagani_bm_has(&b, PbmVoltage));
    // A failed read leaves the field unknown, not at its last value; other fields are untouched.
    assert(!gaugeStore(b, PbmVoltage, false, mv));
    assert(!pagani_bm_has(&b, PbmVoltage) && pagani_bm_has(&b, PbmStatus));
    const uint8_t none[2] = {0xff, 0xff};
    b.valid |= pagani_bm_bit(PbmTimeToEmpty);
    assert(!gaugeStore(b, PbmTimeToEmpty, true, none) && !pagani_bm_has(&b, PbmTimeToEmpty));

    {
        // The sweep: at most once per 500 ms (SLUUBO7 10.2.3).
        GaugeRate rate;
        assert(rate.due(1000) && !rate.due(1499) && rate.due(1500) && !rate.due(1501));
        // Every command in order, the current from Current() 0x0c; each field read is reported.
        const unsigned all = sizeof kGaugeCommands / sizeof kGaugeCommands[0];
        SweepGauge g;
        PbmState s = {};
        uint64_t stored = 0;
        gaugeSweep(&g, 0x55, s, [&](int field) { stored |= pagani_bm_bit(field); });
        assert(g.reads == all && stored == gaugeFields() && (s.valid & gaugeFields()) == gaugeFields());
        // Linux bq27xxx_battery.c bq27z561_regs, with Current() from oplus_hal_bq27z561.h BQ27Z561_REG_AI.
        const uint8_t regs[] = {0x2c, 0x08, 0x0c, 0x06, 0x10, 0x18, 0x16, 0x2a, 0x3c, 0x12};
        assert(all == sizeof regs);
        for (unsigned i = 0; i < all; ++i) assert(g.regs[i] == regs[i]);
        assert(g.regs[2] == 0x0c && kGaugeCommands[2].field == PbmCurrent && s.value[PbmCurrent] == -300000);
        // Known slow fields wait for a slow cycle; unknown ones are read at once.
        g = {};
        stored = 0;
        gaugeSweep(&g, 0x55, s, [&](int field) { stored |= pagani_bm_bit(field); });
        assert(g.reads == all - 3 && !(stored & pagani_bm_bit(PbmCycles)) && pagani_bm_has(&s, PbmCycles));
        s.slow_due = 1;
        g = {};
        gaugeSweep(&g, 0x55, s, [](int) {});
        assert(g.reads == all);
        s.slow_due = 0;
        s.valid &= ~pagani_bm_bit(PbmFull);
        g = {};
        gaugeSweep(&g, 0x55, s, [](int) {});
        assert(g.reads == all - 2 && pagani_bm_has(&s, PbmFull));
        // A failed transfer: no further transfer, and that field and the rest are unknown.
        g = {};
        g.failAt = 3;
        stored = 0;
        s.slow_due = 1;
        gaugeSweep(&g, 0x55, s, [&](int field) { stored |= pagani_bm_bit(field); });
        const uint64_t first = pagani_bm_bit(PbmCapacity) | pagani_bm_bit(PbmVoltage) | pagani_bm_bit(PbmCurrent);
        assert(g.reads == 3 && g.attempts == 4 && stored == first);
        assert(!pagani_bm_has(&s, PbmTemperature) && !pagani_bm_has(&s, PbmFull) && pagani_bm_has(&s, PbmVoltage));
        // Pins that did not map: nothing read, every field unknown.
        s.valid = gaugeFields() | pagani_bm_bit(PbmStatus);
        gaugeSweep(static_cast<SweepGauge *>(nullptr), 0x55, s, [](int) { assert(false); });
        assert(!(s.valid & gaugeFields()) && pagani_bm_has(&s, PbmStatus));
    }
    std::puts("PASS erhai gauge");
    return 0;
}
