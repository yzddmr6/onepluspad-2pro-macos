// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-side checks for the OPD2515 compatibility descriptor and output parser.
#include "../Opd2515Compat.h"
#include <cassert>
#include <cstdio>

using namespace erhaiopd;

static void testDescriptor()
{
    auto walk = [](const uint8_t *buf, size_t size, unsigned &inMask, unsigned &outMask) {
        unsigned depth = 0, reportId = 0;
        inMask = outMask = 0;
        for (size_t i = 0; i < size;) {
            const uint8_t b = buf[i++];
            unsigned len = b & 3;
            if (len == 3) len = 4;
            assert(i + len <= size);
            uint32_t value = 0;
            for (unsigned k = 0; k < len; ++k) value |= uint32_t(buf[i + k]) << (8 * k);
            i += len;
            switch (b & 0xfc) {
            case 0x84: reportId = value; break;
            case 0xa0: ++depth; break;
            case 0xc0: assert(depth > 0); --depth; break;
            case 0x80: if (reportId < 32) inMask |= 1u << reportId; break;
            case 0x90: if (reportId < 32) outMask |= 1u << reportId; break;
            default: break;
            }
        }
        assert(depth == 0);
    };
    unsigned ctrlIn = 0, ctrlOut = 0, kbdIn = 0, kbdOut = 0;
    walk(kControlDescriptor, sizeof kControlDescriptor, ctrlIn, ctrlOut);
    assert(ctrlIn == 0 && (ctrlOut & (1u << 6)) && (ctrlOut & (1u << 7)));
    walk(kKeyboardDescriptor, sizeof kKeyboardDescriptor, kbdIn, kbdOut);
    assert((kbdIn & (1u << 1)) && (kbdIn & (1u << 2)) && (kbdOut & (1u << 1)));
}

static void testPackets()
{
    // Standard 12-byte keys packet [07 11 mods k0..k5 00 00 checksum].
    const uint8_t keys[] = {0x07, 0x11, 0x02, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x00, 0x00, 0x4a};
    auto p = parseOutput(keys, sizeof keys, 7);
    assert(p.kind == InjectKind::Keys && p.mods == 0x02);
    assert(p.keys[0] == 0x04 && p.keys[5] == 0x09);

    // Fallback 11-byte form without report ID.
    auto p2 = parseOutput(keys + 1, sizeof keys - 1, 7);
    assert(p2.kind == InjectKind::Keys && p2.mods == 0x02);
    assert(p2.keys[0] == 0x04 && p2.keys[5] == 0x09);

    // Consumer tap: usage 0x00e9 (volume up) at bytes 9..10 including report ID.
    const uint8_t consumer[] = {0x07, 0x12, 0, 0, 0, 0, 0, 0, 0, 0xe9, 0x00, 0x00};
    auto c = parseOutput(consumer, sizeof consumer, 7);
    assert(c.kind == InjectKind::Consumer && c.consumer == 0x00e9);
    auto c2 = parseOutput(consumer + 1, sizeof consumer - 1, 7);
    assert(c2.kind == InjectKind::Consumer && c2.consumer == 0x00e9);

    const uint8_t clear[] = {0x07, 0x13, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x4e};
    assert(parseOutput(clear, sizeof clear, 7).kind == InjectKind::Clear);

    const uint8_t rect[] = {0x07, 0x14, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x03, 0x00};
    auto r = parseOutput(rect, sizeof rect, 7);
    assert(r.kind == InjectKind::Rect && r.x0 == 0x0100 && r.y0 == 0x0302 &&
           r.x1 == 0x0504 && r.y1 == 0x0706 && r.flags == 3);

    const uint8_t config[16] = {0x06, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    assert(parseOutput(config, sizeof config, 6).kind == InjectKind::Config);
    assert(parseOutput(config, sizeof config, 7).kind == InjectKind::Config);

    assert(parseOutput(nullptr, 0, 0).kind == InjectKind::None);
}

int main()
{
    testDescriptor();
    testPackets();
    std::puts("opd2515 compat descriptor and packets PASS");
    return 0;
}
