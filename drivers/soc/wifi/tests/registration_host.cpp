// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "WifiLink.h"
#include "WifiNet.h"
#include "WifiProfile.h"
#include "WifiUserControl.h"
#include "PianoWifiNet.h"

#include <array>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <future>
#include <mutex>
#include <set>
#include <string>

using namespace pianowifi;
using IOLock = std::mutex;
static std::array<IOLock, 12> locks;
static unsigned allocations;
static bool failPortLock;
IOLock *IOLockAlloc()
{
  // Fail the last module lock once, after the network OIDs are visible.
  ++allocations;
  return failPortLock && allocations == 6 ? nullptr : &locks.at(allocations - 1);
}
struct IOService {
  std::recursive_mutex arbitration;
  bool lockForArbitration() { arbitration.lock(); return true; }
  void unlockForArbitration() { arbitration.unlock(); }
  bool start(IOService *) { return true; }
  void setProperty(const char *, unsigned, unsigned) {}
  void registerService() {}
};
struct PianoWifi : IOService {
  IOLock *firmwareLock{};
  bool start(IOService *provider);
};
using IOReturn = int;
constexpr int kIOReturnSuccess = 0;
namespace pianopower { int join(IOService *) { return 0; } }
template<class... T> void note(const char *, T...) {}

#include "start-args.inc"
IOLock *gNetLock, *gNetCallLock, *gTxLock, *gProfileLock, *gPortLock;
WifiJoinRequest gJoinRequest;
WifiBootPower gBootPower;
uint32_t gPhyWanted, gRxbaWanted, gPsWanted;
void IOLockLock(IOLock *lock) { lock->lock(); }
void IOLockUnlock(IOLock *lock) { lock->unlock(); }
Link gLink;
ScanEntry *gScanEntries;
uint32_t gScanCapacity;
NetQueue gTxQueue;
unsigned tableAttempts;
unsigned scanLimit, txLimit;
struct AllocationGate {
  bool pause = false;
  std::promise<void> entered, resume;
  void beforePublish() {
    if (!pause) return;
    pause = false;
    entered.set_value();
    assert(resume.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready);
  }
};
AllocationGate scanGate, txGate;
void *IOMallocZeroData(size_t bytes)
{
  ++tableAttempts;
  for (unsigned n = kScanEntriesMax; n; n /= 2) {
    if (bytes == n * sizeof(ScanEntry)) {
      if (n > scanLimit) return nullptr;
      scanGate.beforePublish();
      return std::calloc(1, bytes);
    }
  }
  if (bytes > txLimit * sizeof(NetFrame)) return nullptr;
  txGate.beforePublish();
  return std::calloc(1, bytes);
}

struct Oid {
  int *oid_parent, oid_number, oid_kind, oid_version, oid_refcnt, oid_arg2;
  const char *oid_name, *oid_fmt, *oid_descr;
  void *oid_arg1;
  int oid_handler;
};
enum { OID_AUTO, CTLTYPE_INT, CTLTYPE_QUAD, CTLTYPE_STRING, CTLFLAG_RW, CTLFLAG_LOCKED, CTLFLAG_OID2, CTLFLAG_RD,
       SYSCTL_OID_VERSION, sysctlPhy, sysctlRxba, sysctlApple80211, sysctlNativeBoot, sysctlPowerExplicit,
       sysctlLinkDrop, sysctlDatapath, sysctlPs, sysctlJoin, sysctlCurrentJoin };
int sysctl__machdep_children;
Oid gOidPhy, gOidRxba, gOidApple80211, gOidNativeBoot, gOidPowerExplicit, gOidLinkDrop, gOidDatapath,
    gOidPs, gOidJoin, gOidCurrentJoin;
std::set<std::string> oids;
void sysctl_register_oid(Oid *oid) { assert(oids.insert(oid->oid_name).second); }

enum { CTL_FLAG_PRIVILEGED, portConnect, portDisconnect, portSend };
struct kern_ctl_reg {
  char ctl_name[96];
  int ctl_flags, ctl_recvsize, ctl_sendsize, ctl_connect, ctl_disconnect, ctl_send;
};
using errno_t = int;
bool gCtlRegistered;
int gCtlRef, attempts;
IOService platform;
PianoWifi driver;
int ctl_register(kern_ctl_reg *ctl, int *ref)
{
  assert(std::string(ctl->ctl_name) == PIANO_WIFI_8021X_CONTROL && gPortLock);
  // Synchronous reentry must neither hang nor expose partial registration.
  assert(!driver.start(&platform));
  if (++attempts == 1) return ENOMEM;
  *ref = 17;
  return 0;
}

