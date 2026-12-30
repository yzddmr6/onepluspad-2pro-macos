// SPDX-License-Identifier: BSD-2-Clause-Patent
#undef NDEBUG
#include <assert.h>
#include <string.h>

#include "GunyahAbi.h"

using namespace gunyah;

static Assembler assembler;

// A request of `bytes` cut up and put together again, as the RM's reply would be.
static void roundTrip(size_t bytes)
{
  static uint8_t request[kMaxRequest];
  for (size_t i = 0; i < bytes; ++i) request[i] = uint8_t(i * 7 + i / 251);
  Fragmenter f(kMemLend, 0x1234, request, bytes);
  bool last = false;
  unsigned messages = 0;
  while (!last) {
    uint8_t out[kMessageBytes];
    const size_t n = f.next(out, &last);
    assert(n <= kMessageBytes && out[0] == kRpcApi);
    assert((out[1] & 3) == (messages ? kTypeContinuation : kTypeRequest));
    ++messages;
    const auto event = assembler.feed(out, n);
    assert(event == (last ? Assembler::Event::complete : Assembler::Event::none));
  }
  assert(messages == (bytes ? (bytes + kPayloadBytes - 1) / kPayloadBytes : 1));
  assert(assembler.bytes == bytes && !memcmp(assembler.payload, request, bytes));
  assert(assembler.type() == kTypeRequest && assembler.first.seq == 0x1234 && assembler.first.message == kMemLend);
}

int main()
{
  const size_t sizes[] = {0, 1, kPayloadBytes, kPayloadBytes + 1, 3 * kPayloadBytes, kMaxRequest};
  for (size_t bytes : sizes) roundTrip(bytes);

  using Event = Assembler::Event;
  uint8_t m[kMessageBytes] = {kRpcApi, kTypeContinuation | 1 << 2};
  assert(assembler.feed(m, 8) == Event::malformed);    // a continuation of nothing
  assert(assembler.feed(m, 7) == Event::malformed && assembler.feed(m, kMessageBytes + 1) == Event::malformed);
  m[1] = kTypeReply | 1 << 2;
  assert(assembler.feed(m, 20) == Event::none);
  m[1] = kTypeContinuation | 1 << 2;
  m[4] = 1;                                            // of another message
  assert(assembler.feed(m, 20) == Event::malformed);
  assert(assembler.dropped);                           // the reply it was not part of is given up
  assert(assembler.feed(m, 20) == Event::malformed && !assembler.dropped);   // ignored: nothing is open

  const RpcHeader reply = {kRpcApi, kTypeReply | 1 << 2, 7, kMemLend}, notice = {kRpcApi, kTypeNotification | 1 << 2, 0, kNotifyVmStatus};
  const RpcHeader exited = {kRpcApi, kTypeNotification, 0, kNotifyVmExited};
  auto feed = [&](RpcHeader h) {
    uint8_t fragment[20] = {};
    memcpy(fragment, &h, sizeof h);
    return assembler.feed(fragment, sizeof fragment);
  };
  assert(feed(reply) == Event::none && feed(exited) == Event::complete);   // comes in between: only the reply is lost
  assert(assembler.first.message == kNotifyVmExited && assembler.bytes == 12);
  assert(assembler.droppedReplyTo(kMemLend, 7) && !assembler.droppedReplyTo(kMemLend, 8) && !assembler.droppedReplyTo(kMemShare, 7));
  assert(feed(exited) == Event::complete && !assembler.droppedReplyTo(kMemLend, 7));
  assert(feed(notice) == Event::none && feed(reply) == Event::none);       // a notification is lost, not the reply
  assert(assembler.dropped && !assembler.droppedReplyTo(kMemLend, 7));
  RpcHeader rest = reply;
  rest.type = kTypeContinuation | 1 << 2;
  assert(feed(rest) == Event::complete && assembler.type() == kTypeReply && assembler.bytes == 24);

  uint8_t full[kMessageBytes] = {kRpcApi, uint8_t(kTypeReply | 63 << 2)};   // the longest there can be
  assert(assembler.feed(full, sizeof full) == Event::none);
  full[1] = uint8_t(kTypeContinuation | 63 << 2);
  for (unsigned i = 1; i < 63; ++i) assert(assembler.feed(full, sizeof full) == Event::none);
  assert(assembler.feed(full, sizeof full) == Event::complete && assembler.bytes == sizeof assembler.payload);
  m[0] = 0x11;
  assert(assembler.feed(m, 20) == Event::malformed);

  // The layouts of rsc_mgr_rpc.c, byte for byte.
  uint8_t out[128];
  const MemEntry entry = {0x880000000, 0x200000};
  const uint16_t host = 3;
  const uint8_t lend[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 45, 0, 7, 0, 1, 0, 0, 0, 0, 0, 0, 0x80, 8, 0, 0, 0, 0, 0, 0x20, 0, 0, 0, 0, 0,
                          0, 0, 0, 0};
  assert(encodeMemory(out, 0, 45, 7, nullptr, &entry, 1, false) == sizeof lend && !memcmp(out, lend, sizeof lend));
  assert(encodeMemory(out, 9, 45, 6, &host, &entry, 1, true) == sizeof lend + 4);
  assert(out[2] == 2 && out[4] == 9 && out[8] == 2 && out[12] == 45 && out[14] == 6 && out[16] == 3 && out[18] == 7);
  assert(encodeAppend(out, 0x55, &entry, 1, true) == 28 && out[0] == 0x55 && out[4] == 1 && out[8] == 1);
  static_assert(sizeof(HypResource) == 44 && sizeof(ConfigImage) == 40 && sizeof(RpcHeader) == 8, "RM structures");
  static_assert(24 + 4 + kMaxMemEntries * sizeof(MemEntry) <= kMaxRequest, "a full memory request fits the transport");

  // The tablet's node: SPI 960 and 961, rising edge.
  uint8_t node[40] = {0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 3, 0xc0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 3, 0xc1, 0, 0, 0, 1};
  Queues q;
  assert(q.decode(node, sizeof node) && q.tx == 5 && q.rx == 6 && q.txIntid == 992 && q.rxIntid == 993);
  assert(!q.decode(node, 39) && !q.decode(nullptr, 40));
  node[19] = 2;   // not an SPI
  assert(!q.decode(node, sizeof node));
  return 0;
}
