// SPDX-License-Identifier: BSD-2-Clause-Patent
// DCS to the panel through the DSI controllers' own command FIFO, so that no buffer has to be reachable by the DSI's DMA through the
// SMMU; portable. No picture is on the links meanwhile: the hosts are in command mode alone. Per link, from msm's dsi_host.c and
// UniXNU-sm8750-common's PeripheralIO.h (BSD-2-Clause-Patent: the FIFO route on SM8750, its words and its restore):
//   - refuse unless CTRL is command mode alone, TEST_PATTERN_GEN_CTRL is 0 (the FIFO free) and TRIG_CTRL's DMA trigger is software
//     (4); wait until STATUS0's busy bits are clear (20 ms);
//   - INTR_CTRL = its enables (odd bits) | 1 (the done bit is write-one-to-clear); TEST_PATTERN_GEN_CTRL = 0x30006
//     (CMD_DMA_TPG_EN, TPG_DMA_FIFO_MODE, pattern 3: the DMA FIFO); the packet's words into the FIFO (+0x17c), an odd count padded
//     with a zero word; CMD_DMA_CTRL: broadcast (31) and master (30) cleared, FROM_FRAME_BUFFER (28) set, LOW_POWER (26) as asked;
//     the second DMA control word (+0x390) bit 1 cleared; DMA length = the packet's bytes;
//   - TRIG_DMA = 1 on every link, back to back as msm sends a bonded pair's commands; INTR_CTRL bit 0 on each within 50 ms;
//   - restore: INTR_CTRL enables | 1, TEST_PATTERN_GEN_CTRL = 0, +0x1ec pulsed 1 then 0 (PeripheralIO's FIFO reset; SunUEFI's
//     DSI timing DB mode word, idle here either way), CMD_DMA_CTRL, +0x390, the length and CTRL as found. A link whose DMA did not
//     finish still owns the command: it is left alone.
#pragma once
#include <stddef.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include "DpuSlices.h"

namespace sm8750dpu {
namespace panel {
using namespace slices;

constexpr uint8_t kDcsDisplayOff = 0x28, kDcsSleepIn = 0x10, kDcsSleepOut = 0x11, kDcsDisplayOn = 0x29;
constexpr uint32_t kCtrlEnable = 1u, kCtrlVideo = 1u << 1, kCtrlCommand = 1u << 2;
constexpr uint32_t kStatusDmaBusy = 1u << 1, kStatusPictureBusy = 1u << 2, kStatusVideoBusy = 1u << 3;   // dsi.xml STATUS0
constexpr uint32_t kCtrlRun = kCtrlEnable | kCtrlVideo | kCtrlCommand;
constexpr uint32_t kIntDmaDone = 1u, kIntEnables = 0xa222aa02u;   // the odd (enable) bits PeripheralIO keeps; bit 0 = CMD_DMA_DONE
constexpr uint32_t kTpgFifo = 0x30006u;
constexpr uint32_t kDmaBroadcast = 1u << 31, kDmaMaster = 1u << 30, kDmaFromBuffer = 1u << 28, kDmaLowPower = 1u << 26;
constexpr uint32_t kTrigDmaMask = 7u, kTrigDmaSw = 4u;
constexpr uint32_t kDmaCtrl1Bit = 1u << 1;
constexpr uint32_t kDmaDoneTimeoutUs = 50000, kDmaBusyTimeoutUs = 20000;
constexpr uint32_t kPanelReplyTimeoutMs = 1500;

// Owned by the request lock. If a dispatched transition failed, the caller may still have a wake to complete.
struct RequestGate {
  bool ready = false;
  bool wakePending = false;
  bool fallback = false;
  bool blocked = false, inFlight = false;
  void *sleepRef = nullptr;

  // A caller under the request lock may inspect power only while both owners are idle.
  bool idle() const { return !blocked && !inFlight; }

  // The caller can time out while a dispatched transition is still being
  // undone. Only the worker can release that transition to platform sleep.
  bool block(int &queued, void *ref)
  {
    // Platform sleep takes over an off request. Keep a wake for the worker after thaw:
    // the copy thread waits for its answer and coalesces any further on requests.
    blocked = true;
    if (queued == 0) queued = -1;
    if (inFlight) sleepRef = ref;
    return inFlight;
  }

  void *complete()
  {
    inFlight = false;
    void *ref = sleepRef;
    sleepRef = nullptr;
    return ref;
  }

