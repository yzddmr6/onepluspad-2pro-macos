// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of PianoDwc3 suspend/wake:
//  1) Dwc3Gadget::sleepDisconnect() / halt() against a strict Synopsys DWC3 model that refuses
//     DSTS.DEVCTRLHLT while any non-EP0 transfer is active or while GEVNTCOUNT > 0 (matching
//     Linux drivers/usb/dwc3/gadget.c dwc3_gadget_soft_disconnect / dwc3_gadget_run_stop).
//  2) UsbSleep.h sleepPowerDown() / sleepPowerUp() for the 8 SM8750 USB30/PHY GCC branch clocks,
//     both PWRSTS_RET_ON GDSCs (0x39004, 0x50018), and TCSR USB2/USB3 clkref gates.
#include "Dwc3Gadget.h"
#include "UsbSleep.h"
#include "PianoUsbHw.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace pianousb;
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

// --------------------------------------------------------------------------- strict DWC3 soft-disconnect model
struct StrictDwc3Hal {
  static constexpr uint64_t kBase = 0x100000000ull;
  uint8_t mem[Layout::kBytes] = {};
  std::map<uint32_t, uint32_t> regs;
  struct Ep { bool active = false; uint64_t trb = 0; };
  Ep eps[32] = {};
  uint32_t evWrite = 0;
  uint64_t us = 0;
  bool requireEp0IdleForHalt = false;
  bool forceHaltStuck = false;
  bool sawRunStopClearWithActiveDataEp = false;
  bool sawPhySuspendedOnRunStopClear = false;
  unsigned endXferBeforeRunStopClear = 0;
  unsigned runStopCleared = 0;
  unsigned evAcksDuringHalt = 0;
  std::string tx0;

  StrictDwc3Hal()
  {
    using namespace dwc3;
    regs[GCTL] = 0x00102004u;
    regs[DSTS] = DSTS_DEVCTRLHLT;
    regs[GUSB2PHYCFG] = GUSB2PHYCFG_SUSPHY | GUSB2PHYCFG_ENBLSLPM;
    regs[GUSB3PIPECTL] = GUSB3PIPECTL_SUSPHY;
  }

  bool anyDataEpActive() const
  {
    for (unsigned p = 2; p < kPhys; ++p)
      if (eps[p].active) return true;
    return false;
  }
  bool anyEp0Active() const { return eps[0].active || eps[1].active; }

  void refreshHalt()
  {
    using namespace dwc3;
    if (forceHaltStuck || (regs[DCTL] & DCTL_RUN_STOP)) {
      regs[DSTS] &= ~DSTS_DEVCTRLHLT;
      return;
    }
    const bool blockedByEp = anyDataEpActive() || (requireEp0IdleForHalt && anyEp0Active());
    const bool blockedByEvents = (regs[GEVNTCOUNT] & 0xffffu) != 0;
    if (!blockedByEp && !blockedByEvents) regs[DSTS] |= DSTS_DEVCTRLHLT;
    else regs[DSTS] &= ~DSTS_DEVCTRLHLT;
  }

