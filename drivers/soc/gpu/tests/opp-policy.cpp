// SPDX-License-Identifier: BSD-2-Clause-Patent
// Uses the pinned upstream A830PowerFakes.h register/scheduler model.
#include "GpuDesk.h"
#include "ErhaiGpuInputs.h"
#include "A830Suspend.h"
#include "Adreno830OppMax.h"
#include "../../thermal/ThermalEnvelope.h"

static const Adreno830Level bins[][16] = {SM8750_GPU_BIN0_LEVELS, SM8750_GPU_BIN1_LEVELS,
    SM8750_GPU_BIN2_LEVELS, SM8750_GPU_BIN3_LEVELS, SM8750_GPU_BIN4_LEVELS, SM8750_GPU_BIN5_LEVELS};
static const unsigned counts[] = {SM8750_GPU_BIN0_COUNT, SM8750_GPU_BIN1_COUNT, SM8750_GPU_BIN2_COUNT,
    SM8750_GPU_BIN3_COUNT, SM8750_GPU_BIN4_COUNT, SM8750_GPU_BIN5_COUNT};
static uint32_t temperature = 450;
static uint32_t tsens(void *, uint32_t) { return temperature | (1u << 21); }

static void initBin2(A830PowerState &power, A830Recovery &recovery, A830Dcvs &dcvs, A830DcvsConfig c)
{
    resetAll();
    CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(c.initialLevel,c.initialBus);
    static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
    static const Sm8750TsensIo sensors={nullptr,tsens};
    temperature=450;
    CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
    CHECK(dcvs.start()==kIOReturnSuccess);
}

/* The desk under the governor, on erhai's levels. */
struct GovernedDesk {
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    Desk desk;
    explicit GovernedDesk(uint64_t period=Desk::Refresh):desk(dcvs,period)
    {
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=1;c.idleWindowMs=250;
        initBin2(power,recovery,dcvs,c);
    }
    Desk &settled(const Desk::Load &load) {desk.run(&load,1000);desk.count();desk.run(&load,5000);return desk;}
};

static void testDisplayedFrames()
{
    {   // A light repaint every refresh, begun late in it: still being drawn shortly before each refresh, and in time at a low clock.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=700,.startMs=4.5,.ahead=1});
        CHECK(d.fps()>119 && d.mhz()<350);
    }
    {   // 330 MHz of work.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=2750,.startMs=4.5});
        CHECK(d.fps()>119 && d.mhz()<530 && d.high()==0);
    }
    {   // Frames of 9.5 ms at 443 MHz: 60 Hz would keep the GPU 57 % busy; it goes up until they make every refresh.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=4200,.ahead=1});
        CHECK(d.fps()>119 && d.high()==0);
    }
    {   // Frames no clock makes faster: the clock is not raised for them but for a try a second.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=1500,.fixedMs=7.5,.ahead=1});
        CHECK(d.fps()<61 && d.high()<0.2);
    }
    {   // Frames the top clock does not make in time: what 60 Hz needs is enough.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=9500,.ahead=1});
        CHECK(d.fps()>59 && d.fps()<61 && d.mhz()<840);
    }
    {   // A video on the 120 Hz panel, drawn late in the refresh: no clock shows more of it.
        for(const double start:{0.5,2.5,4.5,6.5}) {
            GovernedDesk g;
            const Desk &d=g.settled({.kcycles=3700,.startMs=start,.everyRefresh=2,.ahead=2});
            CHECK(d.fps()>59 && d.fps()<61 && d.mhz()<620 && d.high()==0);
        }
    }
    {   // A video with a frame of the interface between two of its own, about three times a second.
        GovernedDesk g;
        const Desk::Load video={.kcycles=4100,.startMs=2.5,.everyRefresh=2},both={.kcycles=4100,.startMs=2.5};
        const auto seconds=[&](unsigned n) {for(n*=3;n;--n)g.desk.run(&video,325),g.desk.run(&both,Desk::Refresh/1e6);};
        seconds(1);
        g.desk.count();
        seconds(5);
        CHECK(g.desk.fps()>59 && g.desk.mhz()<700 && g.desk.high()<0.15);
    }
    {   // From a video to an animation: every refresh again at once.
        GovernedDesk g;
        const Desk::Load video={.kcycles=3700,.startMs=4.5,.everyRefresh=2},drag={.kcycles=2700};
        g.settled(video);
        g.desk.count();
        g.desk.run(&drag,250);
        CHECK(g.desk.fps()>112);
    }
    {   // Begun too late for the next refresh, they still make the one after it.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=4200,.startMs=4.5,.ahead=1});
        CHECK(d.fps()>59 && d.high()==0);
    }
    {   // An animation begun on a quiet desktop, one frame at a time: a frame that misses its refresh does not make it a video.
        GovernedDesk g;
        const Desk &d=g.settled({.kcycles=2700,.startMs=4.5,.ahead=1});
        CHECK(d.fps()>119);
    }
    {   // One heavy frame among light ones: forgotten after some windows, and the light ones never double on it.
        GovernedDesk g;
        const Desk::Load light={.kcycles=700},heavy={.kcycles=6000};
        g.settled(light);
        const uint8_t before=g.dcvs.level();
        g.desk.run(&heavy,8);
        uint8_t most=0;
        for(unsigned i=0;i<15;++i) {g.desk.run(&light,10);if(g.dcvs.level()>most)most=g.dcvs.level();}
        CHECK(most>before && g.dcvs.level()==before);
    }
}

