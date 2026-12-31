// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include "../Sm8750CdspPowerPolicy.h"
#include "../../../../common/fastrpc/FastRpcAbi.h"

static_assert(uint32_t(Sm8750CdspPowerPolicy::PerfIdle) == uint32_t(Sm8750FastRpcPerfIdle), "");
static_assert(uint32_t(Sm8750CdspPowerPolicy::PerfLow) == uint32_t(Sm8750FastRpcPerfLow), "");
static_assert(uint32_t(Sm8750CdspPowerPolicy::PerfNominal) == uint32_t(Sm8750FastRpcPerfNominal), "");
static_assert(uint32_t(Sm8750CdspPowerPolicy::PerfTurbo) == uint32_t(Sm8750FastRpcPerfTurbo), "");
static_assert(uint32_t(Sm8750CdspPowerPolicy::OpSetPerf) == uint32_t(Sm8750FastRpcControlSetPerf), "");
static_assert(uint32_t(Sm8750CdspPowerPolicy::OpQueryPerf) == uint32_t(Sm8750FastRpcControlQueryPerf), "");

namespace {

struct MockVoteOps {
    uint32_t cxLevel = 0;
    uint32_t nspLevel = 0;
    uint32_t icLevel = 0;
    uint32_t mxcZeroed = 0;
    uint32_t cxCalls = 0;
    uint32_t nspCalls = 0;
    uint32_t icCalls = 0;
    uint32_t boostVotes = 0;
    uint32_t dropVotes = 0;
    bool failNextVote = false;

    bool voteRail(const char *rail, uint32_t level) {
        if (failNextVote) {
            failNextVote = false;
            return false;
        }
        if (strcmp(rail, "mxc.lvl") == 0) {
            if (level == 0u) ++mxcZeroed;
            return false; // Policy must never touch shared mxc.lvl
        }
        if (strcmp(rail, "cx.lvl") == 0) {
            if (cxLevel == 0u && level > 0u) ++boostVotes;
            if (cxLevel > 0u && level == 0u) ++dropVotes;
            cxLevel = level;
            ++cxCalls;
            return true;
        }
        if (strcmp(rail, "nsp.lvl") == 0) {
            if (nspLevel == 0u && level > 0u) ++boostVotes;
            if (nspLevel > 0u && level == 0u) ++dropVotes;
            nspLevel = level;
            ++nspCalls;
            return true;
        }
        return false;
    }

    bool voteInterconnect(uint32_t level) {
        if (failNextVote) {
            failNextVote = false;
            return false;
        }
        if (icLevel == 0u && level > 0u) ++boostVotes;
        if (icLevel > 0u && level == 0u) ++dropVotes;
        icLevel = level;
        ++icCalls;
        return true;
    }
};

void testVotePairingAndMultiSession() {
    MockVoteOps ops{};
    Sm8750CdspPowerPolicy p{};
    p.start(1000);

    // Invalid inputs rejected cleanly
    Sm8750FastRpcControlOut out{};
    assert(p.handleControl(ops, 0, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfLow, 0, 0}, 1000, out) == EINVAL);
    assert(p.handleControl(ops, 1, {Sm8750FastRpcControlSetPerf, 99, 0, 0}, 1000, out) == EINVAL);
    assert(p.handleControl(ops, 1, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfLow, 0, 1}, 1000, out) == EINVAL);
    assert(p.handleControl(ops, 1, {77, Sm8750FastRpcPerfLow, 0, 0}, 1000, out) == EINVAL);

    // Session 1 boosts to Nominal -> cx, nsp, ic all raised
    assert(p.handleControl(ops, 1, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfNominal, 0, 0}, 1010, out) == 0);
    assert(out.activePerfLevel == Sm8750FastRpcPerfNominal);
    assert(out.dvfsVoteCount == 1u && out.idleSuspended == 0u);
    assert(ops.cxLevel == Sm8750FastRpcPerfNominal && ops.nspLevel == Sm8750FastRpcPerfNominal &&
           ops.icLevel == Sm8750FastRpcPerfNominal);

    // Session 2 boosts to Turbo -> rails aggregate to max(Nominal, Turbo) = Turbo
    assert(p.handleControl(ops, 2, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfTurbo, 0, 0}, 1020, out) == 0);
    assert(out.activePerfLevel == Sm8750FastRpcPerfTurbo && out.dvfsVoteCount == 2u);
    assert(ops.nspLevel == Sm8750FastRpcPerfTurbo && ops.icLevel == Sm8750FastRpcPerfTurbo);

    // Query returns current state without mutating votes
    const uint32_t prevNspCalls = ops.nspCalls;
    assert(p.handleControl(ops, 1, {Sm8750FastRpcControlQueryPerf, 0, 0, 0}, 1030, out) == 0);
    assert(out.activePerfLevel == Sm8750FastRpcPerfTurbo && out.dvfsVoteCount == 2u);
    assert(ops.nspCalls == prevNspCalls);

    // Release session 2 -> drops back to Session 1's Nominal
    assert(p.releaseSession(ops, 2, 1040) == 0);
    assert(ops.nspLevel == Sm8750FastRpcPerfNominal && ops.cxLevel == Sm8750FastRpcPerfNominal &&
           ops.icLevel == Sm8750FastRpcPerfNominal);
    assert(p.activeVoteCount == 1u);

    // Release session 1 -> zero residual votes, boost/drop strictly paired, mxc never zeroed
    assert(p.releaseSession(ops, 1, 1050) == 0);
    assert(p.releaseSession(ops, 1, 1050) == ENOENT);
    assert(p.hasZeroResidualVotes());
    assert(ops.cxLevel == 0u && ops.nspLevel == 0u && ops.icLevel == 0u);
    assert(ops.boostVotes == ops.dropVotes);
    assert(ops.mxcZeroed == 0u);
}

