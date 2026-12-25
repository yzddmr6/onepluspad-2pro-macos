// SPDX-License-Identifier: BSD-2-Clause-Patent
// ErhaiGauge.h: the bq27z561 words in the battery manager's units and signs, and the sweep that reads them.
#include "ErhaiGauge.h"
#include <cassert>
#include <cstdio>
#include <cstring>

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

// A gauge that answers MACData() with its HMAC once the flow of SLUUBO7 8.2.2 was written to it, in order, and its
// temperature unless told to fail that many times.
struct FakeGauge {
    uint8_t hmac[kGaugeAuthBytes];
    uint8_t log[64][40];
    unsigned lens[64], writes = 0, reads = 0, temperatureReads = 0, sleptMs = 0;
    int failWrite = -1;
    unsigned temperatureFailures = 0, temperatureAtMs[4] = {};
    int write(uint8_t address, const uint8_t *bytes, unsigned n)
    {
        assert(address == 0x55 && n <= sizeof log[0]);
        if (int(writes) == failWrite) return -5;
        std::memcpy(log[writes], bytes, n);
        lens[writes++] = n;
        return 0;
    }
    int read(uint8_t address, uint8_t reg, uint8_t *data, unsigned n)
    {
        assert(address == 0x55);
        if (reg == 0x06 && n == 2) {
            if (temperatureReads < 4) temperatureAtMs[temperatureReads] = sleptMs;
            ++temperatureReads;
            if (!temperatureFailures) return 0;
            --temperatureFailures;
            return -5;
        }
        assert(reg == 0x40 && n == kGaugeAuthBytes && writes % 4 == 0 && writes && sleptMs >= 200);
        ++reads;
        std::memcpy(data, hmac, n);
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

    // The authentication flow.
    uint8_t challenge[kGaugeAuthBytes], expected[kGaugeAuthBytes];
    for (unsigned i = 0; i < kGaugeAuthBytes; ++i) {
        challenge[i] = uint8_t(0x11 * i + 3);
        expected[i] = uint8_t(0xa5 ^ i);
    }
    FakeGauge g = {};
    std::memcpy(g.hmac, expected, sizeof expected);
    assert(gaugeHmac(g, 0x55, challenge, expected, [&](uint32_t ms) { g.sleptMs += ms; }));
    // AltManufacturerAccess() 0x0000, the challenge at MACData(), the inverted sum, the length 0x24.
    assert(g.lens[0] == 3 && g.log[0][0] == 0x3e && g.log[0][1] == 0 && g.log[0][2] == 0);
    assert(g.lens[1] == 33 && g.log[1][0] == 0x40 && !std::memcmp(&g.log[1][1], challenge, sizeof challenge));
    unsigned sum = 0;
    for (uint8_t c : challenge) sum += c;
    assert(g.lens[2] == 2 && g.log[2][0] == 0x60 && g.log[2][1] == uint8_t(0xff - (sum & 0xff)));
    assert(g.lens[3] == 2 && g.log[3][0] == 0x61 && g.log[3][1] == 0x24 && g.reads == 1);
    // Another HMAC, one byte off, is not genuine; nor is a failed transfer, which reads nothing.
    g = {};
    std::memcpy(g.hmac, expected, sizeof expected);
    g.hmac[31] ^= 1;
    assert(!gaugeHmac(g, 0x55, challenge, expected, [&](uint32_t ms) { g.sleptMs += ms; }));
    g = {};
    g.failWrite = 2;
    assert(!gaugeHmac(g, 0x55, challenge, expected, [&](uint32_t ms) { g.sleptMs += ms; }) && !g.reads);

    // Properties 30 and 40: SMEM item 418 with the challenge and its HMAC at sha256_rst_k0.
    uint8_t item[kGaugeAuthAt + 2 * kGaugeAuthBytes] = {};
    std::memcpy(item + kGaugeAuthAt, challenge, sizeof challenge);
    std::memcpy(item + kGaugeAuthAt + kGaugeAuthBytes, expected, sizeof expected);
    const int32_t whole = sizeof item;
    auto sleep = [&](uint32_t ms) { g.sleptMs += ms; };
    // Decided at the first sweep, and published only then.
    GaugeAuth a;
    PbmState p = {};
    a.publish(p);
    assert(!(p.valid & gaugeAuthFields()));
    g = {};
    std::memcpy(g.hmac, expected, sizeof expected);
    assert(a.due(false));
    gaugeAuthenticate(a, &g, 0x55, item, whole, sleep);
    assert(a.auth == 1 && a.hmac == 1 && g.reads == 1 && g.temperatureReads == 1);
    a.publish(p);
    assert(p.value[PbmAuth] == 1 && p.value[PbmHmac] == 1 && (p.valid & gaugeAuthFields()) == gaugeAuthFields());
    // Both 1: nothing again, not even when a charger comes online.
    assert(!a.due(false) && !a.due(true) && !a.due(true));
    // A failed transfer is 0, as init_sha256_gauge_auth has it, and the charger's next arrival tries again; a sweep
    // without one does not.
    a = {};
    g = {};
    std::memcpy(g.hmac, expected, sizeof expected);
    g.failWrite = 1;
    assert(a.due(true));
    gaugeAuthenticate(a, &g, 0x55, item, whole, sleep);
    assert(a.auth == 1 && a.hmac == 0 && !g.reads);
    assert(!a.due(true) && !a.due(false));
    g.failWrite = -1;
    g.writes = 0;
    assert(a.due(true));
    gaugeAuthenticate(a, &g, 0x55, item, whole, sleep);
    assert(a.auth == 1 && a.hmac == 1 && g.reads == 1);
    // No challenge in SMEM, or a short item, is 0 without a transfer; so is a bus that did not map.
    a = {};
    g = {};
    gaugeAuthenticate(a, &g, 0x55, item, -1, sleep);
    gaugeAuthenticate(a, &g, 0x55, item, whole - 1, sleep);
    assert(a.auth == 1 && a.hmac == 0 && !g.writes);
    a = {};
    gaugeAuthenticate(a, static_cast<FakeGauge *>(nullptr), 0x55, item, whole, sleep);
    assert(a.auth == 0 && a.hmac == 0);
    // auth: the temperature, read once more 10 ms after a failed read; two failures are 0, as many times as the sweep
    // failed before.
    a = {};
    g = {};
    std::memcpy(g.hmac, expected, sizeof expected);
    g.temperatureFailures = 1;
    gaugeAuthenticate(a, &g, 0x55, item, whole, sleep);
    assert(a.auth == 1 && g.temperatureReads == 2 && g.temperatureAtMs[1] - g.temperatureAtMs[0] >= kGaugeTemperatureRetryMs);
    a = {};
    g = {};
    std::memcpy(g.hmac, expected, sizeof expected);
    g.temperatureFailures = 2;
    gaugeAuthenticate(a, &g, 0x55, item, whole, sleep);
    assert(a.auth == 0 && a.hmac == 1 && g.temperatureReads == 2);
    // An auth of 0 is decided again when a charger comes online, and a 1 stays.
    assert(!a.due(false) && a.due(true));
    gaugeAuthenticate(a, &g, 0x55, item, whole, sleep);
    assert(a.auth == 1 && a.hmac == 1 && g.reads == 1 && g.temperatureReads == 3);
    std::puts("PASS erhai gauge");
    return 0;
}