static void testVideoCadence()
{
    constexpr uint64_t Period120=8333333,Period144=6944444;
    constexpr uint32_t TopKhz=1100000;

    // 1. 30 fps and 24 fps video on 120 Hz panel: stays well below the old 1-refresh / 1100 MHz cliff.
    for(const double start:{0.5,4.5,6.5}) {
        GovernedDesk g30;
        const Desk &d30=g30.settled({.kcycles=4100,.startMs=start,.everyRefresh=4,.ahead=2});
        CHECK(d30.fps()>29 && d30.fps()<31 && d30.mhz()<400 && d30.high()==0);
    }
    {
        GovernedDesk g30Heavy;
        const Desk &d=g30Heavy.settled({.kcycles=8500,.startMs=2.5,.everyRefresh=4,.ahead=2});
        CHECK(d.fps()>29 && d.fps()<31 && d.mhz()<780 && d.high()==0);
    }
    {
        GovernedDesk g24;
        const Desk &d=g24.settled({.kcycles=4100,.startMs=4.5,.everyRefresh=5,.ahead=2});
        CHECK(d.fps()>23 && d.fps()<25 && d.mhz()<400 && d.high()==0);
    }
    {
        GovernedDesk g24Heavy;
        const Desk &d=g24Heavy.settled({.kcycles=8500,.startMs=2.5,.everyRefresh=5,.ahead=2});
        CHECK(d.fps()>23 && d.fps()<25 && d.mhz()<780 && d.high()==0);
    }

    // 2. 24 fps and ~29/30 fps video on 144 Hz panel (6.94 ms refresh).
    {
        GovernedDesk g144_24(Period144);
        const Desk &d=g144_24.settled({.kcycles=4100,.startMs=3.5,.everyRefresh=6,.ahead=2});
        CHECK(d.fps()>23 && d.fps()<25 && d.mhz()<400 && d.high()==0);
    }
    {
        GovernedDesk g144_24Heavy(Period144);
        const Desk &d=g144_24Heavy.settled({.kcycles=8500,.startMs=2.0,.everyRefresh=6,.ahead=2});
        CHECK(d.fps()>23 && d.fps()<25 && d.mhz()<780 && d.high()==0);
    }
    {
        GovernedDesk g144_30(Period144);
        const Desk &d=g144_30.settled({.kcycles=5500,.startMs=2.0,.everyRefresh=5,.ahead=2});
        CHECK(d.fps()>28 && d.fps()<30 && d.mhz()<600 && d.high()==0);
    }
    {
        GovernedDesk g144_30Heavy(Period144);
        const Desk &d=g144_30Heavy.settled({.kcycles=8500,.startMs=2.0,.everyRefresh=5,.ahead=2});
        CHECK(d.fps()>28 && d.fps()<30 && d.mhz()<820);
    }

    // 3. Direct governor tests for busy_permille >= 500 stability, 144 Hz pulldown, frame-1 snap-back, and late-frame boost.
    for(const uint64_t period:{Period120,Period144}) {
        const uint64_t tight=period/2;   // late start inside the refresh (half a refresh before vsync)
        const uint64_t workCycles=6000ull*1000000000ull;   // 6.0M cycles in kHz*ns

        // Steady 30 fps (4 refreshes on 120 Hz; 5,5,5,5,4 pulldown on 144 Hz) with busy_permille >= 500 and late_ == 0.
        A830Governor gov;
        uint64_t now=1000000000ull;
        const uint32_t runKhz=443000;
        const uint64_t dur=workCycles/runKhz;   // ~13.5 ms: well inside 3*period, >50% of a 16 ms window
        for(unsigned i=0;i<20;++i) {
            const uint64_t step=(period==Period144 && i%5==4)?4*period:(period==Period144?5*period:4*period);
            now+=step;
            gov.shown(now+dur);
            gov.frame(runKhz,TopKhz,now,now+dur,now+tight,period);
            // A 30 fps frame spans one busy 16 ms window (700) followed by an idle 16 ms window (0): 3-window mean < 500.
            gov.window(now+dur,runKhz,700);
            gov.window(now+dur+16000000ull,runKhz,0);
        }
        // Drain earlier ramp windows: relaxed deadline is 3*period, so frame ask stays low (~264-317 MHz), never 1100 MHz.
        for(unsigned i=0;i<A830Governor::Windows;++i) {
            const uint64_t step=(period==Period144 && i%5==4)?4*period:(period==Period144?5*period:4*period);
            now+=step;
            gov.shown(now+dur);
            gov.frame(runKhz,TopKhz,now,now+dur,now+tight,period);
            gov.window(now+dur,200000,100);   // low work ask so khz() reflects frame ask directly
        }
        const uint32_t expectedRelaxed=uint32_t(workCycles/(3*period)*A830Governor::FrameMargin/1000);
        CHECK(gov.khz()>=expectedRelaxed-1000 && gov.khz()<=expectedRelaxed+1000 && gov.khz()<400000);

        // Immediate snap-back on frame 1 when a fast scroll/animation frame arrives 1 refresh later.
        const uint64_t fastCycles=3000ull*1000000000ull;   // 3.0M cycles
        const uint64_t fastDur=fastCycles/runKhz;
        now+=period;   // gap == 1*period < 1.5*period
        gov.shown(now+fastDur);
        gov.frame(runKhz,TopKhz,now,now+fastDur,now+tight,period);
        gov.window(now+fastDur,200000,100);
        const uint32_t expectedTight=uint32_t(fastCycles/tight*A830Governor::FrameMargin/1000);
        CHECK(gov.khz()>=expectedTight-1000 && gov.khz()>750000);
    }

    // 4. 60 fps on 144 Hz (2,3,2,3,2 pulldown): stays conservatively at 1*period (never over-relaxes to 2*period on a 3-refresh beat).
    {
        A830Governor gov;
        uint64_t now=1000000000ull;
        const uint32_t runKhz=607000;
        const uint64_t cycles=3000ull*1000000000ull;
        const uint64_t dur=cycles/runKhz;   // ~4.94 ms <= 5.44 ms so warmup stays on time
        const uint64_t dueOff=Period144-1500000ull;
        for(unsigned i=0;i<24;++i) {
            now+=(i%2==0?2:3)*Period144;
            gov.shown(now+dur);
            gov.frame(runKhz,TopKhz,now,now+dur,now+dueOff,Period144);
            gov.window(now+dur,200000,100);
        }
        const uint32_t expectedOneRefresh=uint32_t(cycles/Period144*A830Governor::FrameMargin/1000);
        CHECK(gov.khz()>=expectedOneRefresh-1000 && gov.khz()<=expectedOneRefresh+1000);
    }

    // 5. Late-frame safety: missing the relaxed deadline sets late_ > 0 and tightens the next frame immediately.
    {
        A830Governor gov;
        uint64_t now=1000000000ull;
        const uint32_t runKhz=342000,fastKhz=734000;
        const uint64_t normalCycles=4000ull*1000000000ull;
        const uint64_t normalDur=normalCycles/runKhz;   // ~11.7 ms <= 25 ms
        const uint64_t onTimeDur=normalCycles/fastKhz;  // ~5.45 ms <= 6 ms
        for(unsigned i=0;i<20;++i) {
            now+=4*Period120;
            const uint32_t khz=i<10?fastKhz:runKhz;
            const uint64_t dur=i<10?onTimeDur:normalDur;
            gov.shown(now+dur);
            gov.frame(khz,TopKhz,now,now+dur,now+6000000ull,Period120);
            gov.window(now+dur,200000,100);
        }
        CHECK(gov.khz()<250000);

        // One heavy frame exceeds 3*period (25 ms) while top_khz could still finish within 25 ms -> late_ increments.
        const uint64_t heavyCycles=9500ull*1000000000ull;
        const uint64_t heavyDur=heavyCycles/runKhz;   // ~27.8 ms > 25 ms
        now+=4*Period120;
        gov.shown(now+heavyDur);
        gov.frame(runKhz,TopKhz,now,now+heavyDur,now+6000000ull,Period120);
        gov.window(now+heavyDur,200000,100);

        // Next frame arrives at 30 fps spacing, but late_ > 0 disables relaxation so tight due (6 ms) boosts OPP immediately.
        now+=4*Period120;
        gov.shown(now+normalDur);
        gov.frame(runKhz,TopKhz,now,now+normalDur,now+6000000ull,Period120);
        gov.window(now+normalDur,200000,100);
        const uint32_t expectedBoost=uint32_t(normalCycles/6000000ull*A830Governor::FrameMargin/1000);
        CHECK(gov.khz()>=expectedBoost-1000 && gov.khz()>700000);

        // Once on time at the boosted clock, late_ clears and relaxed cadence resumes.
        for(unsigned i=0;i<A830Governor::Windows+2;++i) {
            now+=4*Period120;
            gov.shown(now+onTimeDur);
            gov.frame(fastKhz,TopKhz,now,now+onTimeDur,now+6000000ull,Period120);
            gov.window(now+onTimeDur,200000,100);
        }
        CHECK(gov.khz()<250000);
    }

    // 6. Closed-loop transition from 30 fps / 24 fps video to 120 Hz / 144 Hz scrolling snaps back immediately.
    {
        GovernedDesk g120;
        const Desk::Load video30={.kcycles=4100,.startMs=4.5,.everyRefresh=4},drag120={.kcycles=2700};
        g120.settled(video30);
        g120.desk.count();
        g120.desk.run(&drag120,250);
        CHECK(g120.desk.fps()>112);
    }
    {
        GovernedDesk g144(Period144);
        const Desk::Load video24={.kcycles=4100,.startMs=3.5,.everyRefresh=6},drag144={.kcycles=2400};
        g144.settled(video24);
        g144.desk.count();
        g144.desk.run(&drag144,250);
        CHECK(g144.desk.fps()>135);
    }

    // 7. Heavy struggling animations that drop to every 2-3 refreshes at low clock must NOT be mistaken for video and must recover.
    {
        // 5400 kcycles takes ~15.8 ms at 342 MHz (misses 2 refreshes -> 40 fps if trapped), but 4.9 ms at 1100 MHz -> full 120 fps.
        const Desk::Load video30={.kcycles=4100,.startMs=4.5,.everyRefresh=4,.ahead=2};
        const Desk::Load heavy120={.kcycles=5400,.ahead=1};
        GovernedDesk g;
        g.settled(video30);
        CHECK(g.desk.mhz()<400);
        g.desk.run(&heavy120,500);
        g.desk.count();
        g.desk.run(&heavy120,1000);
        CHECK(g.desk.fps()>115);
    }
    {
        // 9500 kcycles cannot make 120 Hz even at top clock (8.6 ms), so it must boost out of 30/40 fps and settle at 60 fps.
        const Desk::Load video30={.kcycles=4100,.startMs=4.5,.everyRefresh=4,.ahead=2};
        const Desk::Load heavy60={.kcycles=9500,.ahead=1};
        GovernedDesk g;
        g.settled(video30);
        g.desk.run(&heavy60,500);
        g.desk.count();
        g.desk.run(&heavy60,1000);
        CHECK(g.desk.fps()>59 && g.desk.fps()<61);
    }
    {
        // Direct governor check: once relaxed in 30 fps video, a struggling frame with short idle gap (< 1.5 refreshes)
        // drops relaxation immediately and boosts under the tight deadline instead of staying trapped.
        A830Governor gov;
        uint64_t now=1000000000ull;
        const uint32_t runKhz=342000,warmKhz=734000;
        const uint64_t warmDur=5000000ull;     // 5 ms <= 6.8 ms during warmup so deaf_ never triggers
        const uint64_t videoDur=10000000ull;   // 10 ms in 33.3 ms -> 23.3 ms idle gap (>= 1.5 refreshes)
        for(unsigned i=0;i<20;++i) {
            now+=4*Period120;
            const uint32_t khz=i<10?warmKhz:runKhz;
            const uint64_t dur=i<10?warmDur:videoDur;
            gov.shown(now+dur);
            gov.frame(khz,TopKhz,now,now+dur,now+6800000ull,Period120);
            gov.window(now+dur,khz,i<10?312:625);
            gov.window(now+dur+16000000ull,khz,0);
        }
        CHECK(gov.khz()<400000);
        // Struggling heavy animation frames: 16 ms work in 25 ms (idle gap = 9 ms < 1.5 * 8.33 ms = 12.5 ms).
        const uint64_t heavyDur=16000000ull;
        for(unsigned i=0;i<3;++i) {
            now+=3*Period120;
            gov.shown(now+heavyDur);
            gov.frame(runKhz,TopKhz,now,now+heavyDur,now+6800000ull,Period120);
            gov.window(now+heavyDur,runKhz,640);
        }
        CHECK(gov.khz()>700000);
    }
}

