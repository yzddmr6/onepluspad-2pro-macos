// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SM8750 UFS sleep clock gating and optional GDSC collapse (UfsSleepClocks.h).
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "UfsSleepClocks.h"

namespace {

using namespace ufs_sleep_clocks;

enum class OpKind : uint8_t { GccOff, GccOn, PhyGdscDown, PhyGdscUp, MemGdscDown, MemGdscUp, TcsrOff, TcsrOn };

struct Op {
  OpKind kind;
  uint32_t off;
  uint32_t val;
};

struct MockHw {
  uint32_t gccRegs[0x400] = {};
  uint32_t memGdscRegs[4] = {};
  uint32_t tcsrReg = 1U;
  uint32_t totalDelayUs = 0;

  // Fault/behavior injection hooks
  uint32_t noClkOffOnDisableOff = 0xffffffffU;  // stays CLK_OFF=0 on disable (real board phy_aux: 0x08000000)
  uint32_t fsmOnOnlyOnEnableOff = 0xffffffffU;  // keeps CLK_OFF=1 but sets NOC_FSM_STATUS=ON (2) on enable
  uint32_t stuckOnBranchOff = 0xffffffffU;      // never clears CLK_OFF on enable
  unsigned stuckOnRemaining = 0;
  bool stuckMemGdscDown = false;
  bool stuckMemGdscUp = false;
  bool phyGdscOtherVoter = false;
  bool stuckPhyGdscUp = false;
  unsigned delayCfgDownPolls = 0;  // polls where GDSCR.PWR_ON=0 (0x5222f801) before CFG_GDSCR bit15 sets
  unsigned delayCfgUpPolls = 0;    // polls where GDSCR.PWR_ON=1 (0xfa22f800) before CFG_GDSCR bit16 sets
  mutable unsigned cfgDownLeft = 0;
  mutable unsigned cfgUpLeft = 0;

  std::vector<Op> ops;

  MockHw ()
  {
    gccRegs[kPhyGdscPageOff >> 2] = 0xfa22f800U;
    gccRegs[(kPhyGdscPageOff + kGdscCfgOffset) >> 2] = kGdscPwrUpDone;
    memGdscRegs[0] = 0xfa222800U;
    memGdscRegs[1] = kGdscPwrUpDone;

    for (unsigned i = 0; i < kBranchCount; ++i) {
      gccRegs[kBranches[i].pageOff >> 2] = 0x08000001U;
    }
    gccRegs[(GCC_UFS_PHY_AHB_ENABLE - GCC_UFS_PAGE_OFFSET) >> 2] = 0x88000003U;
    gccRegs[(GCC_UFS_PHY_ICE_CORE_ENABLE - GCC_UFS_PAGE_OFFSET) >> 2] = 0x08004001U;
  }

  uint32_t readGcc (uint32_t off) const
  {
    if (off == kPhyGdscPageOff + kGdscCfgOffset) {
      if (cfgDownLeft > 0) {
        --cfgDownLeft;
        return 0x04070000U & ~kGdscPwrDownDone;
      }
      if (cfgUpLeft > 0) {
        --cfgUpLeft;
        return 0x04068000U & ~kGdscPwrUpDone;
      }
    }
    return gccRegs[off >> 2];
  }

  void writeGcc (uint32_t off, uint32_t v)
  {
    if (off == kPhyGdscPageOff) {
      const bool collapse = (v & kGdscSwCollapse) != 0;
      ops.push_back ({ collapse ? OpKind::PhyGdscDown : OpKind::PhyGdscUp, off, v });
      if (collapse) {
        gccRegs[off >> 2] = phyGdscOtherVoter ? (v | kGdscPwrOn) : (0x5222f801U | (v & kGdscRetainFf));
        gccRegs[(off + kGdscCfgOffset) >> 2] = phyGdscOtherVoter ? kGdscPwrUpDone : kGdscPwrDownDone;
        cfgDownLeft = phyGdscOtherVoter ? 0 : delayCfgDownPolls;
      } else {
        gccRegs[off >> 2] = stuckPhyGdscUp ? (v & ~kGdscPwrOn) : (v | kGdscPwrOn);
        gccRegs[(off + kGdscCfgOffset) >> 2] = stuckPhyGdscUp ? kGdscPwrDownDone : kGdscPwrUpDone;
        cfgUpLeft = stuckPhyGdscUp ? 0 : delayCfgUpPolls;
      }
      return;
    }

    const bool enable = (v & kCbcrEnable) != 0;
    ops.push_back ({ enable ? OpKind::GccOn : OpKind::GccOff, off, v });
    if (!enable) {
      gccRegs[off >> 2] = (off == noClkOffOnDisableOff) ? (v & ~kCbcrClkOff) : (v | kCbcrClkOff);
    } else {
      if (off == stuckOnBranchOff && stuckOnRemaining > 0) {
        --stuckOnRemaining;
        gccRegs[off >> 2] = (v | kCbcrClkOff) & ~(kCbcrNocFsmMask << kCbcrNocFsmShift);
        return;
      }
      if (off == fsmOnOnlyOnEnableOff) {
        gccRegs[off >> 2] = (v | kCbcrClkOff) | (kFsmStatusOn << kCbcrNocFsmShift);
      } else if (v & kCbcrHwCtl) {
        gccRegs[off >> 2] = v | kCbcrClkOff;
      } else {
        gccRegs[off >> 2] = v & ~kCbcrClkOff;
      }
    }
  }

