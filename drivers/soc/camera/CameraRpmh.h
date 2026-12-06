// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// One VRM transaction on the application processor's RSC (apps DRV-2) for a camera rail: an idle ACTIVE TCS (2, 1, then 0), its
// commands (message id "write, response required", address, data), WAIT_FOR_CMPL and CMD_ENABLE for them, its IRQ enable bit, the
// trigger, completion polled every 1 ms for at most 100 ms (the TCS's IRQ status bit, or every command's CMD_STATUS completed), then
// the TCS reclaimed. A TCS that did not complete is left as it is and never used again. The caller holds the DRV-2 lock (PianoA830's
// sm8750_rpmh_drv2_owner) around it, as every other user does.
// package/PianoBluetooth/BtRpmh.h of this repository (UPSTREAM has its sha256) with the namespace and the command type changed
// (CameraPower.h's VrmCmd for PianoWcnRails.h's PianoWcnVrmCmd); the sequence is unchanged (PianoWifi's vrmLocked and PianoKeyboard's
// voteLocked are the same). The register layout is package/PianoKeyboard/CmdDb.h's (included, not copied). Level 3 split it in two:
// rpmhSend takes each command with its full address (the shared multimedia votes: an ARC's and a BCM's in one TCS), vrmSend adds a
// VRM resource's base to its registers and calls it; the register sequence is the same.
#pragma once
#include <stdint.h>
#include "CmdDb.h"
#include "CameraPower.h"

struct piano_rpmh_cmd {
  uint32_t addr;
  uint32_t data;
  uint32_t wait;
};
#ifdef KERNEL
extern "C" int piano_rpmh_write_batch(uint32_t state, const struct piano_rpmh_cmd *cmds, uint32_t count);
#endif

namespace pianocamera {

using pianokeyboard::RscLayout;

constexpr uint32_t kAmcEnable = 1u << 16, kAmcTrigger = 1u << 24, kMsgidWriteResp = 8u | 1u << 8 | 1u << 16, kCmdCompleted = 1u << 16;
constexpr unsigned kTcsPollMs = 100;

// Offsets are from the DRV's TCS block (DRV-2 + 0xd00); the DRV id is read once by the owner (DRV-2 + 0) for the layout.
struct RscIo {
  void *ctx = nullptr;
  uint32_t (*rd)(void *ctx, uint32_t off) = nullptr;
  void (*wr)(void *ctx, uint32_t off, uint32_t value) = nullptr;
  void (*sleepMs)(void *ctx, unsigned ms) = nullptr;
};

struct Rsc {
  RscLayout layout{};
  bool stuck[3] = {false, false, false};
};

struct VrmResult {
  int tcs = -1;
  bool done = false;
  unsigned waited = 0;
  uint32_t status[3] = {0, 0, 0};
};

// One command at its full RPMh address (an ARC's or a BCM's: level 3's shared multimedia votes, PianoMmVotes.h).
struct RpmhCmd {
  uint32_t addr, data;
};

// `base` is the resource's RPMh address (cmd-db); each command's register is an offset from it. 0, -16 (no idle TCS), -22 (bad
// arguments) or -60 (not completed within 100 ms).
inline int rpmhSend(Rsc &rsc, const RscIo &io, const RpmhCmd *cmds, unsigned count, VrmResult &res);
inline int vrmSend(Rsc &rsc, const RscIo &io, uint32_t base, const VrmCmd *cmds, unsigned count, VrmResult &res)
{
  res = VrmResult();
  if (!io.rd || !io.wr || !io.sleepMs || !base || !cmds || !count || count > 3) return -22;
  RpmhCmd full[3];
  for (unsigned c = 0; c < count; ++c) full[c] = {base + cmds[c].reg, cmds[c].value};
  return rpmhSend(rsc, io, full, count, res);
}

// The transaction itself (BtRpmh.h's sequence, unchanged, over commands that each carry their address). Same answers as vrmSend.
inline int rpmhSend(Rsc &rsc, const RscIo &io, const RpmhCmd *cmds, unsigned count, VrmResult &res)
{
  res = VrmResult();
#ifdef KERNEL
  (void)rsc;
  (void)io;
  if (!cmds || !count || count > 3) return -22;
  piano_rpmh_cmd batch[3];
  for (unsigned c = 0; c < count; ++c) {
    if (!cmds[c].addr) return -22;
    batch[c] = {cmds[c].addr, cmds[c].data, 1u};
  }
  const int kr = piano_rpmh_write_batch(0u, batch, count);
  res.tcs = 0;
  res.done = (kr == 0);
  return kr == 0 ? 0 : kr == 6 ? -16 : kr == 49 ? -60 : -5;
#else
  if (!io.rd || !io.wr || !io.sleepMs || !cmds || !count || count > 3) return -22;
  for (unsigned c = 0; c < count; ++c)
    if (!cmds[c].addr) return -22;
  const RscLayout &l = rsc.layout;
  static const unsigned kOrder[3] = {2, 1, 0};
  for (unsigned k = 0; k < 3 && res.tcs < 0; ++k)
    if (!rsc.stuck[kOrder[k]] && io.rd(io.ctx, l.tcsStride * kOrder[k] + l.status)) res.tcs = int(kOrder[k]);
  if (res.tcs < 0) return -16;
  const uint32_t at = l.tcsStride * unsigned(res.tcs), bit = 1u << res.tcs, irqEnable = io.rd(io.ctx, 0), mask = (1u << count) - 1;
  if (io.rd(io.ctx, l.irqStatus) & bit) io.wr(io.ctx, l.irqClear, bit);
  for (unsigned c = 0; c < count; ++c) {
    const uint32_t cmd = at + l.cmdStride * c;
    io.wr(io.ctx, cmd + l.cmdMsgid, kMsgidWriteResp);
    io.wr(io.ctx, cmd + l.cmdAddr, cmds[c].addr);
    io.wr(io.ctx, cmd + l.cmdData, cmds[c].data);
  }
  io.wr(io.ctx, at + l.waitForCmpl, mask);
  io.wr(io.ctx, at + l.cmdEnable, mask);
  io.wr(io.ctx, 0, irqEnable | bit);
  const uint32_t control = io.rd(io.ctx, at + l.control);
  io.wr(io.ctx, at + l.control, control & ~kAmcTrigger);
  io.wr(io.ctx, at + l.control, control & ~(kAmcTrigger | kAmcEnable));
  io.wr(io.ctx, at + l.control, kAmcEnable);
  io.wr(io.ctx, at + l.control, kAmcEnable | kAmcTrigger);
  for (;; ++res.waited) {
    uint32_t all = kCmdCompleted;
    for (unsigned c = 0; c < count; ++c) {
      res.status[c] = io.rd(io.ctx, at + l.cmdStride * c + l.cmdData + 4);
      all &= res.status[c];
    }
    res.done = (io.rd(io.ctx, l.irqStatus) & bit) || all == kCmdCompleted;
    if (res.done || res.waited >= kTcsPollMs) break;
    io.sleepMs(io.ctx, 1);
  }
  if (res.done) {
    io.wr(io.ctx, at + l.cmdEnable, 0);
    io.wr(io.ctx, l.irqClear, bit);
    io.wr(io.ctx, at + l.control, io.rd(io.ctx, at + l.control) & ~kAmcTrigger);
    io.wr(io.ctx, at + l.control, 0);
  } else {
    rsc.stuck[res.tcs] = true;
  }
  io.wr(io.ctx, 0, irqEnable);
  return res.done ? 0 : -60;
#endif
}

}  // namespace pianocamera
