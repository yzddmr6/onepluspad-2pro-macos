// SPDX-License-Identifier: BSD-2-Clause-Patent
// The TI bq27z561 fuel gauge on boards whose stock dtbo describes it ("oplus,bq27z561-battery", the gauge-id 2
// overlays): the AP reads it over I2C, and the charger firmware, which reads no gauge there, answers fixed values for
// these fields. Commands, units and signs: Linux drivers/power/supply/bq27xxx_battery.c (bq27z561_regs,
// bq27xxx_battery_current_and_status, bq27xxx_battery_read_temperature, bq27xxx_battery_read_time), except the current:
// the charge model's full, FFC and stall counts are OPLUS's, which read Current() on this gauge (oplus_hal_bq27z561.h
// BQ27Z561_REG_AI 0x0C, bq27z561_get_average_current), where Linux reads AverageCurrent() (0x14).
#pragma once
#include "BatteryBattmgr.h"

namespace erhaipower {

// Each command answers one little-endian word. The capacities and the cycle count are read by a sweep that runs while
// the battery manager's slow flag is set, ErhaiPower's cadence for its slow fields (slowRefresh, a minute), or while
// unknown; a slow cycle whose sweep the rate limit skips, or that a chained cycle follows first, leaves them a minute
// older. DesignCapacity is the pack's own (SLUUBO7 13.1.22, the nominal maximum pack capacity), as a Mac's battery
// reports its pack's design capacity, not the typical capacity of OPLUS's oplus,batt_capacity_mah.
struct GaugeCommand {
    uint8_t reg;
    int field;
    bool slow;
};
constexpr GaugeCommand kGaugeCommands[] = {
    {0x2c, PbmCapacity, false},       // StateOfCharge, %
    {0x08, PbmVoltage, false},        // Voltage, mV
    {0x0c, PbmCurrent, false},        // Current, mA, signed, charging positive
    {0x06, PbmTemperature, false},    // Temperature, 0.1 K
    {0x10, PbmChargeCounter, false},  // RemainingCapacity, mAh
    {0x18, PbmTimeToFull, false},     // AverageTimeToFull, min, 65535 none
    {0x16, PbmTimeToEmpty, false},    // AverageTimeToEmpty, min, 65535 none
    {0x2a, PbmCycles, true},          // CycleCount
    {0x3c, PbmDesign, true},          // DesignCapacity, mAh
    {0x12, PbmFull, true},            // FullChargeCapacity, mAh
};
// bq27z561 Technical Reference Manual (SLUUBO7) section 10.2.4: most clock stretches are under 4 ms; a data flash
// update (Ra table, QMax) stretches the clock up to 40.08 ms.
constexpr uint32_t kGaugeStretchNs = 40080000;
// The same manual, section 10.2.3: the host must not issue all standard commands more than twice a second.
constexpr uint64_t kGaugeSweepMs = 500;

inline uint64_t gaugeFields()
{
    uint64_t mask = 0;
    for (const GaugeCommand &c : kGaugeCommands) mask |= pagani_bm_bit(c.field);
    return mask;
}

// The word in the battery manager's units (BatteryBattmgr.c): hundredths of a percent, uV, uA discharge positive,
// hundredths of a degree C, uAh, s. False when the gauge reports no value.
inline bool gaugeValue(int field, uint16_t word, int32_t *out)
{
    switch (field) {
    case PbmCapacity:
        *out = int32_t(word) * 100;
        return true;
    case PbmCurrent:
        *out = -int32_t(int16_t(word)) * 1000;
        return true;
    case PbmTemperature:
        *out = (int32_t(word) - 2731) * 10;
        return true;
    case PbmTimeToFull:
    case PbmTimeToEmpty:
        if (word == 65535) return false;
        *out = int32_t(word) * 60;
        return true;
    case PbmCycles:
        *out = word;
        return true;
    default:   // voltage, charge counter, design and full capacity
        *out = int32_t(word) * 1000;
        return true;
    }
}

// One command's result into the battery manager's state: read (ok) and valid, or the field is unknown.
inline bool gaugeStore(PbmState &b, int field, bool ok, const uint8_t bytes[2])
{
    int32_t value;
    if (ok && gaugeValue(field, uint16_t(bytes[0] | bytes[1] << 8), &value)) {
        b.value[field] = value;
        b.valid |= pagani_bm_bit(field);
        return true;
    }
    b.valid &= ~pagani_bm_bit(field);
    return false;
}

// The sweep's rate: at most once per kGaugeSweepMs.
struct GaugeRate {
    uint64_t next = 0;
    bool due(uint64_t now)
    {
        if (now < next) return false;
        next = now + kGaugeSweepMs;
        return true;
    }
};

// One sweep into the battery manager's state: every command, the slow ones only when due. A field that does not read is
// unknown until the next sweep; after a failed transfer the commands it would still send are unknown without one,
// since on a held line each would spin out the stretch bound, and a known slow field it skips keeps its value. bus is
// null when its pins did not map; read(address, reg, data, n) is 0 on success. stored(field) for each field read.
template <class Bus, class Stored>
inline void gaugeSweep(Bus *bus, uint8_t address, PbmState &b, Stored stored)
{
    bool ok = bus != nullptr;
    for (const GaugeCommand &c : kGaugeCommands) {
        if (c.slow && !b.slow_due && pagani_bm_has(&b, c.field)) continue;
        uint8_t word[2] = {};
        ok = ok && !bus->read(address, c.reg, word, sizeof word);
        if (gaugeStore(b, c.field, ok, word)) stored(c.field);
    }
}

// OPLUS battery properties 30 (auth) and 40 (hmac), 1 or 0, are the gauge's as well, decided as OPLUS's driver for it
// does (oplus_hal_bq27z561.c), with SLUUBO7 8.2.2's transfers rather than its split blocks, retries and polling:
//  - auth (bq27z561_get_battery_authenticate): the gauge answers its temperature in one of two reads 10 ms apart
//    (bq27z561_get_battery_temperature takes TEMP_MIN, the failure, after two);
//  - hmac (init_sha256_gauge_auth): the gauge answers a challenge with the HMAC-SHA256 that XBL, which holds the key,
//    computed for it; a failed transfer or a missing challenge is 0. XBL leaves the 32-byte challenge and that HMAC in
//    SMEM item 418 (SMEM_RESERVED_BOOT_INFO_FOR_APPS), as sha256_rst_k0 of oplus_gauge_auth_info_type
//    (oplus_hal_bq27z561.h), after rst_k0, rst_k1 (44 bytes each), wls_auth_data (16), rst_k2 (44) and ufcs_k0 (16).
inline uint64_t gaugeAuthFields() { return pagani_bm_bit(PbmAuth) | pagani_bm_bit(PbmHmac); }
constexpr uint32_t kGaugeAuthAt = 164, kGaugeAuthBytes = 32;
// bq27z561 Technical Reference Manual (SLUUBO7) section 8.2.2: the HMAC is in MACData() 200 ms after the length.
constexpr uint32_t kGaugeAuthWaitMs = 200;
constexpr uint32_t kGaugeTemperatureRetryMs = 10;

constexpr uint8_t gaugeRegister(int field)
{
    for (const GaugeCommand &c : kGaugeCommands)
        if (c.field == field) return c.reg;
    return 0;
}

// The authentication flow of the same section: 0x00 to 0x3e and 0x3f (AltManufacturerAccess() 0x0000), the challenge
// to 0x40-0x5f (MACData()) in one write, the inverted 8-bit sum of those bytes to 0x60 and the length 0x24 to 0x61 (two
// byte writes, as OPLUS's driver writes them, where 13.1.25 asks for one word); then MACData() holds the HMAC after
// the section's 200 ms. Bus: write(address, bytes, n) and read(address, reg, data, n), 0 on success. True when the
// gauge answers the expected HMAC; a failed transfer is false, as another HMAC is.
template <class Bus, class Sleep>
inline bool gaugeHmac(Bus &bus, uint8_t address, const uint8_t challenge[kGaugeAuthBytes],
                     const uint8_t expected[kGaugeAuthBytes], Sleep sleepMs)
{
    uint8_t block[1 + kGaugeAuthBytes] = {0x40};
    uint8_t sum = 0;
    for (uint32_t i = 0; i < kGaugeAuthBytes; ++i) {
        block[1 + i] = challenge[i];
        sum = uint8_t(sum + challenge[i]);
    }
    const uint8_t mac[] = {0x3e, 0x00, 0x00}, checksum[] = {0x60, uint8_t(~sum)}, length[] = {0x61, 0x24};
    if (bus.write(address, mac, sizeof mac) || bus.write(address, block, sizeof block) ||
        bus.write(address, checksum, sizeof checksum) || bus.write(address, length, sizeof length))
        return false;
    sleepMs(kGaugeAuthWaitMs);
    uint8_t answer[kGaugeAuthBytes];
    if (bus.read(address, 0x40, answer, sizeof answer)) return false;
    uint8_t differs = 0;
    for (uint32_t i = 0; i < kGaugeAuthBytes; ++i) differs |= uint8_t(answer[i] ^ expected[i]);
    return !differs;
}

// When OPLUS's gauge framework decides them (oplus_mms_gauge.c): at probe, here the first sweep, and again, where one
// is 0, when a charger comes online (oplus_mms_gauge_update_change_work, on WIRED_ITEM_ONLINE). -1 until the first
// decision.
struct GaugeAuth {
    int auth = -1, hmac = -1;
    bool online = false;

