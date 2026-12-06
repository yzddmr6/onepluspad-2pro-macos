// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "WifiNet.h"
#include "WifiDp.h"
#include "WifiSta.h"
#include "WifiAssocSnapshot.h"
#include "WifiApple80211.h"
#include "WifiUserControl.h"

#include <cassert>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <future>
#include <latch>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace pianowifi;
using namespace std::chrono_literals;
using UInt32 = uint32_t;
using UInt64 = uint64_t;
using IOReturn = int;
using IOLock = std::mutex;
thread_local IOLock *watchLock;
thread_local std::promise<void> *lockAttempt;
void IOLockLock(IOLock *l) {
  if (l == watchLock) {
    watchLock = nullptr;
    lockAttempt->set_value();
  }
  l->lock();
}
void IOLockUnlock(IOLock *l) { l->unlock(); }
void IOLockWakeup(IOLock *, void *, bool) {}
template<class... T> void note(const char *, T...) {}

struct __mbuf {
  uint8_t bytes[PIANO_WIFI_NET_FRAME_MAX]{};
  size_t length;
  bool copyError = false;
};
using mbuf_t = __mbuf *;
int objects, released;
mbuf_t allocate(size_t n) { ++objects; auto *m = new __mbuf{}; m->length = n; return m; }
void release(mbuf_t m) { ++released; delete m; }
int mbuf_copydata(mbuf_t m, size_t offset, size_t n, void *dest)
{
  if (m->copyError || n > m->length - offset) return EINVAL;
  std::memcpy(dest, m->bytes + offset, n);
  return 0;
}
int mbuf_copyback(mbuf_t m, size_t, size_t n, const void *src, int)
{
  if (m->copyError) return EINVAL;
  std::memcpy(m->bytes, src, n);
  return 0;
}
size_t mbuf_pkthdr_len(mbuf_t m) { return m->length; }
constexpr int MBUF_DONTWAIT = 0, kIOReturnSuccess = 0, kIOReturnOutputSuccess = 0,
              kIOReturnOutputDropped = 1, kIOReturnOutputStall = 2;
constexpr int kIONetworkLinkValid = 1, kIONetworkLinkActive = 2, kLinkSpeed = 1;
struct IONetworkMedium {};
constexpr uint32_t IFF_RUNNING = 0x40;
using ifnet_t = uint32_t *;
uint32_t ifnet_flags(ifnet_t ifp) { return *ifp; }
void ifnet_set_flags(ifnet_t ifp, uint32_t flags, uint32_t mask) { *ifp = (*ifp & ~mask) | flags; }
struct IONetworkInterface {
  uint32_t flags = 0;
  ifnet_t getIfnet() { return &flags; }
  enum { kInputOptionQueuePacket = 1 };
  std::vector<mbuf_t> pending;
  unsigned delivered = 0, flushes = 0;
  std::promise<void> *inputStarted = nullptr;
  std::future<void> inputRelease;
  void inputPacket(mbuf_t m, unsigned, int option) {
    assert(option == kInputOptionQueuePacket);
    if (inputStarted) {
      inputStarted->set_value();
      assert(inputRelease.wait_for(2s) == std::future_status::ready);
    }
    pending.push_back(m);
  }
  unsigned clearInputQueue() {
    const unsigned n = pending.size();
    for (auto *m : pending) release(m);
    pending.clear();
    return n;
  }
  unsigned flushInputQueue() { ++flushes; auto n = clearInputQueue(); delivered += n; return n; }
};
struct IOBasicOutputQueue {
  enum { kServiceAsync };
  unsigned capacity = 0, services = 0;
  void setCapacity(unsigned n) { capacity = n; }
  void start() {}
  void stop() {}
  void flush() {}
  unsigned service(int) { return ++services; }
  unsigned getDropCount() { return 0; }
};
struct PianoWifiEthernet {
  IONetworkInterface iface, *fInterface = &iface;
  IOBasicOutputQueue output;
  IOLock queueLock;
  bool fLinkUp = false, fTxErrno = true, fMedium11On = false;
  IONetworkMedium *fMedium = nullptr, *fMedium11 = nullptr;
  struct { uint8_t bytes[6]{}; } fAddress;
  bool allocFail = false, copyFail = false;
  mbuf_t allocatePacket(unsigned length) {
    if (allocFail) return nullptr;
    auto *m = allocate(length);
    m->copyError = copyFail;
    return m;
  }
  void freePacket(mbuf_t m) { release(m); }
  void counters(const char *) {}
  void syncRunning(bool, bool = false);
  virtual void linkChanged(bool) {}
  void setLinkStatus(int, IONetworkMedium *, int) {}
  static void netInput(void *, const uint8_t *, uint32_t);
  static void netLink(void *, int, const uint8_t *);
#include "ethernet-members.inc"
  PianoWifiEthernet() { fQueue = &output; fQueueLock = &queueLock; }
};

