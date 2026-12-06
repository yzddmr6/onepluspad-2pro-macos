// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of PianoWifi PCIe0 suspend power-down (WifiBringup.h pciePowerDown):
// verifies PARF_PHY_CTRL.PHY_TEST_PWR_DOWN, GCC vote clearing under sm8750_gcc_vote_owner,
// pcie0/pcie0-phy GDSC collapse via gcc+0x5214c, TCSR clkref clearing, strict preservation of
// unrelated GCC vote bits including GCC_APCS_CLOCK_BRANCH_ENA_VOTE_2 (0x52010 PCIE_RSCC),
// safe behaviour when PARF is unpowered, and failure paths (busy vote lock, stuck GDSC).
#include "WifiBringup.h"
#include <cstdio>
#include <map>
#include <vector>

using namespace pianowifi;
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static constexpr uint32_t kGccVote2 = 0x52010u;
static constexpr uint32_t kVote8Baseline = 0x423c0780u;   // UEFI QUP1/I2C-hub votes
static constexpr uint32_t kVote0Baseline = 0x0020257fu;   // GPLL0 + non-PCIe0 votes
static constexpr uint32_t kVote2Rscc = 0x00f1008fu;       // bits 20/21 PCIE_RSCC must never be touched

struct PcieSleepModel {
  struct Write { unsigned win; uint32_t off; uint32_t val; bool lockHeld; };
  std::map<uint64_t, uint32_t> regs;
  std::vector<Write> writes;
  bool lockHeld = false;
  bool lockBusy = false;
  bool gdscStuckOn = false;
  bool allBranchesStayClkOffZero = false;   // simulates BRANCH_HALT_VOTED/SKIP never asserting CLK_OFF on disable
  unsigned lockAcquires = 0, badParfAccess = 0, vote2Writes = 0, unlockedVoteWrites = 0;
  uint64_t us = 0;

  static uint64_t key(unsigned win, uint32_t off) { return (uint64_t(win) << 32) | off; }

  PcieSleepModel()
  {
    regs[key(kWinGcc, kGccVote8)] = kVote8Baseline | kVote8Bits;
    regs[key(kWinGcc, kGccVote0)] = kVote0Baseline | kVote0Bits;
    regs[key(kWinGcc, kGccVote2)] = kVote2Rscc;
    regs[key(kWinGcc, kGccCollapse)] = 0u;
    regs[key(kWinGcc, kGccPcie0PipeMux)] = kPipeMuxPhy;
    regs[key(kWinParf, kParfPhyCtrl)] = 0u;
    regs[key(kWinTcsr, uint32_t(kTcsrPcie0ClkRef & 0xfff))] = kTcsrClkRefEnable;
  }

  uint32_t stored(unsigned win, uint32_t off) const
  {
    auto it = regs.find(key(win, off));
    return it == regs.end() ? 0u : it->second;
  }

  bool pcie0Powered() const
  {
    return gdscStuckOn || !(stored(kWinGcc, kGccCollapse) & kCollapsePcie0);
  }

  bool phyGdscPowered() const
  {
    return gdscStuckOn || !(stored(kWinGcc, kGccCollapse) & kCollapsePcie0Phy);
  }

  uint32_t read(unsigned win, uint32_t off)
  {
    if (win == kWinParf && (!pcie0Powered() || !(stored(kWinGcc, kGccVote8) & (1u << kBranches[kCfgAhb].bit))))
      ++badParfAccess;
    if (win == kWinGcc) {
      if (off == kGccPcie0Gdsc)
        return pcie0Powered() ? 0xfa22f801u : 0x7222f801u;
      if (off == kGccPcie0Gdsc + kGdscCfgOff)
        return pcie0Powered() ? 0x04070000u : 0x04008000u;
      if (off == kGccPcie0PhyGdsc)
        return phyGdscPowered() ? 0xfa222801u : 0x02222801u;
      if (off == kGccPcie0PhyGdsc + kGdscCfgOff)
        return phyGdscPowered() ? 0x04070000u : 0x04008000u;
      for (unsigned i = 0; i < kBranchCount; ++i) {
        if (off != kBranches[i].cbcr) continue;
        if (allBranchesStayClkOffZero) return 0u;
        const bool voted = (stored(kWinGcc, kBranches[i].vote) >> kBranches[i].bit) & 1u;
        return voted ? 0u : kCbcrClkOff;
      }
    }
    return stored(win, off);
  }

  void write(unsigned win, uint32_t off, uint32_t val)
  {
    if (win == kWinParf && (!pcie0Powered() || !(stored(kWinGcc, kGccVote8) & (1u << kBranches[kCfgAhb].bit))))
      ++badParfAccess;
    if (win == kWinGcc && off == kGccVote2) ++vote2Writes;
    if (win == kWinGcc && (off == kGccVote8 || off == kGccVote0 || off == kGccCollapse) && !lockHeld)
      ++unlockedVoteWrites;
    writes.push_back({win, off, val, lockHeld});
    regs[key(win, off)] = val;
  }

