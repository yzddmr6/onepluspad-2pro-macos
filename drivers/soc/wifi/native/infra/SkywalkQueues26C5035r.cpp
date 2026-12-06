// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "SkywalkQueues26C5035r.h"
#include <IOKit/IOEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>

class IOSkywalkRxCompletionQueue;
class IOSkywalkTxCompletionQueue;

namespace {
struct PoolOptions {
  uint32_t packets, buffers, capacity, buffersPerPacket, segmentSize, flags;
  uint64_t reserved;
};
static_assert(sizeof(PoolOptions) == 32);
using SubmitAction = uint32_t (*)(OSObject *, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *, uint32_t, void *);
using SupplyAction = uint32_t (*)(OSObject *, IOSkywalkRxSubmissionQueue *, IOSkywalkPacket *const *, uint32_t, void *);
using TxCompletionAction = uint32_t (*)(OSObject *, IOSkywalkTxCompletionQueue *, IOSkywalkPacket **, uint32_t, void *);
using RxCompletionAction = uint32_t (*)(OSObject *, IOSkywalkRxCompletionQueue *, IOSkywalkPacket **, uint32_t, void *);

extern "C" IOSkywalkPacketBufferPool *makePool(const char *, OSObject *, uint32_t, const PoolOptions *)
  __asm__("__ZN25IOSkywalkPacketBufferPool8withNameEPKcP8OSObjectjPKNS_11PoolOptionsE");
extern "C" IOEventSource *makeTxSubmit(IOSkywalkPacketBufferPool *, uint32_t, uint32_t, OSObject *, SubmitAction,
                                       void *, uint32_t)
  __asm__("__ZN26IOSkywalkTxSubmissionQueue8withPoolEP25IOSkywalkPacketBufferPooljjP8OSObjectPFjS3_PS_PKP15IOSkywalkPacketjPvES9_j");
extern "C" IOEventSource *makeTxComplete(IOSkywalkPacketBufferPool *, uint32_t, uint32_t, OSObject *, TxCompletionAction,
                                         void *, uint32_t)
  __asm__("__ZN26IOSkywalkTxCompletionQueue8withPoolEP25IOSkywalkPacketBufferPooljjP8OSObjectPFjS3_PS_PP15IOSkywalkPacketjPvES8_j");
extern "C" IOEventSource *makeRxSubmit(IOSkywalkPacketBufferPool *, uint32_t, uint32_t, uint32_t, OSObject *, SupplyAction,
                                       void *, uint32_t)
  __asm__("__ZN26IOSkywalkRxSubmissionQueue8withPoolEP25IOSkywalkPacketBufferPooljjjP8OSObjectPFjS3_PS_PKP15IOSkywalkPacketjPvES9_j");
extern "C" IOEventSource *makeRxComplete(IOSkywalkPacketBufferPool *, uint32_t, uint32_t, OSObject *, RxCompletionAction,
                                         void *, uint32_t)
  __asm__("__ZN26IOSkywalkRxCompletionQueue8withPoolEP25IOSkywalkPacketBufferPooljjP8OSObjectPFjS3_PS_PP15IOSkywalkPacketjPvES8_j");
extern "C" IOReturn allocatePacket(IOSkywalkPacketBufferPool *, uint32_t, IOSkywalkPacket **, uint32_t)
  __asm__("__ZN25IOSkywalkPacketBufferPool14allocatePacketEjPP15IOSkywalkPacketj");
extern "C" void deallocatePacket(IOSkywalkPacketBufferPool *, IOSkywalkPacket *)
  __asm__("__ZN25IOSkywalkPacketBufferPool16deallocatePacketEP15IOSkywalkPacket");
extern "C" IOReturn preparePacket(IOSkywalkPacket *, IOEventSource *, uint32_t, uint32_t)
  __asm__("__ZN15IOSkywalkPacket16prepareWithQueueEP20IOSkywalkPacketQueuejj");
extern "C" IOReturn completePacket(IOSkywalkPacket *, IOEventSource *, uint32_t, uint32_t)
  __asm__("__ZN15IOSkywalkPacket17completeWithQueueEP20IOSkywalkPacketQueuejj");
extern "C" IOReturn setPacketLength(IOSkywalkPacket *, uint32_t)
  __asm__("__ZN15IOSkywalkPacket13setDataLengthEj");
extern "C" IOReturn setPacketOffsetAndLength(IOSkywalkPacket *, uint16_t, uint32_t)
  __asm__("__ZN15IOSkywalkPacket22setDataOffsetAndLengthEtj");
extern "C" IOReturn setPacketHeadroom(IOSkywalkPacket *, uint8_t)
  __asm__("__ZN22IOSkywalkNetworkPacket11setHeadroomEh");
extern "C" IOReturn setPacketEthernetHeader(IOSkywalkPacket *, uint8_t)
  __asm__("__ZN22IOSkywalkNetworkPacket19setLinkHeaderLengthEh");
extern "C" uint32_t packetBuffers(const IOSkywalkPacket *)
  __asm__("__ZNK15IOSkywalkPacket20getPacketBufferCountEv");
extern "C" uint32_t packetLength(const IOSkywalkPacket *)
  __asm__("__ZNK15IOSkywalkPacket13getDataLengthEv");
extern "C" uint16_t packetOffset(const IOSkywalkPacket *)
  __asm__("__ZNK15IOSkywalkPacket13getDataOffsetEv");
extern "C" uint64_t packetAddress(const IOSkywalkPacket *)
  __asm__("__ZNK15IOSkywalkPacket21getDataVirtualAddressEv");
extern "C" IOReturn enqueueTx(IOEventSource *, IOSkywalkPacket *const *, uint32_t, uint32_t)
  __asm__("__ZN26IOSkywalkTxCompletionQueue14enqueuePacketsEPKP15IOSkywalkPacketjj");
extern "C" IOReturn enqueueRx(IOEventSource *, IOSkywalkPacket *const *, uint32_t, uint32_t)
  __asm__("__ZN26IOSkywalkRxCompletionQueue14enqueuePacketsEPKP15IOSkywalkPacketjj");

constexpr uint32_t kTxSubmit = 0, kTxComplete = 1, kRxSubmit = 2, kRxComplete = 3;
}