static void testWaitedWork()
{
    // A third of a millisecond at the top clock, waited for by a CPU that then needs one for the next piece; nothing was shown yet, or a caret.
    const Desk::Load caret={.kcycles=300,.everyRefresh=60};
    for(const bool shown:{false,true}) {
        GovernedDesk g;
        if(shown)g.settled(caret);
        g.desk.waited(330,1,500);
        g.desk.count();
        const double rate=g.desk.waited(330,1,3000);
        CHECK(rate>550 && g.desk.mhz()<600);
    }
    // The same share of the time with frames of a display whose deadlines the clock does not follow, 15 a second.
    A830Governor governor;
    uint64_t now=1000000000;
    const auto windows=[&](bool shown) {
        for(unsigned i=0;i<24;++i,now+=16666667) {if(shown && i%4==0)governor.shown(now);governor.window(now,400000,450);}
        return governor.khz();
    };
    CHECK(windows(true)==240000);
    CHECK(windows(false)==400000);
    CHECK(windows(true)==240000);
}

static void testIdleAndResume()
{
    GovernedDesk g;
    const Desk::Load video={.kcycles=5000,.everyRefresh=2};
    g.settled(video);
    const uint32_t running=g.dcvs.khz(g.dcvs.level());
    CHECK(running>=443000);
    g.desk.run(nullptr,130);
    CHECK(g.dcvs.isIdle() && g.dcvs.level()==1);
    // Nothing looks at an idle GPU for idleWindowMs; the first submission does, and starts at twice what the load needed before.
    const uint32_t votes=g.dcvs.stats().votes;
    g.desk.run(nullptr,400);
    CHECK(g.dcvs.stats().votes==votes);
    g.desk.run(&video,17);
    CHECK(!g.dcvs.isIdle() && g.dcvs.khz(g.dcvs.level())>running);
    g.desk.run(&video,600);
    CHECK(g.dcvs.khz(g.dcvs.level())==running);
    // A light one does not inherit it: the resume is from what was asked last, for the one window that measures it.
    const Desk::Load caret={.kcycles=300,.everyRefresh=60};
    g.desk.run(&caret,2000);
    g.desk.count();
    g.desk.run(&caret,2000);
    CHECK(g.desk.mhz()<200);
    // The first frame of an animation is a whole desktop's: 4 million cycles make its refresh.
    g.desk.run(nullptr,200);
    CHECK(g.dcvs.isIdle());
    g.desk.run(&video,5);
    CHECK(g.dcvs.khz(g.dcvs.level())>=700000);
}