  Hw hw()
  {
    Hw h{};
    h.ctx = this;
    h.read = [](void *c, unsigned w, uint32_t o) { return static_cast<PcieSleepModel *>(c)->read(w, o); };
    h.write = [](void *c, unsigned w, uint32_t o, uint32_t v, const char *) { static_cast<PcieSleepModel *>(c)->write(w, o, v); };
    h.udelay = [](void *c, unsigned d) { static_cast<PcieSleepModel *>(c)->us += d; };
    h.msleep = [](void *c, unsigned d) { static_cast<PcieSleepModel *>(c)->us += uint64_t(d) * 1000u; };
    h.now_ms = [](void *c) { return static_cast<PcieSleepModel *>(c)->us / 1000u; };
    h.vote_lock = [](void *c, int acquire) {
      auto *m = static_cast<PcieSleepModel *>(c);
      if (acquire) {
        if (m->lockBusy) return -1;
        m->lockHeld = true;
        ++m->lockAcquires;
      } else {
        m->lockHeld = false;
      }
      return 0;
    };
    return h;
  }
};

static void testNominalPowerDown()
{
  PcieSleepModel m;
  const PcieSleepState s = pciePowerDown(m.hw());
  CHECK(s.ok() && s.parfPoweredDown && s.votesCleared && s.gdscCollapsed && s.clkRefCleared);
  CHECK(m.badParfAccess == 0 && m.vote2Writes == 0 && m.unlockedVoteWrites == 0 && !m.lockHeld && m.lockAcquires == 2);
  CHECK((m.stored(kWinParf, kParfPhyCtrl) & kParfPhyTestPwrDown) == kParfPhyTestPwrDown);
  CHECK((m.stored(kWinGcc, kGccPcie0PipeMux) & 3u) == kPipeMuxTcxo);
  CHECK(m.stored(kWinGcc, kGccVote8) == kVote8Baseline);
  CHECK(m.stored(kWinGcc, kGccVote0) == kVote0Baseline);
  CHECK(m.stored(kWinGcc, kGccVote2) == kVote2Rscc);
  CHECK((m.stored(kWinGcc, kGccCollapse) & (kCollapsePcie0 | kCollapsePcie0Phy)) == (kCollapsePcie0 | kCollapsePcie0Phy));
  CHECK(!gdscOn(s.gdscAfter) && !gdscOn(s.phyGdscAfter));
  CHECK((s.gdscCfgAfter & kGdscPowerDownComplete) && !(s.gdscCfgAfter & kGdscPowerUpComplete));
  CHECK((s.phyGdscCfgAfter & kGdscPowerDownComplete) && !(s.phyGdscCfgAfter & kGdscPowerUpComplete));
  CHECK((m.stored(kWinTcsr, uint32_t(kTcsrPcie0ClkRef & 0xfff)) & kTcsrClkRefEnable) == 0u);

  // Verify exact order: PARF_PHY_CTRL -> pipe mux -> vote8 -> vote0 -> collapse -> TCSR clkref.
  CHECK(m.writes.size() == 6);
  CHECK(m.writes[0].win == kWinParf && m.writes[0].off == kParfPhyCtrl);
  CHECK(m.writes[1].win == kWinGcc && m.writes[1].off == kGccPcie0PipeMux);
  CHECK(m.writes[2].win == kWinGcc && m.writes[2].off == kGccVote8 && m.writes[2].lockHeld);
  CHECK(m.writes[3].win == kWinGcc && m.writes[3].off == kGccVote0 && m.writes[3].lockHeld);
  CHECK(m.writes[4].win == kWinGcc && m.writes[4].off == kGccCollapse && m.writes[4].lockHeld);
  CHECK(m.writes[5].win == kWinTcsr && m.writes[5].off == uint32_t(kTcsrPcie0ClkRef & 0xfff));

  // Idempotent when called again while already collapsed: zero writes, zero faults on unpowered PARF.
  const size_t writesBefore = m.writes.size();
  const uint64_t usBefore = m.us;
  const PcieSleepState again = pciePowerDown(m.hw());
  CHECK(again.ok() && !again.parfPoweredDown && m.badParfAccess == 0);
  CHECK(m.writes.size() == writesBefore && m.us == usBefore);
}