  uint32_t rd(uint32_t off) { refreshHalt(); return regs[off]; }
  void wr(uint32_t off, uint32_t v)
  {
    using namespace dwc3;
    if (off >= 0xc800 && off < 0xca00 && (off & 0xf) == 0xc) {
      const unsigned phys = (off - 0xc800) / 16;
      const uint32_t cmd = v & 0xf;
      uint32_t res = v & ~DEPCMD_CMDACT;
      if (cmd == CMD_STARTTRANSFER) {
        eps[phys].active = true;
        eps[phys].trb = uint64_t(regs[off - 4]) << 32 | regs[off - 8];
        res |= (phys + 1) << 16;
      } else if (cmd == CMD_ENDTRANSFER) {
        if (phys >= 2 && eps[phys].active && !runStopCleared) ++endXferBeforeRunStopClear;
        eps[phys].active = false;
        // Real DWC3 may leave an event pending on transfer teardown until software acknowledges it.
        if (runStopCleared) enqueueEvent(1u | (DEVT_LINK_CHANGE << 8));
      }
      regs[off] = res;
      refreshHalt();
      return;
    }
    if (off == GEVNTCOUNT) {
      if (v <= regs[off]) regs[off] -= v;
      else regs[off] = 0;
      if (runStopCleared && v) ++evAcksDuringHalt;
      refreshHalt();
      return;
    }
    if (off == DCTL) {
      const bool wasRunning = (regs[DCTL] & DCTL_RUN_STOP) != 0;
      const bool nowRunning = (v & DCTL_RUN_STOP) != 0;
      if (wasRunning && !nowRunning) {
        ++runStopCleared;
        if (anyDataEpActive()) sawRunStopClearWithActiveDataEp = true;
        if ((regs[GUSB2PHYCFG] & (GUSB2PHYCFG_SUSPHY | GUSB2PHYCFG_ENBLSLPM)) || (regs[GUSB3PIPECTL] & GUSB3PIPECTL_SUSPHY))
          sawPhySuspendedOnRunStopClear = true;
        // Real DWC3 flushes a disconnect/link event into the event buffer when RUN_STOP clears.
        enqueueEvent(1u | (DEVT_DISCONNECT << 8));
      }
      regs[off] = v & ~DCTL_CSFTRST;
      refreshHalt();
      return;
    }
    regs[off] = v;
  }

  void enqueueEvent(uint32_t e)
  {
    std::memcpy(&mem[Layout::kEvents + evWrite], &e, 4);
    evWrite = (evWrite + 4) % Layout::kEventBytes;
    regs[dwc3::GEVNTCOUNT] += 4;
  }
  uint8_t *dma() { return mem; }
  uint64_t dmaPhys() const { return kBase; }
  void barrier() {}
  void udelay(unsigned d) { us += d; }
  uint64_t nowUs() const { return us; }
  unsigned rxSpace(unsigned) { return 4096; }
  void rxData(unsigned, const uint8_t *, unsigned) {}
  unsigned txFill(unsigned p, uint8_t *dst, unsigned cap)
  {
    if (p != 0 || tx0.empty()) return 0;
    const unsigned n = tx0.size() < cap ? unsigned(tx0.size()) : cap;
    std::memcpy(dst, tx0.data(), n);
    tx0.erase(0, n);
    return n;
  }
  void lineState(unsigned, uint16_t) {}
  void netLink(bool, uint32_t) {}
  unsigned netTxNext(uint8_t *, unsigned) { return 0; }
  unsigned netRxSpace() { return 65536; }
  bool netRxFrame(const uint8_t *, unsigned) { return true; }
  void netRxDone() {}
  void note(const char *, ...) {}

  void sendSetup(Gadget<StrictDwc3Hal> &g, const uint8_t req[8])
  {
    using namespace dwc3;
    std::memcpy(&mem[Layout::kSetup], req, 8);
    uint32_t *t = reinterpret_cast<uint32_t *>(&mem[Layout::kTrbs]);
    t[2] = 0;
    t[3] &= ~TRB_HWO;
    eps[0].active = false;
    enqueueEvent((0u << 1) | (EPT_XFER_COMPLETE << 6));
    g.poll();
    // Deliver XferNotReady(status) on EP0 IN to arm 2-stage status TRB, then complete it.
    enqueueEvent((1u << 1) | (EPT_XFER_NOT_READY << 6) | (EP0_NOTREADY_STATUS << 12));
    g.poll();
    if (eps[1].active) {
      uint32_t *t1 = reinterpret_cast<uint32_t *>(&mem[Layout::kTrbs + 32]);
      t1[2] = 0;
      t1[3] &= ~TRB_HWO;
      eps[1].active = false;
      enqueueEvent((1u << 1) | (EPT_XFER_COMPLETE << 6));
      g.poll();
    }
  }
};

