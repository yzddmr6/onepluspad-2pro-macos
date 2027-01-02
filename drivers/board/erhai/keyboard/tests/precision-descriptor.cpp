// SPDX-License-Identifier: GPL-2.0-only
#include "precision-fixture.h"
#include <cstdio>

using namespace fixture;
using erhaiptp::Layout;

int main() {
    const Bytes map = keys + pad(4) + config;
    const Parsed p(map);
    assert(p.ok && p.rest == keys);
    const auto &l = p.layout;
    assert(l.modeId == 10 && l.modeBytes == 2 && l.touchId == 6 && l.fingers == 4);
    assert(l.width == 10000 && l.height == 5000 && l.input[6] == 25);
    assert(l.finger[3].id.bit == 122 && l.finger[3].x.bit == 128 && l.finger[3].y.bit == 144);
    assert(l.scan.bit == 160 && l.count.bit == 176 && l.button.bit == 184);
    assert(l.input[1] == 2 && l.output[1] == 2 && l.input[2] == 2 && l.input[3] == 3);
    assert(!l.relative[1] && !l.relative[2] && l.relative[3]);
    assert(l.route(1,2) == Layout::pass && l.route(3,3) == Layout::pass && l.route(6,25) == Layout::touch);
    assert(l.route(256,1) == Layout::ignore && l.route(8,2) == Layout::ignore);
    assert(l.route(1,1) == Layout::invalid && l.route(6,26) == Layout::invalid);
    for (size_t i = 0; i < map.size(); ++i) assert(!Parsed(Bytes(map.begin(), map.begin() + i)).ok);
    assert(!Parsed(keys + pad(1,1) + config).ok && !Parsed(pad(6) + config).ok);
    assert(!Parsed(pad(1,6,0) + config).ok && !Parsed(pad() + pad() + config).ok);
    assert(!Parsed(pad() + config + config).ok);
    for (uint8_t max : {0, 1, 2}) {
        auto bad = config;
        bad[13] = max;
        assert(!Parsed(pad() + bad).ok);
    }
    for (auto field : {Bytes{9,0x52,0xb1,2}, Bytes{9,0x57,0xb1,2}, Bytes{0x85,11,9,0x52,0xb1,2}}) {
        auto bad = config;
        bad.insert(bad.end()-1,field.begin(),field.end());
        assert(!Parsed(pad() + bad).ok);
    }
    // Selector zero is Volume Up. An all-zero disconnect report would press it.
    Bytes array{5,12,9,1,0xa1,1,0x85,2,0x15,0,0x25,2,0x75,8,0x95,1,9,0xe9,9,0xea,9,0,0x81,0,0xc0};
    assert(!Parsed(array + pad() + config).ok);
    // Do not pass an arbitrary output report from a shared interface to
    // a physical device. The keyboard LED bitmap and padding are sufficient.
    auto nonLed = keys;
    for (unsigned i = 0; i + 1 < nonLed.size(); ++i)
        if (nonLed[i] == 5 && nonLed[i+1] == 8) nonLed[i+1] = 12;
    assert(!Parsed(nonLed + pad() + config).ok);
    auto mixedOutput = keys;
    for (unsigned i = 0; i + 1 < mixedOutput.size(); ++i) {
        if (mixedOutput[i] != 0x91 || mixedOutput[i+1] != 1) continue;
        mixedOutput.insert(mixedOutput.begin()+i, {9,6,0x95,1,0x91,2});
        break;
    }
    assert(!Parsed(mixedOutput + pad() + config).ok);
    auto feature = keys;
    feature.insert(feature.end()-1,{9,0x38,0xb1,2});
    assert(!Parsed(feature + pad() + config).ok);
    auto right = pad();
    right.insert(right.end()-1,{9,3,0x81,2});
    assert(!Parsed(right + config).ok);
    for (auto d : {feature, array}) {
        auto split = d + pad() + config;
        erhaiptp::Parser parser;
        Layout layout;
        unsigned size;
        Bytes rest(split.size());
        assert(parser.parse(split.data(),split.size(),layout,rest.data(),size,true));
        assert(!size && !layout.input[1] && !layout.input[2] && !layout.input[3] && layout.input[6]);
    }
    assert(!l.certificationId);
    auto status = pad();
    status.insert(status.end()-1, {5,13,0x85,8,9,0x55,0x25,15,0x75,8,0x95,1,0xb1,2,
                                  6,0,255,0x85,9,9,0xc5,0x26,255,0,0x96,0,1,0xb1,2});
    const Parsed read(status + config);
    assert(read.ok);
    assert(read.layout.certificationId == 9 && Layout::certificationBytes == 257);
    auto shorter = status;
    shorter[shorter.size()-4] = 0;
    assert(!Parsed(shorter + config).ok);
    shorter[shorter.size()-5] = 255;
    const Parsed other(shorter + config);
    assert(other.ok && !other.layout.certificationId);
    status.insert(status.end()-1,{0x95,1,0xb1,3});
    assert(!Parsed(status + config).ok);
    auto selective = config;
    selective.insert(selective.end()-1, {0x85,11,9,0x57,9,0x58,0x25,1,0x75,1,0x95,2,0xb1,2,
                                         0x95,6,0xb1,3});
    const Parsed on(pad() + selective);
    assert(on.ok && on.layout.selectId == 11 && on.layout.selectBytes == 2 && on.layout.switches == 3);
    for (Bytes extra : {Bytes{9,0x57,0xb1,2},Bytes{9,0x60,0xb1,2}}) {
        auto unsafe = selective;
        unsafe.insert(unsafe.end()-1,extra.begin(),extra.end());
        assert(!Parsed(pad() + unsafe).ok);
    }
    auto unrelated = config;
    unrelated[3] = 5;
    assert(!Parsed(unrelated + pad()).ok);
    auto shared = config;
    shared[3] = 4;
    assert(!Parsed(map + shared).ok);
    auto padded = config;
    padded.insert(padded.end()-1, {0xb1,1});
    const Parsed q(pad() + padded);
    assert(q.ok && q.layout.modeBytes == 3 && q.rest.empty());
    for (size_t i = 0; i < map.size(); ++i) {
        auto mutated = map;
        for (unsigned v = 0; v < 256; ++v) {
            mutated[i] = uint8_t(v);
            const Parsed trial(mutated);
            if (trial.ok) {
                assert(trial.layout.input[trial.layout.touchId] <= erhaiptp::maxReport);
                assert(trial.layout.modeId && trial.layout.modeBytes >= 2);
            }
        }
    }
    std::printf("Precision descriptor passed (%zu single-byte substitutions)\n",map.size()*256);
}