IOLock netLock, txLock, portLock, callLock;
IOLock *gNetLock = &netLock, *gTxLock = &txLock, *gPortLock = &portLock, *gNetCallLock = &callLock;
NetQueue gTxQueue;
NetFrame slots[8];
piano_wifi_net_client gNetClient{};
piano_wifi_queue_handler gQueueHandler;
bool gNetAttached, gNetToldUp, gDataEnabled, gTxWaiting;
uint32_t gNetSendSize, gNetSendDown, gNetSendFull, gNetSendOk, gTxStalls, gTxBudget, gTxResumes, gRingFull, gNoBuffer;
WifiUserControl gUserControl;
WifiJoinRequest gJoinRequest;
auto joinRequest() { return gJoinRequest; }
IOLock profileLock, *gProfileLock = &profileLock;
uint64_t nowMs() { return 1000; }
uint32_t gStaProfileGeneration = 1, gAssociation = 1;
Sta gSta;
struct { struct { int vdevId = 0; } options; uint8_t vdevMac[6]{}; } gLink;
Dp gDp;
struct { unsigned l8 = kL8Tx, bgScanS = 120, level = 8; } gArgs;
enum { kBgScanNone = 0, kBgScanArmed = 1 };
struct { bool fast = false; } gPass;
int gChipIo, gBgScan;
HttRx gHtt;
uint32_t gScanDeferrals;
struct sysctl_oid {};
struct sysctl_req { std::string value; };
int SYSCTL_OUT(sysctl_req *req, const char *line, size_t n)
{
  req->value.assign(line, n);
  return 0;
}
template<class D> void dpTxStop(D &dp) { dp.txReady = false; }
template<class D, class P> void dpTxSetupPeer(D &dp, int, int, int, const P *) { dp.txReady = true; }
std::vector<uint8_t> sent;
// The modeled chip consumes the published TCL slot and writes a real WBM
// descriptor. Only the radio thread touches DMA, as in the production driver.
void completeTcl(void *, uint32_t reg, uint32_t value)
{
  if (reg != gDp.tcl.r2) return;
  auto &ring = gDp.tcl;
  auto &wbm = gDp.txComp;
  const auto *entry = ring.va + *ring.theirs * 4;
  auto head = dpdetail::slotOf(wbm, *wbm.theirs);
  auto next = (head + 1) % wbm.entries;
  assert(next != wbm.ours);
  auto *completion = wbm.va + head * wbm.words * 4;
  std::memcpy(completion, entry, 8);
  dpdetail::put32(completion + 8, kDpRelSrcTqm);
  *wbm.theirs = next * wbm.words;
  *ring.theirs = value;
}
ChipIo hw{nullptr, nullptr, completeTcl};
bool dpSend(Dp &dp, int, const uint8_t *data, unsigned length)
{
  if (dp.programmed) return pianowifi::dpSend(dp, hw, data, length);
  sent.push_back(data[0]);
  return true;
}
void deferPhase() {}
void level8Pointers(uint64_t, const char *) {}
std::vector<uint32_t> portEvents;
void portSendLink(uint32_t state) { portEvents.push_back(state); }
NetKeys gKeys;
bool gPortAuthorizeWanted, gPortLeaveWanted;
#include "driver-state.inc"
#include "driver-functions.inc"

using pianowifi::a80211::LinkEvent;
template<class... T> void note80211(const char *, T...) {}
struct PianoWifi80211 : PianoWifiEthernet {
  pianowifi::a80211::State state{}, *fState = &state;
  IOLock syncLock, stateLock, *fSyncLock = &syncLock, *fLock = &stateLock;
  const char *fIfName = "en0";
  std::vector<unsigned> linkEvents;
  bool fDownReported = false;
  void syncAssociation(bool emit = true, bool powerSetAccepted = false, bool initial = false);
  void linkChanged(bool up) override;
  void syncDriverAvailable(bool, const char *) {}
  void postEvent(uint32_t code, const LinkEvent &link = {}) {
    if (code == pianowifi::a80211::kEvLinkChanged) linkEvents.push_back(link.down);
  }
};
#include "apple-functions.inc"