class ErhaiSkywalkEvents : public IOEventSource {
  OSDeclareDefaultStructors(ErhaiSkywalkEvents)
  ErhaiSkywalkQueues *port_ = nullptr;
public:
  bool init(IOService *owner, ErhaiSkywalkQueues *port)
  {
    if (!IOEventSource::init(owner)) return false;
    port_ = port;
    return true;
  }
  bool checkForWork() override { return port_->drain(); }
  void wake() { signalWorkAvailable(); }
  IOReturn retire()
  {
    port_->queues_[kTxSubmit]->disable();
    return port_->flushTransmit() ? kIOReturnSuccess : kIOReturnBusy;
  }
};
OSDefineMetaClassAndStructors(ErhaiSkywalkEvents, IOEventSource)

IOReturn ErhaiSkywalkQueues::open(IOService *owner, IOWorkLoop *loop, Send send, void *context)
#if defined(ERHAI_NATIVE_STA)
{
  return open(owner, loop, send, context, nullptr);
}

IOReturn ErhaiSkywalkQueues::open(IOService *owner, IOWorkLoop *loop, Send send, void *context, Link link)
#endif
{
  if (!owner || !loop || !send) return kIOReturnBadArgument;
  if (loop_) return kIOReturnBusy;
  loop_ = loop;
  loop_->retain();
  send_ = send;
#if defined(ERHAI_NATIVE_STA)
  link_ = link;
#endif
  context_ = context;
  rxLock_ = IOLockAlloc();
  rx_ = static_cast<Frame *>(IOMallocZeroData(sizeof(Frame) * kRxDepth));
  events_ = new ErhaiSkywalkEvents;
  const PoolOptions txOptions{1024, 1024, kCapacity, 1, 4096, 0, 0};
  const PoolOptions rxOptions{256, 256, kCapacity, 1, 4096, 0, 0};
  txPool_ = makePool("erhai-wlan-tx", owner, 1, &txOptions);
  rxPool_ = makePool("erhai-wlan-rx", owner, 1, &rxOptions);
  if (!rxLock_ || !rx_ || !events_ || !events_->init(owner, this) || !txPool_ || !rxPool_) {
    releaseResources();
    return kIOReturnNoMemory;
  }
  queues_[kTxSubmit] = makeTxSubmit(txPool_, kDepth, 0, owner, submit, this, 0);
  queues_[kTxComplete] = makeTxComplete(txPool_, kDepth, 0, owner, nullptr, nullptr, 0);
  queues_[kRxSubmit] = makeRxSubmit(rxPool_, kDepth, 1, 0, owner, receiveBuffers, this, 0);
  queues_[kRxComplete] = makeRxComplete(rxPool_, kDepth, 0, owner, nullptr, nullptr, 0);
  for (auto *queue : queues_) {
    const IOReturn result = queue ? loop_->addEventSource(queue) : kIOReturnNoMemory;
    if (result != kIOReturnSuccess) {
      releaseResources();
      return result;
    }
    ++added_;
  }
  const IOReturn result = loop_->addEventSource(events_);
  if (result != kIOReturnSuccess) {
    releaseResources();
    return result;
  }
  eventsAttached_ = true;
  __atomic_store_n(&open_, true, __ATOMIC_RELEASE);
  return kIOReturnSuccess;
}

