// SPDX-License-Identifier: BSD-2-Clause-Patent
// WCL scan glue for the native Infra (--sta-scan). Included once into the NativeInfraProtocol translation unit, after the
// Apple headers. setWCL_SCAN_REQ (441) schedules one pass on a thread call; the pass reads PianoWifi's published scan list
// (piano-wifi-scan: the last real scan, the list the compat front end answers SCAN_REQ from), posts one
// APPLE80211_M_WCL_SCAN_RESULT (201) per network and then APPLE80211_M_WCL_SCAN_DONE (237, status 0). The request's own
// channel and SSID selection is not applied: WCL filters what it asked for. Counters go to PianoAppleWifiScan (numbers only,
// no network names or addresses).
//
// Stock 26C5035r (offline, 2026-12-03, after answers6):
//   IO80211SkywalkInterface::postMessageInternal hands an event to IO80211Glue::routeEventToWcl only when the last
//   argument is true; with false it goes to postMessageSync (user space) alone. answers6 posted with false, so WCL never saw
//   201 or 237: WCLScanManager's in-progress queue kept the request and every later SCAN_REQ returned 16 (handleScanRequest
//   0x2b0). The scan timer then ran handleTimeout: ABORT_REQ (435, WCLScanManager::abortScan) and TRIGGER_CC (439).
//   WCLScanManager's FSM (IDLE, IN_PROGRESS, HALTED, ABORTED) takes SCAN_COMPLETE in every state; from ABORTED it returns
//   to IDLE, so an aborted scan only needs the done event.
//   The glue copies the event (IO80211Glue::addEventToPendingQueue), so the record buffer is ours again on return.
//   The pass runs kPassDelayMs after the request: WCLScanManager::handleScanRequest sends 441 before it queues the request
//   as in progress, so the done event must not overtake that.
#pragma once

#include <kern/clock.h>
#include <kern/thread_call.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include "StaScan.h"