static void attach(PianoWifiEthernet &eth)
{
  piano_wifi_net_client c{PIANO_WIFI_NET_VERSION, &eth, eth.netInput, eth.netLink};
  assert(piano_wifi_net_attach_queue(&c, eth.queueAction) == 0);
}

static void lifecycle(PianoWifiEthernet &eth)
{
  uint8_t frame[64]{};
  attach(eth);
  eth.enable(nullptr);
  level8Follow(1000);
  assert(eth.fLinkUp && eth.output.capacity && gNetLink.txData);
  eth.netInput(&eth, frame, sizeof frame);
  assert(eth.iface.pending.size() == 1);
  for (unsigned i = 0; i < 6; ++i)
    assert(eth.queuedOutput(allocate(64), nullptr) == kIOReturnOutputSuccess);
  auto *head = allocate(64);
  auto count = released;
  assert(eth.queuedOutput(head, nullptr) == kIOReturnOutputStall && count == released);
  assert(eth.outputPacket(allocate(64), nullptr) == ENOBUFS);
  frame[12] = 0x88; frame[13] = 0x8e;  // even EtherType 802.1X on the Ethernet API uses data quota
  assert(piano_wifi_net_send(frame, sizeof frame) == ENOBUFS);
  frame[0] = 42;
  assert(netQueuePut(gTxQueue, frame, sizeof frame, true));

  // The asynchronous service lets the family retry the original mbuf.
  level8Transmit();
  assert(eth.output.services == 1 && eth.queuedOutput(head, nullptr) == kIOReturnOutputSuccess);
  level8Transmit();
  sent.clear();
  frame[0] = 7;
  assert(piano_wifi_net_send(frame, 64) == 0);
  frame[0] = 42;
  assert(netQueuePut(gTxQueue, frame, sizeof frame, true));
  assert(eth.queuedOutput(allocate(64), nullptr) == kIOReturnOutputSuccess);

  // The worker owns the detach barrier between the first RX and the matching flush.
  // An administrative stop running under the workloop gate must still complete.
  std::unique_lock batch(callLock);
  auto disable = std::async(std::launch::async, [&] { return eth.disable(nullptr); });
  assert(disable.wait_for(2s) == std::future_status::ready && disable.get() == kIOReturnSuccess);
  assert(eth.iface.pending.empty() && eth.iface.delivered == 0 && eth.output.capacity == 0);
  assert(netQueueCount(gTxQueue) == 1 && netQueuePeek(gTxQueue)->eapol);
  assert(eth.outputPacket(allocate(64), nullptr) == ENETDOWN && piano_wifi_net_send(frame, 64) == ENETDOWN);
  assert(gNetLink.txEapol && netQueuePut(gTxQueue, frame, sizeof frame, true));
  eth.netInput(&eth, frame, sizeof frame);
  assert(eth.iface.pending.empty());
  eth.enable(nullptr);
  eth.netInput(&eth, frame, sizeof frame);  // trailing packet in the interrupted batch
  eth.queueAction(&eth, PIANO_WIFI_RX_FLUSH);
  assert(eth.iface.delivered == 0 && eth.iface.flushes == 0);
  batch.unlock();
  level8Transmit();
  assert((sent == std::vector<uint8_t>{42,42}));
  assert(eth.queuedOutput(allocate(64), nullptr) == kIOReturnOutputSuccess);
  level8Transmit();
  assert(sent.size() == 3 && sent.back() == 0);

  eth.netInput(&eth, frame, sizeof frame);
  eth.netInput(&eth, frame, sizeof frame);
  eth.queueAction(&eth, PIANO_WIFI_RX_FLUSH);
  assert(eth.iface.flushes == 1 && eth.iface.delivered == 2);
  // Interleave disable with an inputPacket already executing inside the family.
  std::promise<void> entered, proceed, attempted;
  eth.iface.inputStarted = &entered;
  eth.iface.inputRelease = proceed.get_future();
  auto input = std::async(std::launch::async, [&] { eth.netInput(&eth, frame, sizeof frame); });
  assert(entered.get_future().wait_for(2s) == std::future_status::ready);
  auto stopping = std::async(std::launch::async, [&] {
    watchLock = &eth.queueLock;
    lockAttempt = &attempted;
    eth.disable(nullptr);
  });
  assert(attempted.get_future().wait_for(2s) == std::future_status::ready);
  assert(stopping.wait_for(0s) != std::future_status::ready);
  proceed.set_value();
  input.get();
  stopping.get();
  eth.iface.inputStarted = nullptr;
  eth.netInput(&eth, frame, sizeof frame);
  eth.queueAction(&eth, PIANO_WIFI_RX_FLUSH);
  assert(eth.iface.pending.empty() && eth.iface.delivered == 2 && eth.iface.flushes == 1);
  eth.enable(nullptr);
  eth.allocFail = true;
  eth.netInput(&eth, frame, sizeof frame);
  eth.allocFail = false;
  eth.copyFail = true;
  eth.netInput(&eth, frame, sizeof frame);
  eth.queueAction(&eth, PIANO_WIFI_RX_FLUSH);
  assert(eth.iface.delivered == 2);
  gDp.st.rings.reoPeak = 513;
  gDp.st.rings.refillLow = 3582;
  gHtt.errorsSeen = 9;
  level8Transmit();
  sysctl_req req;
  assert(sysctlDatapath(nullptr, nullptr, 0, &req) == 0);
  assert(req.value.find("rx_reo_peak=513 rx_reo_full=0 rx_refill_low=3582") != std::string::npos);
  assert(req.value.find("rx_dma_err=9 ") != std::string::npos);
  assert(req.value.ends_with(std::string("rx_front_drops=4") + '\0'));
  auto *bad = allocate(64);
  bad->copyError = true;
  assert(eth.outputPacket(bad, nullptr) == EMSGSIZE);
  assert(eth.outputPacket(allocate(1601), nullptr) == EMSGSIZE);
  assert(objects == released);
}

