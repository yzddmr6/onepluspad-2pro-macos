// SPDX-License-Identifier: BSD-2-Clause-Patent
// Kernel glue for the native Infra driver-available handshake (--sta-driver-available).
// Included once into the NativeInfraProtocol translation unit, after NativeScan.inc.
//
// Zero static __DATA/__bss footprint: all per-interface state lives inside ErhaiAppleInfraInterface::driverAvail_
// (heap-allocated with the leaf object and kept alive across thread_call callbacks by infra->retain()/release()).
//
// Locking invariant (verified against 26C5035r IO80211Glue::sendIOUCToWcl +0x148..0x18c, +0x370):
//   IO80211InfraInterface::postMessage(49) invokes IO80211InfraInterface::resetInterface -> loadHwChannels /
//   loadChannelInfo / sendDrbgEntropy -> routeIoctlToWcl -> IO80211Glue::sendIOUCToWcl, which panics
//   ("trying to send on thread panic") unless workQueue->inGate() == true && workQueue->onThread() == false.
//   Running postMessage inside controller->getWorkLoop()->runAction(...) from a thread_call thread
//   satisfies both predicates: IO80211Controller::getWorkLoop() delegates to getWorkQueue() (the IO80211WorkQueue
//   checked by IO80211Glue::sendIOUCToWcl), so the thread_call acquires its gate (inGate=true) while executing
//   off the workQueue thread (onThread=false), allowing IO80211Glue::runActionBlockOnSerial::commandSleep to
//   safely release and re-acquire the gate without deadlock or panic.
//
// Counters are serialized on demand in ErhaiAppleInfraInterface::serializeProperties() as PianoAppleWifiDriverAvail
// (numbers only; never setProperty inside WCL callbacks, and never a MAC address, SSID, or BSSID).
#pragma once

#include <kern/clock.h>
#include <kern/thread_call.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include "StaDriverAvailable.h"

extern "C" int piano_wifi_regulatory_country_snapshot(char *country, uint32_t *validPhyMask);

