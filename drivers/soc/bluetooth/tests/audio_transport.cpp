// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for ErhaiBtIrqPolicy and ErhaiBtAudioStats (ASan + UBSan).
#include "ErhaiBtAudioTransport.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using pianobt::ErhaiBtAudioStats;
using pianobt::ErhaiBtGeniIrqOps;
using pianobt::ErhaiBtIrqPolicy;
using pianobt::ErhaiBtWakeGate;

static void testIrqPolicyAndStormGuard()
{
  ErhaiBtIrqPolicy p;
  // Before attach: unusable, always falls back to 1 ms polling.
  assert(!p.irqUsable());
  assert(p.waitMs(false, true) == ErhaiBtIrqPolicy::kPollFallbackMs);
  assert(p.waitMs(true, true) == ErhaiBtIrqPolicy::kPollFallbackMs);

  // Disabled via piano-bt-irq=0 even if attached.
  p.attached = true;
  p.enabled = false;
  assert(!p.irqUsable());
  assert(p.waitMs(true, true) == ErhaiBtIrqPolicy::kPollFallbackMs);

  // Enabled and attached: 4 ms SCO active, 8 ms active, 50 ms idle, 1 ms if not armed.
  p.enabled = true;
  assert(p.irqUsable());
  assert(p.waitMs(true, true, true) == ErhaiBtIrqPolicy::kIrqScoWaitMs);
  assert(p.waitMs(true, false, true) == ErhaiBtIrqPolicy::kIrqScoWaitMs);
  assert(p.waitMs(true, true) == ErhaiBtIrqPolicy::kIrqActiveWaitMs);
  assert(p.waitMs(true, false) == ErhaiBtIrqPolicy::kIrqIdleWaitMs);
  assert(p.waitMs(false, true, true) == ErhaiBtIrqPolicy::kPollFallbackMs);

  // Productive IRQs reset consecutiveNoRx and never trip storm guard.
  for (uint32_t i = 0; i < ErhaiBtIrqPolicy::kStormLimit * 2u; ++i) {
    p.noteIrq(true);
    p.notePumpResult(true, true);
  }
  assert(p.irqUsable());
  assert(p.irqCount == ErhaiBtIrqPolicy::kStormLimit * 2u);
  assert(p.strayCount == 0);
  assert(p.consecutiveNoRx == 0);

  // Consecutive unproductive IRQs trip storm guard at kStormLimit and revert to 1 ms polling.
  for (uint32_t i = 0; i < ErhaiBtIrqPolicy::kStormLimit - 1u; ++i) {
    p.noteIrq(true);
    p.notePumpResult(true, false);
    assert(p.irqUsable());
  }
  p.noteIrq(true);
  p.notePumpResult(true, false);
  assert(!p.irqUsable());
  assert(p.tripped);
  assert(p.waitMs(true, true) == ErhaiBtIrqPolicy::kPollFallbackMs);

  // Stray IRQ storm when unarmed also trips cleanly.
  ErhaiBtIrqPolicy stray;
  stray.attached = true;
  for (uint32_t i = 0; i < ErhaiBtIrqPolicy::kStormLimit; ++i) stray.noteIrq(false);
  assert(stray.strayCount == ErhaiBtIrqPolicy::kStormLimit);
  assert(stray.tripped && !stray.irqUsable());
}

