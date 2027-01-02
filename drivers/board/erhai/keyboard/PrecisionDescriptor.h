// SPDX-License-Identifier: GPL-2.0-only
// HID 1.11 sections 6.2.2.2 and 6.2.2.4-8. Microsoft Windows Precision Touchpad
// and Configuration collections. Only dedicated configuration reports may be written.
#pragma once
#include <stdint.h>

namespace erhaiptp {
// Local memory budgets, not HID maxima. Bound stack buffers to 128 bytes
// each and keep at most 8 KiB of descriptor data per interface.
constexpr unsigned maxReport = 128, maxDescriptor = 8192;
struct Field {
    uint16_t bit;
    uint8_t bits;
    uint32_t max;
    explicit operator bool() const { return bits != 0; }
    uint32_t value(const uint8_t *bytes) const {
        uint32_t v = 0;
        for (unsigned i = 0; i < bits; ++i)
            v |= uint32_t(bytes[(bit + i) / 8] >> ((bit + i) % 8) & 1) << i;
        return v;
    }
};
struct Finger { Field tip, confidence, id, x, y; };
struct Layout {
    // The existing MT2 child has five slots (PogoContacts.h). Lengths include the report ID.
    Finger finger[5];
    Field count, button, external, scan;
    uint32_t width, height; // hundredths of a millimetre
    uint8_t fingers, touchId, modeId, modeBytes;
    uint8_t selectId, selectBytes, switches, controls;
    uint8_t certificationId;
    static constexpr unsigned certificationBytes = 1 + 256; // Microsoft PTP certification status
    uint16_t input[256], output[256];
    // Budget one relative field group per possible ID, shared by all
    // reports. One main item can cover both axes and the wheel.
    struct Delta { uint16_t first, end; uint8_t id; } deltas[256];
    unsigned deltaCount;
    bool relative[256], absolute[256];
    void clearMotion(uint8_t *report) const {
        const uint8_t id = report[0];
        if (!relative[id]) return;
        for (unsigned i = 0; i < deltaCount; ++i) {
            const auto &d = deltas[i];
            if (d.id != id) continue;
            for (unsigned bit = d.first; bit < d.end; ++bit)
                report[1 + bit / 8] &= uint8_t(~(1u << (bit % 8)));
        }
    }
    enum Route { ignore, touch, pass, invalid };
    Route route(unsigned id, uint64_t length) const {
        if (id > 255 || !input[id]) return ignore;
        if (length != input[id]) return invalid;
        return id == touchId ? touch : pass;
    }
    // linux-sm8750 e8702034 drivers/hid/hid-multitouch.c:85,668-672,1834-1859.
    static constexpr uint8_t touchMode = 3;
};

// Heap allocated by probe. Keep input, output and feature ownership separate (HID 1.11 §6.2.2.7).
class Parser {
    struct Globals {
        uint32_t page, size, count, unit, high, physicalHigh;
        int32_t low, physicalLow, exponent;
        uint8_t id;
    } g;
    // Cap untrusted local usages at 256 bytes per parser. Large contiguous
    // Usage Minimum/Maximum runs still use one entry (HID 1.11 §6.2.2.8).
    struct Range { uint32_t first, last; } ranges[32];
    unsigned used, depth, collection, fingerDepth;
    uint32_t first;
    bool pending;
    enum Kind { input, output, feature, kinds };
    struct Report { uint16_t bits, owner; bool data; } reports[kinds][256];
    enum { other, pad, config, keys, consumer, mouse } app;
    bool havePad, haveConfig, relativeX, relativeY, separate;
    bool keep() const { return app == keys || app == consumer || app == mouse; }

