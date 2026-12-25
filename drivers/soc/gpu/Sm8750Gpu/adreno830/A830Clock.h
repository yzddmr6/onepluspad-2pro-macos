/* SPDX-License-Identifier: MIT */
#ifndef A830_CLOCK_H
#define A830_CLOCK_H
#include "A830Regs.h"
#include "AdrenoPM4.h"
#include "NativeAdrenoRing.h"

/* The GPU's clock at an instant of the CPU's: the counter that jobs write, asked for as they do (CP_REG_TO_MEM of CP_ALWAYS_ON_COUNTER,
 * Turnip's vkCmdWriteTimestamp2). The CP has one for all its pipes. */
struct A830ClockPair {uint64_t gpu,cpu;};              /* in ticks of 19.2 MHz; as now() */
enum : unsigned {A830ClockTries=4};                    /* the one with the quickest answer counts */

/* slot: 8 uncached bytes the CP writes at iova. now(): the CPU's clock, patience in its units. Nobody else uses the ring meanwhile.
 * It ends with a yield the CP may not have read yet. */
template<class Now>
IOReturn a830PairClocks(NativeAdrenoRing &ring,volatile uint64_t *slot,uint64_t iova,uint64_t patience,Now now,A830ClockPair *out)
{
    uint32_t words[6];
    if(AdrenoPM4Type7(A8XX_PM4_CP_THREAD_CONTROL,1,&words[0])!=AdrenoPM4Success ||
       AdrenoPM4Type7(A8XX_PM4_CP_REG_TO_MEM,3,&words[2])!=AdrenoPM4Success)return kIOReturnIOError;
    words[1]=A8XX_CP_THREAD_BR;
    words[3]=A8XX_CP_REG_TO_MEM_64(A8XX_CP_ALWAYS_ON_COUNTER);words[4]=uint32_t(iova);words[5]=uint32_t(iova>>32);
    uint64_t quickest=UINT64_MAX;
    for(unsigned i=0;i<A830ClockTries;++i) {
        __atomic_store_n(slot,UINT64_C(0),__ATOMIC_RELEASE);
        uint32_t wptr;
        const uint64_t asked=now();
        const IOReturn status=ring.submitRaw(words,6,&wptr);
        if(status!=kIOReturnSuccess)return status;
        uint64_t gpu,took;
        do {gpu=__atomic_load_n(slot,__ATOMIC_ACQUIRE);took=now()-asked;} while(!gpu && took<patience);
        if(!gpu)return kIOReturnTimeout;
        if(took<quickest) {quickest=took;*out={gpu,asked+took/2};}
    }
    return ring.yield();
}
#endif
