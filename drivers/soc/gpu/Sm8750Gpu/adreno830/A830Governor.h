/* SPDX-License-Identifier: MIT */
#ifndef A830_GOVERNOR_H
#define A830_GOVERNOR_H
#include <stdint.h>

/* The lowest GPU clock that keeps up, in kHz. Two things ask for one:
 *   the work: a window of time in which the GPU was busy for a share of it needs the clock that makes the share BusyTarget;
 *   the display: a frame worked on from since to done needs the clock that makes it for the first refresh any clock makes. A load whose
 *     frames take 9 ms shows at 60 Hz with the GPU 60 % busy, so the first rule alone leaves it there.
 * A video's frames come at every other refresh and leave the GPU idle for longer than one: no clock shows more of them, so each may take a
 * whole refresh, whenever it began.
 * Neither depends on the clock it was measured at: raising the clock does not raise what is asked for. What was asked in the last Windows
 * windows holds. Times are ns. */
class A830Governor {
public:
    enum : uint32_t {
        BusyTarget=750,                                /* permille: above it fewer seconds of a 120 Hz load reach 115 fps */
        BusySlow=450,                                  /* of the slow frames': below half, where the same work fits in one refresh */
        BusyFull=900,                                  /* the window says nothing about how much more there is */
        FrameMargin=1100,
        Windows=6,                                     /* outlasts the pause that counts as idle: what a load asked for is there when it resumes */
        LateFrames=8,                                  /* in a row, for all the clock did */
        SlowFrames=8,                                  /* in a row, two refreshes apart or more */
        HurryFrames=SlowFrames/2,                       /* isolated 1-3 close compositor frames, not sustained 120 Hz */
        ResumeKhz=700000,                              /* the desktop's full frame, 4 million cycles, inside a 120 Hz refresh */
    };
    static constexpr uint64_t GiveUpNs=1000000000;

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
        const bool slow=busy_permille<500 && __atomic_load_n(&slow_,__ATOMIC_ACQUIRE)>=SlowFrames;
        __atomic_store_n(&unhurried_,slow,__ATOMIC_RELEASE);
        const uint32_t target=slow?BusySlow:BusyTarget;
        asks_[next_++%Windows]={busy_permille>=BusyFull?khz*2:uint32_t(uint64_t(khz)*busy_permille/target),frame};
    }
    /* A frame the display wanted by due, or else a period later. From one thread at a time, any. */
    void frame(uint32_t khz,uint32_t top_khz,uint64_t since,uint64_t done,uint64_t due,uint64_t period)
    {
        if(done<=since || !period)return;
        const bool apart=since-last_>=period*3/2;
        last_=since;
        uint32_t slow=__atomic_load_n(&slow_,__ATOMIC_ACQUIRE);
        if(apart) {
            close_=0;
            if(slow<SlowFrames)++slow;
        } else {
            if(close_<HurryFrames)++close_;
            if(close_>=HurryFrames)slow=0;
        }
        __atomic_store_n(&slow_,slow,__ATOMIC_RELEASE);
        if(slow>=SlowFrames && __atomic_load_n(&unhurried_,__ATOMIC_ACQUIRE) && due<since+period)due=since+period;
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

private:
    struct Ask {uint32_t work,frame;} asks_[Windows]={};
    uint32_t next_=0;
    bool resuming_=false;
    uint32_t frame_=0;                                 /* the most a frame asked for since the last window */
    uint32_t late_=0;                                  /* frames in a row that a higher clock was to bring in time and that were late */
    uint64_t last_=0;                                  /* when the last frame began */
    uint32_t close_=0;                                  /* frame() thread only, alongside last_ */
    uint32_t slow_=0;                                  /* frames in a row far apart, up to SlowFrames */
    bool unhurried_=false;                             /* they are, and the GPU idles for more than a refresh between them */
    bool deaf_=false;                                  /* it did not: they get a refresh more for now */
    uint64_t deaf_until_=0;
};
#endif