void testIdleDownscaleAndSuspend() {
    MockVoteOps ops{};
    Sm8750CdspPowerPolicy p{};
    p.start(2000);

    Sm8750FastRpcControlOut out{};
    assert(p.handleControl(ops, 10, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfTurbo, 0, 0}, 2000, out) == 0);
    assert(ops.nspLevel == Sm8750FastRpcPerfTurbo && ops.icLevel == Sm8750FastRpcPerfTurbo);

    // In-flight invoke prevents premature idle downscale
    assert(p.beginInvoke(ops, 2100));
    p.tickIdle(ops, 3000);
    assert(ops.nspLevel == Sm8750FastRpcPerfTurbo);
    p.endInvoke(ops, 3000);

    // Before idleDownscaleMs (500ms) -> stays Turbo
    p.tickIdle(ops, 3499);
    assert(ops.nspLevel == Sm8750FastRpcPerfTurbo);

    // At 500ms with active session -> downscales to Low floor (ic drops to 0)
    p.tickIdle(ops, 3500);
    assert(p.state == Sm8750CdspPowerPolicy::Active);
    assert(ops.nspLevel == Sm8750FastRpcPerfLow && ops.cxLevel == Sm8750FastRpcPerfLow && ops.icLevel == 0u);

    // Release session -> after idleSuspendMs (2000ms) enters IdleSuspended with zero residual votes
    assert(p.releaseSession(ops, 10, 3600) == 0);
    p.tickIdle(ops, 5599);
    assert(p.state == Sm8750CdspPowerPolicy::Active);
    p.tickIdle(ops, 5600);
    assert(p.state == Sm8750CdspPowerPolicy::IdleSuspended);
    assert(p.hasZeroResidualVotes());
    assert(ops.boostVotes == ops.dropVotes);

    // Query reflects idleSuspended == 1
    assert(p.handleControl(ops, 10, {Sm8750FastRpcControlQueryPerf, 0, 0, 0}, 5610, out) == 0);
    assert(out.idleSuspended == 1u);

    // Demand wakeup on new invoke restores Active + Low level
    assert(p.beginInvoke(ops, 5700));
    assert(p.state == Sm8750CdspPowerPolicy::Active);
    assert(ops.nspLevel == Sm8750FastRpcPerfLow);
    p.endInvoke(ops, 5750);

    // Idle suspend again -> paired zero votes
    p.tickIdle(ops, 7750);
    assert(p.state == Sm8750CdspPowerPolicy::IdleSuspended);
    assert(p.hasZeroResidualVotes());
    assert(ops.boostVotes == ops.dropVotes);
    assert(ops.mxcZeroed == 0u);
}