static void concurrentTx(PianoWifiEthernet &eth)
{
  std::vector<uint64_t> memory((4u << 20) / sizeof(uint64_t));
  Arena arena;
  arenaInit(arena, reinterpret_cast<uint8_t *>(memory.data()), 0x20000000, uint32_t(memory.size() * sizeof(uint64_t)));
  assert(dpPlan(gDp, arena, nullptr));
  gDp.programmed = gDp.txReady = true;
  const unsigned before = gTxQueue.dropped;
  constexpr unsigned producers = 4, perProducer = 2048;
  std::latch start(producers + 2);
  std::atomic<unsigned> active{producers};
  std::vector<std::thread> threads;
  for (unsigned p = 0; p < producers; ++p) {
    threads.emplace_back([&, p] {
      uint8_t frame[64] = {uint8_t(p)};
      start.arrive_and_wait();
      for (unsigned n = 0; n < perProducer;) {
        const int rc = piano_wifi_net_send(frame, sizeof frame);
        if (!rc) ++n;
        else {
          assert(rc == ENETDOWN || rc == ENOBUFS);
          std::this_thread::yield();
        }
      }
      --active;
    });
  }
  std::thread radio([&] {
    start.arrive_and_wait();
    do {
      level8Transmit();
      dpReapTx(gDp, hw);
    } while (active.load());
    level8Transmit(); // the test's eight-slot host queue fits in one slice
    dpReapTx(gDp, hw);
  });
  start.arrive_and_wait();
  for (unsigned i = 0; i < 64; ++i) {
    eth.disable(nullptr);
    uint8_t frame[64]{};
    assert(piano_wifi_net_send(frame, sizeof frame) == ENETDOWN);
    {
      std::lock_guard guard(txLock);
      assert(!netQueueCount(gTxQueue));
    }
    eth.enable(nullptr);
  }
  for (auto &t : threads) t.join();
  radio.join();
  assert(gDp.st.txFrames && gDp.st.txCompletions == gDp.st.txFrames && !gDp.st.txBadCookie);
  assert(gDp.st.txFrames + gTxQueue.dropped - before == producers * perProducer);
  for (const auto &b : gDp.tx) assert(!b.busy);
  renew(gDp);
  gDp.txReady = true;
}

