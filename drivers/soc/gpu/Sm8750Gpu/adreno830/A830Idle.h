/* SPDX-License-Identifier: MIT */
#ifndef A830_IDLE_H
#define A830_IDLE_H
#include <stddef.h>
#include <stdint.h>

/* What an idle GPU costs. After idleMs without work it goes into its full slumber (A830PowerState P1): CX collapsed, the GMU's votes dropped
 * through its RSC's sleep. While it runs, the GMU votes its GX, CX, MX and DDR; the votes of this processor (apps DRV-2) are everybody
 * else's:
 *   DDR: what they say they need (Sm8750Bandwidth.h);
 *   CX at NOM_L1: the lit panel holds MMCX there (the MDP at 575 MHz) and CX is its parent on SM8750; UFS at HS-G5, USB and PCIe Gen3 need
 *     NOM, a GPU waking from its slumber less (the GMU's 650 MHz: SVS);
 *   MX at LOW_SVS, where Linux holds it on this tablet with the panel, UFS, USB and PCIe at work. */
enum : uint32_t {A830PanelCxVlvl=0x140,A830HostMxVlvl=0x40};

/* 800 ms keeps short 200-700 ms inter-subtest compute gaps awake while bright-screen desktop idle still slumbers ~90% of the time. */
constexpr uint32_t A830IdleSlumberMs=800,A830IdleWindowMs=250;   /* the window: the DCVS's while nothing runs */

/* Which transitions get a console line of their own: the first 8, then every 10th, 100th, ...; the rest go into the minute's summary. */
static inline bool A830IdleLogged(uint32_t count)
{
    if(count<=8)return count!=0;
    uint64_t mark=1;
    while(mark<count)mark*=10;
    return mark==count;
}

/* One transition, or the minute's summary, for the console; the board prints it (adreno830_board_idle_event). */
enum A830IdleEventKind : uint8_t {
    A830IdleEventFloor,     /* S10: the boot's votes went to what is needed (result 0) or could not (the Sm8750Rpmh status) */
    A830IdleEventSlumber,   /* the entry took us, after ms of quiet */
    A830IdleEventWake,      /* asleep for ms, the wake (what the first submission waited) took us */
    A830IdleEventSummary,   /* the last ms: slumbers, wakes, maxWakeUs */
};
struct A830IdleEvent {
    uint8_t kind;
    uint32_t count;               /* the transition's own count since the boot */
    uint64_t ms;
    uint32_t us;
    uint32_t ddrAverage,ddrPeak;  /* the host DDR vote after it, kBps (Sm8750Bandwidth.h) */
    uint32_t cxVlvl,mxVlvl;       /* the host rails after it */
    int32_t result;
    uint32_t slumbers,wakes,maxWakeUs;
};

#ifdef __cplusplus
extern "C" {
#endif
/* The board's (Sm8750Gpu.cpp); a weak default in Adreno830Start.cpp. */
void adreno830_board_idle_event(const A830IdleEvent *event);
#ifdef __cplusplus
}
#endif
#endif