static void testAudioStatsAndUnknownVsc()
{
  ErhaiBtAudioStats st;
  char buf[256] = {};
  st.formatUnknownVsc(buf, sizeof buf);
  assert(strcmp(buf, "none") == 0);

  // Full-MTU A2DP ACL TX (1029 B) and RX (2064 B) + bidirectional SCO (60 B payload).
  std::vector<uint8_t> aclTx(1029, 0xaa);
  aclTx[0] = 0x02u;
  st.observeTx(aclTx.data(), aclTx.size());
  std::vector<uint8_t> aclRx(2064, 0xbb);
  st.observeRx(0x02u, aclRx.data(), aclRx.size());
  const uint8_t scoTx[64] = {0x03u, 0x05u, 0x00u, 60u};
  const uint8_t scoRx[63] = {0x05u, 0x00u, 60u};
  st.observeTx(scoTx, sizeof scoTx);
  st.observeRx(0x03u, scoRx, sizeof scoRx);

  // Legacy Setup_Synchronous_Connection (0x0428) + Enhanced (0x043d) with Input/Output_Data_Path = 0x01 / 0x00.
  const uint8_t legacySco[4] = {0x01u, 0x28u, 0x04u, 0x00u};
  st.observeTx(legacySco, sizeof legacySco);
  uint8_t enhSco[4 + 59] = {};
  enhSco[0] = 0x01u;
  enhSco[1] = 0x3du;
  enhSco[2] = 0x04u;
  enhSco[3] = 59u;
  enhSco[4 + 50] = 0x01u;  // Input_Data_Path (PCM)
  enhSco[4 + 51] = 0x00u;  // Output_Data_Path (HCI)
  st.observeTx(enhSco, sizeof enhSco);

  // Read_Buffer_Size (0x1005) Command Complete (without H4 0x04 indicator): SCO MTU=60, total=8.
  const uint8_t bufSizeCc[13] = {0x0eu, 0x0bu, 0x01u, 0x05u, 0x10u, 0x00u, 0xfdu, 0x03u, 60u, 0x08u, 0x00u, 0x08u, 0x00u};
  st.observeRx(0x04u, bufSizeCc, sizeof bufSizeCc);
  assert(st.scoMtu == 60u && st.scoTotalPkts == 8u);

  // Synchronous_Connection_Complete (0x2c) handle=0x0005, status=0x00, linkType=0x02 (eSCO).
  uint8_t scoCc[19] = {};
  scoCc[0] = 0x2cu; scoCc[1] = 0x11u; scoCc[2] = 0x00u; scoCc[3] = 0x05u; scoCc[4] = 0x00u; scoCc[11] = 0x02u;
  st.observeRx(0x04u, scoCc, sizeof scoCc);
  assert(st.hasActiveSco() && st.activeScoCount == 1u);

  // Number_Of_Completed_Packets (0x13) with 1 ACL handle (0x0040, ignored) + 1 SCO handle (0x0005, +3).
  const uint8_t nocp[11] = {0x13u, 0x09u, 0x02u, 0x40u, 0x00u, 0x02u, 0x00u, 0x05u, 0x00u, 0x03u, 0x00u};
  st.observeRx(0x04u, nocp, sizeof nocp);
  assert(st.scoNocpPackets == 3u);
  // Truncated NOCP packet (claims 10 handles in 5 bytes) must never read out of bounds.
  const uint8_t badNocp[5] = {0x13u, 0x03u, 0x0au, 0x05u, 0x00u};
  st.observeRx(0x04u, badNocp, sizeof badNocp);
  assert(st.scoNocpPackets == 3u);

  st.formatAudioStats(buf, sizeof buf, 2u, 1u, true);
  assert(strcmp(buf, "tx_acl=1 rx_acl=1 max_acl=1029/2064 tx_sco=1 rx_sco=1 sco_cmd=1/1 path=01/00 sco_cc=1 st=00 lt=02 act=1 mtu=60/8 nocp=3 rw=2 drop=1 wbs=1") == 0);

  // Disconnection_Complete (0x05) removes handle 0x0005 cleanly.
  const uint8_t discEv[6] = {0x05u, 0x04u, 0x00u, 0x05u, 0x00u, 0x13u};
  st.observeRx(0x04u, discEv, sizeof discEv);
  assert(!st.hasActiveSco() && st.activeScoCount == 0u);

  // Handled Broadcom VSCs (including 0xfc1c/0xfc1e/0xfc7e SCO/WBS) and non-VSC opcodes stay out of unknown VSC table.
  st.observeInterceptedVsc(0x0c5au, 0u);
  st.observeInterceptedVsc(0xfc01u, 6u);
  st.observeInterceptedVsc(0xfc1cu, 5u);
  st.observeInterceptedVsc(0xfc1eu, 5u);
  st.observeInterceptedVsc(0xfc5au, 0u);
  st.observeInterceptedVsc(0xfc79u, 0u);
  st.observeInterceptedVsc(0xfc7eu, 3u);
  for (uint16_t op = 0xfd48u; op <= 0xfd4eu; ++op) st.observeInterceptedVsc(op, 8u);
  assert(st.unknownVscCount == 0);

  // Wave 5A live-captured unimplemented VSCs remain tracked transparently in unknown VSC telemetry.
  st.observeInterceptedVsc(0xfc2eu, 0u);
  st.observeInterceptedVsc(0xfc4cu, 36u);
  st.observeInterceptedVsc(0xfc4cu, 36u);
  st.observeInterceptedVsc(0xfce9u, 14u);
  assert(st.unknownVscCount == 3);
  st.formatUnknownVsc(buf, sizeof buf);
  assert(strcmp(buf, "fc2e:1(0) fc4c:2(36) fce9:1(14)") == 0);

  // Table saturates cleanly at 16 slots and counts overflow without OOB write.
  for (uint16_t i = 0; i < 18u; ++i) st.observeInterceptedVsc(uint16_t(0xfd00u + i), 3u);
  assert(st.unknownVscCount == ErhaiBtAudioStats::kUnknownVscSlots);
  assert(st.unknownVscOverflow == 5u);
  st.formatUnknownVsc(buf, sizeof buf);
  assert(strstr(buf, "+ovf=5") != nullptr);
}