/* A submission between the look that finds the GPU idle and the mark of it. */
static void testIdleRace()
{
    GovernedDesk g;
    g.dcvs.noteSubmit();
    g.desk.run(nullptr,60);
    gHw.readHook=[&](uint8_t window,uint32_t offset,uint32_t *) {
        if(window==A830PowerWinGmu && offset==M(A8XX_GMUCX_POWER_COUNTER_XOCLK_H_0) && gEnv.wakes==0) {
            const uint64_t now=gEnv.now;
            gEnv.now-=65000000;g.dcvs.noteSubmit();gEnv.now=now;   // its time is not stored yet
            gHw.readHook=nullptr;
        }
        return false;
    };
    gEnv.now+=20000000;
    CHECK(g.dcvs.serviceTick(gEnv.now)<=gEnv.now+1000000 && g.dcvs.isIdle());
    gEnv.now+=1000000;
    g.dcvs.serviceTick(gEnv.now);
    CHECK(!g.dcvs.isIdle());
}

static void testThermalVoteRounding()
{
    A830PowerState power;
    A830Recovery recovery;
    A830Dcvs dcvs;
    A830DcvsConfig config;
    config.acd=true;
    initBin2(power,recovery,dcvs,config);
    sm8750thermal::envelope::GpuVote slot;
    unsigned attempts=0;
    bool online=true;
    auto vote=[&](unsigned khz) {
        ++attempts;
        if(online)adreno830_dcvs_set_ceiling(khz);
        return online;
    };
    auto update=[&](unsigned khz,unsigned required) {
        slot.update(khz,required,vote,adreno830_dcvs_park_if_above);
        dcvs.serviceTick(gEnv.now);
        return dcvs.khz(dcvs.ceiling());
    };

    CHECK(update(825000,0)==734000);
    online=false;
    CHECK(update(734000,734000)==734000);
    CHECK(update(734000,734000)==734000 && attempts==3);
    online=true;
    CHECK(update(734000,734000)==734000 && attempts==4);
    CHECK(update(0,0)==1100000);  // A permanent park would prevent this release.
    online=false;
    adreno830_dcvs_set_ceiling(525000);  // Another client holds a tighter slot.
    CHECK(update(734000,734000)==525000);
    adreno830_dcvs_set_ceiling(0);
    CHECK(update(734000,734000)==160000);  // An unprotected 1100 MHz bin still parks.
}