static void configureConnectedGadget(StrictDwc3Hal &h, Gadget<StrictDwc3Hal> &g)
{
  using namespace dwc3;
  g.bind(&h, 3, 0x0104, 0, true);
  CHECK(g.init() && g.run(10));
  h.regs[DSTS] = (h.regs[DSTS] & ~7u) | SPEED_HS;
  h.enqueueEvent(1u | (DEVT_CONNECT_DONE << 8));
  g.poll();
  const uint8_t setAddr[8] = {0x00, 5, 7, 0, 0, 0, 0, 0};
  const uint8_t setCfg[8] = {0x00, 9, 1, 0, 0, 0, 0, 0};
  h.sendSetup(g, setAddr);
  h.sendSetup(g, setCfg);
  h.tx0 = std::string(200, 'c');
  g.pump();
  CHECK(g.configured() && h.anyDataEpActive() && g.inBusy(0));
}

static void testStrictDwc3SleepDisconnect()
{
  using namespace dwc3;
  {   // Connected host with active ACM/NCM transfers + pending events: must halt cleanly.
    StrictDwc3Hal h;
    Gadget<StrictDwc3Hal> g{};
    configureConnectedGadget(h, g);
    // Simulate suspend starting with an unacknowledged event already sitting in GEVNTCOUNT and PHY SUSPHY set.
    h.enqueueEvent(1u | (DEVT_LINK_CHANGE << 8));
    h.regs[GUSB2PHYCFG] |= GUSB2PHYCFG_SUSPHY | GUSB2PHYCFG_ENBLSLPM;
    h.regs[GUSB3PIPECTL] |= GUSB3PIPECTL_SUSPHY;

    CHECK(g.sleepDisconnect());
    CHECK(!h.sawRunStopClearWithActiveDataEp);
    CHECK(!h.sawPhySuspendedOnRunStopClear);
    CHECK(h.endXferBeforeRunStopClear >= 4);
    CHECK(h.evAcksDuringHalt >= 1);
    CHECK(h.regs[DEVTEN] == 0u);
    CHECK((h.regs[DSTS] & DSTS_DEVCTRLHLT) != 0 && !(h.regs[DCTL] & DCTL_RUN_STOP));
    CHECK((h.regs[GEVNTCOUNT] & 0xffffu) == 0u);
    CHECK(!h.anyDataEpActive() && !h.anyEp0Active());
    CHECK(g.takeInUnconfirmed(0) == 200u && g.takeInUnconfirmed(0) == 0u);

    // Wake reconnect re-enables DEVTEN and allows fresh enumeration.
    CHECK(g.sleepConnect());
    CHECK((h.regs[DEVTEN] & DEVTEN_CONNECTDONE) != 0 && (h.regs[DCTL] & DCTL_RUN_STOP) != 0);
  }
  {   // Strict revision requiring even EP0 SETUP TRB ended before DEVCTRLHLT asserts.
    StrictDwc3Hal h;
    h.requireEp0IdleForHalt = true;
    Gadget<StrictDwc3Hal> g{};
    configureConnectedGadget(h, g);
    CHECK(g.sleepDisconnect());
    CHECK((h.regs[DSTS] & DSTS_DEVCTRLHLT) != 0 && !h.anyDataEpActive() && !h.anyEp0Active());
  }
  {   // Mid-EP0 IN data stage when suspend arrives: EP0 data transfer ended before RUN_STOP=0.
    StrictDwc3Hal h;
    Gadget<StrictDwc3Hal> g{};
    configureConnectedGadget(h, g);
    const uint8_t getDesc[8] = {0x80, 6, 0, 1, 0, 0, 18, 0};
    std::memcpy(&h.mem[Layout::kSetup], getDesc, 8);
    uint32_t *t0 = reinterpret_cast<uint32_t *>(&h.mem[Layout::kTrbs]);
    t0[2] = 0;
    t0[3] &= ~TRB_HWO;
    h.eps[0].active = false;
    h.enqueueEvent((0u << 1) | (EPT_XFER_COMPLETE << 6));
    g.poll();
    CHECK(g.ep0Active() && h.eps[1].active);
    CHECK(g.sleepDisconnect());
    CHECK(!h.sawRunStopClearWithActiveDataEp && !h.anyDataEpActive() && !h.anyEp0Active());
    CHECK((h.regs[DSTS] & DSTS_DEVCTRLHLT) != 0);
  }
  {   // Stuck controller: DEVCTRLHLT never asserts -> sleepDisconnect returns false so clocks stay on.
    StrictDwc3Hal h;
    h.forceHaltStuck = true;
    Gadget<StrictDwc3Hal> g{};
    configureConnectedGadget(h, g);
    CHECK(!g.sleepDisconnect());
  }
}

