// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Gunyah hypervisor and resource manager (RM) interface, as linux-sm8750 e870203 uses it:
// arch/arm64/gunyah/gunyah_hypercall.c, include/linux/gunyah.h, drivers/virt/gunyah/{rsc_mgr,rsc_mgr_rpc}.c and rsc_mgr.h.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace gunyah {

// SMCCC fast 64-bit calls of the vendor hypervisor service.
enum Call : uint64_t {
  kHypIdentify = 0xc6008000,
  kBellSend = 0xc6008012,
  kMsgqSend = 0xc600801b,
  kMsgqRecv = 0xc600801c,
  kVcpuRun = 0xc6008065,
};
constexpr uint64_t kOk = 0, kRetry = ~1ull, kMsgqEmpty = 60;
constexpr uint64_t kMsgqPush = 1;
constexpr uint64_t kApiVersionMask = 0x3fff, kApiVersion = 1;

// What VCPU_RUN returns: linux-sm8750 include/linux/gunyah.h enum gunyah_vcpu_state.
enum VcpuState : uint64_t {
  kReady = 0,
  kExpectsWakeup = 1,
  kPoweredOff = 2,
  kBlocked = 3,
  kMmioRead = 4,
  kMmioWrite = 5,
  kExpectsWakeupOrTimeout = 8,
  kSystemOff = 0x100,
};

enum Message : uint32_t {
  kMemLend = 0x51000012,
  kMemShare = 0x51000013,
  kMemReclaim = 0x51000015,
  kMemAppend = 0x51000018,
  kVmAllocVmid = 0x56000001,
  kVmDeallocVmid = 0x56000002,
  kVmStart = 0x56000004,
  kVmStop = 0x56000005,
  kVmReset = 0x56000006,
  kVmConfigImage = 0x56000009,
  kVmInit = 0x5600000b,
  kVmGetHypResources = 0x56000020,
  kVmGetVmid = 0x56000024,
  kNotifyVmExited = 0x56100001,
  kNotifyVmStatus = 0x56100008,
};

enum VmStatus : uint8_t {
  kNoState = 0,
  kVmReady = 2,
  kRunning = 3,
  kLoad = 5,
  kInitFailed = 8,
  kExited = 9,
  kReset = 11,
  kResetFailed = 12,
};

enum ResourceType : uint8_t { kBellTx = 0, kVcpu = 4 };
constexpr uint32_t kAclX = 1, kAclW = 2, kAclR = 4;
constexpr uint32_t kMaxMemEntries = 512;

struct __attribute__((packed)) RpcHeader {
  uint8_t api, type;
  uint16_t seq;
  uint32_t message;
};
constexpr uint8_t kRpcApi = 0x21;   // version 1, two header words
constexpr uint8_t kTypeContinuation = 0, kTypeRequest = 1, kTypeReply = 2, kTypeNotification = 3;
constexpr size_t kMessageBytes = 240, kPayloadBytes = kMessageBytes - sizeof(RpcHeader);
constexpr unsigned kMaxFragments = 62;
constexpr size_t kMaxRequest = kMaxFragments * kPayloadBytes;
constexpr size_t kMaxReceived = 64 * kPayloadBytes;   // the count of further fragments has 6 bits

struct __attribute__((packed)) MemEntry {
  uint64_t base, bytes;
};
struct __attribute__((packed)) HypResource {
  uint8_t type, reserved;
  uint16_t partnerVmid;
  uint32_t handle, label;
  uint64_t cap;
  uint32_t virqHandle, virq;
  uint64_t base, size;
};
struct __attribute__((packed)) ConfigImage {
  uint16_t vmid, auth;
  uint32_t handle;
  uint64_t imageOffset, imageBytes, dtbOffset, dtbBytes;
};
struct __attribute__((packed)) StopRequest {
  uint16_t vmid;
  uint8_t flags, reserved;
  uint32_t reason;
};
constexpr uint8_t kStopForce = 1;
constexpr uint32_t kStopReasonForce = 3;

// Little-endian words of a request that has variable parts.
struct Words {
  uint8_t *at;
  size_t bytes;
  void u32(uint32_t v) { put(&v, sizeof v); }
  void put(const void *p, size_t n)
  {
    __builtin_memcpy(at + bytes, p, n);
    bytes += n;
  }
};