void testIopmSleepWakeQuiesce() {
    MockVoteOps ops{};
    Sm8750CdspPowerPolicy p{};
    p.start(10000);

    Sm8750FastRpcControlOut out{};
    assert(p.handleControl(ops, 5, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfNominal, 0, 0}, 10000, out) == 0);
    assert(p.beginInvoke(ops, 10010));

    // Sleep while invoke is in flight -> enters SleepQuiescing, rejects new invokes & perf boosts
    assert(!p.beginSleep(ops, 10020));
    assert(p.state == Sm8750CdspPowerPolicy::SleepQuiescing);
    assert(!p.beginInvoke(ops, 10025));
    assert(p.handleControl(ops, 5, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfTurbo, 0, 0}, 10025, out) == EBUSY);

    // Last in-flight invoke finishes -> drops all non-shared votes and transitions to Suspended
    p.endInvoke(ops, 10050);
    assert(p.state == Sm8750CdspPowerPolicy::Suspended);
    assert(p.hasZeroResidualVotes());
    assert(ops.boostVotes == ops.dropVotes);

    // Wake with active session -> restores Active and Nominal perf level
    assert(p.completeWake(ops, 12000));
    assert(p.state == Sm8750CdspPowerPolicy::Active);
    assert(ops.nspLevel == Sm8750FastRpcPerfNominal && ops.icLevel == Sm8750FastRpcPerfNominal);

    // Release session, sleep immediately (no inflight), wake -> enters IdleSuspended cleanly
    assert(p.releaseSession(ops, 5, 12100) == 0);
    assert(p.beginSleep(ops, 12110));
    assert(p.state == Sm8750CdspPowerPolicy::Suspended);
    assert(p.hasZeroResidualVotes());
    assert(p.completeWake(ops, 13000));
    assert(p.state == Sm8750CdspPowerPolicy::IdleSuspended);
    assert(p.hasZeroResidualVotes());
    assert(ops.boostVotes == ops.dropVotes);
    assert(ops.mxcZeroed == 0u);
}

void testSsrAndSleepRaces() {
    // 1. SSR during active Turbo + deferred IOPM sleep request during SSR
    MockVoteOps ops{};
    Sm8750CdspPowerPolicy p{};
    p.start(20000);

    Sm8750FastRpcControlOut out{};
    assert(p.handleControl(ops, 7, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfTurbo, 0, 0}, 20000, out) == 0);
    assert(p.beginInvoke(ops, 20010));

    // SSR fault drops all non-shared votes, wipes sessions/inflight, preserves mxc.lvl
    assert(p.onSsrStart(ops));
    assert(p.state == Sm8750CdspPowerPolicy::SsrInProgress);
    assert(p.hasZeroResidualVotes() && p.activeSessions == 0u && p.inflightInvokes == 0u);
    assert(ops.boostVotes == ops.dropVotes);
    assert(p.handleControl(ops, 7, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfLow, 0, 0}, 20020, out) == ENODEV);

    // IOPM sleep arrives mid-SSR -> deferred until SSR finishes
    assert(!p.beginSleep(ops, 20030));
    assert(p.sleepPendingAfterSsr);

    // SSR rebuild completes -> honors deferred sleep and enters Suspended with zero votes
    assert(p.onSsrComplete(ops, true, 20500));
    assert(p.state == Sm8750CdspPowerPolicy::Suspended);
    assert(!p.sleepPendingAfterSsr);
    assert(p.hasZeroResidualVotes());
    assert(p.completeWake(ops, 21000));
    assert(p.state == Sm8750CdspPowerPolicy::IdleSuspended);

    // 2. SSR arriving during SleepQuiescing -> preserves sleep intent, fails closed if rebuild fails
    assert(p.handleControl(ops, 8, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfNominal, 0, 0}, 21100, out) == 0);
    assert(p.beginInvoke(ops, 21110));
    assert(!p.beginSleep(ops, 21120));
    assert(p.state == Sm8750CdspPowerPolicy::SleepQuiescing);
    assert(p.onSsrStart(ops));
    assert(p.state == Sm8750CdspPowerPolicy::SsrInProgress && p.sleepPendingAfterSsr);
    assert(!p.onSsrComplete(ops, false, 21500));
    assert(p.state == Sm8750CdspPowerPolicy::Quarantined);
    assert(!p.beginSleep(ops, 21600));
    assert(!p.completeWake(ops, 21700));
    assert(ops.mxcZeroed == 0u);
}

void testVoteFailureQuarantines() {
    MockVoteOps ops{};
    Sm8750CdspPowerPolicy p{};
    p.start(30000);

    Sm8750FastRpcControlOut out{};
    ops.failNextVote = true;
    assert(p.handleControl(ops, 1, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfLow, 0, 0}, 30000, out) == EIO);
    assert(p.state == Sm8750CdspPowerPolicy::Quarantined);
    assert(p.handleControl(ops, 1, {Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfLow, 0, 0}, 30010, out) == ENODEV);
    assert(ops.mxcZeroed == 0u);
}

} // namespace

int main() {
    testVotePairingAndMultiSession();
    testIdleDownscaleAndSuspend();
    testIopmSleepWakeQuiesce();
    testSsrAndSleepRaces();
    testVoteFailureQuarantines();
    return 0;
}
