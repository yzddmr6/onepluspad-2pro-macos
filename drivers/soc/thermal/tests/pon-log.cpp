// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PonObserver.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

using namespace ponlog;
namespace adc = pianothermal::adc;

// A forward-only PMIC writer, independent of the reader's backward cursor calculation.
struct Fifo {
    unsigned blocks = 2, block = 0, addr = first, headerReads = 0;
    uint8_t sizeUnits[2] = {4, 4};
    uint8_t bytes[2][256]{};
    void push(Record r) {
        for (uint8_t byte : {r.state, r.event, r.data1, r.data0}) {
            bytes[block][addr++] = byte;
            if (addr > last) {
                addr = first;
                block = (block + 1) % blocks;
            }
        }
    }
    const char *read(unsigned b, unsigned reg, uint8_t *dst, unsigned n) {
        assert(b < blocks && n && n <= 8);
        if (reg == 0x44) {
            assert(n == 1);
            *dst = sizeUnits[b];
        } else if (reg == 0x45) {
            assert(b == 0 && n == 3);
            dst[0] = uint8_t(blocks - 1);
            dst[1] = uint8_t(addr);
            dst[2] = uint8_t(block);
            ++headerReads;
        } else {
            assert(reg >= first && reg + n - 1 <= last);
            memcpy(dst, bytes[b] + reg, n);
        }
        return nullptr;
    }
    Snapshot snapshot() {
        Snapshot s;
        assert(!capture([&](auto... args) { return read(args...); }, s));
        assert(s.blocks == blocks && s.pushBlock == block && s.pushAddr == addr);
        assert(headerReads == 2);
        return s;
    }
};

static void allCursors() {
    for (unsigned blocks : {1u, 2u}) {
        const unsigned capacity = blocks * 117 / 4;
        for (unsigned start = 0; start < blocks * 117; ++start) {
            Fifo f;
            f.blocks = blocks;
            f.addr = first + start % 117;
            f.block = start / 117;
            // Overwrite the oldest records, leaving nonzero oldest fragments.
            for (unsigned i = 1; i <= capacity + 3; ++i)
                f.push({uint8_t(i), 6, 0xa5, uint8_t(255 - i)});
            Snapshot s = f.snapshot();
            assert(s.count == capacity);
            for (unsigned i = 0; i < s.count; ++i) {
                Record r = s.records[i];
                assert(r.state == i + 4 && r.event == 6 && r.data1 == 0xa5 && r.data0 == 255 - (i + 4));
            }
        }
    }
}

static void sparseAndRecent() {
    Fifo f;
    f.addr = last - 1; // first entry straddles the two SDAMs
    f.push({2, 6, 0, 0x84});
    f.push({});
    f.push({2, 7, 0, 4});
    f.push({0, 0, 0, 1}); // nonempty, unknown event still has raw evidence
    Snapshot s = f.snapshot();
    assert(s.count == 3);
    Line line;
    recent(s, line);
    assert(!strcmp(line, "recent (state/event/data1/data0): 02060084 02070004 00000001"));
    Fifo many;
    for (uint8_t i = 0; i < 12; ++i) many.push({1, 0x0e, 0, i});
    recent(many.snapshot(), line);
    assert(!strcmp(line, "recent (state/event/data1/data0): 010e0004 010e0005 010e0006 010e0007 010e0008 010e0009 010e000a 010e000b"));
    Fifo empty;
    assert(empty.snapshot().count == 0);
}

static void retainedSidFault() {
    Fifo f;
    f.push({0, 0x10, 0, 0x40});  // SID1 UVLO
    for (unsigned i = 0; i < 8; ++i) f.push({0, 0x0e, 0, 0});  // PON_SUCCESS
    std::vector<std::string> lines;
    assert(appendLines(f.snapshot(), [&](const char *line) {
        lines.emplace_back(line);
        return true;
    }));
    assert(lines.size() == 11 && lines[1] == "#0 raw=0x00100040");
    for (unsigned i = 1; i <= 8; ++i)
        assert(lines[i + 1] == "#" + std::to_string(i) + " raw=0x000e0000");
    assert(lines.back() == "recent (state/event/data1/data0): 000e0000 000e0000 000e0000 000e0000 000e0000 000e0000 000e0000 000e0000");
}

