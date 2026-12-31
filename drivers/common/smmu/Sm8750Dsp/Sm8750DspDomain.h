// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../../../soc/wifi/Sm8750Wifi/WifiSmmuWindow.h"
namespace sm8750dsp {
using namespace sm8750wifi::iova;
struct Match { unsigned slot; uint32_t oldSmr, oldS2cr, desired; };
// One device-lifetime domain per DSP client. The caller holds Sm8750AppsSmmuGuard
// from the first register read through commit or rollback.
template<class Registers, unsigned count>
struct Domain {
Registers &mmu;
const unsigned (&ids)[count];
unsigned bytes;
uint64_t (*nowMs)();
Match matches[count] = {};
unsigned nMatches = 0, nWritten = 0, bank = 0, cb = 0;
bool bankTouched = false;
bool find(Match (&matches)[count], unsigned &nMatches, unsigned &bank, unsigned &cb, unsigned &oas) {
    const unsigned id0 = mmu.read(kIdr0), id1 = mmu.read(kIdr1), id2 = mmu.read(kIdr2);
    unsigned groups = id0 & 255, banks = id1 & 255, pages = 2u << ((id1 >> 28) & 7);
    // NUMSMRG is eight bits. OPD2413 IDR0 reports 132, including slots above 127.
    oas = idr2Oas(id2);
    if (!(id0 & kIdr0S1ts) || !(id2 & kIdr2Ptfs4k) || (id1 >> 31) || !groups || banks < 2 ||
        banks > 128 || (pages + banks)*4096 > bytes || !oas || oas > 5) return false;
    bool used[128] = {}, covered[count] = {};
    unsigned freeSlots[count], nFree = 0;
    nMatches = 0;
    for (unsigned i=0; i<groups; ++i) {
        unsigned smr = mmu.read(smrOffset(i)), s2cr = mmu.read(s2crOffset(i));
        if (!(smr >> 31)) { if (nFree < count) freeSlots[nFree++] = i; continue; }
        const unsigned type = (s2cr >> 16) & 3, assigned = s2cr & 255, mask = (smr >> 16) & 0x7fff;
        if (type == 0 && assigned < banks) used[assigned] = true;
        unsigned hit = 0;
        for (unsigned j=0; j<count; ++j) {
            if ((ids[j] ^ smr) & 0x7fff & ~mask) continue;
            if (covered[j]) return false;
            covered[j] = true;
            ++hit;
        }
        if (!hit) continue;
        // A masked firmware entry can be redirected only if ALL its IDs belong to this client.
        if (hit != (1u << __builtin_popcount(mask)) || nMatches == count ||
            (type == 0 && (assigned >= banks || (mmu.read((pages+assigned)*4096) & kSctlrM)))) return false;
        matches[nMatches++] = {i,smr,s2cr,smr};
    }
    for (unsigned i=0; i<count; ++i) if (!covered[i]) {
        if (!nFree) return false;
        unsigned slot = freeSlots[--nFree];
        matches[nMatches++] = {slot, mmu.read(smrOffset(slot)), mmu.read(s2crOffset(slot)), 0x80000000u | ids[i]};
    }
    // Stage-2-only banks precede the stage-1 banks. Allocate from the high end like Sm8750Wifi and Sm8750Sensors.
    const unsigned firstS1 = (id1 >> 16) & 255;
    for (unsigned b = banks - 1; b-- > firstS1;) {
        if (used[b] || (mmu.read((pages+b)*4096) & kSctlrM)) continue;
        bank = b; cb = (pages+b)*4096;
        return true;
    }
    return false;
}
bool sync() {
    mmu.write(kTlbiAllNsNh, ~0u);
    mmu.write(kTlbGSync, ~0u);
    // Same 100 ms TLB sync bound as the PCM path.
    const uint64_t deadline = nowMs() + 100;
    while (mmu.read(kTlbGStatus) & 1) if (nowMs() >= deadline) return false;
    return true;
}
bool bind(uint64_t tablePa) {
    unsigned oas = 0;
    if (!find(matches,nMatches,bank,cb,oas)) return false;
    Match verify[count];
    unsigned found=0, b=0, context=0, size=0;
    if(!find(verify,found,b,context,size) || b!=bank || context!=cb || size!=oas || found!=nMatches ||
       memcmp(verify,matches,found*sizeof(Match))) return false;
    bankTouched = true;
    mmu.write(cba2rOffset(bank), 1);
    mmu.write(cbarOffset(bank), kCbarStage1);
    mmu.write(cb+kCbTcr2, tcr2Window(oas));
    mmu.write(cb+kCbTcr, kTcrWindow);
    mmu.write(cb+kCbTtbr0Lo, uint32_t(tablePa));
    mmu.write(cb+kCbTtbr0Hi, ttbr0Hi(tablePa,bank));
    mmu.write(cb+kCbTtbr1Lo, 0); mmu.write(cb+kCbTtbr1Lo+4, 0);
    mmu.write(cb+kCbContextIdr, 0); mmu.write(cb+kCbMair0, kMair0Nc); mmu.write(cb+kCbMair1, 0);
    mmu.write(cb+kCbTlbiAll, ~0u); mmu.write(cb+kCbTlbSync, ~0u);
    const uint64_t deadline = nowMs()+100;
    while (mmu.read(cb+kCbTlbStatus) & 1) if (nowMs() >= deadline) return false;
    if (unsigned fsr = mmu.read(cb+kCbFsr) & kFsrFaults) mmu.write(cb+kCbFsr,fsr);
    mmu.write(cb+kCbSctlr,kSctlrWindow);
    if ((mmu.read(cb+kCbSctlr)&kSctlrRequired)!=kSctlrRequired || mmu.read(cba2rOffset(bank))!=1 ||
        mmu.read(cbarOffset(bank))!=kCbarStage1 || mmu.read(cb+kCbTtbr0Lo)!=uint32_t(tablePa) ||
        (mmu.read(cb+kCbTcr2)&7u)!=oas || mmu.read(cb+kCbMair0)!=kMair0Nc ||
        mmu.read(cb+kCbTtbr0Hi)!=ttbr0Hi(tablePa,bank) || mmu.read(cb+kCbTcr)!=kTcrWindow) return false;
    for (unsigned i=0; i<nMatches; ++i) {
        const Match &m = matches[i];
        if (mmu.read(smrOffset(m.slot))!=m.oldSmr || mmu.read(s2crOffset(m.slot))!=m.oldS2cr) return false;
        ++nWritten;
        mmu.write(s2crOffset(m.slot), bank);
        if (m.oldSmr!=m.desired) mmu.write(smrOffset(m.slot), m.desired);
        if ((mmu.read(s2crOffset(m.slot))&0x300ffu)!=bank || mmu.read(smrOffset(m.slot))!=m.desired) return false;
    }
    return sync();
}
bool rollbackSmmu() {
    if (bankTouched) {
        for (unsigned i=nWritten; i>0; --i) {
            const Match &m=matches[i-1];
            mmu.write(smrOffset(m.slot),m.oldSmr); mmu.write(s2crOffset(m.slot),m.oldS2cr);
            if (mmu.read(smrOffset(m.slot))!=m.oldSmr || mmu.read(s2crOffset(m.slot))!=m.oldS2cr) return false;
        }
        if (!sync()) return false;
        mmu.write(cb+kCbSctlr,0);
        if (mmu.read(cb+kCbSctlr)&kSctlrM) return false;
        mmu.write(cb+kCbTtbr0Lo,0); mmu.write(cb+kCbTtbr0Hi,0);
        bankTouched = false;
    }
    nWritten = 0;
    return true;
}
};
}