#include "start-functions.inc"

int main(int argc, char **argv)
{
  gArgs.level = 8;
  gArgs.currentJoinReceipt = true;
  const std::string scenario = argc > 1 ? argv[1] : "no-tables";
  failPortLock = scenario == "lock-failure";
  if (scenario == "scan-only") scanLimit = kScanEntriesMax;
  if (scenario == "one-scan-entry") scanLimit = 1;
  if (scenario == "tx-only") txLimit = kNetQueueSlots;
  if (scenario == "one-tx-slot") txLimit = 1;
  if (scenario == "two-tx-slots") txLimit = 2;
  const auto firstTxSlots = txLimit >= 2 ? txLimit : 0;
  const auto recoveredTxSlots = firstTxSlots ? firstTxSlots : kNetQueueSlots;
  const auto recoveredScanEntries = scanLimit ? scanLimit : kScanEntriesMax;
  if (failPortLock)
    assert(!driver.start(&platform) && !gPortLock && oids.size() == 6 && !attempts);
  assert(driver.start(&platform) && !gCtlRegistered && attempts == 1 && oids.size() == 10);
  runLink(0);
  auto *oldScan = gLink.scan.entries;
  auto *oldTx = gTxQueue.slot;
  assert((oldScan != nullptr) == (scanLimit != 0) && (oldTx != nullptr) == (firstTxSlots != 0));
  assert(gLink.scan.capacity == scanLimit && gTxQueue.slots == firstTxSlots);
  uint8_t data[64]{};
  if (oldScan) oldScan[0].channel = 11;
  if (oldTx) {
    data[0] = 42;
    assert(netQueuePut(gTxQueue, data, sizeof data, false));
  }
  const auto port = gPortLock;
  const auto allocated = allocations;
  const auto attemptsBeforeRecovery = tableAttempts;
  const unsigned missing = unsigned(!oldScan) + unsigned(!oldTx);
  scanLimit = kScanEntriesMax;
  txLimit = kNetQueueSlots;
  scanGate.pause = !oldScan;
  txGate.pause = !oldTx;
  std::promise<void> go;
  auto start = [gate = go.get_future().share()] { gate.wait(); return driver.start(&platform); };
  auto first = std::async(std::launch::async, start);
  auto second = std::async(std::launch::async, start);
  go.set_value();
  if (!oldScan) {
    assert(scanGate.entered.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    linkReset(gLink);
    runLink(0);
    assert(!gLink.scan.entries && !gLink.scan.capacity);
    scanGate.resume.set_value();
  }
  if (!oldTx) {
    assert(txGate.entered.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    // The radio can reset its Link and adopt the scan table while the TX allocation is in flight.
    linkReset(gLink);
    runLink(0);
    assert(gLink.scan.entries && gLink.scan.capacity == recoveredScanEntries);
    {
      std::lock_guard guard(*gTxLock);
      assert(!gTxQueue.slot && !gTxQueue.slots && !netQueuePut(gTxQueue, data, sizeof data, false));
    }
    txGate.resume.set_value();
  }
  assert(first.get() && second.get() && driver.start(&platform));
  runLink(0);
  assert(gCtlRegistered && gCtlRef == 17 && attempts == 2 && gPortLock == port);
  assert(allocations == allocated && tableAttempts == attemptsBeforeRecovery + missing && oids.size() == 10);
  assert(gLink.scan.entries && gLink.scan.capacity == recoveredScanEntries && (!oldScan || oldScan == gLink.scan.entries));
  assert(gTxQueue.slot && gTxQueue.slots == recoveredTxSlots && (!oldTx || oldTx == gTxQueue.slot));
  if (oldScan) assert(gLink.scan.entries[0].channel == 11);
  if (oldTx) {
    assert(netQueuePeek(gTxQueue)->bytes[0] == 42);
    netQueuePop(gTxQueue, true);
  }
  assert(netQueuePut(gTxQueue, data, sizeof data, false));
  // The minimum ring can hold one frame at a time. Check the full ring's FIFO as well.
  if (recoveredTxSlots > 2) assert(netQueuePut(gTxQueue, data, sizeof data, true));
  assert(!netQueuePeek(gTxQueue)->eapol);
  netQueuePop(gTxQueue, true);
  if (recoveredTxSlots == 2) assert(netQueuePut(gTxQueue, data, sizeof data, true));
  assert(netQueuePeek(gTxQueue)->eapol);
  std::free(gScanEntries);
  std::free(gTxQueue.slot);
}