// --------------------------------------------------------------------------- SM8750 USB30/PHY GCC + GDSC model
struct SleepPowerModel {
  enum class OpKind : uint8_t { gccOff, gccOn, gdscCollapse, gdscEnable, tcsr2Off, tcsr2On, tcsr3Off, tcsr3On };
  struct Op { OpKind kind; uint32_t reg; };
  std::map<uint32_t, uint32_t> regs;
  std::map<uint32_t, bool> branchStuckOn, branchStuckOff, gdscStuckOn, gdscStuckOff;
  bool pipeStaysClkOff = false;
  uint32_t tcsr2 = 1u, tcsr3 = 1u;
  unsigned us = 0;
  std::vector<Op> ops;
  static constexpr uint32_t kPhyGdscFields = (2u << 20) | (2u << 16) | (2u << 12);

  SleepPowerModel()
  {
    using namespace pianohw;
    regs[kGccUsb30Gdsc] = kGdscPwrOn | kGdscWaits | kGdscRetainFf;
    regs[kGccUsb30Gdsc + kGdscCfgOff] = kGdscPowerUpComplete;
    regs[kGccUsb3PhyGdsc] = kGdscPwrOn | kPhyGdscFields | kGdscRetainFf;
    regs[kGccUsb3PhyGdsc + kGdscCfgOff] = kGdscPowerUpComplete;
    for (unsigned i = 0; i < kSleepBranchCount; ++i) regs[kSleepBranches[i].offset] = kCbcrClkEnable;
  }
  uint32_t gcc(uint32_t off) const { return regs.at(off); }
  void gccWrite(uint32_t off, uint32_t v)
  {
    using namespace pianohw;
    if (off == kGccUsb30Gdsc || off == kGccUsb3PhyGdsc) {
      const bool collapse = (v & kGdscSwCollapse) != 0;
      ops.push_back({collapse ? OpKind::gdscCollapse : OpKind::gdscEnable, off});
      const bool on = collapse ? gdscStuckOn[off] : !gdscStuckOff[off];
      regs[off] = on ? (v | kGdscPwrOn) : (v & ~kGdscPwrOn);
      regs[off + kGdscCfgOff] = on ? kGdscPowerUpComplete : 0u;
      return;
    }
    const bool enable = (v & kCbcrClkEnable) != 0;
    ops.push_back({enable ? OpKind::gccOn : OpKind::gccOff, off});
    const bool offBit = enable ? (branchStuckOff[off] || (off == kGccUsb3PhyPipe && pipeStaysClkOff)) : !branchStuckOn[off];
    regs[off] = offBit ? (v | kCbcrClkOff) : (v & ~kCbcrClkOff);
  }
  uint32_t tcsrUsb2() const { return tcsr2; }
  void tcsrUsb2Write(uint32_t v) { ops.push_back({(v & 1u) ? OpKind::tcsr2On : OpKind::tcsr2Off, 0}); tcsr2 = v; }
  uint32_t tcsrUsb3() const { return tcsr3; }
  void tcsrUsb3Write(uint32_t v) { ops.push_back({(v & 1u) ? OpKind::tcsr3On : OpKind::tcsr3Off, 0}); tcsr3 = v; }
  void udelay(unsigned d) { us += d; }
};