IOReturn ErhaiSkywalkQueues::quiesce()
{
  if (!loop_) return kIOReturnSuccess;
  __atomic_store_n(&open_, false, __ATOMIC_RELEASE);
  return loop_->runAction([](OSObject *event, void *, void *, void *, void *) -> IOReturn {
    return static_cast<ErhaiSkywalkEvents *>(event)->retire();
  }, events_);
}

IOReturn ErhaiSkywalkQueues::close()
{
  const IOReturn result = quiesce();
  if (loop_ && result == kIOReturnSuccess) releaseResources();
  return result;
}

void ErhaiSkywalkQueues::releaseResources()
{
  if (eventsAttached_) loop_->removeEventSource(events_);
  eventsAttached_ = false;
  while (added_) loop_->removeEventSource(queues_[--added_]);
  for (auto &queue : queues_) {
    if (queue) queue->release();
    queue = nullptr;
  }
  if (events_) events_->release();
  events_ = nullptr;
  if (txPool_) reinterpret_cast<OSObject *>(txPool_)->release();
  txPool_ = nullptr;
  if (rxPool_) reinterpret_cast<OSObject *>(rxPool_)->release();
  rxPool_ = nullptr;
  if (rx_) IOFreeData(rx_, sizeof(Frame) * kRxDepth);
  rx_ = nullptr;
  if (rxLock_) IOLockFree(rxLock_);
  rxLock_ = nullptr;
  rxCount_ = rxHead_ = 0;
#if defined(ERHAI_NATIVE_STA)
  pendingLink_ = 0;
#endif
  loop_->release();
  loop_ = nullptr;
}

void ErhaiSkywalkQueues::registrationQueues(IOSkywalkPacketQueue *(&result)[kQueues]) const
{
  for (uint32_t i = 0; i < kQueues; ++i) result[i] = reinterpret_cast<IOSkywalkPacketQueue *>(queues_[i]);
}

uint32_t ErhaiSkywalkQueues::submit(OSObject *, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *packets,
                                   uint32_t count, void *context)
{
  auto &port = *static_cast<ErhaiSkywalkQueues *>(context);
  if (!__atomic_load_n(&port.open_, __ATOMIC_ACQUIRE)) return 0;
  // Reclaim previously-accepted TX completions before filling txDone_ so a burst never hits kDepth.
  if (port.txDoneCount_ >= kDepth || port.txDoneCount_ + count > kDepth) {
    port.flushTransmit();
  }
  uint32_t accepted = 0;
  uint32_t sentOk = 0;
  uint32_t dropped = 0;
  while (accepted < count && port.txDoneCount_ < kDepth) {
    auto *packet = packets[accepted];
    const uint32_t length = packetLength(packet);
    const uint32_t offset = packetOffset(packet);
    const auto *base = reinterpret_cast<const uint8_t *>(packetAddress(packet));
    const bool valid = base && packetBuffers(packet) == 1 && length >= 14 && length <= kFrameMax &&
                       offset <= kCapacity - length;
    // Never return 0 / break on invalid packets or lower-layer backpressure (ENOBUFS/ENETDOWN):
    // IOSkywalkTxSubmissionQueue would wedge permanently with no re-signal path. Tail-drop and
    // complete the packet cleanly instead.
    if (!valid || port.send_(port.context_, base + offset, length) != 0) {
      ++dropped;
    } else {
      ++sentOk;
    }
    port.txDone_[port.txDoneCount_++] = packet;
    ++accepted;
  }
  if (sentOk) __atomic_add_fetch(&port.txAccepted_, sentOk, __ATOMIC_RELAXED);
  if (dropped) __atomic_add_fetch(&port.txDropped_, dropped, __ATOMIC_RELAXED);
  if (accepted || port.txDoneCount_) {
    // The original queue relinquishes its accepted prefix only after return.
    port.events_->wake();
  }
  return accepted;
}

uint32_t ErhaiSkywalkQueues::receiveBuffers(OSObject *, IOSkywalkRxSubmissionQueue *, IOSkywalkPacket *const *,
                                           uint32_t, void *)
{
  // This driver allocates the packet from the RX pool on actual frame arrival.
  // Unused RX supply stays owned by the original queue.
  return 0;
}