static void testOppMaxPublication()
{
    for (unsigned bin = 0; bin < 6; ++bin) {
        Adreno830OppMax published;
        A830VoteTables votes{};
        CHECK(published.mhz() == 0);
        for (unsigned i = 0; i < counts[bin]; ++i) {
            votes.level[i] = bins[bin][i];
            ++votes.levels;
            CHECK(published.mhz() == 0);
        }
        published.publish(votes);
        CHECK(published.mhz() == bins[bin][counts[bin] - 1].khz / 1000);
    }
}

/* The DCVS on erhai's fused bin 2 under a saturating load: the whole table (1100 MHz) with ACD, the fastest level without an ACD value
 * (342 MHz) without it, said so in ceilingWhy; the sensors decide nothing here (105 C reported, the ceiling unchanged): only the external
 * ceiling, the thermal control's, lowers it. */
static void testFullTableAndAcd()
{
    for (unsigned bin=0; bin<6; ++bin) {
        resetAll();
        A830PowerState power;
        A830Recovery recovery;
        A830Dcvs dcvs;
        CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
        CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
        power.start(1,2);
        A830DcvsConfig c;
        c.acd=true;c.initialLevel=1;c.initialBus=2;
        const A830DcvsTable table={bins[bin],uint8_t(counts[bin]),kDdr,12};
        const Sm8750TsensIo sensors={nullptr,tsens};
        temperature=450;
        CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
        CHECK(dcvs.start()==kIOReturnSuccess);
        const auto step=[&] {
            gEnv.now+=16000000;
            gHw.busyTicks+=uint64_t(A830_XO_HZ)*16/1000;
            dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
            dcvs.serviceTick(gEnv.now);
        };
        for(unsigned i=0;i<20;++i)step();
        CHECK(dcvs.khz(dcvs.ceiling())==bins[bin][counts[bin]-1].khz && dcvs.stats().ceilingWhy==0);
        CHECK(dcvs.khz(dcvs.level())==bins[bin][counts[bin]-1].khz);
        if(bin==2)CHECK(dcvs.khz(dcvs.ceiling())==1100000);
        dcvs.setAcd(false);
        CHECK(dcvs.khz(dcvs.ceiling())==342000 && dcvs.stats().ceilingWhy==A830DcvsCeilingAcdOff);
        dcvs.setAcd(true);
        for(unsigned i=0;i<4;++i)step();
        temperature=1100;step();step();
        CHECK(dcvs.stats().tempDeci==1100 && dcvs.stats().zone==Sm8750ThermalCritical && !dcvs.stats().limiting);
        CHECK(dcvs.ceiling()==counts[bin] && dcvs.khz(dcvs.level())==bins[bin][counts[bin]-1].khz);
        adreno830_dcvs_set_ceiling(342000);step();
        CHECK(dcvs.khz(dcvs.ceiling())==342000 && dcvs.khz(dcvs.level())==342000);
        CHECK(dcvs.stats().tempDeci==1100 && dcvs.stats().limiting);
        adreno830_dcvs_set_ceiling(0);step();
        CHECK(dcvs.ceiling()==counts[bin]);
        temperature=450;
    }
}