  uint32_t readMemGdsc (uint32_t off) const { return memGdscRegs[off >> 2]; }

  void writeMemGdsc (uint32_t off, uint32_t v)
  {
    assert (off == 0);
    const bool collapse = (v & kGdscSwCollapse) != 0;
    ops.push_back ({ collapse ? OpKind::MemGdscDown : OpKind::MemGdscUp, off, v });
    if (collapse) {
      memGdscRegs[0] = stuckMemGdscDown ? (v | kGdscPwrOn) : (v & ~kGdscPwrOn);
      memGdscRegs[1] = stuckMemGdscDown ? kGdscPwrUpDone : kGdscPwrDownDone;
    } else {
      memGdscRegs[0] = stuckMemGdscUp ? (v & ~kGdscPwrOn) : (v | kGdscPwrOn);
      memGdscRegs[1] = stuckMemGdscUp ? kGdscPwrDownDone : kGdscPwrUpDone;
    }
  }

  uint32_t readTcsr () const { return tcsrReg; }
  void writeTcsr (uint32_t v)
  {
    ops.push_back ({ (v & kCbcrEnable) ? OpKind::TcsrOn : OpKind::TcsrOff, TCSR_UFS_CLKREF_OFF, v });
    tcsrReg = v;
  }

  Io makeIo (bool hasGcc = true, bool hasPhyGdsc = true, bool hasTcsr = true)
  {
    Io io;
    io.ctx = this;
    io.hasGcc = hasGcc;
    io.hasPhyGdsc = hasPhyGdsc;
    io.hasTcsr = hasTcsr;
    io.gccRead = [] (void *c, uint32_t off) { return static_cast<MockHw *> (c)->readGcc (off); };
    io.gccWrite = [] (void *c, uint32_t off, uint32_t v) { static_cast<MockHw *> (c)->writeGcc (off, v); };
    io.phyGdscRead = [] (void *c, uint32_t off) { return static_cast<MockHw *> (c)->readMemGdsc (off); };
    io.phyGdscWrite = [] (void *c, uint32_t off, uint32_t v) { static_cast<MockHw *> (c)->writeMemGdsc (off, v); };
    io.tcsrRead = [] (void *c) { return static_cast<MockHw *> (c)->readTcsr (); };
    io.tcsrWrite = [] (void *c, uint32_t v) { static_cast<MockHw *> (c)->writeTcsr (v); };
    io.delayUs = [] (void *c, uint32_t us) { static_cast<MockHw *> (c)->totalDelayUs += us; };
    return io;
  }
};

// 1. Stage 2A: all 9 GCC branch clocks gate in HC->bridge->PHY order and restore strictly in reverse.
void testStage2aOrderAndHwCtl ()
{
  MockHw hw;
  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();

  assert (gate (io, st, false, &why));
  assert (st.active && gatedCount (st) == kBranchCount);
  assert (!st.tcsrGated && !st.memPhyCollapsed && !st.phyGdscCollapsed);
  assert (hw.ops.size () == kBranchCount);
  for (unsigned i = 0; i < kBranchCount; ++i) {
    assert (hw.ops[i].kind == OpKind::GccOff && hw.ops[i].off == kBranches[i].pageOff);
    assert ((hw.readGcc (kBranches[i].pageOff) & kCbcrEnable) == 0);
  }
  // 8 non-HW_CTL branches delay 10 us each on disable; HW_CTL (AHB) skips wait (clk_branch_in_hwcg_mode).
  assert (hw.totalDelayUs == 8 * kBranchDelayUs);
  assert (hw.ops[5].off == GCC_UFS_PHY_AXI_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert (hw.ops[6].off == GCC_AGGRE_UFS_PHY_AXI_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert (hw.ops[7].off == GCC_UFS_PHY_AHB_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert (hw.ops[8].off == GCC_UFS_PHY_PHY_AUX_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert ((hw.readGcc (kPhyGdscPageOff) & kGdscSwCollapse) == 0);
  assert ((hw.readMemGdsc (0) & kGdscSwCollapse) == 0);
  assert ((hw.readTcsr () & kCbcrEnable) == 1U);

  hw.ops.clear ();
  assert (ungate (io, st, &why));
  assert (!st.active && st.gatedMask == 0 && hw.ops.size () == kBranchCount);
  for (unsigned i = 0; i < kBranchCount; ++i) {
    const unsigned expected = kBranchCount - 1 - i;
    assert (hw.ops[i].kind == OpKind::GccOn && hw.ops[i].off == kBranches[expected].pageOff);
    assert ((hw.readGcc (kBranches[expected].pageOff) & kCbcrEnable) != 0);
  }
  const uint32_t ahb = hw.readGcc (GCC_UFS_PHY_AHB_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert ((ahb & (kCbcrEnable | kCbcrHwCtl | kCbcrClkOff)) == (kCbcrEnable | kCbcrHwCtl | kCbcrClkOff));
}

// 2. Real SM8750 hardware regression: phy_aux (BRANCH_HALT_VOTED) reads 0x08000000 (CLK_OFF=0) after
//    ENABLE is cleared; disable must succeed with 10 us delay per clk-branch.c, and enable accepts NOC_FSM_STATUS=ON.
void testVotedDisableNoClkOffAndFsmReady ()
{
  MockHw hw;
  hw.noClkOffOnDisableOff = GCC_UFS_PHY_PHY_AUX_ENABLE - GCC_UFS_PAGE_OFFSET;
  hw.fsmOnOnlyOnEnableOff = GCC_AGGRE_UFS_PHY_AXI_ENABLE - GCC_UFS_PAGE_OFFSET;
  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();

  assert (gate (io, st, false, &why));
  assert (st.active && gatedCount (st) == kBranchCount);
  // phy_aux read back 0x08000000 (ENABLE=0, CLK_OFF=0) without failing suspend.
  assert (hw.readGcc (GCC_UFS_PHY_PHY_AUX_ENABLE - GCC_UFS_PAGE_OFFSET) == 0x08000000U);

  assert (ungate (io, st, &why));
  assert (!st.active && st.gatedMask == 0);
  // aggre_ufs_phy_axi accepted via NOC_FSM_STATUS == FSM_STATUS_ON even with CLK_OFF set.
  const uint32_t aggre = hw.readGcc (GCC_AGGRE_UFS_PHY_AXI_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert (branchEnabledReady (aggre) && (aggre & kCbcrEnable) != 0);
}

// 3. Pre-disabled optional clocks are neither written on suspend nor enabled on resume.
void testSkipAlreadyDisabledClocks ()
{
  MockHw hw;
  hw.gccRegs[(GCC_UFS_PHY_RX_SYMBOL1_ENABLE - GCC_UFS_PAGE_OFFSET) >> 2] = kCbcrClkOff;
  hw.gccRegs[(GCC_UFS_PHY_ICE_CORE_ENABLE - GCC_UFS_PAGE_OFFSET) >> 2] = kCbcrClkOff;

  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();
  assert (gate (io, st, false, &why));
  assert (gatedCount (st) == kBranchCount - 2);
  assert ((st.gatedMask & (1U << 2)) == 0);  // rx_symbol_1
  assert ((st.gatedMask & (1U << 3)) == 0);  // ice_core

  hw.ops.clear ();
  assert (ungate (io, st, &why));
  assert (hw.ops.size () == kBranchCount - 2);
  assert ((hw.readGcc (GCC_UFS_PHY_RX_SYMBOL1_ENABLE - GCC_UFS_PAGE_OFFSET) & kCbcrEnable) == 0);
  assert ((hw.readGcc (GCC_UFS_PHY_ICE_CORE_ENABLE - GCC_UFS_PAGE_OFFSET) & kCbcrEnable) == 0);
}

// 4. Stage 2B: full clock gate + TCSR clkref off + both GDSCs collapsed (RETAIN_FF_ENABLE preserved),
//    and exact reverse wake order: phy_gdsc -> mem_phy_gdsc -> TCSR -> phy_aux -> AHB -> aggre AXI -> ...
void testStage2bGdscAndTcsr ()
{
  MockHw hw;
  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();

  assert (gate (io, st, true, &why));
  assert (st.active && st.tcsrGated && st.memPhyCollapsed && st.phyGdscCollapsed && !st.phyGdscVotableBusy);
  assert (hw.ops.size () == kBranchCount + 3);
  assert (hw.ops[kBranchCount + 0].kind == OpKind::TcsrOff);
  assert (hw.ops[kBranchCount + 1].kind == OpKind::MemGdscDown);
  assert (hw.ops[kBranchCount + 2].kind == OpKind::PhyGdscDown);
  assert ((hw.readMemGdsc (0) & (kGdscRetainFf | kGdscSwCollapse | kGdscPwrOn)) == (kGdscRetainFf | kGdscSwCollapse));
  assert ((hw.readGcc (kPhyGdscPageOff) & (kGdscRetainFf | kGdscSwCollapse | kGdscPwrOn)) == (kGdscRetainFf | kGdscSwCollapse));
  assert ((hw.readTcsr () & kCbcrEnable) == 0);

  hw.ops.clear ();
  assert (ungate (io, st, &why));
  assert (!st.active && !st.tcsrGated && !st.memPhyCollapsed && !st.phyGdscCollapsed && st.gatedMask == 0);
  assert (hw.ops.size () == kBranchCount + 3);
  assert (hw.ops[0].kind == OpKind::PhyGdscUp);
  assert (hw.ops[1].kind == OpKind::MemGdscUp);
  assert (hw.ops[2].kind == OpKind::TcsrOn);
  assert (hw.ops[3].kind == OpKind::GccOn && hw.ops[3].off == GCC_UFS_PHY_PHY_AUX_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert (hw.ops[4].kind == OpKind::GccOn && hw.ops[4].off == GCC_UFS_PHY_AHB_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert (hw.ops[5].kind == OpKind::GccOn && hw.ops[5].off == GCC_AGGRE_UFS_PHY_AXI_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert ((hw.readMemGdsc (0) & (kGdscRetainFf | kGdscSwCollapse | kGdscPwrOn)) == (kGdscRetainFf | kGdscPwrOn));
  assert ((hw.readGcc (kPhyGdscPageOff) & (kGdscRetainFf | kGdscSwCollapse | kGdscPwrOn)) == (kGdscRetainFf | kGdscPwrOn));
  assert ((hw.readTcsr () & kCbcrEnable) == 1U);
}

// 5. VOTABLE gcc_ufs_phy_gdsc kept powered by another voter does not abort suspend and restores cleanly on wake.
void testVotablePhyGdscOtherVoter ()
{
  MockHw hw;
  hw.phyGdscOtherVoter = true;
  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();

  assert (gate (io, st, true, &why));
  assert (st.active && st.phyGdscCollapsed && st.phyGdscVotableBusy);
  assert (ungate (io, st, &why));
  assert (!st.active && !st.phyGdscCollapsed && !st.phyGdscVotableBusy);
  assert ((hw.readGcc (kPhyGdscPageOff) & kGdscSwCollapse) == 0);
}

// 6. Idempotency and conservative no-op when GCC is unmapped.
void testIdempotencyAndUnmappedGcc ()
{
  MockHw hw;
  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();

  assert (ungate (io, st, &why));
  assert (hw.ops.empty ());

  assert (gate (io, st, false, &why));
  const size_t firstOps = hw.ops.size ();
  assert (gate (io, st, false, &why));
  assert (hw.ops.size () == firstOps);

  assert (ungate (io, st, &why));
  const size_t afterWakeOps = hw.ops.size ();
  assert (ungate (io, st, &why));
  assert (hw.ops.size () == afterWakeOps);

  MockHw hw2;
  State st2;
  const Io noGcc = hw2.makeIo (false, false, false);
  assert (gate (noGcc, st2, true, &why));
  assert (hw2.ops.empty () && !st2.active);
  assert (ungate (noGcc, st2, &why));
  assert (hw2.ops.empty ());
}

// 7. Rollback on mem_phy_gdsc collapse timeout: restores mem_phy_gdsc, TCSR refclk, and all 9 clocks in reverse.
void testRollbackOnMemGdscStuck ()
{
  MockHw hw;
  hw.stuckMemGdscDown = true;
  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();

  assert (!gate (io, st, true, &why));
  assert (why != nullptr);
  assert (std::strcmp (st.failedName, "gcc_ufs_mem_phy_gdsc") == 0);
  assert (!st.active && st.gatedMask == 0 && !st.tcsrGated && !st.memPhyCollapsed && !st.phyGdscCollapsed);
  assert ((hw.readMemGdsc (0) & (kGdscSwCollapse | kGdscPwrOn)) == kGdscPwrOn);
  assert ((hw.readTcsr () & kCbcrEnable) == 1U);
  for (unsigned i = 0; i < kBranchCount; ++i) {
    assert ((hw.readGcc (kBranches[i].pageOff) & kCbcrEnable) != 0);
  }
}

// 8. Resumable wake retry: transient ungate timeout on ufs_phy_axi succeeds on retry without repeating earlier items.
void testWakeRetryResumable ()
{
  MockHw hw;
  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();

  assert (gate (io, st, true, &why));
  hw.ops.clear ();

  hw.stuckOnBranchOff = GCC_UFS_PHY_AXI_ENABLE - GCC_UFS_PAGE_OFFSET;
  hw.stuckOnRemaining = 1;
  assert (!ungate (io, st, &why));
  assert (st.active);
  assert (!st.phyGdscCollapsed && !st.memPhyCollapsed && !st.tcsrGated);
  assert (std::strcmp (st.failedName, "ufs_phy_axi") == 0);
  // phy_aux (8), AHB (7), and aggre_ufs_phy_axi (6) already cleared; 5..0 remain.
  assert ((st.gatedMask & ((1U << 8) | (1U << 7) | (1U << 6))) == 0);
  assert ((st.gatedMask & (1U << 5)) != 0);

  hw.ops.clear ();
  assert (ungate (io, st, &why));
  assert (!st.active && st.gatedMask == 0);
  // Retry only restored branches 5..0 (6 ops), without re-touching GDSCs, TCSR, phy_aux, AHB, or aggre AXI.
  assert (hw.ops.size () == 6);
  assert (hw.ops[0].kind == OpKind::GccOn && hw.ops[0].off == GCC_UFS_PHY_AXI_ENABLE - GCC_UFS_PAGE_OFFSET);
  assert (hw.ops[5].kind == OpKind::GccOn && hw.ops[5].off == GCC_UFS_PHY_TX_SYMBOL0_ENABLE - GCC_UFS_PAGE_OFFSET);
}

// 9. POLL_CFG_GDSCR strictness: never short-circuit on GDSCR.PWR_ON when CFG_GDSCR bit15/16 is still 0.
void testPollCfgGdscrIgnoresRawPwrOn ()
{
  MockHw hw;
  hw.delayCfgDownPolls = 5;
  hw.delayCfgUpPolls = 7;
  State st;
  const char *why = nullptr;
  const Io io = hw.makeIo ();

  assert (gate (io, st, true, &why));
  assert (hw.cfgDownLeft == 0);
  // 8 non-HW_CTL branches (80 us) + TCSR (10 us) + 5 delayed CFG_GDSCR down polls (5 us).
  assert (hw.totalDelayUs == 8 * kBranchDelayUs + kBranchDelayUs + 5);

  hw.totalDelayUs = 0;
  assert (ungate (io, st, &why));
  assert (hw.cfgUpLeft == 0);
  // TCSR (10 us) + 3 BRANCH_HALT_DELAY symbol clocks (30 us) + 7 delayed CFG_GDSCR up polls (7 us).
  assert (hw.totalDelayUs == 4 * kBranchDelayUs + 7);

  // Even if GDSCR reads raw=0x5222f801 (PWR_ON=0), CFG_GDSCR bit15 never setting MUST time out (votable busy).
  MockHw hw2;
  hw2.delayCfgDownPolls = kGdscPollUs + 10;
  State st2;
  const Io io2 = hw2.makeIo ();
  assert (gate (io2, st2, true, &why));
  assert (st2.phyGdscVotableBusy);
  assert (hw2.readGcc (kPhyGdscPageOff) == 0x5222f801U);
}

}  // namespace

int main ()
{
  testStage2aOrderAndHwCtl ();
  testVotedDisableNoClkOffAndFsmReady ();
  testSkipAlreadyDisabledClocks ();
  testStage2bGdscAndTcsr ();
  testVotablePhyGdscOtherVoter ();
  testIdempotencyAndUnmappedGcc ();
  testRollbackOnMemGdscStuck ();
  testWakeRetryResumable ();
  testPollCfgGdscrIgnoresRawPwrOn ();
  std::printf ("ufs-sleep-clocks: all 9 host tests passed\n");
  return 0;
}
