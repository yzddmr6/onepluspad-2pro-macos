// SPDX-License-Identifier: BSD-2-Clause-Patent
// The boot worker's actual sequence, including the reporters, with TestOps' board and a delayed vote acknowledgement.
namespace planWorker {
static Rig rig;
static Loader &gLoader = rig.loader;
static Pmic &gPmic = rig.pmic;
struct Ops : TestOps {
  Ops() : TestOps(rig.b) {}
  Survey *survey = nullptr;
  bool railOffPending = false, failResetOff = false;
  int mmRails(bool on) { return !on && railOffPending ? -60 : TestOps::mmRails(on); }
  bool rearReset(bool high) {
    const bool fail = failResetOff && !high && b.rearReleased;
    return TestOps::rearReset(high) && !fail;
  }
};
struct Sm8750Camera { bool sequence(char *, size_t); };
static int gServeLock, gSequenceLock, gMm, gRequestResult;
static bool gHardwareUnsafe, gKeepFrame;
static uint32_t gVoteWithdrawals, retryMask;
static unsigned retryCalls;
static Sm8750CameraLiveStatus gLiveStatus;
static constexpr int PIANO_MM_MXC = 0, PIANO_MM_MMCX = 1, PIANO_MM_MM1 = 2;
static constexpr int PianoMmDefaultBoundMs = 5000, kIOReturnOffline = -1;
static uint64_t gLoads, gStores, gQuietStores;
static unsigned gMapFailures;
static void IOLockLock(int &lock) { CHECK(lock++ == 0); }
static void IOLockUnlock(int &lock) { CHECK(--lock == 0); }
static void IOSleep(int) { CHECK(!gServeLock && !gSequenceLock); }
static bool suspended() { return false; }
static void stage(int, const char *) {}
static void note(const char *, ...) {}
static void setProperty(const char *, const char *) {}
static void fillInfo(const StreamResult &) {}
static uint32_t piano_mm_votes_retry_withdrawals(int *, uint32_t);

#include "plan-worker-source.inc"

static uint32_t piano_mm_votes_retry_withdrawals(int *, uint32_t pending)
{
  CHECK(!gServeLock && !gSequenceLock);
  retryMask = pending;
  if (++retryCalls == 1) return pending;
  if (pending & (1u << PIANO_MM_MM1)) {
    gWork.ops.mmOffPending = false;
    CHECK(!gWork.ops.mmBus(false));
  }
  if (pending & (1u << PIANO_MM_MXC)) CHECK(!gWork.ops.TestOps::mmRails(false));
  return 0;
}

static void test()
{
  Sm8750Camera camera;
  gArgs.sensor = gArgs.cycles = gArgs.pull = gArgs.mclk24 = gArgs.votes = gArgs.frames = 1;
  gArgs.halfUs = 5;
  gArgs.cciKhz = 400;
  gArgs.timeoutMs = 100;
  gArgs.gain = 128;
  for (unsigned level : {2u, 3u}) {
    for (bool otherFailure : {false, true}) {
      gArgs.level = level;
      gWork.survey = rig.survey();
      gWork.ops.railOffPending = true;
      gWork.ops.mmOffPending = level == 3;
      gWork.ops.failResetOff = otherFailure;
      gHardwareUnsafe = false;
      gLiveStatus = {};
      retryCalls = retryMask = 0;
      char verdict[240];
      CHECK(camera.sequence(verdict, sizeof verdict) == !otherFailure);
      CHECK(retryCalls == 2 && retryMask == (level == 3 ? 7u : 3u));
      CHECK(!gVoteWithdrawals && !rig.b.mm1On && !rig.b.mxcVoted);
      CHECK(bool(gLiveStatus.cleanOff) == !otherFailure);
      if (level == 3) CHECK(std::strstr(verdict, otherFailure ? "power down incomplete" : "power down complete"));
    }
  }
}
} // namespace planWorker