  void latchFallback()
  {
    ready = wakePending = false;
    fallback = true;
  }

  void sleepTimedOut(int &queued)
  {
    queued = -1;   // the worker takes and clears it under the same lock
    latchFallback();
  }

  bool undoLateSleep(int dispatched, bool asleep) const { return fallback && dispatched == 0 && asleep; }

  template <class Log>
  bool admit(bool on, Log log) const
  {
    if ((!on && blocked) || fallback) return false;
    if (ready || (on && wakePending)) return true;
    log(on ? "panel: wake refused: panel sleep unavailable" : "panel: sleep refused: panel sleep unavailable");
    return false;
  }
};

// A packet in msm's command DMA layout (dsi_cmd_dma_add): word 0 = last-command flag (31) | long (30) | data type << 16 | header
// byte 2 << 8 | header byte 1 (a short write: the command and its parameter; a long write: the word count), the long payload
// after it with 0xff to the word, the DMA length that many bytes; an odd word count padded with a zero word for the FIFO.
struct Packet {
  static constexpr unsigned kMaxWords = kPanelCommand ? 14 : 8;   // the board's longest transaction
  uint32_t words[kMaxWords] = {};
  unsigned count = 0;
  uint32_t bytes = 0;
};
constexpr uint32_t kDcsShortWrite = 0x05, kDcsShortWriteParam = 0x15, kDcsLongWrite = 0x39;
inline Packet dcsShort(uint8_t command)
{
  Packet p;
  p.words[0] = 0x80000000u | (kDcsShortWrite << 16) | command;
  p.words[1] = 0;   // the odd count's pad word
  p.count = 2;
  p.bytes = 4;
  return p;
}
// A DCS write of `n` bytes (the command, then its parameters): short without (0x05) or with one parameter (0x15), long (0x39)
// otherwise, as mipi_dsi_dcs_write_buffer chooses. Only these three data types: never a PPS (0x0a) or compression mode (0x07).
inline bool dcsWrite(const uint8_t *bytes, unsigned n, Packet *out)
{
  if (!bytes || !n || n > 4 * (Packet::kMaxWords - 1)) return false;
  Packet p;
  if (n <= 2) {
    p.words[0] = 0x80000000u | ((n == 1 ? kDcsShortWrite : kDcsShortWriteParam) << 16) | (n == 2 ? uint32_t(bytes[1]) << 8 : 0u) | bytes[0];
    p.count = 1;
    p.bytes = 4;
  } else {
    p.words[0] = 0xc0000000u | (kDcsLongWrite << 16) | ((n >> 8) & 0xffu) << 8 | (n & 0xffu);
    p.count = 1 + (n + 3) / 4;
    for (unsigned w = 1; w < p.count; ++w) {
      uint32_t v = 0;
      for (unsigned b = 0; b < 4; ++b) {
        const unsigned i = 4 * (w - 1) + b;
        v |= uint32_t(i < n ? bytes[i] : 0xffu) << (8 * b);
      }
      p.words[w] = v;
    }
    p.bytes = 4 * p.count;
  }
  if (p.count & 1u) p.words[p.count++] = 0;   // the FIFO takes words in pairs; the length stays the packet's
  *out = p;
  return true;
}

struct LinkSaved {
  uint32_t ctrl = 0, dma = 0, dma1 = 0, length = 0, intr = 0;
};
struct Sent {
  bool ok = false;
  const char *why = "";
  bool triggered = false, done[2] = {false, false};
  LinkSaved before[2];
};

template <class Io, class Write>
void restoreDcsLink(Io &io, unsigned l, const LinkSaved &k, bool clearFifo, Write wr)
{
  wr(dsiReg(l, kDsiIntrCtrl), (k.intr & kIntEnables) | kIntDmaDone);
  wr(dsiReg(l, kDsiTpgCtrl), 0);
  if (clearFifo) {
    wr(dsiReg(l, kDsiShadow[2]), 1);
    io.delayUs(1);
    wr(dsiReg(l, kDsiShadow[2]), 0);
  }
  wr(dsiReg(l, kDsiCmdDmaCtrl), k.dma);
  wr(dsiReg(l, kDsiDmaCtrl1), k.dma1);
  wr(dsiReg(l, kDsiDmaLength), k.length);
  wr(dsiReg(l, kDsiCtrl), k.ctrl);
}

// One packet on the panel's links (the FIFO route above).
template <class Io>
Sent sendPacket(Io &io, const Packet &pk, bool lowPower)
{
  Sent s;
  bool refused = false;
  auto wr = [&](uint64_t pa, uint32_t v) { refused |= !io.wr(pa, v); };
  if (!pk.count || pk.count > Packet::kMaxWords || (pk.count & 1u) || !pk.bytes || pk.bytes > 4 * pk.count) {
    s.why = "not a packet";
    return s;
  }
  for (unsigned l = 0; l < kPanelLinks; ++l) {
    LinkSaved &k = s.before[l];
    k.ctrl = io.rd(dsiReg(l, kDsiCtrl));
    k.dma = io.rd(dsiReg(l, kDsiCmdDmaCtrl));
    k.dma1 = io.rd(dsiReg(l, kDsiDmaCtrl1));
    k.length = io.rd(dsiReg(l, kDsiDmaLength));
    k.intr = io.rd(dsiReg(l, kDsiIntrCtrl));
    if ((k.ctrl & kCtrlRun) != (kCtrlEnable | kCtrlCommand)) s.why = "a DSI host is not in command-only mode";
    else if (io.rd(dsiReg(l, kDsiTpgCtrl))) s.why = "a DSI controller's test-pattern / command FIFO is in use";
    else if ((io.rd(dsiReg(l, kDsiTrigCtrl)) & kTrigDmaMask) != kTrigDmaSw) s.why = "a DSI controller's command DMA is not software-triggered (TRIG_CTRL)";
    if (*s.why) return s;
  }
  const uint64_t busyStart = io.nowUs();
  const uint32_t busy = kStatusDmaBusy | kStatusVideoBusy | (kPanelCommand ? kStatusPictureBusy : 0);
  for (unsigned l = 0; l < kPanelLinks; ++l)
    while (io.rd(dsiReg(l, kDsiStatus0)) & busy) {
      if (io.nowUs() - busyStart >= kDmaBusyTimeoutUs) {
        s.why = "a DSI host stayed busy for 20 ms (nothing written)";
        return s;
      }
      io.delayUs(100);
    }
  for (unsigned l = 0; l < kPanelLinks; ++l) {
    const LinkSaved &k = s.before[l];
    wr(dsiReg(l, kDsiIntrCtrl), (k.intr & kIntEnables) | kIntDmaDone);
    wr(dsiReg(l, kDsiTpgCtrl), kTpgFifo);
    for (unsigned w = 0; w < pk.count; ++w) wr(dsiReg(l, kDsiTpgFifo), pk.words[w]);
    wr(dsiReg(l, kDsiCmdDmaCtrl), (k.dma & ~(kDmaBroadcast | kDmaMaster | kDmaLowPower)) | kDmaFromBuffer | (lowPower ? kDmaLowPower : 0));
    wr(dsiReg(l, kDsiDmaCtrl1), k.dma1 & ~kDmaCtrl1Bit);
    wr(dsiReg(l, kDsiDmaLength), pk.bytes);
  }
  if (refused) {
    s.why = "the store guard refused a store";
    return s;
  }
  const uint64_t t0 = io.nowUs();
  s.triggered = true;
  for (unsigned l = 0; l < kPanelLinks; ++l) wr(dsiReg(l, kDsiTrigDma), 1);
  for (;;) {
    bool all = true;
    for (unsigned l = 0; l < kPanelLinks; ++l) all &= s.done[l] = s.done[l] || (io.rd(dsiReg(l, kDsiIntrCtrl)) & kIntDmaDone);
    if (all || io.nowUs() - t0 >= kDmaDoneTimeoutUs) break;
    io.delayUs(20);   // microseconds, and a command panel's next frame waits for it
  }
  for (unsigned l = 0; l < kPanelLinks; ++l)
    if (s.done[l]) restoreDcsLink(io, l, s.before[l], true, wr);
  if (!s.done[0] || (kPanelLinks == 2 && !s.done[1])) s.why = s.done[0] ? "DSI1's command DMA did not finish within 50 ms" : "DSI0's command DMA did not finish within 50 ms";
  else if (refused) s.why = "the store guard refused a store";
  else {
    s.ok = true;
    s.why = "ok";
  }
  return s;
}

}  // namespace panel
}  // namespace sm8750dpu