namespace erhai_sta_driver_available {

constexpr uint32_t kBootDelayMs = 50;
constexpr uint32_t kEnumDelayMs = 50;
constexpr bool kToWcl = true;

struct State {
  uint32_t hwOk, hwErr;
  uint32_t chOk, chErr, chCc;
  uint32_t bootSched, availPosted, fwPosted, enumRepost, gateErr;
  uint32_t bootOnce, enumOnce;
  thread_call_t bootCall, enumCall;
  IOWorkLoop *workLoop;
#if defined(ERHAI_STA_WCL_JOIN)
  uint32_t powerPosted;
  EnumRepostGate enumGate;
  thread_call_t powerCall;
#endif
};

inline void bump(uint32_t &c) { __atomic_fetch_add(&c, 1u, __ATOMIC_RELAXED); }

inline void formatStatus(const State &s, char *text, size_t size)
{
  snprintf(text, size,
#if defined(ERHAI_STA_WCL_JOIN)
           "hw_ok=%u hw_err=%u ch_ok=%u ch_err=%u ch_cc=%u boot_sched=%u avail_post=%u fw_post=%u enum_repost=%u pwr_post=%u gate_err=%u",
#else
           "hw_ok=%u hw_err=%u ch_ok=%u ch_err=%u ch_cc=%u boot_sched=%u avail_post=%u fw_post=%u enum_repost=%u gate_err=%u",
#endif
           __atomic_load_n(&s.hwOk, __ATOMIC_RELAXED),
           __atomic_load_n(&s.hwErr, __ATOMIC_RELAXED),
           __atomic_load_n(&s.chOk, __ATOMIC_RELAXED),
           __atomic_load_n(&s.chErr, __ATOMIC_RELAXED),
           __atomic_load_n(&s.chCc, __ATOMIC_RELAXED),
           __atomic_load_n(&s.bootSched, __ATOMIC_RELAXED),
           __atomic_load_n(&s.availPosted, __ATOMIC_RELAXED),
           __atomic_load_n(&s.fwPosted, __ATOMIC_RELAXED),
           __atomic_load_n(&s.enumRepost, __ATOMIC_RELAXED),
#if defined(ERHAI_STA_WCL_JOIN)
           __atomic_load_n(&s.powerPosted, __ATOMIC_RELAXED),
#endif
           __atomic_load_n(&s.gateErr, __ATOMIC_RELAXED));
}

inline IOReturn answerHwAddr(State &s, void *reply, const uint8_t *mac)
{
  const IOReturn r = hwMacAddress(reply, mac);
  bump(r == kIOReturnSuccess ? s.hwOk : s.hwErr);
  return r;
}

inline IOReturn answerWclChannelsInfo(State &s, void *reply)
{
  bool ccFilled = false;
  const IOReturn r = wclChannelsInfo(reply, piano_wifi_regulatory_country_snapshot, &ccFilled);
  bump(r == kIOReturnSuccess ? s.chOk : s.chErr);
  if (ccFilled) bump(s.chCc);
  return r;
}

inline IOReturn gatedBootReady(OSObject *, void *arg0, void *arg1, void *, void *)
{
  auto *infra = static_cast<IO80211SkywalkInterface *>(arg0);
  auto *s = static_cast<State *>(arg1);
  if (!infra || infra->isInactive()) return kIOReturnAborted;
  DriverAvailableData avail;
  fillDriverAvailable(avail);
  infra->postMessage(kEventDriverAvailable, &avail, sizeof avail, kToWcl);
  bump(s->availPosted);
  uint32_t fwLoaded = kFwLoadedValue;
  infra->postMessage(kEventResetInterface, &fwLoaded, sizeof fwLoaded, kToWcl);
  bump(s->fwPosted);
#if defined(ERHAI_STA_WCL_JOIN)
  infra->postMessage(kEventPowerChanged, nullptr, 0, kToWcl);
  bump(s->powerPosted);
#endif
  return kIOReturnSuccess;
}

inline IOReturn gatedEnumRepost(OSObject *, void *arg0, void *arg1, void *, void *)
{
  auto *infra = static_cast<IO80211SkywalkInterface *>(arg0);
  auto *s = static_cast<State *>(arg1);
  if (!infra || infra->isInactive()) return kIOReturnAborted;
  DriverAvailableData avail;
  fillDriverAvailable(avail);
  infra->postMessage(kEventDriverAvailable, &avail, sizeof avail, kToWcl);
  bump(s->availPosted);
  bump(s->enumRepost);
#if defined(ERHAI_STA_WCL_JOIN)
  infra->postMessage(kEventPowerChanged, nullptr, 0, kToWcl);
  bump(s->powerPosted);
#endif
  return kIOReturnSuccess;
}

#if defined(ERHAI_STA_WCL_JOIN)
inline IOReturn gatedPowerChanged(OSObject *, void *arg0, void *arg1, void *, void *)
{
  auto *infra = static_cast<IO80211SkywalkInterface *>(arg0);
  auto *s = static_cast<State *>(arg1);
  if (!infra || infra->isInactive()) return kIOReturnAborted;
  infra->postMessage(kEventPowerChanged, nullptr, 0, kToWcl);
  bump(s->powerPosted);
  return kIOReturnSuccess;
}

inline void powerChangedPass(thread_call_param_t p0, thread_call_param_t p1)
{
  auto *s = static_cast<State *>(p0);
  auto *infra = static_cast<IO80211SkywalkInterface *>(p1);
  IOWorkLoop *loop = __atomic_load_n(&s->workLoop, __ATOMIC_ACQUIRE);
  const IOReturn rc = loop ? loop->runAction(gatedPowerChanged, infra, infra, s) : kIOReturnNotReady;
  if (rc != kIOReturnSuccess && rc != kIOReturnAborted) bump(s->gateErr);
  infra->release();
}
#endif

inline void bootReadyPass(thread_call_param_t p0, thread_call_param_t p1)
{
  auto *s = static_cast<State *>(p0);
  auto *infra = static_cast<IO80211SkywalkInterface *>(p1);
  IOWorkLoop *loop = __atomic_load_n(&s->workLoop, __ATOMIC_ACQUIRE);
  const IOReturn rc = loop ? loop->runAction(gatedBootReady, infra, infra, s) : kIOReturnNotReady;
  if (rc != kIOReturnSuccess && rc != kIOReturnAborted) bump(s->gateErr);
  infra->release();
}

inline void enumRepostPass(thread_call_param_t p0, thread_call_param_t p1)
{
  auto *s = static_cast<State *>(p0);
  auto *infra = static_cast<IO80211SkywalkInterface *>(p1);
  IOWorkLoop *loop = __atomic_load_n(&s->workLoop, __ATOMIC_ACQUIRE);
  const IOReturn rc = loop ? loop->runAction(gatedEnumRepost, infra, infra, s) : kIOReturnNotReady;
  if (rc != kIOReturnSuccess && rc != kIOReturnAborted) bump(s->gateErr);
  infra->release();
}

inline thread_call_t callFor(thread_call_t &slot, thread_call_func_t func, State &s)
{
  thread_call_t call = __atomic_load_n(&slot, __ATOMIC_ACQUIRE);
  if (call) return call;
  thread_call_t fresh = thread_call_allocate(func, &s);
  if (!fresh) return nullptr;
  thread_call_t expected = nullptr;
  if (!__atomic_compare_exchange_n(&slot, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    thread_call_free(fresh);
  return __atomic_load_n(&slot, __ATOMIC_ACQUIRE);
}

inline void scheduleDelayed(thread_call_t &slot, thread_call_func_t func, IO80211SkywalkInterface *infra, State &s, uint32_t delayMs)
{
  thread_call_t call = callFor(slot, func, s);
  if (!call || !infra) return;
  uint64_t deadline = 0;
  clock_interval_to_deadline(delayMs, kMillisecondScale, &deadline);
  infra->retain();
  if (thread_call_enter1_delayed(call, infra, deadline)) infra->release();
}

inline void scheduleBootReady(IO80211SkywalkInterface *infra, IOWorkLoop *loop, State &s)
{
  if (!infra || !loop || infra->isInactive()) return;
  __atomic_store_n(&s.workLoop, loop, __ATOMIC_RELEASE);
  if (__atomic_exchange_n(&s.bootOnce, 1u, __ATOMIC_ACQ_REL) != 0) return;
  bump(s.bootSched);
  scheduleDelayed(s.bootCall, bootReadyPass, infra, s, kBootDelayMs);
}

// If airportd attaches and sends 512 before observeBsdAttachment runs, kick off the single bootReadyPass (55+49)
// directly so it does not race a second pass later. If bootReadyPass already ran earlier, schedule one idempotent
// event 55 repost so airportd still receives DRIVER_AVAILABLE on its live event socket.
inline void onInfraEnumerated(IO80211SkywalkInterface *infra, IOWorkLoop *loop, State &s)
{
  if (!infra || !loop || infra->isInactive()) return;
  __atomic_store_n(&s.workLoop, loop, __ATOMIC_RELEASE);
  if (__atomic_exchange_n(&s.bootOnce, 1u, __ATOMIC_ACQ_REL) == 0) {
    bump(s.bootSched);
    scheduleDelayed(s.bootCall, bootReadyPass, infra, s, kBootDelayMs);
    return;
  }
#if defined(ERHAI_STA_WCL_JOIN)
  uint64_t nowNs = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &nowNs);
  if (!s.enumGate.tryAcquire(nowNs)) return;
#else
  if (__atomic_exchange_n(&s.enumOnce, 1u, __ATOMIC_ACQ_REL) != 0) return;
#endif
  scheduleDelayed(s.enumCall, enumRepostPass, infra, s, kEnumDelayMs);
}

#if defined(ERHAI_STA_WCL_JOIN)
inline void schedulePowerChanged(IO80211SkywalkInterface *infra, IOWorkLoop *loop, State &s)
{
  if (!infra || !loop || infra->isInactive()) return;
  __atomic_store_n(&s.workLoop, loop, __ATOMIC_RELEASE);
  scheduleDelayed(s.powerCall, powerChangedPass, infra, s, 1u);
}
#endif

}  // namespace erhai_sta_driver_available