static void association(PianoWifiEthernet &eth)
{
  gSta.disconnect = kStaDiscBeaconMiss;
  level8Follow(1050);
  assert(gNetToldUp && !gNetLink.txData && !gNetLink.txEapol);
  assert(portEvents.back() == PIANO_WIFI_8021X_STATE_AUTHORIZED); // same-session PTK survives the grace
  auto generation = gNetLink.generation;
  piano_wifi_net_detach(&eth);
  PianoWifiEthernet replacement;
  replacement.enable(nullptr);  // BSD may enable before backend attach
  attach(replacement);
  assert(replacement.fLinkUp && replacement.output.capacity);
  gSta.disconnect = kStaDiscNone;
  gSta.vdevUp = gSta.authorized = false;
  level8Follow(1060);
  assert(gNetLink.generation == generation && gNetLink.txEapol && !gNetLink.txData);
  gSta.vdevUp = true;
  level8Follow(1070);
  assert(gNetLink.txEapol && !gNetLink.txData);
  gSta.authorized = true;
  level8Follow(1080);
  assert(gNetLink.txData && gNetLink.txEapol && replacement.fLinkUp && !gL8.disconnectGraceUntil);
  assert(replacement.outputPacket(allocate(64), nullptr) == 0);
  gSta.disconnect = kStaDiscBeaconMiss;
  level8Follow(1120);
  assert(!netQueueCount(gTxQueue));
  gKeys.pairwiseWaiting = gPortAuthorizeWanted = gL8.keyAnswered = true;
  ++gAssociation;
  gSta.disconnect = kStaDiscNone;
  gSta.bssid[0] = 9;
  gLink.vdevMac[0] = 8;
  gSta.authorized = false;
  level8Follow(1130);
  assert(gNetLink.generation == generation + 1 && gNetLink.bssid[0] == 9 && gNetLink.own[0] == 8);
  assert(!gKeys.pairwiseWaiting && !gPortAuthorizeWanted && !gL8.keyAnswered && gNetLink.txEapol);
  level8Follow(1619);
  assert(replacement.fLinkUp && !gNetLink.txData);
  level8Follow(1620); // grace expires even though the new vdev is already up
  assert(!replacement.fLinkUp && gNetLink.txEapol && !gNetLink.txData);
  gSta.authorized = true;
  level8Follow(1700);
  assert(replacement.fLinkUp && gNetLink.txData);
  gSta.disconnect = kStaDiscBeaconMiss;
  level8Follow(1750);
  level8Follow(2249);
  assert(replacement.fLinkUp);
  level8Follow(2250);
  assert(!replacement.fLinkUp && !gNetLink.txData && !gNetLink.txEapol);
  assert(portEvents.back() == PIANO_WIFI_8021X_STATE_IDLE);
  piano_wifi_net_detach(&replacement);
  assert(objects == released);
}

static void checkGets(PianoWifi80211 &wifi, int state, int result, bool down)
{
  using namespace pianowifi::a80211;
  alignas(uint32_t) uint8_t scratch[kScratchBytes]{};
  LinkEvent data{};
  const UserIo io{&data, nullptr, [](void *ctx, const void *src, uint64_t, uint32_t n) {
    assert(n == sizeof(LinkEvent));
    std::memcpy(ctx, src, n);
    return 0;
  }};
  wifi.syncAssociation(false);
  Req rq{};
  rq.type = kState;
  assert(!handle(wifi.state, {}, false, rq, io, scratch).error && rq.value == state);
  rq.type = kAssociateResult;
  assert(!handle(wifi.state, {}, false, rq, io, scratch).error && rq.value == result);
  rq.type = kLinkChangedEventData;
  rq.data = 1;
  rq.length = sizeof data;
  assert(handle(wifi.state, {}, false, rq, io, scratch).wrote == sizeof data && data.down == down);
}

