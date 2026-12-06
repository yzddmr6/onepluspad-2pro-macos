// SPDX-License-Identifier: BSD-2-Clause-Patent
// PMK8550 FIFO layout, events and SDAM capacity from OnePlusOSS/android_kernel_oneplus_sm8750
// fe7332c9b344a4000a3fc92bb72dcac76c4d7bc5, drivers/soc/qcom/pmic-pon-log.c
// and drivers/nvmem/qcom-spmi-sdam.c.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

namespace ponlog {
constexpr unsigned first = 0x4b, last = 0xbf, blockBytes = last - first + 1;
constexpr unsigned maxBlocks = 2;
struct Record {
    uint8_t state, event, data1, data0;
};
static_assert(sizeof(Record) == 4, "PON wire record");

struct Snapshot {
    unsigned blocks, pushBlock, pushAddr, count;
    Record records[maxBlocks * blockBytes / sizeof(Record)];  // oldest first
};

// read(block, register, destination, length) issues an observer read and returns
// null on success. Publish records only after both copies of all three header bytes agree.
template<class Read>
const char *capture(Read read, Snapshot &out)
{
    out = {};
    auto checkCapacity = [&](unsigned block) -> const char * {
        uint8_t units;
        if (const char *error = read(block, 0x44, &units, 1)) return error;
        return units * 32u < last - 0x40 + 1 ? "SDAM too small for PON FIFO" : nullptr;
    };
    if (const char *error = checkCapacity(0)) return error;
    uint8_t before[3], after[3];
    const char *error = read(0, 0x45, before, sizeof(before));
    if (error) return error;
    const unsigned blocks = unsigned(before[0]) + 1;
    if (blocks > maxBlocks) return "invalid SDAM count";
    if (before[1] < first || before[1] > last || before[2] >= blocks) return "invalid push cursor";
    for (unsigned block = 1; block < blocks; ++block)
        if (const char *error = checkCapacity(block)) return error;

    uint8_t ring[maxBlocks * blockBytes];
    for (unsigned block = 0; block < blocks; ++block) {
        for (unsigned pos = 0; pos < blockBytes; ) {
            const unsigned left = blockBytes - pos;
            const unsigned n = left < 8 ? left : 8;  // SPMI extended read, one peripheral per command
            error = read(block, first + pos, ring + block * blockBytes + pos, n);
            if (error) return error;
            pos += n;
        }
    }
    error = read(0, 0x45, after, sizeof(after));
    if (error) return error;
    for (unsigned i = 0; i < sizeof(before); ++i)
        if (after[i] != before[i]) return "incomplete: FIFO header changed";

    out.blocks = blocks;
    out.pushBlock = before[2];
    out.pushAddr = before[1];
    const unsigned size = blocks * blockBytes;
    const unsigned end = out.pushBlock * blockBytes + out.pushAddr - first;
    const unsigned slots = size / sizeof(Record);
    // The push cursor is the next byte to write. The partial oldest slot is
    // immediately after it. Neither the cursor nor the block size is record-aligned.
    unsigned pos = (end + size - slots * sizeof(Record)) % size;
    for (unsigned slot = 0; slot < slots; ++slot) {
        Record r = {ring[pos], ring[(pos + 1) % size], ring[(pos + 2) % size], ring[(pos + 3) % size]};
        if (r.state || r.event || r.data1 || r.data0) out.records[out.count++] = r;
        pos = (pos + sizeof(Record)) % size;
    }
    return nullptr;
}

inline const char *trigger(uint8_t event, unsigned code)
{
    if (event == 0x01) {
        switch (code) {
        case 0x0084: return "PS_HOLD";
        case 0x0085: return "HARD_RESET";
        case 0x0086: return "RESIN_N";
        case 0x0087: return "KPDPWR_N";
        case 0x0621: return "RTC_ALARM";
        case 0x0640: return "SMPL";
        case 0x18c0: return "PMIC_SID1_GPIO5";
        case 0x0202: case 0x18a0: case 0x2763: case 0x31c2: case 0x71c2: case 0x8732: return "USB_CHARGER";
        }
    } else {
        switch (code) {
        case 0x0080: return "KPDPWR_N_S2";
        case 0x0081: return "RESIN_N_S2";
        case 0x0082: return "KPDPWR_N_AND_RESIN_N_S2";
        case 0x0083: return "PMIC_WATCHDOG_S2";
        case 0x0084: return "PS_HOLD";
        case 0x0085: return "SW_RESET";
        case 0x0086: return "RESIN_N_DEBOUNCE";
        case 0x0087: return "KPDPWR_N_DEBOUNCE";
        case 0x21e3: return "PMIC_SID2_BCL_ALARM";
        case 0x31f5: return "PMIC_SID3_BCL_ALARM";
        case 0x11d0: return "PMIC_SID1_OCP";
        case 0x21d0: return "PMIC_SID2_OCP";
        case 0x41d0: return "PMIC_SID4_OCP";
        case 0x51d0: return "PMIC_SID5_OCP";
        }
    }
    return nullptr;
}

// The longest line contains all 16 FAULT_REASON1/2 names.
using Line = char[256];
inline void describe(const Record &r, unsigned index, Line &line)
{
    const unsigned data = unsigned(r.data1) << 8 | r.data0;
    if (r.event == 0x01 || r.event == 0x06) {
        const char *kind = r.event == 0x01 ? "pon-trigger" : "reset-trigger";
        const char *name = trigger(r.event, data);
        if (name) snprintf(line, sizeof(line), "#%u %s=%s (0x%04x)", index, kind, name, data);
        else snprintf(line, sizeof(line), "#%u %s=0x%04x SID=%x PID=%02x IRQ=%u",
                      index, kind, data, data >> 12, (data >> 4) & 255, data & 7);
        return;
    }
    if (r.event == 0x07) {
        const char *type = "UNKNOWN";
        switch (r.data0) {
        case 1: type = "WARM_RESET"; break;
        case 4: type = "SHUTDOWN"; break;
        case 7: type = "HARD_RESET"; break;
        }
        snprintf(line, sizeof(line), "#%u reset-type=%s (0x%02x)", index, type, r.data0);
        return;
    }
    if (r.event != 0x09 && r.event != 0x0a) {
        snprintf(line, sizeof(line), "#%u raw=0x%02x%02x%02x%02x", index, r.state, r.event, r.data1, r.data0);
        return;
    }
    static constexpr const char *reasons[] = {
        "GP_FAULT0", "GP_FAULT1", "GP_FAULT2", "GP_FAULT3", "MBG_FAULT", "OVLO", "UVLO", "AVDD_RB",
        "UNKNOWN_R2_0", "UNKNOWN_R2_1", "PMIC_RB", "FAULT_N", "FAULT_WATCHDOG", "PBS_NACK", "RESTART_PON", "OVERTEMP_STAGE3",
        "GP_FAULT4", "GP_FAULT5", "GP_FAULT6", "GP_FAULT7", "GP_FAULT8", "GP_FAULT9", "GP_FAULT10", "GP_FAULT11",
    };
    const bool third = r.event == 0x0a;
    const unsigned mask = third ? unsigned(r.data0) << 16 : data;
    unsigned used = snprintf(line, sizeof(line), "#%u fault%s=0x%x", index, third ? "3" : "1/2", third ? r.data0 : data);
    for (unsigned bit = 0; bit < 24 && used < sizeof(line); ++bit) {
        if (mask & (1u << bit)) used += snprintf(line + used, sizeof(line) - used, " %s", reasons[bit]);
    }
}

inline void recent(const Snapshot &s, Line &line)
{
    constexpr unsigned limit = 8;
    unsigned used = snprintf(line, sizeof(line), "recent (state/event/data1/data0):");
    for (unsigned i = s.count > limit ? s.count - limit : 0; i < s.count; ++i) {
        const Record &r = s.records[i];
        used += snprintf(line + used, sizeof(line) - used, " %02x%02x%02x%02x", r.state, r.event, r.data1, r.data0);
    }
}

template<class Append>
bool appendLines(const Snapshot &s, Append append)
{
    Line line;
    const unsigned slots = s.blocks * blockBytes / sizeof(Record);
    snprintf(line, sizeof(line), "%u/%u records, push SDAM[%u]+0x%02x%s", s.count, slots,
             s.pushBlock, s.pushAddr, s.count == slots ? ", full: older history may be lost" : "");
    if (!append(line)) return false;
    for (unsigned i = 0; i < s.count; ++i) {
        describe(s.records[i], i, line);
        if (!append(line)) return false;
    }
    recent(s, line);
    return append(line);
}
} // namespace ponlog