static void testGeniSIrqNarrowAndFlush()
{
  struct MockSe {
    uint32_t sIrqStatus = 0, sIrqEn = 0, rxFifoStatus = 0, seIrqEn = 0;
    uint32_t seIrqReads = 0, sIrqClearWrites = 0, sIrqEnClearWrites = 0, sIrqEnSetWrites = 0;
    uint32_t injectRxOnClear = 0;
    uint32_t rd(uint32_t reg) {
      if (reg == ErhaiBtGeniIrqOps::kRegSIrqStatus) return sIrqStatus;
      if (reg == ErhaiBtGeniIrqOps::kRegSIrqEn) return sIrqEn;
      if (reg == ErhaiBtGeniIrqOps::kRegRxFifoStatus) return rxFifoStatus;
      if (reg == ErhaiBtGeniIrqOps::kRegSeIrqEn) { ++seIrqReads; return seIrqEn; }
      return 0u;
    }
    void wr(uint32_t reg, uint32_t val) {
      if (reg == ErhaiBtGeniIrqOps::kRegSIrqEnClear) { sIrqEn &= ~val; ++sIrqEnClearWrites; }
      else if (reg == ErhaiBtGeniIrqOps::kRegSIrqEnSet) { sIrqEn |= val; ++sIrqEnSetWrites; }
      else if (reg == ErhaiBtGeniIrqOps::kRegSIrqClear) {
        sIrqStatus &= ~val; ++sIrqClearWrites;
        if (injectRxOnClear) { rxFifoStatus = injectRxOnClear; injectRxOnClear = 0; }
      } else if (reg == ErhaiBtGeniIrqOps::kRegSeIrqEn) { seIrqEn = val; }
    }
    bool spiLineAsserted() const { return (seIrqEn & ErhaiBtGeniIrqOps::kBitSeSIrqOut) && (sIrqStatus & sIrqEn); }
  };

  // Case 1: Polled mode leaves kSCommonIrqs enabled and stale RX_FIFO_LAST latched with empty FIFO.
  // Arming must narrow S_IRQ_EN to RX bits only, clear all stale S_IRQ_STATUS, and keep SPI line quiet.
  MockSe se;
  const uint32_t kPolledSIrqEn = 0x3eu | 0x3e00u | (1u << 24) | (1u << 25) | ErhaiBtGeniIrqOps::kBitRxIrqs;
  se.sIrqEn = kPolledSIrqEn;
  se.sIrqStatus = (1u << 27) | (1u << 4) | (1u << 10);  // stale RX_FIFO_LAST + cancel + GP bit
  se.rxFifoStatus = 0;
  uint32_t savedEn = 0; bool hasSaved = false;
  auto rd = [&](uint32_t r) { return se.rd(r); };
  auto wr = [&](uint32_t r, uint32_t v) { se.wr(r, v); };
  assert(ErhaiBtGeniIrqOps::arm(rd, wr, savedEn, hasSaved));
  assert(hasSaved && savedEn == kPolledSIrqEn);
  assert(se.sIrqEn == ErhaiBtGeniIrqOps::kBitRxIrqs);
  assert(se.sIrqStatus == 0u);
  assert(se.seIrqEn == ErhaiBtGeniIrqOps::kBitSeSIrqOut);
  assert(!se.spiLineAsserted());  // Zero immediate false-trigger storm!
  assert(se.sIrqEnClearWrites == 1u && se.sIrqClearWrites == 1u && se.seIrqReads == 1u);

  // Incoming RX asserts SPI line; ISR masks SE_IRQ_EN and flushes via readback before EOI.
  se.sIrqStatus = 1u << 27;
  se.rxFifoStatus = 2u;
  assert(se.spiLineAsserted());
  ErhaiBtGeniIrqOps::maskInIsr(rd, wr);
  assert(se.seIrqEn == 0u && !se.spiLineAsserted() && se.seIrqReads == 2u);

  // Disarm restores the original polled S_IRQ_EN mask.
  ErhaiBtGeniIrqOps::disarm(rd, wr, savedEn, hasSaved);
  assert(!hasSaved && se.sIrqEn == kPolledSIrqEn && se.seIrqEn == 0u);

  // Case 2: Non-empty FIFO before arm refuses to arm and leaves SE_IRQ_EN untouched.
  assert(!ErhaiBtGeniIrqOps::arm(rd, wr, savedEn, hasSaved));
  assert(!hasSaved && se.seIrqEn == 0u);

  // Case 3: Race where RX arrives right as S_IRQ_CLEAR runs -> aborts arm, restores S_IRQ_EN, never enables SE_IRQ_EN.
  se.rxFifoStatus = 0u;
  se.sIrqStatus = 1u << 26;
  se.injectRxOnClear = 1u;
  assert(!ErhaiBtGeniIrqOps::arm(rd, wr, savedEn, hasSaved));
  assert(!hasSaved && se.seIrqEn == 0u && se.sIrqEn == kPolledSIrqEn);
}

