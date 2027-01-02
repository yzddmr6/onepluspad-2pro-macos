/* SPDX-License-Identifier: MIT */
#ifndef A830_GOVERNOR_H
#define A830_GOVERNOR_H
#include <stdint.h>

/* The lowest GPU clock that keeps up, in kHz. Two things ask for one:
 *   the work: a window of time in which the GPU was busy for a share of it needs the clock that makes the share BusyTarget;
 *   the display: a frame worked on from since to done needs the clock that makes it for the first refresh any clock makes. A load whose
 *     frames take 9 ms shows at 60 Hz with the GPU 60 % busy, so the first rule alone leaves it there.
 * A video's frames come at every other refresh and leave the GPU idle for longer than one: no clock shows more of them, so each may take a
 * whole refresh, whenever it began. An animation that misses every other refresh looks the same, so this takes more than SlowFrames of them
 * that were asked to be in time. A frame of the interface in between counts against it, but does not end it.
 * Neither depends on the clock it was measured at: raising the clock does not raise what is asked for.
 * Work with no display behind it has nothing to be in time for, and what waits for it is the CPU: at BusyTarget the GPU would be three
 * quarters of that wait, so it gets the clock that makes it less than half.
 * What was asked in the last Windows windows holds. Times are ns. */
class A830Governor {
public:
    enum : uint32_t {
        BusyTarget=750,                                /* permille: above it fewer seconds of a 120 Hz load reach 115 fps */
        BusyAlone=450,                                 /* without a display */
        BusyFull=900,                                  /* the window says nothing about how much more there is */
        FrameMargin=1100,
        Windows=6,                                     /* outlasts the pause that counts as idle: what a load asked for is there when it resumes */
        LateFrames=8,                                  /* in a row, for all the clock did */
        SlowFrames=8,                                  /* two refreshes apart or more, less two for each that is not */
        ResumeKhz=700000,                              /* the desktop's full frame, 4 million cycles, inside a 120 Hz refresh */
    };
    static constexpr uint64_t GiveUpNs=1000000000;
    static constexpr uint64_t AloneNs=70000000;        /* no frame done for this long: longer than from one to the next at 15 a second */

    /* A window closed. */
    void window(uint64_t now,uint32_t khz,uint32_t busy_permille)
    {
        resuming_=false;
        const uint32_t frame=__atomic_exchange_n(&frame_,0u,__ATOMIC_ACQ_REL);
        if(__atomic_load_n(&late_,__ATOMIC_ACQUIRE)>=LateFrames) {
            deaf_until_=now+GiveUpNs;
            __atomic_store_n(&late_,0u,__ATOMIC_RELEASE);
            for(Ask &ask:asks_)ask.frame=0;
        }
        __atomic_store_n(&deaf_,now<deaf_until_,__ATOMIC_RELEASE);
        __atomic_store_n(&unhurried_,busy_permille<500,__ATOMIC_RELEASE);
        const uint32_t target=now>__atomic_load_n(&shown_,__ATOMIC_ACQUIRE)+AloneNs?BusyAlone:BusyTarget;
        asks_[next_++%Windows]={busy_permille>=BusyFull?khz*2:uint32_t(uint64_t(khz)*busy_permille/target),frame};
    }
    /* A frame of any display, or of a video that is encoded. From any thread. */
    void shown(uint64_t done)
    {
        if(done>__atomic_load_n(&shown_,__ATOMIC_ACQUIRE))__atomic_store_n(&shown_,done,__ATOMIC_RELEASE);
    }
    /* A frame the display wanted by due, or else a period later; khz 0: worked on at two clocks. From one thread at a time, any. */
    void frame(uint32_t khz,uint32_t top_khz,uint64_t since,uint64_t done,uint64_t due,uint64_t period)
    {
        if(done<=since || !period)return;
        const bool apart=since-last_>=period*3/2;
        last_=since;
        if(!apart)slow_-=slow_<2?slow_:2;
        else if(slow_<2*SlowFrames)++slow_;
        if(!khz)return;
        if(apart && slow_>SlowFrames && due<since+period && __atomic_load_n(&unhurried_,__ATOMIC_ACQUIRE))due=since+period;
        const uint64_t cycles=khz*(done-since),soonest=since+cycles/top_khz+1;
        uint64_t by=__atomic_load_n(&deaf_,__ATOMIC_ACQUIRE)?due+period:due;
        if(by<soonest)by+=(soonest-by+period-1)/period*period;
        const uint32_t late=__atomic_load_n(&late_,__ATOMIC_ACQUIRE);
        __atomic_store_n(&late_,done<=due?0:late || by==due?late+1:0,__ATOMIC_RELEASE);
        uint64_t ask=cycles/(by-since)*FrameMargin/1000;
        if(ask>top_khz)ask=top_khz;
        if(ask>__atomic_load_n(&frame_,__ATOMIC_ACQUIRE))__atomic_store_n(&frame_,uint32_t(ask),__ATOMIC_RELEASE);
    }
    /* The GPU went idle: the next work starts at twice what the last asked for, until a window has measured it (Linux msm_devfreq_active).
     * An animation opens with its heaviest frame, so never below ResumeKhz. */
    void pause() {resuming_=true;}
    uint32_t khz() const
    {
        uint32_t most=0;
        for(const Ask &ask:asks_)most=ask.work>most?ask.work:most,most=ask.frame>most?ask.frame:most;
        return !resuming_?most:most*2>ResumeKhz?most*2:ResumeKhz;
    }
    uint32_t khzNoFloor() const
    {
        uint32_t most=0;
        for(const Ask &ask:asks_)most=ask.work>most?ask.work:most,most=ask.frame>most?ask.frame:most;
        return resuming_?most*2:most;
    }

private:
    struct Ask {uint32_t work,frame;} asks_[Windows]={};
    uint32_t next_=0;
    bool resuming_=false;
    uint32_t frame_=0;                                 /* the most a frame asked for since the last window */
    uint32_t late_=0;                                  /* frames in a row that a higher clock was to bring in time and that were late */
    uint64_t last_=0;                                  /* when the last frame began */
    uint64_t shown_=0;                                 /* when the last frame of any display was done */
    uint32_t slow_=0;                                  /* SlowFrames */
    bool unhurried_=false;                             /* the GPU was busy for less than half of the last window */
    bool deaf_=false;                                  /* it did not: they get a refresh more for now */
    uint64_t deaf_until_=0;
};
#endif