// MEM_LEND to one VM, or MEM_SHARE between it and the host. At most kMaxMemEntries entries; `more` announces a MEM_APPEND.
inline size_t encodeMemory(uint8_t *out, uint32_t label, uint16_t guest, uint32_t guestRights, const uint16_t *host,
                           const MemEntry *entries, uint32_t count, bool more)
{
  Words w{out, 0};
  w.u32(more ? 2u << 16 : 0);   // memory type normal; the APPEND flag of the request's flags byte
  w.u32(label);
  w.u32(host ? 2 : 1);
  w.u32(guest | guestRights << 16);
  if (host) w.u32(*host | (kAclR | kAclW | kAclX) << 16);
  w.u32(count);
  w.put(entries, count * sizeof *entries);
  w.u32(0);   // no memory attributes
  return w.bytes;
}
inline size_t encodeAppend(uint8_t *out, uint32_t handle, const MemEntry *entries, uint32_t count, bool last)
{
  Words w{out, 0};
  w.u32(handle);
  w.u32(last ? 1 : 0);
  w.u32(count);
  w.put(entries, count * sizeof *entries);
  return w.bytes;
}

// The fragments of one request.
struct Fragmenter {
  const uint8_t *payload;
  size_t left;
  RpcHeader header;
  Fragmenter(uint32_t message, uint16_t seq, const void *request, size_t bytes)
      : payload(static_cast<const uint8_t *>(request)), left(bytes),
        header{kRpcApi, uint8_t(kTypeRequest | (bytes ? (bytes - 1) / kPayloadBytes : 0) << 2), seq, message}
  {
  }
  // The next message, its bytes returned; *last on the one that carries the push flag.
  size_t next(uint8_t *out, bool *last)
  {
    const size_t n = left < kPayloadBytes ? left : kPayloadBytes;
    __builtin_memcpy(out, &header, sizeof header);
    __builtin_memcpy(out + sizeof header, payload, n);
    payload += n;
    left -= n;
    *last = !left;
    header.type &= uint8_t(~3u);   // the rest are continuations
    return sizeof header + n;
  }
};

// Reassembles what the RM sends: the reply to the one request in flight, and notifications. What does not fit together is handled as
// in rsc_mgr.c: gunyah_rm_process_notif, _reply and _cont.
struct Assembler {
  uint8_t payload[kMaxReceived];
  size_t bytes;
  RpcHeader first;
  unsigned expected, received;
  bool open;
  bool dropped;     // the last feed() gave up the message that was open, of which this is the header
  RpcHeader lost;

  // malformed: what was fed is ignored.
  enum class Event { none, complete, malformed };
  Event feed(const uint8_t *msg, size_t n)
  {
    RpcHeader h;
    dropped = false;
    if (n < sizeof h || n > kMessageBytes) return Event::malformed;
    __builtin_memcpy(&h, msg, sizeof h);
    if (h.api != kRpcApi) return Event::malformed;
    const unsigned type = h.type & 3, fragments = h.type >> 2;
    if (type == kTypeContinuation) {
      if (!open) return Event::malformed;
      if (h.message != first.message || fragments != expected) {
        drop();
        return Event::malformed;
      }
      ++received;
    } else {
      if (open) drop();
      first = h;
      expected = fragments;
      received = 0;
      bytes = 0;
      open = true;
    }
    __builtin_memcpy(payload + bytes, msg + sizeof h, n - sizeof h);
    bytes += n - sizeof h;
    if (received != expected) return Event::none;
    open = false;
    return Event::complete;
  }
  void drop()
  {
    open = false;
    dropped = true;
    lost = first;
  }
  bool droppedReplyTo(uint32_t message, uint16_t seq) const
  {
    return dropped && (lost.type & 3) == kTypeReply && lost.message == message && lost.seq == seq;
  }
  unsigned type() const { return first.type & 3; }
};

// The RM's queues from the firmware's device tree: `reg` (tx, rx capability) and `interrupts` (tx, rx as <type number flags>).
struct Queues {
  uint64_t tx, rx;
  uint32_t txIntid, rxIntid;
  static uint64_t big(const uint8_t *p, unsigned n)
  {
    uint64_t v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
  }
  bool decode(const uint8_t *p, size_t n)
  {
    if (!p || n != 40 || big(p + 16, 4) || big(p + 28, 4)) return false;   // both SPIs
    tx = big(p, 8);
    rx = big(p + 8, 8);
    txIntid = uint32_t(big(p + 20, 4)) + 32;
    rxIntid = uint32_t(big(p + 32, 4)) + 32;
    return tx && rx && tx != rx;
  }
};

}  // namespace gunyah