namespace erhai_sta_scan {

constexpr uint32_t kPassDelayMs = 20;
constexpr bool kToWcl = true;  // postMessageInternal: true routes through IO80211Glue to WCL (and on to user space)

struct Counters {
  uint32_t requests, passes, listed, posted, skipped, noList, aborts, abortDone;
};
inline Counters gCounters;
inline thread_call_t gCall, gAbortCall;

inline void bump(uint32_t &c, uint32_t by = 1) { __atomic_fetch_add(&c, by, __ATOMIC_RELAXED); }

// The compat front end's reading of one list entry (PianoWifi80211::refreshScanLocked).
inline bool readEntry(OSDictionary *d, pw::Bss &b)
{
  b = {};
  OSString *bssid = OSDynamicCast(OSString, d->getObject("bssid"));
  if (!bssid || !pw::parseBssid(bssid->getCStringNoCopy(), b.bssid)) return false;
  if (OSData *raw = OSDynamicCast(OSData, d->getObject("ssid-raw"))) {
    b.ssidLength = uint8_t(raw->getLength() <= pianowifi::kSsidMax ? raw->getLength() : pianowifi::kSsidMax);
    memcpy(b.ssid, raw->getBytesNoCopy(), b.ssidLength);
  } else if (OSString *ssid = OSDynamicCast(OSString, d->getObject("ssid"))) {
    b.ssidLength = uint8_t(ssid->getLength() <= pianowifi::kSsidMax ? ssid->getLength() : pianowifi::kSsidMax);
    memcpy(b.ssid, ssid->getCStringNoCopy(), b.ssidLength);
  }
  auto number = [d](const char *key) -> uint32_t {
    OSNumber *n = OSDynamicCast(OSNumber, d->getObject(key));
    return n ? n->unsigned32BitValue() : 0;
  };
  b.channel = uint16_t(number("channel"));
  b.freq = number("freq");
  b.rssi = int32_t(number("rssi"));
  b.capability = uint16_t(number("capability"));
  b.beaconInterval = uint16_t(number("beacon-interval"));
  if (OSData *rates = OSDynamicCast(OSData, d->getObject("rates"))) {
    b.rateCount = uint8_t(rates->getLength() <= sizeof b.rates ? rates->getLength() : sizeof b.rates);
    memcpy(b.rates, rates->getBytesNoCopy(), b.rateCount);
  }
  if (OSData *rsn = OSDynamicCast(OSData, d->getObject("rsn"))) {
    b.rsnLength = uint8_t(rsn->getLength() <= sizeof b.rsn ? rsn->getLength() : 0);
    memcpy(b.rsn, rsn->getBytesNoCopy(), b.rsnLength);
  }
  b.hidden = d->getObject("hidden") == kOSBooleanTrue;
  return true;
}

inline void publish(IO80211SkywalkInterface *infra)
{
  char text[128];
  snprintf(text, sizeof text, "requests=%u passes=%u listed=%u posted=%u skipped=%u no_list=%u aborts=%u abort_done=%u",
           __atomic_load_n(&gCounters.requests, __ATOMIC_RELAXED), __atomic_load_n(&gCounters.passes, __ATOMIC_RELAXED),
           __atomic_load_n(&gCounters.listed, __ATOMIC_RELAXED), __atomic_load_n(&gCounters.posted, __ATOMIC_RELAXED),
           __atomic_load_n(&gCounters.skipped, __ATOMIC_RELAXED), __atomic_load_n(&gCounters.noList, __ATOMIC_RELAXED),
           __atomic_load_n(&gCounters.aborts, __ATOMIC_RELAXED), __atomic_load_n(&gCounters.abortDone, __ATOMIC_RELAXED));
  infra->setProperty("PianoAppleWifiScan", text);
}

inline void pass(thread_call_param_t, thread_call_param_t param)
{
  auto *infra = static_cast<IO80211SkywalkInterface *>(param);
  bump(gCounters.passes);
  uint8_t *record = static_cast<uint8_t *>(IOMallocZeroData(kRecordMax));
  IOService *wifi = IOService::copyMatchingService(IOService::serviceMatching("PianoWifi"));
  OSObject *property = wifi ? wifi->copyProperty("piano-wifi-scan") : nullptr;
  OSArray *list = OSDynamicCast(OSArray, property);
  if (!list) bump(gCounters.noList);
  for (unsigned i = 0; record && list && i < list->getCount() && i < pianowifi::kScanEntriesMax; ++i) {
    OSDictionary *d = OSDynamicCast(OSDictionary, list->getObject(i));
    pw::Bss b;
    if (!d || !readEntry(d, b)) { bump(gCounters.skipped); continue; }
    bump(gCounters.listed);
    const uint32_t n = buildRecord(b, record);
    if (!n) { bump(gCounters.skipped); continue; }
    infra->postMessage(kEventScanResult, record, n, kToWcl);
    bump(gCounters.posted);
  }
  OSSafeReleaseNULL(property);
  OSSafeReleaseNULL(wifi);
  if (record) IOFreeData(record, kRecordMax);
  uint32_t status = 0;
  infra->postMessage(kEventScanDone, &status, sizeof status, kToWcl);
  publish(infra);
  infra->release();
}

// WCL_SCAN_ABORT (435): nothing is in flight beyond a pending pass, so the answer is the done event WCL waits for in
// ABORTED (status 0; WCLScanManager::handleScanComplete treats it as a finished scan).
inline void abortDone(thread_call_param_t, thread_call_param_t param)
{
  auto *infra = static_cast<IO80211SkywalkInterface *>(param);
  bump(gCounters.abortDone);
  uint32_t status = 0;
  infra->postMessage(kEventScanDone, &status, sizeof status, kToWcl);
  publish(infra);
  infra->release();
}

inline thread_call_t callFor(thread_call_t &slot, thread_call_func_t func)
{
  thread_call_t call = __atomic_load_n(&slot, __ATOMIC_ACQUIRE);
  if (call) return call;
  thread_call_t fresh = thread_call_allocate(func, nullptr);
  if (!fresh) return nullptr;
  thread_call_t expected = nullptr;
  if (!__atomic_compare_exchange_n(&slot, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    thread_call_free(fresh);
  return __atomic_load_n(&slot, __ATOMIC_ACQUIRE);
}

inline IOReturn enter(thread_call_t call, IO80211SkywalkInterface *infra)
{
  if (!call) return kIOReturnNoMemory;
  uint64_t deadline = 0;
  clock_interval_to_deadline(kPassDelayMs, kMillisecondScale, &deadline);
  infra->retain();
  if (thread_call_enter1_delayed(call, infra, deadline)) infra->release();  // already pending: it holds its own reference
  return kIOReturnSuccess;
}

// One pass per request; a request while a pass is pending is folded into it.
inline IOReturn schedule(IO80211SkywalkInterface *infra)
{
  bump(gCounters.requests);
  return enter(callFor(gCall, pass), infra);
}

// An abort cancels a pending pass (its reference is dropped here) and answers with the done event alone.
inline IOReturn abort(IO80211SkywalkInterface *infra)
{
  bump(gCounters.aborts);
  if (thread_call_t call = __atomic_load_n(&gCall, __ATOMIC_ACQUIRE); call && thread_call_cancel(call)) infra->release();
  return enter(callFor(gAbortCall, abortDone), infra);
}

}  // namespace erhai_sta_scan
