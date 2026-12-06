// SPDX-License-Identifier: BSD-2-Clause-Patent
// Uses the pinned upstream A830PowerFakes.h register/scheduler model.
#include "A830PowerFakes.h"
#include "A830Profile.h"
#include "erhai/ErhaiGpuInputs.h"
#include "ErhaiGpuPolicy.h"

static const Adreno830Level bins[][16] = {PIANO_GPU_BIN0_LEVELS, PIANO_GPU_BIN1_LEVELS,
    PIANO_GPU_BIN2_LEVELS, PIANO_GPU_BIN3_LEVELS, PIANO_GPU_BIN4_LEVELS, PIANO_GPU_BIN5_LEVELS};
static const unsigned counts[] = {PIANO_GPU_BIN0_COUNT, PIANO_GPU_BIN1_COUNT, PIANO_GPU_BIN2_COUNT,
    PIANO_GPU_BIN3_COUNT, PIANO_GPU_BIN4_COUNT, PIANO_GPU_BIN5_COUNT};
static uint32_t temperature = 450;
static uint32_t tsens(void *, uint32_t) { return temperature | (1u << 21); }

static void initBin2(A830PowerState &power, A830Recovery &recovery, A830Dcvs &dcvs, A830DcvsConfig c)
{
    resetAll();
    adreno830_profile_value=A830ProfileAnnibale;
    gQueuePower=&power;
    CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(c.initialLevel,c.initialBus);
    static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
    static const Sm8750TsensIo sensors={nullptr,tsens};
    temperature=450;
    CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
    CHECK(dcvs.start()==kIOReturnSuccess);
}