static void testWakeGateRaceFree()
{
  ErhaiBtWakeGate gate;
  int wakes = 0, arms = 0, asserts = 0, unlocks = 0, blocks = 0, locks = 0, clears = 0, disarms = 0;
  bool rxReady = false, kickInArm = false, kickInAssert = false, rxInAssert = false;
  auto reset = [&] {
    wakes = arms = asserts = unlocks = blocks = locks = clears = disarms = 0;
    rxReady = kickInArm = kickInAssert = rxInAssert = false;
  };
  auto run = [&](bool canSleep, uint32_t obs, bool rxPending) {
    return gate.waitIfIdle(
        canSleep, obs, rxPending,
        [&] { ++arms; if (kickInArm) gate.kick([&] { ++wakes; }); return true; },
        [&] { return rxReady; },
        [&](bool irqArmed) {
          assert(irqArmed); ++asserts;
          if (kickInAssert) gate.kick([&] { ++wakes; });
          if (rxInAssert) rxReady = true;
          return true;
        },
        [&] { ++unlocks; }, [&] { assert(unlocks == locks + 1); ++blocks; },
        [&] { ++locks; }, [&] { ++clears; }, [&] { ++disarms; });
  };

  // Case 1: Normal idle sleep -> arms, asserts wait under lock, unlocks, blocks, relocks, disarms.
  reset();
  assert(run(true, gate.load(), false));
  assert(arms == 1 && asserts == 1 && unlocks == 1 && blocks == 1 && locks == 1 && clears == 0 && disarms == 1);

  // Case 2: Wake arrives after obs snapshot, before waitIfIdle -> returns false immediately without arming.
  reset();
  const uint32_t obsBeforeKick = gate.load();
  gate.kick([&] { ++wakes; });
  assert(!run(true, obsBeforeKick, false));
  assert(wakes == 1 && arms == 0 && asserts == 0 && blocks == 0 && disarms == 0);

  // Case 3: Wake arrives during arm() -> skips assert_wait and block, still disarms cleanly.
  reset();
  kickInArm = true;
  assert(!run(true, gate.load(), false));
  assert(wakes == 1 && arms == 1 && asserts == 0 && blocks == 0 && clears == 0 && disarms == 1);

  // Case 4: Lost-wakeup race window — IRQ/TX kicks right after assert_wait registers thread ->
  // must call clear_wait, never unlock/block, and disarm cleanly.
  reset();
  kickInAssert = true;
  assert(!run(true, gate.load(), false));
  assert(wakes == 1 && arms == 1 && asserts == 1 && unlocks == 0 && blocks == 0 && locks == 0 && clears == 1 && disarms == 1);

  // Case 5: RX arrives between assert_wait and recheck -> clear_wait, no block, disarm.
  reset();
  rxInAssert = true;
  assert(!run(true, gate.load(), false));
  assert(arms == 1 && asserts == 1 && blocks == 0 && clears == 1 && disarms == 1);

  // Case 6: !canSleep or rxPending returns false immediately with zero side effects.
  reset();
  assert(!run(false, gate.load(), false));
  assert(!run(true, gate.load(), true));
  assert(arms == 0 && asserts == 0 && blocks == 0 && disarms == 0);
}

}  // namespace

int main()
{
  testIrqPolicyAndStormGuard();
  testAudioStatsAndUnknownVsc();
  testGeniSIrqNarrowAndFlush();
  testWakeGateRaceFree();
  std::puts("audio_transport: IRQ policy, wake gate, storm guard, GENI S_IRQ narrowing, SCO/ACL telemetry, and unknown VSC histogram PASS");
  return 0;
}