static void invalidHeader(unsigned count, unsigned addr, unsigned block) {
    Snapshot s{};
    unsigned reads = 0;
    const char *error = capture([&](unsigned b, unsigned reg, uint8_t *dst, unsigned n) -> const char * {
        assert(b == 0);
        if (++reads == 1) {
            assert(reg == 0x44 && n == 1);
            *dst = 4;
            return nullptr;
        }
        assert(reads == 2 && reg == 0x45 && n == 3);
        dst[0] = uint8_t(count);
        dst[1] = uint8_t(addr);
        dst[2] = uint8_t(block);
        return nullptr;
    }, s);
    assert(error && reads == 2 && s.count == 0 && s.blocks == 0);
}

static void failures() {
    for (unsigned n = 0; n <= 255; ++n) {
        if (n > 1) invalidHeader(n, first, 0);
        if (n < first || n > last) invalidHeader(1, n, 0);
        if (n >= 1) invalidHeader(0, first, n);
        if (n >= 2) invalidHeader(1, last, n);
    }
    for (int field = 0; field < 3; ++field) {
        Fifo f;
        f.push({1, 1, 6, 0x21});
        Snapshot s{};
        const char *error = capture([&](unsigned b, unsigned reg, uint8_t *v, unsigned n) {
            f.read(b, reg, v, n);
            if (f.headerReads == 2) v[field] ^= 1;
            return static_cast<const char *>(nullptr);
        }, s);
        assert(error && strstr(error, "changed") && s.count == 0 && s.blocks == 0);
    }
    // Fail each individual bus read, including the final header, without publishing a prefix.
    for (unsigned fail = 1; fail <= 34; ++fail) {
        Fifo f;
        f.push({2, 7, 0, 4});
        Snapshot s{};
        unsigned calls = 0;
        const char *error = capture([&](unsigned b, unsigned reg, uint8_t *v, unsigned n) {
            return ++calls == fail ? "read denied" : f.read(b, reg, v, n);
        }, s);
        assert(error && calls == fail && s.count == 0 && s.blocks == 0);
    }
    for (unsigned small : {0u, 1u}) {
        Fifo f;
        f.sizeUnits[small] = 3;  // valid through 0x9f only
        Snapshot s{};
        s.count = 1;
        unsigned sizeReads = 0;
        const char *error = capture([&](unsigned b, unsigned reg, uint8_t *dst, unsigned n) {
            assert(reg < first);  // no FIFO reads until every declared block covers 0xbf
            if (reg == 0x44) assert(b == sizeReads++);
            return f.read(b, reg, dst, n);
        }, s);
        assert(error && !strcmp(error, "SDAM too small for PON FIFO") && sizeReads == small + 1);
        assert(!s.count && !s.blocks);
    }
}

static void events() {
    Line line;
    struct Example { Record r; const char *text; };
    const Example examples[] = {
        {{4, 6, 0, 0x83}, "reset-trigger=PMIC_WATCHDOG_S2"}, {{1, 1, 6, 0x21}, "pon-trigger=RTC_ALARM"},
        {{1, 1, 0, 0x85}, "pon-trigger=HARD_RESET"}, {{4, 6, 0, 0x85}, "reset-trigger=SW_RESET"},
        {{1, 1, 0, 0x84}, "pon-trigger=PS_HOLD"}, {{4, 6, 0, 0x84}, "reset-trigger=PS_HOLD"},
        {{4, 6, 0xa3, 0x16}, "0xa316 SID=a PID=31 IRQ=6"},
        {{2, 7, 0xff, 1}, "reset-type=WARM_RESET"}, {{2, 7, 0, 4}, "reset-type=SHUTDOWN"},
        {{2, 7, 0, 7}, "reset-type=HARD_RESET"}, {{2, 7, 0, 2}, "UNKNOWN (0x02)"},
        {{0, 9, 0x10, 0x40}, "fault1/2=0x1040 UVLO FAULT_WATCHDOG"},
        {{0, 10, 0xff, 0x81}, "fault3=0x81 GP_FAULT4 GP_FAULT11"},
        {{0, 9, 0xff, 0xff}, "RESTART_PON OVERTEMP_STAGE3"},
    };
    for (const auto &e : examples) {
        describe(e.r, 12, line);
        assert(!strncmp(line, "#12 ", 4) && strstr(line, e.text));
    }
    describe({1, 0xee, 2, 3}, 0, line);
    assert(!strcmp(line, "#0 raw=0x01ee0203"));
}

