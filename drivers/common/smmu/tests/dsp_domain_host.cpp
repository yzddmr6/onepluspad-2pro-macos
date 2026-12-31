// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include <cstdint>
#include "../Sm8750Dsp/Sm8750DspDomain.h"
#include "Sm8750DspMemory.h"

using namespace sm8750wifi::iova;
struct Registers {
    unsigned regs[16384]{};
    unsigned refuse = 0;
    unsigned read(unsigned at) { return regs[at/4]; }
    void write(unsigned at, unsigned value) {
        if (at != refuse) regs[at/4] = value;
    }
};
static uint64_t tick() { static uint64_t ms; return ++ms; }

int main()
{
    Window w;
    uint64_t table[1024]{};
    constexpr uint64_t pa = 0x8c0000000ull, root = pa + 0x800000;
    assert(buildWindow(w, table, table+512, root, pa, 0x800000, SM8750_DSP_SENSOR_IOVA));
    for (unsigned i=0; i<w.bytes; i+=4096) assert(translate(w, w.base+i)==pa+i);
    assert(!translate(w, w.base-1) && !translate(w, w.base+w.bytes));
    const unsigned ids[] = {0x1003,0x1083,0x1043,0x1063};
    Registers r;
    r.write(kIdr0,kIdr0S1ts|4);
    r.write(kIdr1,8);
    r.write(kIdr2,kIdr2Ptfs4k|0x20);
    sm8750dsp::Domain<Registers,4> d{r,ids,sizeof r.regs,tick};
    // OPD2413 IDR0: a conflicting high slot must be seen before allocation.
    r.write(kIdr0,0x4c017e84);
    r.write(smrOffset(131),0x80ff1003);
    assert(!d.bind(root) && !d.bankTouched);
    r.write(smrOffset(131),0);
    assert(d.bind(root) && d.nMatches == 4 && d.rollbackSmmu());
    r.write(kIdr0,kIdr0S1ts|3);
    assert(!d.bind(root) && !d.bankTouched);
    r.write(kIdr0,kIdr0S1ts|4);
    r.write(smrOffset(0),0x80ff1003);
    assert(!d.bind(root) && !d.bankTouched);
    r.write(smrOffset(0),0x80801003);
    unsigned oas = 0;
    assert(d.find(d.matches,d.nMatches,d.bank,d.cb,oas));
    const unsigned fields[] = {kCbTcr2, kCbMair0};
    for (unsigned reg : fields) {
        r.refuse = d.cb + reg;
        r.regs[r.refuse/4] = 0;
        assert(!d.bind(root) && d.nWritten == 0 && d.rollbackSmmu());
    }
    r.refuse = smrOffset(2);
    assert(!d.bind(root) && d.nWritten == 3);
    assert(d.rollbackSmmu() && !r.read(s2crOffset(0)) && !r.read(smrOffset(3)));
    r.refuse = 0;
    r.write(kTlbGStatus,1);
    assert(!d.bind(root) && !d.rollbackSmmu() && d.bankTouched);
    r.write(kTlbGStatus,0);
    assert(d.rollbackSmmu() && d.bind(root) && d.nMatches==3);
    for (unsigned i=0; i<d.nMatches; ++i) assert(r.read(s2crOffset(d.matches[i].slot))==d.bank);
}