static void testSleepClocksGdsc()
{
  using namespace pianohw;
  using OpKind = SleepPowerModel::OpKind;
  const uint32_t expectedDown[8] = {
    kGccUsb30Master, kGccUsb30MockUtmi, kGccUsb30Sleep, kGccUsb3PhyPipe,
    kGccUsb3PhyAux, kGccUsb3PhyComAux, kGccAggreUsb3Axi, kGccCfgNocUsb3Axi,
  };
  {
    SleepPowerModel m;
    const SleepPowerResult down = sleepPowerDown(m);
    CHECK(down.ok() && down.branchesGated == 8 && down.gdscsCollapsed == 2);
    for (unsigned i = 0; i < kSleepBranchCount; ++i)
      CHECK(!(m.gcc(kSleepBranches[i].offset) & kCbcrClkEnable) && (m.gcc(kSleepBranches[i].offset) & kCbcrClkOff));
    CHECK((m.gcc(kGccUsb30Gdsc) & (kGdscPwrOn | kGdscSwCollapse | kGdscRetainFf)) == (kGdscSwCollapse | kGdscRetainFf));
    CHECK((m.gcc(kGccUsb3PhyGdsc) & (kGdscPwrOn | kGdscSwCollapse | kGdscRetainFf | kGdscWaitMask)) ==
          (kGdscSwCollapse | kGdscRetainFf | SleepPowerModel::kPhyGdscFields));
    CHECK((m.tcsrUsb2() & 1u) == 0 && (m.tcsrUsb3() & 1u) == 0 && m.ops.size() == 12);
    for (unsigned i = 0; i < 8; ++i) CHECK(m.ops[i].kind == OpKind::gccOff && m.ops[i].reg == expectedDown[i]);
    CHECK(m.ops[8].kind == OpKind::gdscCollapse && m.ops[8].reg == kGccUsb30Gdsc);
    CHECK(m.ops[9].kind == OpKind::gdscCollapse && m.ops[9].reg == kGccUsb3PhyGdsc);
    CHECK(m.ops[10].kind == OpKind::tcsr2Off && m.ops[11].kind == OpKind::tcsr3Off);

    m.ops.clear();
    m.pipeStaysClkOff = true;
    const SleepWakeResult wake = sleepPowerUp(m);
    CHECK(wake.ok() && wake.usb30WasCollapsed && wake.branchesEnabled == 8);
    CHECK((m.tcsrUsb2() & 1u) == 1u && (m.tcsrUsb3() & 1u) == 1u && m.ops.size() == 12);
    CHECK((m.gcc(kGccUsb3PhyGdsc) & (kGdscPwrOn | kGdscSwCollapse | kGdscRetainFf | kGdscWaitMask)) ==
          (kGdscPwrOn | kGdscRetainFf | SleepPowerModel::kPhyGdscFields));
    CHECK((m.gcc(kGccUsb30Gdsc) & (kGdscPwrOn | kGdscSwCollapse | kGdscRetainFf | kGdscWaitMask)) ==
          (kGdscPwrOn | kGdscRetainFf | kGdscWaits));
    for (unsigned i = 0; i < kSleepBranchCount; ++i)
      CHECK((m.gcc(kSleepBranches[i].offset) & kCbcrClkEnable) &&
            (kSleepBranches[i].halt == HaltCheck::kSkip || !(m.gcc(kSleepBranches[i].offset) & kCbcrClkOff)));
    CHECK(m.ops[0].kind == OpKind::tcsr2On && m.ops[1].kind == OpKind::tcsr3On);
    CHECK(m.ops[2].kind == OpKind::gdscEnable && m.ops[2].reg == kGccUsb3PhyGdsc);
    CHECK(m.ops[3].kind == OpKind::gdscEnable && m.ops[3].reg == kGccUsb30Gdsc);
    for (unsigned i = 0; i < 8; ++i) CHECK(m.ops[4 + i].kind == OpKind::gccOn && m.ops[4 + i].reg == expectedDown[7 - i]);
    CHECK(sleepPowerDown(m).ok() && sleepPowerUp(m).ok());
  }
  {
    // BRANCH_HALT_VOTED + hwcg_bit=1 (aggre_usb3_prim_axi, cfg_noc_usb3_prim_axi): CLK_OFF staying 0 after
    // clearing ENABLE must NOT trigger rollback and must still collapse both USB GDSCs (Linux clk-branch.c).
    SleepPowerModel mv;
    mv.branchStuckOn[kGccAggreUsb3Axi] = true;
    mv.branchStuckOn[kGccCfgNocUsb3Axi] = true;
    const SleepPowerResult dv = sleepPowerDown(mv);
    CHECK(dv.ok() && dv.clocksOff && dv.gdscCollapsed && !dv.rolledBack && dv.branchesGated == 8 && dv.gdscsCollapsed == 2);
    CHECK(!(mv.gcc(kGccAggreUsb3Axi) & kCbcrClkEnable) && !(mv.gcc(kGccCfgNocUsb3Axi) & kCbcrClkEnable));
    CHECK(!(mv.gcc(kGccUsb30Gdsc + kGdscCfgOff) & kGdscPowerUpComplete) && (mv.tcsrUsb2() & 1u) == 0);
    // Wake with HW_CTL set on voted NoC branches succeeds even if hardware clock-gating keeps CLK_OFF=1.
    mv.regs[kGccAggreUsb3Axi] |= kCbcrHwCtl;
    mv.regs[kGccCfgNocUsb3Axi] |= kCbcrHwCtl;
    mv.branchStuckOff[kGccAggreUsb3Axi] = true;
    mv.branchStuckOff[kGccCfgNocUsb3Axi] = true;
    CHECK(sleepPowerUp(mv).ok());

    // Exclusive BRANCH_HALT failure (usb3_phy_aux) still rolls back all previously gated branches in reverse order.
    SleepPowerModel m;
    m.branchStuckOn[kGccUsb3PhyAux] = true;
    const SleepPowerResult d1 = sleepPowerDown(m);
    CHECK(!d1.ok() && !d1.clocksOff && d1.rolledBack && d1.gdscsCollapsed == 0);
    CHECK((m.gcc(kGccUsb30Gdsc + kGdscCfgOff) & kGdscPowerUpComplete) && (m.tcsrUsb2() & 1u));
    for (unsigned i = 0; i < kSleepBranchCount; ++i) CHECK(m.gcc(kSleepBranches[i].offset) & kCbcrClkEnable);
    // Partial GDSC failure (usb30 collapsed, phy stuck on) un-collapses usb30 and re-enables all 8 clocks.
    SleepPowerModel m2;
    m2.gdscStuckOn[kGccUsb3PhyGdsc] = true;
    const SleepPowerResult d2 = sleepPowerDown(m2);
    CHECK(!d2.ok() && d2.clocksOff && !d2.gdscCollapsed && d2.rolledBack && d2.gdscsCollapsed == 1);
    CHECK((m2.gcc(kGccUsb30Gdsc + kGdscCfgOff) & kGdscPowerUpComplete) != 0 && (m2.tcsrUsb2() & 1u));
    CHECK(!(m2.gcc(kGccUsb30Gdsc) & kGdscSwCollapse));
    for (unsigned i = 0; i < kSleepBranchCount; ++i) CHECK(m2.gcc(kSleepBranches[i].offset) & kCbcrClkEnable);
  }
  {
    SleepPowerModel m;
    CHECK(sleepPowerDown(m).ok());
    m.gdscStuckOff[kGccUsb30Gdsc] = true;
    const SleepWakeResult w1 = sleepPowerUp(m);
    CHECK(!w1.ok() && !w1.gdscOn && w1.branchesEnabled == 0);
    for (unsigned i = 0; i < kSleepBranchCount; ++i) CHECK(!(m.gcc(kSleepBranches[i].offset) & kCbcrClkEnable));
    SleepPowerModel m2;
    CHECK(sleepPowerDown(m2).ok());
    m2.branchStuckOff[kGccAggreUsb3Axi] = true;
    const SleepWakeResult w2 = sleepPowerUp(m2);
    CHECK(!w2.ok() && w2.gdscOn && !w2.clocksOn);
  }
}

int main()
{
  testStrictDwc3SleepDisconnect();
  testSleepClocksGdsc();
  std::printf("usb_sleep_clocks_gdsc: %s (%d failures)\n", failures ? "FAILED" : "ok", failures);
  return failures ? 1 : 0;
}