/* A vote the GMU refuses keeps the level and goes again with the next window's decision (never ends the frequency changes); a vote
 * with no answer is a GMU failure for the recovery. */
static void testVoteFailures()
{
    resetAll();
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830DcvsConfig c;
    c.acd=true;c.initialLevel=1;c.initialBus=2;
    initBin2(power,recovery,dcvs,c);
    const auto step=[&] {
        gEnv.now+=16000000;
        gHw.busyTicks+=uint64_t(A830_XO_HZ)*16/1000;
        dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
        dcvs.serviceTick(gEnv.now);
    };
    step();
    const uint8_t before=dcvs.level();
    gOps.fail["perfVote"]=kIOReturnIOError;
    step();
    CHECK(dcvs.stats().voteFailures==1 && dcvs.level()==before && !recovery.pending());
    const unsigned votes=gOps.count("perfVote");
    dcvs.serviceTick(gEnv.now);   /* the same decision: not sent again */
    CHECK(gOps.count("perfVote")==votes);
    for(unsigned i=0;i<20;++i)step();
    CHECK(dcvs.level()==14 && dcvs.stats().voteFailures==1);
    dcvs.setAcd(false);step();
    gOps.fail["perfVote"]=kIOReturnNotResponding;
    dcvs.setAcd(true);step();
    CHECK(dcvs.stats().voteTimeouts==1 && recovery.pending());
}