    // After each sweep, with the battery manager's USB online.
    bool due(bool chargerOnline)
    {
        const bool attached = chargerOnline && !online;
        online = chargerOnline;
        return auth < 0 || (attached && (auth == 0 || hmac == 0));
    }
    void publish(PbmState &b) const
    {
        if (auth < 0) return;
        b.value[PbmAuth] = auth;
        b.value[PbmHmac] = hmac;
        b.valid |= gaugeAuthFields();
    }
};

// Decides what is not 1 yet. bus is null when its pins did not map; item and size: what sm8750_smem_gauge_auth_info
// copied of item 418.
template <class Bus, class Sleep>
inline void gaugeAuthenticate(GaugeAuth &a, Bus *bus, uint8_t address, const uint8_t *item, int32_t size,
                              Sleep sleepMs)
{
    if (a.auth != 1) {
        uint8_t word[2];
        const uint8_t temperature = gaugeRegister(PbmTemperature);
        bool answered = bus && !bus->read(address, temperature, word, sizeof word);
        if (bus && !answered) {
            sleepMs(kGaugeTemperatureRetryMs);
            answered = !bus->read(address, temperature, word, sizeof word);
        }
        a.auth = answered ? 1 : 0;
    }
    if (a.hmac != 1)
        a.hmac = bus && size >= int32_t(kGaugeAuthAt + 2 * kGaugeAuthBytes) &&
                 gaugeHmac(*bus, address, item + kGaugeAuthAt, item + kGaugeAuthAt + kGaugeAuthBytes, sleepMs);
}

}  // namespace erhaipower