// Exercise the actual observer adapter and shared PianoSpmi transaction. Only a
// read command to one of the declared APIDs is legal, including on error paths.
struct ArbiterModel {
    Fifo fifo;
    uint32_t version = 0x70000000, status = 1;
    bool secondMapped = true;
    unsigned commands = 0, active = 0;
    uint8_t data[8]{};
    uint32_t read(adc::Win win, unsigned off) {
        if (win == adc::Win::core) {
            if (off == 0) return version;
            if (off == 4) return 12;
            assert(off >= 0x2000 && off < 0x2030 && off % 4 == 0);
            switch ((off - 0x2000) / 4) {
            case 2: case 7: return 0x07400; // both match SDAM5, prefer the AP-owned APID 7
            case 9: return secondMapped ? 0x07500 : 0;
            default: return 0x17100;
            }
        }
        if (win == adc::Win::cnfg) {
            assert(off == 8 || off == 28 || off == 36);
            return off == 28 ? 0 : 1;
        }
        assert(win == adc::Win::obsv && off / 32 == active);
        if (off % 32 == 8) return status;
        assert(off % 32 == 24 || off % 32 == 28);
        unsigned i = off % 32 - 24;
        return unsigned(data[i]) | unsigned(data[i+1]) << 8 | unsigned(data[i+2]) << 16 | unsigned(data[i+3]) << 24;
    }
    void write(adc::Win win, unsigned off, uint32_t cmd) {
        assert(win == adc::Win::obsv && off % 32 == 0 && cmd >> 27 == 1);
        active = off / 32;
        assert(active == 7 || (active == 9 && secondMapped));
        unsigned reg = (cmd >> 4) & 255, n = (cmd & 7) + 1;
        assert(cmd == ((1u << 27) | (reg << 4) | (n - 1)));
        ++commands;
        if (status == 1) fifo.read(active == 7 ? 0 : 1, reg, data, n);
    }
    adc::Io io() {
        return {this,
            [](void *p, adc::Win w, uint32_t o) { return static_cast<ArbiterModel *>(p)->read(w, o); },
            [](void *p, adc::Win w, uint32_t o, uint32_t v) { static_cast<ArbiterModel *>(p)->write(w, o, v); },
            [](void *, uint32_t) { assert(false); }, nullptr};
    }
};

static void observer() {
    static_assert(erhai::ponLogSid == 0 && erhai::ponLogBases[0] == 0x7400 && erhai::ponLogBases[1] == 0x7500);
    Snapshot s{};
    ArbiterModel m;
    m.fifo.push({1, 1, 6, 0x21});
    assert(!captureSpmi(m.io(), s) && m.commands == 34 && s.count == 1 && s.records[0].data0 == 0x21);
    m.secondMapped = false;
    assert(!strcmp(captureSpmi(m.io(), s), "PON SDAM missing from APID map") && !s.count);
    m.fifo.blocks = 1;
    assert(!captureSpmi(m.io(), s) && s.count == 1);
    m.status = 5;  // DONE | DENIED
    m.commands = 0;
    assert(!strcmp(captureSpmi(m.io(), s), "SPMI transaction denied") && m.commands == 1 && !s.count);
    m.version = 0x60000000;
    m.commands = 0;
    s.count = 1;
    assert(!strcmp(captureSpmi(m.io(), s), "unsupported SPMI arbiter") && !m.commands && !s.count);
}

int main() {
    allCursors();
    sparseAndRecent();
    retainedSidFault();
    failures();
    events();
    observer();
    puts("pon-log: 351 cursor positions, retained SID fault, SDAM capacities, malformed/moving headers, read failures, event decoding and observer commands passed");
}