/* The system suspend: a failed entry leaves the next sleep free to take part. */
static void testSuspendFailures()
{
    A830SuspendMachine m;
    CHECK(m.sleepWanted());
    m.sleepDone(A830SuspendFailed);
    CHECK(A830SuspendMachine::cancelWanted(A830SuspendFailed) && m.sleepWanted() && m.refusals==1);
    m.sleepDone(A830SuspendOk);
    CHECK(!m.sleepWanted() && m.wakeWanted());
}

/* A failed P1 slumber entry goes to the recovery; once the GPU is back, the next quiet period slumbers again. */
static void testSlumberAfterFailure()
{
    resetAll();
    A830PowerState power;A830Recovery recovery;
    A830PowerConfig pc;
    pc.slumber=A830SlumberFull;pc.idleMs=50;
    CHECK(power.init(pc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(1,2);
    gOps.fail["rsccSleep"]=kIOReturnTimeout;
    power.tick(gEnv.now);
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    CHECK(power.stats().failures==1 && recovery.pending());
    CHECK(recovery.runPending()==kIOReturnSuccess && power.phase()==A830PowerActive);
    const uint32_t entries=power.stats().entries;
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    CHECK(power.stats().entries==entries+1 && power.phase()==A830PowerSlumber);
}

static void testRecoveryAccounting()
{
    constexpr uint64_t Ms=1000000ull;
    GovernedDesk g;
    const auto &ns=g.dcvs.stats().levelNs;
    gOps.during=[](const std::string &op) {if(op=="gmuStart")gEnv.now+=3*Ms;};

    // Failed slumber leaves the GPU down both before and during the restart.
    gOps.fail["rsccSleep"]=kIOReturnTimeout;
    CHECK(g.power.enterSlumber(A830SlumberFull)==kIOReturnTimeout);
    CHECK(g.power.phase()==A830PowerRecovering && g.recovery.pending());
    gEnv.now+=7*Ms;
    g.dcvs.serviceTick(gEnv.now);
    CHECK(g.power.phase()==A830PowerActive && ns[0]==10*Ms && ns[1]==0);

    // A reported HFI fault leaves the GPU active until recovery starts.
    const uint8_t level=g.dcvs.level();
    g.recovery.report(A830FaultHfi,0);
    gOps.fail["gmuStart"]=kIOReturnTimeout;
    gEnv.now+=5*Ms;
    g.dcvs.serviceTick(gEnv.now);
    CHECK(g.recovery.lost() && ns[level]==5*Ms && ns[0]==13*Ms);
    gEnv.now+=2*Ms;
    g.dcvs.serviceTick(gEnv.now);
    CHECK(ns[level]==5*Ms && ns[0]==15*Ms);
}

/* A submission wakes the GPU before the service thread looks again. */
static void testSubmitWakeAccounting()
{
    constexpr uint64_t Ms=1000000ull;
    GovernedDesk g;
    const auto &ns=g.dcvs.stats().levelNs;
    CHECK(g.power.enterSlumber(A830SlumberFull)==kIOReturnSuccess);
    g.dcvs.serviceTick(gEnv.now);
    const uint64_t slept=ns[0],ran=ns[1];
    gOps.during=[](const std::string &op) {if(op=="gmuStart")gEnv.now+=3*Ms;};
    gEnv.now+=50*Ms;
    CHECK(g.power.acquire()==kIOReturnSuccess);
    g.power.release();
    gEnv.now+=5*Ms;
    g.dcvs.serviceTick(gEnv.now);
    CHECK(ns[0]==slept+53*Ms && ns[1]==ran+5*Ms);
}

/* Input during a tick, after the tick looked at it: the wait that follows does not sleep through it. */
static void testWakeDuringTick()
{
    GovernedDesk g;
    g.dcvs.noteSubmit();
    g.desk.run(nullptr,60);
    const uint64_t next=g.dcvs.serviceTick(gEnv.now);
    CHECK(next>gEnv.now);
    g.dcvs.noteInput();
    const uint64_t then=gEnv.now;
    g.power.waitService(next);
    CHECK(gEnv.now==then);
    g.power.waitService(next);
    CHECK(gEnv.now==next);
}

static void testInputPrewake()
{
    constexpr uint64_t Ms=1000000ull;
    resetAll();
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830PowerConfig pc;
    pc.slumber=A830SlumberFull;pc.idleMs=500;pc.touchPrewake=true;
    CHECK(power.init(pc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(1,2);
    A830DcvsConfig c;
    c.acd=true;c.initialLevel=1;c.initialBus=2;
    c.idleWindowMs=250;
    static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
    static const Sm8750TsensIo sensors={nullptr,tsens};
    temperature=450;
    CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
    CHECK(dcvs.start()==kIOReturnSuccess);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==1 && power.phase()==A830PowerActive);

    // 1. Active GPU: input draws nothing by itself, so the clock stays; the first submission after it begins at the resume clock.
    const uint32_t wakesBefore=gEnv.wakes;
    gEnv.now+=70*Ms;
    dcvs.serviceTick(gEnv.now);
    sm8750_gpu_input_boost();
    CHECK(gEnv.wakes==wakesBefore+1);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.isIdle() && dcvs.level()==1);
    dcvs.noteSubmit();
    CHECK(gEnv.wakes==wakesBefore+2);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==734000);
    for(unsigned i=0;i<10;++i) {gEnv.now+=16*Ms;dcvs.serviceTick(gEnv.now);}
    CHECK(dcvs.isIdle() && dcvs.level()==1);

    // 2. Quiet past idleMs: enters full slumber; slumber must not schedule 16 ms touch polling.
    const uint64_t activeBefore=dcvs.stats().levelNs[1];
    gEnv.now+=600*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(power.phase()==A830PowerSlumber);
    CHECK(dcvs.stats().levelNs[1]==activeBefore+600*Ms && dcvs.stats().levelNs[0]==0);
    gEnv.now+=600*Ms;
    const uint64_t next=dcvs.serviceTick(gEnv.now);
    CHECK(power.phase()==A830PowerSlumber);
    CHECK(next>=gEnv.now+500*Ms);

    // 3. Input while asleep: sm8750_gpu_input_boost wakes DCVS and pre-wakes the GPU before any Metal submit, which finds it up.
    const uint64_t asleepBefore=dcvs.stats().levelNs[0],lowBefore=dcvs.stats().levelNs[1];
    const uint32_t wakesSlumber=gEnv.wakes;
    sm8750_gpu_input_boost();
    CHECK(gEnv.wakes==wakesSlumber+1);
    gEnv.now+=1*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(power.phase()==A830PowerActive && dcvs.level()==1);
    CHECK(dcvs.stats().levelNs[0]==asleepBefore+Ms && dcvs.stats().levelNs[1]==lowBefore);
    dcvs.noteSubmit();
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==734000);

    // 4. The thermal/external ceiling holds for the resume clock too.
    adreno830_dcvs_set_ceiling(525000);
    gEnv.now+=1*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==525000);
    adreno830_dcvs_set_ceiling(0);
}

int main()
{
    testOppMaxPublication();
    testFullTableAndAcd();
    testVoteFailures();
    testSuspendFailures();
    testSlumberAfterFailure();
    testRecoveryAccounting();
    testSubmitWakeAccounting();
    testThermalVoteRounding();
    testWaitedWork();
    testDisplayedFrames();
    testVideoCadence();
    testIdleAndResume();
    testIdleRace();
    testWakeDuringTick();
    testInputPrewake();
    std::printf("PASS: six fused tables to their tops (1100 MHz on bin 2), 342 MHz without ACD, no thermal decision of the DCVS's own, "
                "refused and unanswered votes, suspend failures, slumber after a failure, displayed frames, idle and resume, "
                "input pre-wake\n");
}