    uint32_t usage(unsigned i) const {
        for (unsigned j = 0; j < used; ++j) {
            const auto &r = ranges[j];
            if (i <= r.last - r.first) return r.first + i;
            i -= r.last - r.first + 1;
        }
        return used ? ranges[used - 1].last : 0;
    }
    uint32_t length() const {
        // HID 1.11 §6.2.2.7, SI linear centimetres or English linear inches.
        if ((g.unit != 0x11 && g.unit != 0x13) || g.physicalLow || !g.physicalHigh) return 0;
        uint64_t v = uint64_t(g.physicalHigh) * (g.unit == 0x11 ? 1000 : 2540);
        for (int e = g.exponent; e > 0 && v <= UINT32_MAX; --e) v *= 10;
        for (int e = g.exponent; e < 0; ++e) v /= 10;
        return v > UINT32_MAX ? 0 : uint32_t(v);
    }
    bool field(Layout &l, unsigned u, unsigned bit) {
        Field *to = nullptr;
        if (fingerDepth) {
            auto &f = l.finger[l.fingers];
            if (u == 0xd0042) to = &f.tip;
            if (u == 0xd0047) to = &f.confidence;
            if (u == 0xd0051) to = &f.id;
            if (u == 0x10030 || u == 0x10031) {
                auto &extent = u == 0x10030 ? l.width : l.height;
                const auto mm = length();
                if (!mm || (extent && extent != mm)) return false;
                extent = mm;
                to = u == 0x10030 ? &f.x : &f.y;
            }
        } else {
            if (u == 0xd0054) to = &l.count;
            if (u == 0xd0056 && g.size == 16 && g.high == 65535 && g.unit == 0x1001 && g.exponent == -4)
                to = &l.scan;
            // hid-multitouch.c:1000-1008, board switch and external primary button.
            if (u >> 16 == 9 && u != 0x90001 && u != 0x90002) return false;
            if (u == 0x90001) to = &l.button;
            if (u == 0x90002) to = &l.external;
        }
        if (!to) return true;
        if (*to || g.low || !g.high || g.size > 32 || (g.size < 32 && g.high >= (1u << g.size))) return false;
        *to = {uint16_t(bit), uint8_t(g.size), g.high};
        return true;
    }
    bool data(Layout &l, Kind k, unsigned flags) {
        if (!depth || !g.id || !g.size || !g.count || g.size > 65535 || g.count > 65535) return false;
        Report &r = reports[k][g.id];
        if (r.owner && r.owner != collection) return false;
        r.owner = uint16_t(collection);
        const unsigned start = r.bits;
        if (g.size * g.count > 65535u - start) return false;
        r.bits += g.size * g.count;
        // A split keyboard stays with its own driver. Do not advertise a shared
        // keyboard or mouse feature on the virtual child if we cannot service it.
        if (separate && keep()) return true;
        if (k == feature) {
            if (keep()) return false;
            if (flags & 1) return true;
            // Microsoft PTP certification status, 256 octets. Some devices
            // need the host to fetch it once (hid-multitouch.c:601-605).
            if (app == pad && !fingerDepth && !start && flags == 2 && used == 1 &&
                usage(0) == 0xff0000c5 && usage(255) == 0xff0000c5 &&
                g.size == 8 && g.count == 256 && !g.low && g.high == 255) {
                if (l.certificationId) return false;
                l.certificationId = g.id;
            }
            if (app == config) {
                if (g.id == l.modeId || g.count > 8 * maxReport) return false;
                for (unsigned i = 0; i < g.count; ++i) {
                    // Precision Touchpad Configuration Collection, Selective
                    // Reporting: enable surface and button reports, never other fields.
                    const auto u = usage(i);
                    if (u == 0xd0057 || u == 0xd0058) {
                        const auto bit = start + i;
                        const uint8_t control = u == 0xd0057 ? 1 : 2;
                        if ((l.selectId && l.selectId != g.id) || (l.controls & control) ||
                            (r.data && l.selectId != g.id) || g.size != 1 || g.low || g.high != 1 ||
                            flags != 2 || bit >= 8 || (i && l.selectId != g.id)) return false;
                        l.selectId = g.id;
                        l.controls |= control;
                        l.switches |= uint8_t(1u << bit);
                        continue;
                    }
                    if (g.id == l.selectId) return false;
                    if (u != 0xd0052) continue;
                    if (l.modeId || r.data || start || g.count != 1 || g.size < 2 || g.size > 8 || flags != 2 ||
                        g.low || g.high < Layout::touchMode || g.high >= (1u << g.size)) return false;
                    l.modeId = g.id;
                }
            }
            r.data = true;
            return true;
        }
        if (k == output && !keep()) return true; // never forward output for a removed collection
        if (r.bits > 8 * (maxReport - 1)) return false;
        if (k == output) {
            // HID Usage Tables, LED page 0x08, keyboard indicators 1..5.
            // The forwarded child may change these bits only. Reject mixed
            // output rather than writing zeros to an unrelated control.
            if (app != keys) return false;
            if (!(flags & 1)) {
                if (flags != 2 || g.size != 1 || g.low || g.high != 1) return false;
                for (unsigned i = 0; i < g.count; ++i) {
                    const auto u = usage(i);
                    if (u < 0x80001 || u > 0x80005) return false;
                }
                r.data = true;
            }
            if (r.data) l.output[g.id] = 1 + (r.bits + 7) / 8;
            return true;
        }
        if (app != pad && !keep()) return false;
        l.input[g.id] = 1 + (r.bits + 7) / 8;
        if (app == pad) {
            if (l.touchId && l.touchId != g.id) return false;
            l.touchId = g.id;
            if (flags & 1) return true;
            if ((flags & 7) != 2) return false;
            for (unsigned i = 0; i < g.count; ++i)
                if (!field(l, usage(i), start + i * g.size)) return false;
        } else if (!(flags & 1)) {
            if (flags & 4) {
                if (g.low > 0 || l.deltaCount == sizeof l.deltas / sizeof *l.deltas) return false;
                l.deltas[l.deltaCount++] = {uint16_t(start), r.bits, g.id};
                l.relative[g.id] = true;
            } else l.absolute[g.id] = true;
            // lift() uses all zeroes. HID 1.11 §6.2.2.5 arrays index usages
            // starting at Logical Minimum. Require the keyboard's No Event at zero.
            if (!(flags & 2)) {
                if (app != keys || g.low || usage(0) != 0x70000) return false;
            } else if (!(flags & 4) && g.low) return false;
            if (app != mouse) return true;
            for (unsigned i = 0; i < g.count; ++i) {
                const auto u = usage(i);
                if (u != 0x10030 && u != 0x10031) continue;
                if ((flags & 7) != 6) return false;
                if (u == 0x10030) relativeX = true;
                else relativeY = true;
            }
        }
        return true;
    }
    bool begin(Layout &l, unsigned type) {
        const auto u = usage(0);
        if (!depth) {
            if (type != 1 || !u || used != 1 || ranges[0].first != ranges[0].last) return false; // application
            ++collection;
            app = u == 0xd0005 ? pad : u == 0xd000e ? config : u == 0x10006 ? keys :
                  u == 0xc0001 ? consumer : u == 0x10002 ? mouse : other;
            if ((app == pad && havePad) || (app == config && haveConfig)) return false;
            havePad |= app == pad;
            haveConfig |= app == config;
            relativeX = relativeY = false;
        } else if (app == pad && u == 0xd0022) {
            if (fingerDepth || l.fingers == 5) return false;
            fingerDepth = depth + 1;
        }
        ++depth;
        return true;
    }
    bool end(Layout &l) {
        if (!depth) return false;
        if (depth == fingerDepth) {
            const auto &f = l.finger[l.fingers++];
            if (!f.tip || !f.id || !f.x || !f.y) return false;
            fingerDepth = 0;
        }
        --depth;
        return separate || depth || app != mouse || (relativeX && relativeY);
    }
public:
    // REST has size bytes. Preserve global items across dropped applications, since
    // keyboard and consumer controls that follow may depend on them.
    bool parse(const uint8_t *d, unsigned size, Layout &l, uint8_t *rest, unsigned &restSize, bool split = false) {
        separate = split;
        if (!size || size > maxDescriptor) return false;
        g = {};
        used = depth = collection = fingerDepth = 0;
        pending = havePad = haveConfig = false;
        app = other;
        for (auto &kind : reports)
            for (auto &r : kind) r = {};
        l = {};
        restSize = 0;
        unsigned complete = 0, start = 0;
        for (unsigned at = 0; at < size;) {
            const uint8_t head = d[at];
            const unsigned n = (head & 3) == 3 ? 4 : head & 3, next = at + n + 1, tag = head & 0xfc;
            if (next > size) return false;
            uint32_t raw = 0;
            for (unsigned i = 0; i < n; ++i) raw |= uint32_t(d[at + 1 + i]) << (8 * i);
            const int32_t value = n == 1 ? int8_t(raw) : n == 2 ? int16_t(raw) : int32_t(raw);
            if (tag != 0xc0 && !n) return false;
            switch (tag) {
            case 0x04: if (raw > 65535) return false; g.page = raw; break;
            case 0x14: g.low = value; break;
            case 0x24: g.high = raw; break;
            case 0x34: g.physicalLow = value; break;
            case 0x44: g.physicalHigh = raw; break;
            case 0x54: g.exponent = raw & 15; if (g.exponent > 7) g.exponent -= 16; break;
            case 0x64: g.unit = raw; break;
            case 0x74: g.size = raw; break;
            case 0x84: if (!raw || n != 1) return false; g.id = uint8_t(raw); break;
            case 0x94: g.count = raw; break;
            case 0x08: case 0x18: case 0x28: {
                const auto u = n == 4 ? raw : (g.page << 16) | raw;
                if (pending != (tag == 0x28)) return false;
                if (tag == 0x18) { first = u; pending = true; break; }
                if (used == sizeof ranges / sizeof *ranges) return false;
                if (pending && (first > u || first >> 16 != u >> 16)) return false;
                ranges[used++] = {pending ? first : u, u};
                pending = false;
                break;
            }
            case 0xa0: if (!begin(l, raw)) return false; break;
            case 0xc0: if (n || !end(l)) return false; break;
            case 0x80: case 0x90: case 0xb0:
                if (!data(l, tag == 0x80 ? input : tag == 0x90 ? output : feature, raw)) return false;
                break;
            default: return false; // no long items, delimiters or global push/pop
            }
            if (!(head & 12)) {
                if (pending) return false;
                used = 0;
                for (unsigned i = start; i < next;) {
                    const unsigned stop = i + 1 + ((d[i] & 3) == 3 ? 4 : d[i] & 3);
                    if (keep() || (d[i] & 12) == 4)
                        for (unsigned j = i; j < stop; ++j) rest[restSize++] = d[j];
                    i = stop;
                }
                if (keep() && !depth) complete = restSize;
                start = next;
            }
            at = next;
        }
        restSize = separate ? 0 : complete;
        if (depth || start != size || !l.count || !l.fingers || !l.modeId) return false;
        const unsigned bytes = 1 + (reports[feature][l.modeId].bits + 7) / 8;
        if (bytes > maxReport) return false;
        l.modeBytes = uint8_t(bytes);
        if (l.certificationId && reports[feature][l.certificationId].bits != 256 * 8) return false;
        if (l.selectId) {
            const auto n = 1u + (reports[feature][l.selectId].bits + 7) / 8;
            if (n > maxReport || l.controls != 3) return false;
            l.selectBytes = uint8_t(n);
        }
        return true;
    }
};
}