static void appleGrace()
{
  using namespace pianowifi::a80211;
  PianoWifi80211 wifi;
  gSta.disconnect = kStaDiscNone;
  level8Follow(3000);
  attach(wifi);
  assert(wifi.fLinkUp && (wifi.iface.flags & IFF_RUNNING));
  assert(wifi.state.association.publishedLink && wifi.state.association.authorized);
  wifi.linkEvents.clear();
  gSta.disconnect = kStaDiscBeaconMiss;
  level8Follow(3050);
  assert(gL8.disconnectGraceUntil == 3550 && !gNetLink.txData && !gNetLink.txEapol);
  checkGets(wifi, kStateInit, 2, false);
  assert(!wifi.state.association.authorized && wifi.state.association.state == kStateInit);
  assert(wifi.state.association.result == 2 && !wifi.state.linkEvent.down);
  wifi.syncAssociation(true);
  assert(wifi.fLinkUp && (wifi.iface.flags & IFF_RUNNING) && wifi.linkEvents.empty());
  wifi.syncAssociation(true, false, true); // late BSD filter attach during grace
  assert((wifi.linkEvents == std::vector<unsigned>{0}));
  wifi.linkEvents.clear();
  gSta.disconnect = kStaDiscNone;
  level8Follow(3300);
  wifi.syncAssociation(true);
  assert(gNetLink.txData && wifi.state.association.authorized && wifi.linkEvents.empty());

  gSta.disconnect = kStaDiscBeaconMiss;
  level8Follow(3350);
  level8Follow(3849);
  wifi.syncAssociation(true);
  assert(wifi.linkEvents.empty() && (wifi.iface.flags & IFF_RUNNING));
  level8Follow(3850); // real Ethernet callback -> Apple sync; the snapshot must already be down
  assert(!wifi.fLinkUp && !(wifi.iface.flags & IFF_RUNNING));
  assert((wifi.linkEvents == std::vector<unsigned>{1}) && wifi.state.linkEvent.down);
  checkGets(wifi, kStateInit, 2, true);
  wifi.syncAssociation(true);
  assert(wifi.linkEvents.size() == 1);
  // A replacement SET20 can still be pending when grace expires. Its later
  // failure is association progress; BSD already received the link-down edge.
  gSta.disconnect = kStaDiscNone;
  level8Follow(4000);
  gSta.disconnect = kStaDiscBeaconMiss;
  level8Follow(4050);
  ++gAssociation;
  ++gStaProfileGeneration;
  gJoinRequest.accept(gStaProfileGeneration, 4060, 0);
  gJoinRequest.consume(4060);
  gSta.disconnect = kStaDiscNone;
  gSta.authorized = false;
  level8Follow(4070);
  piano_wifi_net_detach(&wifi);
  struct Binding : PianoWifi80211 {
    std::promise<void> downPublished, continueCallback;
    static void link(void *ctx, int up, const uint8_t *mac) {
      auto &self = *static_cast<Binding *>(ctx);
      if (!up) {
        self.downPublished.set_value();
        assert(self.continueCallback.get_future().wait_for(2s) == std::future_status::ready);
      }
      self.netLink(ctx, up, mac);
    }
  } late;
  piano_wifi_net_client client{PIANO_WIFI_NET_VERSION, &late, late.netInput, Binding::link};
  assert(piano_wifi_net_attach_queue(&client, late.queueAction) == 0);
  assert(late.state.association.publishedLink && !late.state.association.authorized);
  late.linkEvents.clear();

  auto expiry = std::async(std::launch::async, [] { level8Follow(4550); });
  assert(late.downPublished.get_future().wait_for(2s) == std::future_status::ready);
  // The worker stored down and holds the callback barrier. Initial BSD sync wins the edge.
  late.syncAssociation(true, false, true);
  assert((late.linkEvents == std::vector<unsigned>{1}));
  late.continueCallback.set_value();
  expiry.get();
  gSta.disconnect = kStaDiscBeaconMiss;
  assert(gJoinRequest.finish(gStaProfileGeneration, 2, 4600, 0));
  level8Follow(4600);
  late.syncAssociation(true);
  assert(late.linkEvents.size() == 1 && late.state.association.result == 2);

  // Replaying an already-down carrier for a new pending join does not consume its failure.
  gJoinRequest.accept(++gStaProfileGeneration, 5000, 0);
  gJoinRequest.consume(5000);
  late.syncAssociation(true, false, true);
  assert(late.linkEvents.size() == 2 && !late.fDownReported);
  assert(gJoinRequest.finish(gStaProfileGeneration, 2, 5100, 0));
  late.syncAssociation(true, false, true);
  assert(late.fDownReported);
  late.syncAssociation(true);
  assert((late.linkEvents == std::vector<unsigned>{1, 1, 1}));
  piano_wifi_net_detach(&late);
}

int main()
{
  gSta.vdevUp = gSta.authorized = gSta.assocAnswered = true;
  gSta.step = kStaAssociated;
  gSta.assocStatus = kDot11StatusSuccess;
  gJoinRequest.accept(gStaProfileGeneration, 0, 0);
  gJoinRequest.consume(0);
  assert(gJoinRequest.finish(gStaProfileGeneration, 1, 500, 0));
  gTxQueue.slot = slots; gTxQueue.slots = 8;
  PianoWifiEthernet eth;
  lifecycle(eth);
  concurrentTx(eth);
  association(eth);
  appleGrace();
}
