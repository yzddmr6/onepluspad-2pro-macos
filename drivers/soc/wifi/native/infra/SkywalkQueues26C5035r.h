// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>

class ErhaiSkywalkEvents;
class IOEventSource;
class IOWorkLoop;
class IOSkywalkPacket;
class IOSkywalkPacketBufferPool;
class IOSkywalkPacketQueue;
class IOSkywalkTxSubmissionQueue;
class IOSkywalkRxSubmissionQueue;

// Driver-facing Ethernet II transport. The lower sender copies the offered
// frame synchronously and returns zero only when it has accepted ownership
// of those bytes. Stop the lower RX callback before closing the queues.
class ErhaiSkywalkQueues {
public:
  using Send = int (*)(void *context, const uint8_t *frame, uint32_t length);
  static constexpr uint32_t kQueues = 4;
  static constexpr uint32_t kFrameMax = 1600;
  struct Statistics { uint32_t rxDelivered, rxDropped, txAccepted, txCompleted, txDropped; };

  IOReturn open(IOService *owner, IOWorkLoop *loop, Send send, void *context);
#if defined(ERHAI_NATIVE_STA)
  using Link = void (*)(void *context, bool up);
  IOReturn open(IOService *owner, IOWorkLoop *loop, Send send, void *context, Link link);
#endif
  IOReturn quiesce();
  IOReturn close();  // Call after disabling producers, before destroying the owner.
  bool receive(const uint8_t *frame, uint32_t length);
#if defined(ERHAI_NATIVE_STA)
  void linkChanged(bool up);
#endif
  void registrationQueues(IOSkywalkPacketQueue *(&result)[kQueues]) const;
  IOSkywalkPacketBufferPool *txPool() const { return txPool_; }
  IOSkywalkPacketBufferPool *rxPool() const { return rxPool_; }
  Statistics statistics() const;

private:
  friend class ErhaiSkywalkEvents;
  static constexpr uint32_t kDepth = 128;
  static constexpr uint32_t kRxDepth = 256;
  static constexpr uint32_t kCapacity = 2048;
  struct Frame { uint16_t length; uint8_t bytes[kFrameMax]; };

  static uint32_t submit(OSObject *, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *,
                         uint32_t, void *context);
  static uint32_t receiveBuffers(OSObject *, IOSkywalkRxSubmissionQueue *, IOSkywalkPacket *const *,
                                 uint32_t, void *context);
  bool flushTransmit();
  bool drain();
  bool completeReceive(const Frame &);
  void releaseResources();

  IOWorkLoop *loop_ = nullptr;
  IOEventSource *queues_[kQueues]{};
  uint32_t added_ = 0;
  IOSkywalkPacketBufferPool *txPool_ = nullptr, *rxPool_ = nullptr;
  ErhaiSkywalkEvents *events_ = nullptr;
  bool eventsAttached_ = false;
  bool open_ = false;
  Send send_ = nullptr;
#if defined(ERHAI_NATIVE_STA)
  Link link_ = nullptr;
  uint32_t pendingLink_ = 0;
#endif
  void *context_ = nullptr;
  IOLock *rxLock_ = nullptr;
  Frame *rx_ = nullptr;
  uint32_t rxHead_ = 0, rxCount_ = 0;
  IOSkywalkPacket *txDone_[kDepth]{};
  uint32_t txDoneCount_ = 0;
  uint32_t rxDelivered_ = 0, rxDropped_ = 0, txAccepted_ = 0, txCompleted_ = 0, txDropped_ = 0;
};