static void testDeadlineBoost()
{
    constexpr uint64_t Ms=1000000ull;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=2;c.initialBus=2;c.wakeBoostKhz=0;
    c.annibaleHotDeci=ERHAI_GPU_PASSIVE_MC/100;
    c.annibaleCoolDeci=(ERHAI_GPU_PASSIVE_MC-ERHAI_GPU_HYSTERESIS_MC)/100;
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    initBin2(power,recovery,dcvs,c);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==2 && dcvs.bus()==2);

    // 1. Fence retires before deadline - 3 ms: no boost.
    gOps.lastSubmitted=10;gOps.retired=9;
    dcvs.noteSubmit();
    dcvs.noteFenceDeadline(10,gEnv.now+8*Ms);
    uint64_t next=dcvs.serviceTick(gEnv.now);
    CHECK(next==gEnv.now+5*Ms);
    CHECK(dcvs.level()==2 && dcvs.stats().deadlineBoosts==0);
    gOps.retired=10;
    gEnv.now+=5*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==2 && dcvs.bus()==2 && dcvs.stats().deadlineBoosts==0);

    // 2. Fence still unretired at deadline - 3 ms: clock doubles (222 -> 525 MHz, level 6) and bus rises to bus_max (6).
    gOps.lastSubmitted=11;gOps.retired=10;
    dcvs.noteSubmit();
    const uint64_t startNs=gEnv.now;
    dcvs.noteFenceDeadline(11,startNs+8*Ms);
    next=dcvs.serviceTick(gEnv.now);
    CHECK(next==startNs+5*Ms);
    CHECK(dcvs.level()==2);
    gEnv.now=startNs+5*Ms;
    next=dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1);
    CHECK(dcvs.level()==6 && dcvs.khz(dcvs.level())==525000);
    CHECK(dcvs.bus()==bins[2][5].bus_max && dcvs.bus()==6);
    CHECK(dcvs.bus()>bins[2][5].bus);

    // 3. Consecutive missed deadline while boosted doubles again (525 -> 1050 MHz, level 13, bus_max 11), then clamps at ceiling (1100 MHz).
    gOps.lastSubmitted=12;gOps.retired=11;
    dcvs.noteSubmit();
    dcvs.noteFenceDeadline(12,gEnv.now+2*Ms);   // already within 3 ms lead -> immediate trigger
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==2);
    CHECK(dcvs.level()==13 && dcvs.khz(dcvs.level())==1050000 && dcvs.bus()==11);
    gOps.lastSubmitted=13;gOps.retired=12;
    dcvs.noteFenceDeadline(13,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==14 && dcvs.khz(dcvs.level())==1100000 && dcvs.bus()==11);

    // 4. After 50 ms hold, boost hands back to normal DCVS (both clock and bus return to policy/busOf).
    gOps.retired=13;
    gEnv.now+=50*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(!dcvs.deadlineBoostActive(gEnv.now));
    CHECK(dcvs.level()==dcvs.policyLevel() && dcvs.bus()==dcvs.busOf(dcvs.level()));

    // 5. Pipelined two fences: earlier retires before trigger, later still fires at its own trigger.
    initBin2(power,recovery,dcvs,c);
    dcvs.serviceTick(gEnv.now);
    gOps.lastSubmitted=21;gOps.retired=19;
    dcvs.noteSubmit();
    const uint64_t t0=gEnv.now;
    dcvs.noteFenceDeadline(20,t0+7*Ms);   // trigger t0+4 ms
    dcvs.noteFenceDeadline(21,t0+15*Ms);  // trigger t0+12 ms
    next=dcvs.serviceTick(t0);
    CHECK(next==t0+4*Ms);
    gOps.retired=20;
    gEnv.now=t0+4*Ms;
    next=dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==0 && dcvs.level()==2 && next==t0+12*Ms);
    gEnv.now=t0+12*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1 && dcvs.level()==6 && dcvs.bus()==6);

    // 6. 32-bit wrap-around fence comparison.
    initBin2(power,recovery,dcvs,c);
    dcvs.serviceTick(gEnv.now);
    gOps.lastSubmitted=0xffffffffu;gOps.retired=0xfffffffeu;
    dcvs.noteFenceDeadline(0xffffffffu,gEnv.now+2*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1 && dcvs.level()==6);
    gOps.retired=0u;
    gEnv.now+=50*Ms;
    dcvs.serviceTick(gEnv.now);
    dcvs.noteFenceDeadline(0xffffffffu,gEnv.now+1*Ms);  // already retired across wrap
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1);

    // 7. Runtime toggle (machdep.piano_gpu_deadline_boost): 0 cancels active boost at once and blocks new deadlines.
    gOps.lastSubmitted=2;gOps.retired=1;
    dcvs.noteFenceDeadline(2,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.deadlineBoostActive(gEnv.now) && dcvs.level()==6 && dcvs.bus()==6);
    CHECK(adreno830_dcvs_deadline_boost_enabled()==1);
    adreno830_dcvs_set_deadline_boost(0);
    CHECK(adreno830_dcvs_deadline_boost_enabled()==0);
    dcvs.serviceTick(gEnv.now);
    CHECK(!dcvs.deadlineBoostActive(gEnv.now) && dcvs.level()==dcvs.policyLevel() && dcvs.bus()==dcvs.busOf(dcvs.level()));
    const uint32_t boostsBefore=dcvs.stats().deadlineBoosts;
    adreno830_dcvs_fence_deadline(2,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==boostsBefore && !dcvs.deadlineBoostActive(gEnv.now));
    adreno830_dcvs_set_deadline_boost(1);
    CHECK(adreno830_dcvs_deadline_boost_enabled()==1);

    // 8. Thermal ceiling still caps deadline boost.
    temperature=1050;
    gEnv.now+=16*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.ceiling()==1 && dcvs.level()==1);
    gOps.lastSubmitted=3;gOps.retired=2;
    dcvs.noteFenceDeadline(3,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==1);
}

static void testIdleExitWindow()
{
    constexpr uint64_t Ms=1000000ull;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=1;c.initialBus=2;c.wakeBoostKhz=0;
    c.idleWindowMs=250;
    c.annibaleHotDeci=ERHAI_GPU_PASSIVE_MC/100;
    c.annibaleCoolDeci=(ERHAI_GPU_PASSIVE_MC-ERHAI_GPU_HYSTERESIS_MC)/100;
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    initBin2(power,recovery,dcvs,c);
    // Enter idle at the floor.
    for(unsigned i=0;i<10;++i) {
        gEnv.now+=16*Ms;
        dcvs.serviceTick(gEnv.now);
    }
    CHECK(dcvs.isIdle() && dcvs.level()==1);
    const uint32_t winBefore=dcvs.stats().windows;
    // Stay idle for 100 ms (< 250 ms idleWindowMs), then submit a frame.
    gEnv.now+=100*Ms;
    gOps.lastSubmitted=1;gOps.retired=0;
    dcvs.noteSubmit();
    const uint64_t next=dcvs.serviceTick(gEnv.now);
    // Stretched idle window must close immediately at submit time, leaving a full 16 ms next window (no 1 ms catch-up).
    CHECK(!dcvs.isIdle());
    CHECK(dcvs.stats().windows==winBefore+1);
    CHECK(next==gEnv.now+16*Ms);
    // Next 16 ms of saturated GPU work must not be diluted by the prior 100 ms idle span and must ramp up immediately.
    gEnv.now+=16*Ms;
    gHw.busyTicks+=uint64_t(A830_XO_HZ)*15/1000;
    gOps.retired=1;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()>1);
}