static void testParkWakeSecondParkCycle()
{
  // Full sleepoff=2 lifecycle: pre-sleep park collapses PCIe0 -> redundant park check is a 0-write no-op ->
  // wake bring-up restores GDSCs/clocks/clkref -> second sleep collapses PCIe0 cleanly again.
  PcieSleepModel m;
  m.allBranchesStayClkOffZero = true;   // real SM8750 BRANCH_HALT_VOTED/SKIP branches may keep CLK_OFF=0
  const PcieSleepState park1 = pciePowerDown(m.hw());
  CHECK(park1.ok() && park1.gdscCollapsed && park1.clkRefCleared && m.us == 10);

  const size_t afterPark1 = m.writes.size();
  const PcieSleepState recheck = pciePowerDown(m.hw());
  CHECK(recheck.ok() && !recheck.parfPoweredDown && m.writes.size() == afterPark1 && m.badParfAccess == 0);

  // Simulate level 3 step 301/302/304/305 wake bring-up.
  m.regs[PcieSleepModel::key(kWinGcc, kGccCollapse)] = 0u;
  m.regs[PcieSleepModel::key(kWinGcc, kGccVote8)] = kVote8Baseline | kVote8Bits;
  m.regs[PcieSleepModel::key(kWinGcc, kGccVote0)] = kVote0Baseline | kVote0Bits;
  m.regs[PcieSleepModel::key(kWinGcc, kGccPcie0PipeMux)] = kPipeMuxPhy;
  m.regs[PcieSleepModel::key(kWinParf, kParfPhyCtrl)] = 0u;
  m.regs[PcieSleepModel::key(kWinTcsr, uint32_t(kTcsrPcie0ClkRef & 0xfff))] = kTcsrClkRefEnable;

  const PcieSleepState park2 = pciePowerDown(m.hw());
  CHECK(park2.ok() && park2.parfPoweredDown && park2.gdscCollapsed && park2.clkRefCleared);
  CHECK(m.writes.size() == afterPark1 + 6 && m.badParfAccess == 0 && m.vote2Writes == 0 && m.unlockedVoteWrites == 0);
}

static void testFailurePaths()
{
  {   // Busy GCC vote lock: must touch ZERO registers (no PARF, pipe mux, votes, collapse, or TCSR).
    PcieSleepModel m;
    m.lockBusy = true;
    const PcieSleepState s = pciePowerDown(m.hw());
    CHECK(!s.ok() && s.voteLock != 0 && m.writes.empty() && m.unlockedVoteWrites == 0 && m.vote2Writes == 0);
    CHECK((m.stored(kWinParf, kParfPhyCtrl) & kParfPhyTestPwrDown) == 0u);
    CHECK((m.stored(kWinGcc, kGccPcie0PipeMux) & 3u) == kPipeMuxPhy);
    CHECK((m.stored(kWinGcc, kGccVote8) & kVote8Bits) == kVote8Bits);
    CHECK((m.stored(kWinGcc, kGccCollapse) & (kCollapsePcie0 | kCollapsePcie0Phy)) == 0u);
    CHECK((m.stored(kWinTcsr, uint32_t(kTcsrPcie0ClkRef & 0xfff)) & kTcsrClkRefEnable) == kTcsrClkRefEnable);
  }
  {   // All PCIe0 branches are BRANCH_HALT_VOTED/SKIP (including mstr_axi 0x6b030): CLK_OFF=0 must NOT abort GDSC collapse.
    PcieSleepModel m;
    m.allBranchesStayClkOffZero = true;
    const PcieSleepState s = pciePowerDown(m.hw());
    CHECK(s.ok() && s.votesCleared && s.clocksOff && s.gdscCollapsed && s.clkRefCleared && !m.lockHeld);
    CHECK((s.gdscCfgAfter & kGdscPowerDownComplete) && !(s.gdscCfgAfter & kGdscPowerUpComplete));
    CHECK((m.stored(kWinTcsr, uint32_t(kTcsrPcie0ClkRef & 0xfff)) & kTcsrClkRefEnable) == 0u);
  }
  {   // Stuck GDSC (POLL_CFG_GDSCR stays POWER_UP_COMPLETE): votes cleared and collapse requested, TCSR clkref left on.
    PcieSleepModel m;
    m.gdscStuckOn = true;
    const PcieSleepState s = pciePowerDown(m.hw());
    CHECK(!s.ok() && s.votesCleared && !s.gdscCollapsed && !s.clkRefCleared);
    CHECK((s.gdscCfgAfter & kGdscPowerUpComplete) && !(s.gdscCfgAfter & kGdscPowerDownComplete));
    CHECK((m.stored(kWinTcsr, uint32_t(kTcsrPcie0ClkRef & 0xfff)) & kTcsrClkRefEnable) == kTcsrClkRefEnable);
    CHECK(m.vote2Writes == 0 && m.stored(kWinGcc, kGccVote2) == kVote2Rscc);
  }
}

int main()
{
  testNominalPowerDown();
  testParkWakeSecondParkCycle();
  testFailurePaths();
  std::printf("pcie_sleep_host: %s (%d failures)\n", failures ? "FAILED" : "ok", failures);
  return failures ? 1 : 0;
}