bool ErhaiSkywalkQueues::flushTransmit()
{
  while (txDoneCount_) {
    const uint32_t batch = txDoneCount_ > kDepth / 2 ? kDepth / 2 : txDoneCount_;
    if (enqueueTx(queues_[kTxComplete], txDone_, batch, 0) != kIOReturnSuccess) return false;
    txDoneCount_ -= batch;
    memmove(txDone_, txDone_ + batch, txDoneCount_ * sizeof(txDone_[0]));
    __atomic_add_fetch(&txCompleted_, batch, __ATOMIC_RELAXED);
  }
  return true;
}

bool ErhaiSkywalkQueues::receive(const uint8_t *frame, uint32_t length)
{
  if (!frame || length < 14 || length > kFrameMax || !__atomic_load_n(&open_, __ATOMIC_ACQUIRE)) return false;
  IOLockLock(rxLock_);
  const bool room = rxCount_ != kRxDepth;
  if (room) {
    Frame &next = rx_[(rxHead_ + rxCount_) % kRxDepth];
    next.length = uint16_t(length);
    memcpy(next.bytes, frame, length);
    ++rxCount_;
  }
  IOLockUnlock(rxLock_);
  if (room) events_->wake();
  else __atomic_add_fetch(&rxDropped_, 1u, __ATOMIC_RELAXED);
  return room;
}

#if defined(ERHAI_NATIVE_STA)
void ErhaiSkywalkQueues::linkChanged(bool up)
{
  if (!__atomic_load_n(&open_, __ATOMIC_ACQUIRE)) return;
  __atomic_store_n(&pendingLink_, up ? 2u : 1u, __ATOMIC_RELEASE);
  events_->wake();
}
#endif

bool ErhaiSkywalkQueues::completeReceive(const Frame &frame)
{
  IOSkywalkPacket *packet = nullptr;
  if (allocatePacket(rxPool_, 1, &packet, 1) != kIOReturnSuccess || !packet) return false;
  const bool prepared = preparePacket(packet, queues_[kRxSubmit], 0, 0) == kIOReturnSuccess;
  if (prepared && packetBuffers(packet) == 1 && setPacketOffsetAndLength(packet, 0, frame.length) == kIOReturnSuccess) {
    auto *destination = reinterpret_cast<uint8_t *>(packetAddress(packet));
    if (destination && reinterpret_cast<OSObject *>(packet)->metaCast("IOSkywalkNetworkPacket") &&
        setPacketHeadroom(packet, 0) == kIOReturnSuccess && setPacketEthernetHeader(packet, 14) == kIOReturnSuccess) {
      memcpy(destination, frame.bytes, frame.length);
      if (enqueueRx(queues_[kRxComplete], &packet, 1, 0) == kIOReturnSuccess) return true;
      bzero(destination, frame.length);
    }
  }
  if (prepared) {
    setPacketLength(packet, 0);
    completePacket(packet, queues_[kRxSubmit], 0, 0);
  }
  deallocatePacket(rxPool_, packet);
  return false;
}

bool ErhaiSkywalkQueues::drain()
{
  if (!__atomic_load_n(&open_, __ATOMIC_ACQUIRE)) return false;
#if defined(ERHAI_NATIVE_STA)
  const uint32_t link = __atomic_exchange_n(&pendingLink_, 0u, __ATOMIC_ACQ_REL);
  if (link && link_) link_(context_, link == 2);
#endif
  flushTransmit();
  bool more = false;
  for (uint32_t i = 0; i < 64; ++i) {
    Frame current;
    IOLockLock(rxLock_);
    if (!rxCount_) {
      IOLockUnlock(rxLock_);
      return false;
    }
    current = rx_[rxHead_];
    rxHead_ = (rxHead_ + 1) % kRxDepth;
    more = --rxCount_ != 0;
    IOLockUnlock(rxLock_);
    if (completeReceive(current)) __atomic_add_fetch(&rxDelivered_, 1u, __ATOMIC_RELAXED);
    else __atomic_add_fetch(&rxDropped_, 1u, __ATOMIC_RELAXED);
  }
  return more;
}

ErhaiSkywalkQueues::Statistics ErhaiSkywalkQueues::statistics() const
{
  return {__atomic_load_n(&rxDelivered_, __ATOMIC_RELAXED), __atomic_load_n(&rxDropped_, __ATOMIC_RELAXED),
          __atomic_load_n(&txAccepted_, __ATOMIC_RELAXED), __atomic_load_n(&txCompleted_, __ATOMIC_RELAXED),
          __atomic_load_n(&txDropped_, __ATOMIC_RELAXED)};
}