static void testHangcheckAlignment()
{
    constexpr uint64_t Ms=1000000ull;
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=2;c.initialBus=2;c.wakeBoostKhz=0;
    c.annibaleHotDeci=ERHAI_GPU_PASSIVE_MC/100;
    c.annibaleCoolDeci=(ERHAI_GPU_PASSIVE_MC-ERHAI_GPU_HYSTERESIS_MC)/100;
    initBin2(power,recovery,dcvs,c);
    CHECK(recovery.config().watchdogPeriodMs==250);
    CHECK(recovery.config().watchdogLimitMs==500);

    // 1. Stuck CP without progress fires at 500 ms after first arming (strictly < display 2000 ms).
    gOps.lastSubmitted=10;gOps.retired=9;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=100;
    gPipeRegs[A8XX_CP_IB1_BASE]=0x1000;
    gPipeRegs[A8XX_CP_IB1_REM_SIZE]=16;
    CHECK(!recovery.watchdogTick(gEnv.now));
    gEnv.now+=250*Ms;
    CHECK(!recovery.watchdogTick(gEnv.now));
    gEnv.now+=250*Ms;
    CHECK(recovery.watchdogTick(gEnv.now));
    CHECK(recovery.pending() && recovery.stats().reports==1);

    // 2. Advancing CP without fence retirement allows at most 3 progress retries, then declares hang.
    initBin2(power,recovery,dcvs,c);
    gOps.lastSubmitted=20;gOps.retired=19;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=200;
    CHECK(!recovery.watchdogTick(gEnv.now));
    for(unsigned retry=0;retry<3;++retry) {
        gEnv.now+=250*Ms;
        gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=201+retry;
        CHECK(!recovery.watchdogTick(gEnv.now));
    }
    gEnv.now+=250*Ms;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=204;
    CHECK(!recovery.watchdogTick(gEnv.now));
    gEnv.now+=250*Ms;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=205;
    CHECK(recovery.watchdogTick(gEnv.now));
    CHECK(recovery.pending() && recovery.stats().reports==1);
}

int main()
{
    for (unsigned bin=0; bin<6; ++bin) {
        resetAll();
        adreno830_profile_value=A830ProfileAnnibale;
        A830PowerState power;
        A830Recovery recovery;
        A830Dcvs dcvs;
        gQueuePower=&power;
        CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
        CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
        power.start(1,2);
        A830DcvsConfig c;
        c.acd=true;c.sustainKhz=0;c.initialLevel=1;c.initialBus=2;
        c.annibaleHotDeci=ERHAI_GPU_PASSIVE_MC/100;
        c.annibaleCoolDeci=(ERHAI_GPU_PASSIVE_MC-ERHAI_GPU_HYSTERESIS_MC)/100;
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
        CHECK(dcvs.khz(dcvs.ceiling())==bins[bin][counts[bin]-1].khz);
        CHECK(dcvs.khz(dcvs.level())==bins[bin][counts[bin]-1].khz);
        dcvs.setAcd(false);
        CHECK(dcvs.khz(dcvs.ceiling())==342000);
        dcvs.setAcd(true);
        temperature=1050;step();
        CHECK(dcvs.ceiling()==1);
        temperature=1010;step();CHECK(dcvs.ceiling()==1);
        temperature=990;step();CHECK(dcvs.ceiling()==counts[bin]);
    }
    testDeadlineBoost();
    testIdleExitWindow();
    testHangcheckAlignment();
    std::printf("PASS: all six board OPP maxima, ACD dependency fallback, 105/100 C protection, deadline boost, idle-exit window, hangcheck\n");
}
