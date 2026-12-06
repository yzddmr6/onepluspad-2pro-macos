// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable helpers for PianoBluetooth's audio-grade H4 transport (QUP2 SE6 GIC SPI 461 / INTID 493,
// BT Core Spec Vol 4 Part E 7.1.28/7.1.45/7.7.35 SCO/ACL telemetry, and unknown OGF 0x3f VSC histogram).
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include "BtHw.h"
#include "GeniUart.h"
extern "C" IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
#else
#include <stdio.h>
#endif
namespace pianobt {
struct ErhaiBtIrqPolicy {
  // PianoBluetooth.cpp polled cadence (1 ms); BT Core Spec eSCO 7.5 ms -> 4 ms, A2DP 20 ms -> 8 ms; PianoIrq.h idle 50 ms & 64-stray guard.
  static constexpr uint32_t kPollFallbackMs = 1u, kIrqScoWaitMs = 4u, kIrqActiveWaitMs = 8u, kIrqIdleWaitMs = 50u, kStormLimit = 64u;
  bool enabled = true, attached = false, tripped = false; uint32_t consecutiveNoRx = 0; uint64_t irqCount = 0, strayCount = 0;
  bool irqUsable() const { return enabled && attached && !__atomic_load_n(&tripped, __ATOMIC_ACQUIRE); }
  uint32_t waitMs(bool irqArmed, bool active, bool scoActive = false) const {
    return (irqArmed && irqUsable()) ? (scoActive ? kIrqScoWaitMs : (active ? kIrqActiveWaitMs : kIrqIdleWaitMs)) : kPollFallbackMs;
  }
  void noteIrq(bool wasArmed) { __atomic_add_fetch(&irqCount, 1u, __ATOMIC_RELAXED); if (!wasArmed) { __atomic_add_fetch(&strayCount, 1u, __ATOMIC_RELAXED); if (__atomic_add_fetch(&consecutiveNoRx, 1u, __ATOMIC_RELAXED) >= kStormLimit) __atomic_store_n(&tripped, true, __ATOMIC_RELEASE); } }
  void notePumpResult(bool wokeByIrq, bool gotRx) { if (gotRx) __atomic_store_n(&consecutiveNoRx, 0u, __ATOMIC_RELAXED); else if (wokeByIrq && __atomic_add_fetch(&consecutiveNoRx, 1u, __ATOMIC_RELAXED) >= kStormLimit) __atomic_store_n(&tripped, true, __ATOMIC_RELEASE); }
};
// Race-free wait generation gate (same assert_wait + generation recheck pattern as KeyboardUart.h / XNU lck_mtx_sleep_deadline).
struct ErhaiBtWakeGate {
  volatile uint32_t gen = 0;
  uint32_t load() const { return __atomic_load_n(&gen, __ATOMIC_SEQ_CST); }
  template <class WakeFn> void kick(WakeFn wake) { __atomic_add_fetch(&gen, 1u, __ATOMIC_SEQ_CST); wake(); }
  template <class ArmFn, class ReadyFn, class AssertFn, class UnlockFn, class BlockFn, class LockFn, class ClearFn, class DisarmFn>
  bool waitIfIdle(bool canSleep, uint32_t obs, bool rxPending, ArmFn arm, ReadyFn ready, AssertFn assertWait, UnlockFn unlock, BlockFn block, LockFn lock, ClearFn clearWait, DisarmFn disarm) {
    if (!canSleep || rxPending || load() != obs) return false;
    const bool irqArmed = arm(); bool slept = false;
    if (load() == obs && !ready() && assertWait(irqArmed)) { if (load() == obs && !ready()) { unlock(); block(); lock(); slept = true; } else clearWait(); }
    disarm(); return slept;
  }
};
struct ErhaiBtAudioStats {
  static constexpr size_t kUnknownVscSlots = 16u, kMaxScoHandles = 4u;
  struct UnknownVsc { uint16_t opcode = 0; uint8_t lastLen = 0; uint32_t count = 0; };
  uint64_t txAclPackets = 0, rxAclPackets = 0, txScoPackets = 0, rxScoPackets = 0, scoSetupLegacy = 0, scoSetupEnhanced = 0, scoConnCompletes = 0, scoNocpPackets = 0;
  uint32_t maxTxAclBytes = 0, maxRxAclBytes = 0, unknownVscOverflow = 0;
  uint16_t scoHandles[kMaxScoHandles] = {}, scoTotalPkts = 0;
  uint8_t activeScoCount = 0, scoMtu = 0, lastScoInPath = 0xffu, lastScoOutPath = 0xffu, lastScoStatus = 0xffu, lastScoLinkType = 0xffu;
  UnknownVsc unknownVsc[kUnknownVscSlots] = {}; size_t unknownVscCount = 0;
  bool hasActiveSco() const { return activeScoCount != 0u; }
  bool isActiveScoHandle(uint16_t h) const {
    for (uint8_t i = 0; i < activeScoCount; ++i) if (scoHandles[i] == h) return true;
    return false;
  }
  void addScoHandle(uint16_t h) {
    if (!isActiveScoHandle(h) && activeScoCount < kMaxScoHandles) scoHandles[activeScoCount++] = h;
  }
  void removeScoHandle(uint16_t h) {
    for (uint8_t i = 0; i < activeScoCount; ++i)
      if (scoHandles[i] == h) { scoHandles[i] = scoHandles[--activeScoCount]; return; }
  }
  static bool isHandledBroadcomVsc(uint16_t op) {
    return op == 0xfc01u || op == 0xfc1cu || op == 0xfc1eu || op == 0xfc5au || op == 0xfc79u || op == 0xfc7eu || (op >= 0xfd48u && op <= 0xfd4eu);
  }
  void observeInterceptedVsc(uint16_t op, uint8_t plen) {
    if ((op >> 10) != 0x3fu || isHandledBroadcomVsc(op)) return;
    for (size_t i = 0; i < unknownVscCount; ++i) if (unknownVsc[i].opcode == op) { ++unknownVsc[i].count; unknownVsc[i].lastLen = plen; return; }
    if (unknownVscCount < kUnknownVscSlots) unknownVsc[unknownVscCount++] = {op, plen, 1u}; else ++unknownVscOverflow;
  }
  void observeTx(const uint8_t *f, size_t n) {
    if (!f || !n) return;
    if (f[0] == 0x02u) { ++txAclPackets; if (n > maxTxAclBytes) maxTxAclBytes = uint32_t(n); } else if (f[0] == 0x03u) ++txScoPackets;
    else if (f[0] == 0x01u && n >= 4u) {
      const uint16_t op = uint16_t(f[1]) | (uint16_t(f[2]) << 8);
      if (op == 0x0c03u) { activeScoCount = 0; scoMtu = 0; scoTotalPkts = 0; }
      else if (op == 0x0428u || op == 0x0429u) ++scoSetupLegacy;
      else if (op == 0x043du) { ++scoSetupEnhanced; if (f[3] >= 52u && n >= 56u) { lastScoInPath = f[54]; lastScoOutPath = f[55]; } }
      else if (op == 0x043eu) { ++scoSetupEnhanced; if (f[3] >= 56u && n >= 60u) { lastScoInPath = f[58]; lastScoOutPath = f[59]; } }
    }
  }
  void observeRx(uint8_t t, const uint8_t *p, size_t n) {
    if (!p || !n) return;
    if (t == 0x02u) { ++rxAclPackets; if (n > maxRxAclBytes) maxRxAclBytes = uint32_t(n); } else if (t == 0x03u) ++rxScoPackets;
    else if (t == 0x04u && n >= 3u) {
      if (p[0] == 0x2cu && n >= 12u) {
        ++scoConnCompletes; lastScoStatus = p[2]; lastScoLinkType = p[11];
        if (p[2] == 0x00u) addScoHandle((uint16_t(p[3]) | (uint16_t(p[4]) << 8)) & 0x0fffu);
      } else if (p[0] == 0x05u && n >= 6u && p[2] == 0x00u) {
        removeScoHandle((uint16_t(p[3]) | (uint16_t(p[4]) << 8)) & 0x0fffu);
      } else if (p[0] == 0x13u) {
        const uint8_t num = p[2];
        for (uint8_t i = 0; i < num && size_t(3u + 4u * i + 3u) < n; ++i) {
          const size_t o = 3u + 4u * size_t(i);
          if (isActiveScoHandle((uint16_t(p[o]) | (uint16_t(p[o + 1u]) << 8)) & 0x0fffu))
            scoNocpPackets += uint16_t(p[o + 2u]) | (uint16_t(p[o + 3u]) << 8);
        }
      } else if (p[0] == 0x0eu && n >= 13u && p[3] == 0x05u && p[4] == 0x10u && p[5] == 0x00u) {
        scoMtu = p[8]; scoTotalPkts = uint16_t(p[11]) | (uint16_t(p[12]) << 8);
      }
    }
  }
  static size_t clampLen(int n, size_t cap) { return n > 0 ? (size_t(n) < cap ? size_t(n) : cap - 1u) : 0u; }
  size_t formatAudioStats(char *buf, size_t cap, uint64_t scoPathRewrites = 0, uint64_t scoDroppedTx = 0, bool wbs = false) const {
    return (!buf || !cap) ? 0 : clampLen(snprintf(buf, cap,
        "tx_acl=%llu rx_acl=%llu max_acl=%u/%u tx_sco=%llu rx_sco=%llu sco_cmd=%llu/%llu path=%02x/%02x sco_cc=%llu st=%02x lt=%02x act=%u mtu=%u/%u nocp=%llu rw=%llu drop=%llu wbs=%u",
        (unsigned long long)txAclPackets, (unsigned long long)rxAclPackets, maxTxAclBytes, maxRxAclBytes, (unsigned long long)txScoPackets, (unsigned long long)rxScoPackets,
        (unsigned long long)scoSetupLegacy, (unsigned long long)scoSetupEnhanced, lastScoInPath, lastScoOutPath, (unsigned long long)scoConnCompletes, lastScoStatus, lastScoLinkType,
        unsigned(activeScoCount), unsigned(scoMtu), unsigned(scoTotalPkts), (unsigned long long)scoNocpPackets,
        (unsigned long long)scoPathRewrites, (unsigned long long)scoDroppedTx, unsigned(wbs)), cap);
  }
  size_t formatUnknownVsc(char *buf, size_t cap) const {
    if (!buf || !cap) { return 0; } if (!unknownVscCount) { return clampLen(snprintf(buf, cap, "none"), cap); }
    size_t pos = 0; for (size_t i = 0; i < unknownVscCount && pos + 1u < cap; ++i) pos += clampLen(snprintf(buf + pos, cap - pos, "%s%04x:%u(%u)", pos ? " " : "", unknownVsc[i].opcode, unknownVsc[i].count, unknownVsc[i].lastLen), cap - pos);
    if (unknownVscOverflow && pos + 1u < cap) pos += clampLen(snprintf(buf + pos, cap - pos, " +ovf=%u", unknownVscOverflow), cap - pos);
    return pos;
  }
};
// SM8750 GENI UART S_IRQ_EN narrowing and W1C clearing (Linux include/linux/soc/qcom/geni-se.h, qcom_geni_serial.c).
struct ErhaiBtGeniIrqOps {
  static constexpr uint32_t kRegSIrqStatus = 0x640u, kRegSIrqEn = 0x644u, kRegSIrqClear = 0x648u, kRegSIrqEnSet = 0x64cu, kRegSIrqEnClear = 0x650u, kRegRxFifoStatus = 0x804u, kRegSeIrqEn = 0xe1cu;
  static constexpr uint32_t kBitRxIrqs = (1u << 26) | (1u << 27), kBitRxWords = 0x1ffffffu, kBitSeSIrqOut = 1u << 3;
  template <class Rd, class Wr> static void maskInIsr(Rd rd, Wr wr) { wr(kRegSeIrqEn, 0u); (void)rd(kRegSeIrqEn); }
  template <class Rd, class Wr> static void disarm(Rd rd, Wr wr, uint32_t &savedEn, bool &hasSaved) {
    maskInIsr(rd, wr); if (!hasSaved) { return; } const uint32_t cur = rd(kRegSIrqEn);
    if (const uint32_t d = cur & ~savedEn) { wr(kRegSIrqEnClear, d); } if (const uint32_t a = savedEn & ~cur) { wr(kRegSIrqEnSet, a); } hasSaved = false;
  }
  template <class Rd, class Wr> static bool arm(Rd rd, Wr wr, uint32_t &savedEn, bool &hasSaved) {
    if ((rd(kRegRxFifoStatus) & kBitRxWords) != 0u) return false;
    const uint32_t curEn = rd(kRegSIrqEn); if (!hasSaved) { savedEn = curEn; hasSaved = true; }
    if (const uint32_t d = curEn & ~kBitRxIrqs) { wr(kRegSIrqEnClear, d); } if (const uint32_t a = kBitRxIrqs & ~curEn) { wr(kRegSIrqEnSet, a); }
    if (const uint32_t st = rd(kRegSIrqStatus)) wr(kRegSIrqClear, st);
    if ((rd(kRegRxFifoStatus) & kBitRxWords) != 0u) { disarm(rd, wr, savedEn, hasSaved); return false; }
    wr(kRegSeIrqEn, kBitSeSIrqOut); (void)rd(kRegSeIrqEn); return true;
  }
};
#ifdef KERNEL
static_assert(ErhaiBtGeniIrqOps::kRegSIrqStatus == kSIrqStatus && ErhaiBtGeniIrqOps::kRegSIrqEn == kSIrqEn && ErhaiBtGeniIrqOps::kRegSIrqClear == kSIrqClear && ErhaiBtGeniIrqOps::kRegRxFifoStatus == kRxFifoStatus && ErhaiBtGeniIrqOps::kRegSeIrqEn == kSeIrqEn && ErhaiBtGeniIrqOps::kBitRxIrqs == (kSRxFifoWatermark | kSRxFifoLast), "GENI IRQ mismatch");
struct ErhaiBtUartIrq {
  IOSimpleLock *lock = nullptr; IOLock *wakeLock = nullptr; void *wakeEvent = nullptr; uintptr_t seVa = 0;
  bool armed = false, hasSavedSIrqEn = false; uint32_t savedSIrqEn = 0; uint64_t irqSeen = 0; ErhaiBtIrqPolicy policy; ErhaiBtWakeGate wake;
  static uint32_t mmioRd(uintptr_t a) { uint32_t v; __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
  static void mmioWr(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]\n dsb sy" : : "r"(v), "r"(a) : "memory"); }
  bool init(IOLock *wl, void *we, bool en) { wakeLock = wl; wakeEvent = we; policy.enabled = en; return (lock = IOSimpleLockAlloc()) != nullptr; }
  void destroy() { mask(true); if (lock) { IOSimpleLockFree(lock); lock = nullptr; } }
  void kick() { wake.kick([&] { if (wakeEvent) thread_wakeup_prim(static_cast<event_t>(wakeEvent), FALSE, THREAD_AWAKENED); }); }
  static void onIrq(void *ctx) {
    auto *s = static_cast<ErhaiBtUartIrq *>(ctx); IOSimpleLockLock(s->lock); const bool was = s->armed;
    if (s->seVa) ErhaiBtGeniIrqOps::maskInIsr([&](uint32_t r) { return mmioRd(s->seVa + r); }, [&](uint32_t r, uint32_t v) { mmioWr(s->seVa + r, v); });
    s->armed = false; IOSimpleLockUnlock(s->lock); s->policy.noteIrq(was); s->kick();
  }
  void mask(bool clearVa) {
    if (!lock) { return; } const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    if (seVa) ErhaiBtGeniIrqOps::disarm([&](uint32_t r) { return mmioRd(seVa + r); }, [&](uint32_t r, uint32_t v) { mmioWr(seVa + r, v); }, savedSIrqEn, hasSavedSIrqEn);
    armed = false; if (clearVa) { seVa = 0; hasSavedSIrqEn = false; } IOSimpleLockUnlockEnableInterrupt(lock, s);
  }
  IOReturn bindAndAttach(uintptr_t va, uint32_t &rb) {
    if (!lock) return kIOReturnNotReady;
    const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock); seVa = va; armed = hasSavedSIrqEn = false; IOSimpleLockUnlockEnableInterrupt(lock, s);
    if (!policy.enabled || policy.attached) return kIOReturnSuccess;
    uint64_t router = 0; const IOReturn rc = armcpu_spi_attach(kSpiUart14 + 32u, false, onIrq, this, &rb, &router); policy.attached = rc == kIOReturnSuccess; return rc;
  }
  bool sleepIfIdle(bool canSleep, uint32_t obs, bool active, bool rxPending, bool scoActive = false) {
    return wake.waitIfIdle(canSleep, obs, rxPending,
      [&]() -> bool { if (!lock || !policy.irqUsable()) { return false; } const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock); const bool ok = (seVa && policy.irqUsable()) && (armed = ErhaiBtGeniIrqOps::arm([&](uint32_t r) { return mmioRd(seVa + r); }, [&](uint32_t r, uint32_t v) { mmioWr(seVa + r, v); }, savedSIrqEn, hasSavedSIrqEn)); IOSimpleLockUnlockEnableInterrupt(lock, s); return ok; },
      [&] { return seVa && (mmioRd(seVa + kRxFifoStatus) & kRxWordsMask); },
      [&](bool irqArmed) { uint64_t dl = 0; clock_interval_to_deadline(policy.waitMs(irqArmed, active, scoActive), kMillisecondScale, &dl); return assert_wait_deadline(static_cast<event_t>(wakeEvent), THREAD_UNINT, dl) == THREAD_WAITING; },
      [&] { IOLockUnlock(wakeLock); }, [&] { thread_block(THREAD_CONTINUE_NULL); }, [&] { IOLockLock(wakeLock); }, [&] { clear_wait(current_thread(), THREAD_AWAKENED); }, [&] { mask(false); });
  }
  void publish(IOService *svc, const ErhaiBtAudioStats &st, uint64_t scoPathRewrites = 0, uint64_t scoDroppedTx = 0, bool wbs = false) const {
    svc->setProperty("piano-bt-irq-active", policy.irqUsable()); svc->setProperty("piano-bt-irq-count", __atomic_load_n(&policy.irqCount, __ATOMIC_RELAXED), 64); svc->setProperty("piano-bt-irq-strays", __atomic_load_n(&policy.strayCount, __ATOMIC_RELAXED), 64);
    char aBuf[320], vBuf[256]; st.formatAudioStats(aBuf, sizeof aBuf, scoPathRewrites, scoDroppedTx, wbs); st.formatUnknownVsc(vBuf, sizeof vBuf); svc->setProperty("piano-bt-audio-stats", aBuf); svc->setProperty("piano-bt-unknown-vsc", vBuf);
  }
};
#endif
}  // namespace pianobt
