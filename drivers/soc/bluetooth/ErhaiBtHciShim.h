// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/breezeczz/UniXNU-caihong commit 53670d214535f8a69907c4aef3f140197b7024f6
// (package/PadBluetoothHciShim.inc).
// Copyright (c) 2026 breezeczz and yzddmr6.
//
// Kernel H4 compatibility shim between stock unmodified macOS 27.3 BlueTool / bluetoothd
// (transport-encoding = 3, POSIX UART /dev/cu.BLTH) and the Qualcomm WCN7860 controller:
//   - Complete H4 TX frame reassembly up to 2064 bytes so partial client writes on close
//     never reach WCN7860, full-MTU A2DP L2CAP/ACL frames stay intact, and unknown H4
//     indicators or oversized frames are drained and dropped without losing frame sync.
//   - Local Command Complete replies for Broadcom/Apple vendor commands (OGF 0x3f:
//     0xfc79/0xfc5a identify BCM4355 0x85, 0xfc01 acknowledges BD_ADDR, 0xfd48..0xfd4e
//     bridge Apple/Broadcom Multi-Advertising instances onto standard Legacy LE Advertising
//     0x2005/0x2006/0x2008/0x2009/0x200a with time-sliced rotation across concurrent active
//     instances, remaining 0xfc00..0xffff return Unknown HCI Command 0x01) and Default
//     Erroneous Data Reporting (0x0c5a -> 0x00 disabled, 0x0c5b -> 0x00 success).
//   - Standard LE HCI sanitization: strips random Own_Address_Type bit 0 when no random address
//     has been programmed yet (Bluetooth Core Spec Vol 4 Part E 7.8.10/7.8.53/7.8.64; Linux
//     include/net/bluetooth/hci.h) and clamps LE_Set_Scan_Enable booleans.
//   - Continuous H4 RX stream framer across client sessions: sets Read_Local_Supported_Commands
//     (0x1002) byte 18 bits 2..3 (Linux net/bluetooth/hci_sync.c commands[18] & 0x0c) for
//     0x0c5a/0x0c5b, and swallows Command Complete / Command Status events belonging to
//     shim-injected LE Advertising commands.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace pianobt {

struct ErhaiBtHciShim {
  static constexpr size_t kTxBufBytes = 2064;
  static constexpr size_t kRxBufBytes = 1024;
  static constexpr uint8_t kBcm4355ChipId = 0x85;
  static constexpr size_t kMaxAdvSlots = 8;
  static constexpr size_t kInjQueueCap = 12;
  static constexpr size_t kInjCmdMax = 40;
  static constexpr size_t kUnknownVscSlots = 16;
  // Time-slice rotation intervals (ms) across concurrent Legacy LE Advertising instances
  // (Bluetooth Core Spec Vol 4 Part E 7.8.5 allows >= 20 ms intervals): equal 150 ms slices
  // when slots share connectability, or weighted 360 ms / 90 ms when a connectable ADV_IND
  // Continuity slot competes with non-connectable slots to preserve its RPA window.
  static constexpr uint64_t kRotateSliceMs = 150;
  // Weighted dwell for mixed connectable/non-connectable slots (Bluetooth Core Spec Vol 4 Part E 7.8.5).
  static constexpr uint64_t kConnectableSliceMs = 360;
  static constexpr uint64_t kNonConnBurstSliceMs = 90;
  // Upper bound (ms) to clear a stalled in-flight HCI command tracker (matches BtBringup.h 500 ms HCI command budget).
  static constexpr uint64_t kInFlightTimeoutMs = 500;

  uint8_t txBuf[kTxBufBytes] = {};
  size_t txHave = 0;
  size_t txNeed = 0;
  size_t txDiscard = 0;
  bool txReady = false;

  uint8_t rxBuf[kRxBufBytes] = {};
  size_t rxHead = 0;
  size_t rxLen = 0;

  struct RxFramer {
    uint8_t hdr[7] = {};
    size_t pos = 0;
    size_t total = 0;
    bool patchCmdMask = false;
    bool holdingEvent = false;
    bool swallowEvent = false;
    uint8_t evBuf[7] = {};
    size_t evLen = 0;
    uint8_t outBuf[72] = {};
    size_t outHead = 0;
    size_t outLen = 0;
    uint8_t leSub = 0;
    uint8_t leStatus = 0;
  } rxFramer;

  struct AdvSlot {
    bool allocated = false;
    bool enabled = false;
    uint8_t addrType = 0;
    uint8_t addr[6] = {};
    uint16_t minInt = 0x00a0u;
    uint16_t maxInt = 0x00f0u;
    uint8_t advType = 0x03u;
    uint8_t chanMap = 0x07u;
    uint8_t txPower = 0;
    uint8_t advDataLen = 0;
    uint8_t advData[31] = {};
    uint8_t scanRspLen = 0;
    uint8_t scanRsp[31] = {};
    uint64_t expireMs = 0;
  };

  struct UnknownVscEntry {
    uint16_t opcode = 0;
    uint8_t lastLen = 0;
    uint32_t count = 0;
  };

  struct InjCmd {
    uint8_t bytes[kInjCmdMax] = {};
    uint8_t len = 0;
    uint16_t opcode = 0;
    bool setsAdvEnable = false;
    bool advEnableVal = false;
  };

  AdvSlot advSlots[kMaxAdvSlots] = {};
  int8_t activeAdvSlot = -1;
  bool ctrlAdvEnabled = false;
  bool advResumePending = false;
  uint64_t advExpiredCount = 0;

  InjCmd injQ[kInjQueueCap] = {};
  size_t injHead = 0;
  size_t injLen = 0;
  bool injInFlight = false;
  uint16_t injInFlightOp = 0;
  bool injInFlightSetsAdv = false;
  bool injInFlightAdvVal = false;
  uint64_t injSentMs = 0;

  uint8_t hostCmdInFlight = 0;
  uint64_t hostCmdSentMs = 0;
  bool hostRandInFlight = false;
  bool reenableAfterHostRand = false;
  bool deferredHostActive = false;
  uint8_t deferredHostBuf[16] = {};
  size_t deferredHostLen = 0;

  uint8_t hostRandomAddr[6] = {};
  bool hasHostRandomAddr = false;

  uint64_t lastNowMs = 0;
  uint64_t lastRotateMs = 0;

  bool hasRandomAddress = false;
  uint64_t advSetRandomMask = 0;
  uint64_t vscCount = 0;
  UnknownVscEntry unknownVsc[kUnknownVscSlots] = {};
  size_t unknownVscCount = 0;
  uint32_t unknownVscOverflow = 0;

  void resetMultiAdvState()
  {
    for (size_t i = 0; i < kMaxAdvSlots; ++i) advSlots[i] = AdvSlot{};
    activeAdvSlot = -1;
    ctrlAdvEnabled = false;
    advResumePending = false;
    injHead = 0;
    injLen = 0;
    injInFlight = false;
    injInFlightOp = 0;
    injInFlightSetsAdv = false;
    injInFlightAdvVal = false;
    hostCmdInFlight = 0;
    hostRandInFlight = false;
    reenableAfterHostRand = false;
    deferredHostActive = false;
    deferredHostLen = 0;
    hasHostRandomAddr = false;
    for (size_t i = 0; i < 6; ++i) hostRandomAddr[i] = 0;
    lastRotateMs = lastNowMs;
  }

  // Discards client-scoped TX partial state and queued synthetic replies on /dev/cu.BLTH close
  // while keeping rxFramer synchronized with the controller's continuous UART byte stream.
  void resetSession()
  {
    txHave = 0;
    txNeed = 0;
    txDiscard = 0;
    txReady = false;
    rxHead = 0;
    rxLen = 0;
    injHead = 0;
    injLen = 0;
    injInFlight = false;
    injInFlightOp = 0;
    injInFlightSetsAdv = false;
    injInFlightAdvVal = false;
    hostCmdInFlight = 0;
    hostRandInFlight = false;
    reenableAfterHostRand = false;
    advResumePending = false;
    deferredHostActive = false;
    deferredHostLen = 0;
  }

  void resetController()
  {
    resetSession();
    rxFramer = RxFramer{};
    hasRandomAddress = false;
    advSetRandomMask = 0;
    for (size_t i = 0; i < kUnknownVscSlots; ++i) unknownVsc[i] = UnknownVscEntry{};
    unknownVscCount = 0;
    unknownVscOverflow = 0;
    advExpiredCount = 0;
    resetMultiAdvState();
  }

  bool txPending() const { return txReady || txHave != 0 || txDiscard != 0 || deferredHostActive || injLen != 0; }
  size_t rxAvailable() const { return rxLen + rxFramer.outLen; }

  static bool addrIsNonZero(const uint8_t addr[6])
  {
    for (size_t i = 0; i < 6; ++i) {
      if (addr[i] != 0) return true;
    }
    return false;
  }

  static void copyBytes(uint8_t *dst, const uint8_t *src, size_t n)
  {
    for (size_t i = 0; i < n; ++i) dst[i] = src[i];
  }

  static void zeroBytes(uint8_t *dst, size_t n)
  {
    for (size_t i = 0; i < n; ++i) dst[i] = 0;
  }

  static void stripRandomOwnAddr(uint8_t &oat, bool haveRand)
  {
    if (!haveRand && (oat == 0x01u || oat == 0x03u)) oat = uint8_t(oat & ~0x01u);
  }

  void clearInjQueue()
  {
    injHead = 0;
    injLen = 0;
  }

  bool pushInjCmd(uint16_t opcode, const uint8_t *params, uint8_t plen, bool setsAdv = false, bool advVal = false)
  {
    if (injLen >= kInjQueueCap || size_t(4u) + plen > kInjCmdMax) return false;
    InjCmd &cmd = injQ[(injHead + injLen) % kInjQueueCap];
    cmd.bytes[0] = 0x01u;
    cmd.bytes[1] = uint8_t(opcode & 0xffu);
    cmd.bytes[2] = uint8_t((opcode >> 8) & 0xffu);
    cmd.bytes[3] = plen;
    if (plen && params) copyBytes(cmd.bytes + 4, params, plen);
    cmd.len = uint8_t(4u + plen);
    cmd.opcode = opcode;
    cmd.setsAdvEnable = setsAdv;
    cmd.advEnableVal = advVal;
    ++injLen;
    return true;
  }

  bool advWillBeEnabled() const
  {
    if (injInFlight && injInFlightSetsAdv) return injInFlightAdvVal;
    return ctrlAdvEnabled;
  }

  void enqueueAdvEnable(bool enable)
  {
    const uint8_t p[1] = {enable ? uint8_t(1u) : uint8_t(0u)};
    (void)pushInjCmd(0x200au, p, 1u, true, enable);
  }

  void enqueueAdvData(const AdvSlot &slot)
  {
    uint8_t p[32] = {};
    p[0] = slot.advDataLen <= 31u ? slot.advDataLen : 31u;
    copyBytes(p + 1, slot.advData, p[0]);
    (void)pushInjCmd(0x2008u, p, 32u);
  }

  void enqueueScanRspData(const AdvSlot &slot)
  {
    uint8_t p[32] = {};
    p[0] = slot.scanRspLen <= 31u ? slot.scanRspLen : 31u;
    copyBytes(p + 1, slot.scanRsp, p[0]);
    (void)pushInjCmd(0x2009u, p, 32u);
  }

  void enqueueDisableAdvAndRestoreHostAddr()
  {
    advResumePending = false;
    if (!deferredHostActive) clearInjQueue();
    if (advWillBeEnabled()) enqueueAdvEnable(false);
    if (hasHostRandomAddr) (void)pushInjCmd(0x2005u, hostRandomAddr, 6u);
  }

  void enqueueSyncSlot(uint8_t inst)
  {
    if (inst >= kMaxAdvSlots || !advSlots[inst].allocated || !advSlots[inst].enabled) return;
    advResumePending = false;
    const AdvSlot &slot = advSlots[inst];
    if (!deferredHostActive) clearInjQueue();

    if (advWillBeEnabled()) enqueueAdvEnable(false);

    const bool useRandom = (slot.addrType == 0x01u) && addrIsNonZero(slot.addr);
    if (useRandom) {
      (void)pushInjCmd(0x2005u, slot.addr, 6u);
      hasRandomAddress = true;
    }

    uint16_t minInt = slot.minInt;
    if (minInt < 0x0020u) minInt = 0x0020u;
    if (minInt > 0x4000u) minInt = 0x4000u;
    uint16_t maxInt = slot.maxInt;
    if (maxInt < minInt) maxInt = minInt;
    if (maxInt > 0x4000u) maxInt = 0x4000u;

    uint8_t params[15] = {};
    params[0] = uint8_t(minInt & 0xffu);
    params[1] = uint8_t((minInt >> 8) & 0xffu);
    params[2] = uint8_t(maxInt & 0xffu);
    params[3] = uint8_t((maxInt >> 8) & 0xffu);
    params[4] = slot.advType <= 0x03u ? slot.advType : 0x03u;
    params[5] = useRandom ? 0x01u : 0x00u;
    params[6] = 0x00u;  // peer_addr_type
    // params[7..12] = peer_addr = 0
    params[13] = (slot.chanMap & 0x07u) ? uint8_t(slot.chanMap & 0x07u) : 0x07u;
    params[14] = 0x00u;  // filter_policy
    (void)pushInjCmd(0x2006u, params, 15u);

    enqueueAdvData(slot);
    enqueueScanRspData(slot);
    enqueueAdvEnable(true);
  }

  int8_t findNextEnabledSlot(int8_t after) const
  {
    const size_t start = after >= 0 ? size_t(after + 1) : 0u;
    for (size_t off = 0; off < kMaxAdvSlots; ++off) {
      const size_t idx = (start + off) % kMaxAdvSlots;
      if (advSlots[idx].allocated && advSlots[idx].enabled) return int8_t(idx);
    }
    return -1;
  }

  size_t countEnabledSlots() const
  {
    size_t count = 0;
    for (size_t i = 0; i < kMaxAdvSlots; ++i) {
      if (advSlots[i].allocated && advSlots[i].enabled) ++count;
    }
    return count;
  }

  uint64_t currentSliceMs() const
  {
    if (activeAdvSlot < 0 || size_t(activeAdvSlot) >= kMaxAdvSlots) return kRotateSliceMs;
    bool hasConn = false, hasNonConn = false;
    for (size_t i = 0; i < kMaxAdvSlots; ++i) {
      if (!advSlots[i].allocated || !advSlots[i].enabled) continue;
      if (advSlots[i].advType == 0x00u) hasConn = true;
      else hasNonConn = true;
    }
    if (hasConn && hasNonConn)
      return advSlots[activeAdvSlot].advType == 0x00u ? kConnectableSliceMs : kNonConnBurstSliceMs;
    return kRotateSliceMs;
  }

  void recordUnknownVsc(uint16_t opcode, uint8_t plen)
  {
    for (size_t i = 0; i < unknownVscCount; ++i) {
      if (unknownVsc[i].opcode == opcode) {
        ++unknownVsc[i].count;
        unknownVsc[i].lastLen = plen;
        return;
      }
    }
    if (unknownVscCount < kUnknownVscSlots) unknownVsc[unknownVscCount++] = UnknownVscEntry{opcode, plen, 1u};
    else ++unknownVscOverflow;
  }

  uint32_t unknownVscHits(uint16_t opcode) const
  {
    for (size_t i = 0; i < unknownVscCount; ++i)
      if (unknownVsc[i].opcode == opcode) return unknownVsc[i].count;
    return 0;
  }

  void tick(uint64_t nowMs)
  {
    lastNowMs = nowMs;
    if (injInFlight && (nowMs - injSentMs) >= kInFlightTimeoutMs) {
      injInFlight = false;
      injInFlightOp = 0;
      injInFlightSetsAdv = false;
      injInFlightAdvVal = false;
    }
    if (hostCmdInFlight != 0 && (nowMs - hostCmdSentMs) >= kInFlightTimeoutMs) {
      hostCmdInFlight = 0;
      hostRandInFlight = false;
    }
    if (deferredHostActive || injInFlight || injLen != 0 || hostCmdInFlight != 0) return;

    // Retire Multi-Adv instances whose 0xfd4d duration32 window has elapsed.
    bool activeExpired = false;
    for (size_t i = 0; i < kMaxAdvSlots; ++i) {
      if (advSlots[i].allocated && advSlots[i].enabled && advSlots[i].expireMs != 0 && nowMs >= advSlots[i].expireMs) {
        advSlots[i].enabled = false;
        advSlots[i].expireMs = 0;
        ++advExpiredCount;
        if (activeAdvSlot == int8_t(i)) activeExpired = true;
      }
    }
    if (activeExpired) {
      const int8_t next = findNextEnabledSlot(activeAdvSlot);
      if (next >= 0) {
        activeAdvSlot = next;
        lastRotateMs = nowMs;
        enqueueSyncSlot(uint8_t(next));
      } else {
        activeAdvSlot = -1;
        enqueueDisableAdvAndRestoreHostAddr();
      }
      return;
    }

    // Resume advertising after a peripheral LE connection auto-stopped Legacy Advertising (single or multi-slot).
    if (advResumePending) {
      advResumePending = false;
      int8_t resume = (activeAdvSlot >= 0 && advSlots[activeAdvSlot].allocated && advSlots[activeAdvSlot].enabled)
                          ? activeAdvSlot
                          : findNextEnabledSlot(-1);
      if (resume >= 0) {
        activeAdvSlot = resume;
        lastRotateMs = nowMs;
        enqueueSyncSlot(uint8_t(resume));
        return;
      }
    }

    if (countEnabledSlots() >= 2u && (nowMs - lastRotateMs) >= currentSliceMs()) {
      const int8_t next = findNextEnabledSlot(activeAdvSlot);
      if (next >= 0 && next != activeAdvSlot) {
        activeAdvSlot = next;
        lastRotateMs = nowMs;
        enqueueSyncSlot(uint8_t(next));
      }
    }
  }

  // Offsets from Linux erhai-v0.12.2 include/net/bluetooth/hci.h:
  //   0x2006 hci_cp_le_set_adv_param.own_address_type (5, len 15)
  //   0x200b hci_cp_le_set_scan_param.own_address_type (5, len 7)
  //   0x200c hci_cp_le_set_scan_enable.{enable,filter_dup} (0..1, len 2)
  //   0x200d hci_cp_le_create_conn.own_address_type (12, len 25)
  //   0x2035 hci_cp_le_set_adv_set_rand_addr.handle (0, len 7)
  //   0x2036 hci_cp_le_set_ext_adv_params.own_addr_type (10, len 25)
  //   0x203c hci_cp_le_remove_adv_set.handle (0, len 1)
  //   0x2041 hci_cp_le_set_ext_scan_params.own_addr_type (0, len >= 3)
  //   0x2043 hci_cp_le_ext_create_conn.own_addr_type (1, len >= 10)
  void sanitizeStandardCmd(uint16_t opcode, uint8_t *params, uint8_t plen)
  {
    if (opcode == 0x0c03u) {
      hasRandomAddress = false;
      advSetRandomMask = 0;
      resetMultiAdvState();
    } else if (opcode == 0x2005u && plen == 6u) {
      hasRandomAddress = true;
      copyBytes(hostRandomAddr, params, 6u);
      hasHostRandomAddr = true;
    } else if (opcode == 0x200au && plen == 1u) {
      ctrlAdvEnabled = (params[0] != 0);
    } else if (opcode == 0x2035u && plen == 7u) {
      if (params[0] < 64u) advSetRandomMask |= (uint64_t(1) << params[0]);
    } else if (opcode == 0x203cu && plen == 1u) {
      if (params[0] < 64u) advSetRandomMask &= ~(uint64_t(1) << params[0]);
    } else if (opcode == 0x203du && plen == 0u) {
      advSetRandomMask = 0;
    } else if (opcode == 0x2006u && plen == 15u) {
      stripRandomOwnAddr(params[5], hasRandomAddress);
    } else if (opcode == 0x200bu && plen == 7u) {
      stripRandomOwnAddr(params[5], hasRandomAddress);
    } else if (opcode == 0x200cu && plen == 2u) {
      if (params[0] > 1u) params[0] = 1u;
      if (params[1] > 1u) params[1] = 1u;
    } else if (opcode == 0x200du && plen == 25u) {
      stripRandomOwnAddr(params[12], hasRandomAddress);
    } else if (opcode == 0x2036u && plen == 25u) {
      const bool setHasRand = params[0] < 64u && ((advSetRandomMask & (uint64_t(1) << params[0])) != 0);
      stripRandomOwnAddr(params[10], hasRandomAddress || setHasRand);
    } else if (opcode == 0x2041u && plen >= 3u) {
      stripRandomOwnAddr(params[0], hasRandomAddress);
    } else if (opcode == 0x2043u && plen >= 10u) {
      stripRandomOwnAddr(params[1], hasRandomAddress);
    }
  }

  template <class Deliver>
  bool flushRxOut(Deliver &&deliver)
  {
    while (rxFramer.outLen > 0) {
      const size_t took = deliver(rxFramer.outBuf + rxFramer.outHead, rxFramer.outLen);
      if (!took) return false;
      rxFramer.outHead += took;
      rxFramer.outLen -= took;
      if (rxFramer.outLen == 0) rxFramer.outHead = 0;
    }
    return true;
  }

  void handleCompletedEventHeader()
  {
    const uint8_t evCode = rxFramer.evBuf[1];
    const uint8_t plen = rxFramer.evBuf[2];
    bool matchedInjected = false;

    if (evCode == 0x0eu && rxFramer.evLen >= 7u) {
      const uint16_t op = uint16_t(rxFramer.evBuf[4]) | (uint16_t(rxFramer.evBuf[5]) << 8);
      const uint8_t status = rxFramer.evBuf[6];
      if (injInFlight && op == injInFlightOp) {
        matchedInjected = true;
        if (injInFlightSetsAdv && status == 0x00u) ctrlAdvEnabled = injInFlightAdvVal;
        injInFlight = false;
        injInFlightOp = 0;
        injInFlightSetsAdv = false;
        injInFlightAdvVal = false;
      } else {
        if (hostCmdInFlight > 0) --hostCmdInFlight;
        if (op == 0x2005u && hostRandInFlight) {
          hostRandInFlight = false;
          if (reenableAfterHostRand) {
            reenableAfterHostRand = false;
            if (activeAdvSlot >= 0 && advSlots[activeAdvSlot].allocated && advSlots[activeAdvSlot].enabled)
              enqueueSyncSlot(uint8_t(activeAdvSlot));
          }
        }
        if (plen == 0x44u && op == 0x1002u && status == 0x00u) rxFramer.patchCmdMask = true;
      }
    } else if (evCode == 0x0fu && rxFramer.evLen >= 7u) {
      const uint16_t op = uint16_t(rxFramer.evBuf[5]) | (uint16_t(rxFramer.evBuf[6]) << 8);
      if (injInFlight && op == injInFlightOp) {
        matchedInjected = true;
        injInFlight = false;
        injInFlightOp = 0;
        injInFlightSetsAdv = false;
        injInFlightAdvVal = false;
      } else if (hostCmdInFlight > 0) {
        --hostCmdInFlight;
      }
    }

    rxFramer.holdingEvent = false;
    if (matchedInjected) {
      rxFramer.swallowEvent = true;
      rxFramer.evLen = 0;
    }
  }

  template <class Deliver>
  size_t forwardRealRx(const uint8_t *p, size_t n, Deliver &&deliver)
  {
    if (!flushRxOut(deliver)) return 0;

    uint8_t batch[64];
    size_t batchLen = 0;
    auto flushBatch = [&]() -> bool {
      if (!batchLen) return true;
      const size_t took = deliver(batch, batchLen);
      if (took < batchLen) {
        const size_t rem = batchLen - took;
        copyBytes(rxFramer.outBuf, batch + took, rem);
        rxFramer.outHead = 0;
        rxFramer.outLen = rem;
        batchLen = 0;
        return false;
      }
      batchLen = 0;
      return true;
    };

    size_t accepted = 0;
    while (accepted < n) {
      if (rxFramer.outLen > 0) break;
      uint8_t b = p[accepted++];
      RxFramer &f = rxFramer;

      if (f.pos == 0) {
        f.hdr[0] = b;
        f.patchCmdMask = false;
        f.holdingEvent = false;
        f.swallowEvent = false;
        f.evLen = 0;
        f.leSub = 0;
        f.leStatus = 0xffu;
        switch (b) {
        case 0x04u:
          f.pos = 1;
          f.total = 3;
          f.holdingEvent = true;
          f.evBuf[0] = b;
          f.evLen = 1;
          continue;
        case 0x03u: f.pos = 1; f.total = 4; break;
        case 0x02u:
        case 0x05u: f.pos = 1; f.total = 5; break;
        default:    f.pos = 0; f.total = 0; break;
        }
        batch[batchLen++] = b;
        if (batchLen >= sizeof(batch) - sizeof(f.evBuf) && !flushBatch()) break;
        continue;
      }

      if (f.pos < sizeof(f.hdr)) f.hdr[f.pos] = b;
      if (f.hdr[0] == 0x04u && f.pos == 2) {
        f.total = 3u + size_t(b);
      } else if (f.hdr[0] == 0x03u && f.pos == 3) {
        f.total = 4u + size_t(b);
      } else if (f.hdr[0] == 0x02u && f.pos == 4) {
        f.total = 5u + (size_t(f.hdr[3]) | (size_t(b) << 8));
      } else if (f.hdr[0] == 0x05u && f.pos == 4) {
        f.total = 5u + ((size_t(f.hdr[3]) | (size_t(b) << 8)) & 0x3fffu);
      }

      if (f.holdingEvent) {
        f.evBuf[f.evLen++] = b;
        ++f.pos;

        const bool notCmdReply = (f.evLen == 2u && f.evBuf[1] != 0x0eu && f.evBuf[1] != 0x0fu);
        const bool hdrComplete = (f.evLen == 7u || f.pos >= f.total);
        if (notCmdReply) {
          f.holdingEvent = false;
        } else if (hdrComplete) {
          handleCompletedEventHeader();
        }

        if (!f.holdingEvent && !f.swallowEvent && f.evLen > 0) {
          if (batchLen + f.evLen > sizeof(batch)) {
            if (!flushBatch()) {
              // Flush failed partway; queue evBuf after pending outBuf? Never exceeds 64B if flushed at 57B.
            }
          }
          if (rxFramer.outLen == 0) {
            copyBytes(batch + batchLen, f.evBuf, f.evLen);
            batchLen += f.evLen;
          } else {
            // Preserve ordering strictly: outBuf already has room only up to 64; ensure flush threshold <= 56 below.
            for (size_t i = 0; i < f.evLen && rxFramer.outHead + rxFramer.outLen < sizeof(rxFramer.outBuf); ++i)
              rxFramer.outBuf[rxFramer.outHead + rxFramer.outLen++] = f.evBuf[i];
          }
          f.evLen = 0;
        }

        if (f.pos >= f.total) {
          f.pos = 0;
          f.total = 0;
          f.patchCmdMask = false;
          f.holdingEvent = false;
          f.swallowEvent = false;
          f.evLen = 0;
        }
        if (batchLen >= sizeof(batch) - sizeof(f.evBuf) && !flushBatch()) break;
        continue;
      }

      if (f.hdr[0] == 0x04u && f.hdr[1] == 0x3eu) {
        if (f.pos == 3) f.leSub = b;
        else if (f.pos == 4) f.leStatus = b;
        else if (f.pos == 7 && (f.leSub == 0x01u || f.leSub == 0x0au) && f.leStatus == 0x00u && b == 0x01u) {
          ctrlAdvEnabled = false;  // Controller automatically stops Legacy Advertising on peripheral connection.
          if (countEnabledSlots() >= 1u) advResumePending = true;
        }
      } else if (f.hdr[0] == 0x04u && f.hdr[1] == 0x05u && f.pos == 3 && b == 0x00u) {
        if (!ctrlAdvEnabled && countEnabledSlots() >= 1u) advResumePending = true;
      }

      if (f.patchCmdMask && f.pos == 25) b = uint8_t(b | 0x0cu);

      ++f.pos;
      const bool emit = !f.swallowEvent;
      if (f.pos >= f.total) {
        f.pos = 0;
        f.total = 0;
        f.patchCmdMask = false;
        f.swallowEvent = false;
      }
      if (emit) {
        batch[batchLen++] = b;
        if (batchLen >= sizeof(batch) - sizeof(f.evBuf) && !flushBatch()) break;
      }
    }

    (void)flushBatch();
    return accepted;
  }

  bool enqueueRx(const uint8_t *data, size_t len)
  {
    if (len > kRxBufBytes - rxLen) return false;
    for (size_t i = 0; i < len; ++i)
      rxBuf[(rxHead + rxLen + i) % kRxBufBytes] = data[i];
    rxLen += len;
    return true;
  }

  template <class Deliver>
  size_t drainRx(Deliver &&deliver)
  {
    size_t drained = 0;
    while (rxFramer.outLen > 0) {
      const size_t took = deliver(rxFramer.outBuf + rxFramer.outHead, rxFramer.outLen);
      if (!took) return drained;
      rxFramer.outHead += took;
      rxFramer.outLen -= took;
      drained += took;
      if (rxFramer.outLen == 0) rxFramer.outHead = 0;
    }
    if (rxFramer.pos != 0) return drained;
    while (rxLen) {
      const size_t contig = kRxBufBytes - rxHead;
      const size_t chunk = rxLen < contig ? rxLen : contig;
      const size_t took = deliver(rxBuf + rxHead, chunk);
      if (!took) break;
      rxHead = (rxHead + took) % kRxBufBytes;
      rxLen -= took;
      drained += took;
    }
    return drained;
  }

  bool handleVsc(uint16_t opcode, const uint8_t *params, uint8_t plen)
  {
    if (kRxBufBytes - rxLen < 16u) return false;
    uint8_t ev[16] = {};
    size_t evLen = 0;
    ev[0] = 0x04u;
    ev[1] = 0x0eu;
    ev[3] = 0x01u;
    ev[4] = uint8_t(opcode & 0xffu);
    ev[5] = uint8_t((opcode >> 8) & 0xffu);
    ev[6] = 0x00u;

    switch (opcode) {
    case 0x0c5au:
      ev[2] = 5u;
      ev[7] = 0x00u;  // Erroneous Data Reporting disabled on WCN7860
      evLen = 8u;
      break;
    case 0x0c5bu:
    case 0xfc01u:
      ev[2] = 4u;
      evLen = 7u;
      break;
    case 0xfc79u:
      ev[2] = 10u;
      ev[7] = kBcm4355ChipId;
      ev[8] = 0x01u;
      ev[9] = 0x00u;
      ev[10] = 0x01u;
      ev[11] = 0x01u;
      ev[12] = 0x00u;
      evLen = 13u;
      break;
    case 0xfc5au:
      ev[2] = 12u;
      ev[7] = kBcm4355ChipId;
      ev[8] = 0x01u;
      evLen = 15u;
      break;
    case 0xfd48u: {  // _BCM_CreateMultipleAdvInstance(LE_Address{type, addr[6]}) -> status, handle
      ev[2] = 5u;
      evLen = 8u;
      if (plen < 7u) {
        ev[6] = 0x12u;  // Invalid HCI Command Parameters
        ev[7] = 0xffu;
        break;
      }
      int found = -1;
      for (size_t i = 0; i < kMaxAdvSlots; ++i) {
        if (!advSlots[i].allocated) {
          found = int(i);
          break;
        }
      }
      if (found < 0) {
        ev[6] = 0x07u;  // Memory Capacity Exceeded
        ev[7] = 0xffu;
        break;
      }
      advSlots[found] = AdvSlot{};
      advSlots[found].allocated = true;
      advSlots[found].addrType = params[0];
      copyBytes(advSlots[found].addr, params + 1, 6u);
      ev[7] = uint8_t(found);
      break;
    }
    case 0xfd49u: {  // _BCM_RemoveMultipleAdvInstance(inst)
      ev[2] = 4u;
      evLen = 7u;
      if (plen < 1u || params[0] >= kMaxAdvSlots || !advSlots[params[0]].allocated) {
        ev[6] = 0x12u;
        break;
      }
      const uint8_t inst = params[0];
      const bool wasActive = (activeAdvSlot == int8_t(inst));
      advSlots[inst] = AdvSlot{};
      if (wasActive) {
        const int8_t next = findNextEnabledSlot(int8_t(inst));
        if (next >= 0) {
          activeAdvSlot = next;
          lastRotateMs = lastNowMs;
          enqueueSyncSlot(uint8_t(next));
        } else {
          activeAdvSlot = -1;
          enqueueDisableAdvAndRestoreHostAddr();
        }
      }
      break;
    }
    case 0xfd4au: {  // _BCM_SetMultipleAdvInstanceParams(inst, minInt16, maxInt16, advType, chanMap, txPower)
      ev[2] = 4u;
      evLen = 7u;
      if (plen < 8u || params[0] >= kMaxAdvSlots || !advSlots[params[0]].allocated) {
        ev[6] = 0x12u;
        break;
      }
      const uint8_t inst = params[0];
      AdvSlot &slot = advSlots[inst];
      slot.minInt = uint16_t(params[1]) | (uint16_t(params[2]) << 8);
      slot.maxInt = uint16_t(params[3]) | (uint16_t(params[4]) << 8);
      slot.advType = params[5];
      slot.chanMap = params[6];
      slot.txPower = params[7];
      if (slot.enabled && activeAdvSlot == int8_t(inst)) enqueueSyncSlot(inst);
      break;
    }
    case 0xfd4bu: {  // _BCM_SetMultipleAdvInstanceData(inst, len, data[31])
      ev[2] = 4u;
      evLen = 7u;
      if (plen < 2u || params[0] >= kMaxAdvSlots || !advSlots[params[0]].allocated) {
        ev[6] = 0x12u;
        break;
      }
      const uint8_t inst = params[0];
      AdvSlot &slot = advSlots[inst];
      uint8_t dlen = params[1];
      const uint8_t avail = uint8_t(plen - 2u);
      if (dlen > 31u) dlen = 31u;
      if (dlen > avail) dlen = avail;
      zeroBytes(slot.advData, 31u);
      if (dlen) copyBytes(slot.advData, params + 2, dlen);
      slot.advDataLen = dlen;
      if (slot.enabled && activeAdvSlot == int8_t(inst)) {
        if (!deferredHostActive && injLen == 0 && ctrlAdvEnabled)
          enqueueAdvData(slot);
        else
          enqueueSyncSlot(inst);
      }
      break;
    }
    case 0xfd4cu: {  // _BCM_SetMultipleScanRspInstanceData(inst, len, data[31])
      ev[2] = 4u;
      evLen = 7u;
      if (plen < 2u || params[0] >= kMaxAdvSlots || !advSlots[params[0]].allocated) {
        ev[6] = 0x12u;
        break;
      }
      const uint8_t inst = params[0];
      AdvSlot &slot = advSlots[inst];
      uint8_t dlen = params[1];
      const uint8_t avail = uint8_t(plen - 2u);
      if (dlen > 31u) dlen = 31u;
      if (dlen > avail) dlen = avail;
      zeroBytes(slot.scanRsp, 31u);
      if (dlen) copyBytes(slot.scanRsp, params + 2, dlen);
      slot.scanRspLen = dlen;
      if (slot.enabled && activeAdvSlot == int8_t(inst)) {
        if (!deferredHostActive && injLen == 0 && ctrlAdvEnabled)
          enqueueScanRspData(slot);
        else
          enqueueSyncSlot(inst);
      }
      break;
    }
    case 0xfd4du: {  // _BCM_SetMultipleAdvInstanceEnable(inst, enable, duration32, flag)
      ev[2] = 4u;
      evLen = 7u;
      if (plen < 2u || params[0] >= kMaxAdvSlots || !advSlots[params[0]].allocated) {
        ev[6] = 0x12u;
        break;
      }
      const uint8_t inst = params[0];
      const bool enable = (params[1] != 0);
      advSlots[inst].enabled = enable;
      if (enable) {
        // Duration in 10 ms units (Bluetooth Core Spec Vol 4 Part E 7.8.56); 0 means indefinite.
        const uint32_t dur = (plen >= 6u) ? (uint32_t(params[2]) | (uint32_t(params[3]) << 8) |
                                             (uint32_t(params[4]) << 16) | (uint32_t(params[5]) << 24))
                                          : 0u;
        const uint64_t durMs = uint64_t(dur) * 10u;
        advSlots[inst].expireMs = dur ? ((UINT64_MAX - lastNowMs > durMs) ? (lastNowMs + durMs) : UINT64_MAX) : 0u;
        activeAdvSlot = int8_t(inst);
        lastRotateMs = lastNowMs;
        enqueueSyncSlot(inst);
      } else {
        advSlots[inst].expireMs = 0u;
        if (activeAdvSlot == int8_t(inst)) {
          const int8_t next = findNextEnabledSlot(int8_t(inst));
          if (next >= 0) {
            activeAdvSlot = next;
            lastRotateMs = lastNowMs;
            enqueueSyncSlot(uint8_t(next));
          } else {
            activeAdvSlot = -1;
            enqueueDisableAdvAndRestoreHostAddr();
          }
        }
      }
      break;
    }
    case 0xfd4eu: {  // _BCM_UpdateMultipleAdvInstanceAddress(inst, addrType, addr[6])
      ev[2] = 4u;
      evLen = 7u;
      if (plen < 8u || params[0] >= kMaxAdvSlots || !advSlots[params[0]].allocated) {
        ev[6] = 0x12u;
        break;
      }
      const uint8_t inst = params[0];
      advSlots[inst].addrType = params[1];
      copyBytes(advSlots[inst].addr, params + 2, 6u);
      if (advSlots[inst].enabled && activeAdvSlot == int8_t(inst)) enqueueSyncSlot(inst);
      break;
    }
    default:
      recordUnknownVsc(opcode, plen);
      ev[6] = 0x01u;  // Unknown HCI Command
      ev[2] = 4u;
      evLen = 7u;
      break;
    }
    if (!enqueueRx(ev, evLen)) return false;
    ++vscCount;
    return true;
  }

  static size_t headerSize(uint8_t type)
  {
    switch (type) {
    case 0x01u:
    case 0x03u: return 4u;
    case 0x02u:
    case 0x05u: return 5u;
    default:    return 0u;
    }
  }

  static size_t frameTotal(const uint8_t *hdr)
  {
    switch (hdr[0]) {
    case 0x01u:
    case 0x03u: return 4u + size_t(hdr[3]);
    case 0x02u: return 5u + (size_t(hdr[3]) | (size_t(hdr[4]) << 8));
    case 0x05u: return 5u + ((size_t(hdr[3]) | (size_t(hdr[4]) << 8)) & 0x3fffu);
    default:    return 0u;
    }
  }

  bool popNextInjectedToTxBuf()
  {
    if (injLen == 0 || injInFlight || hostCmdInFlight != 0) return false;
    const InjCmd &cmd = injQ[injHead];
    copyBytes(txBuf, cmd.bytes, cmd.len);
    txHave = cmd.len;
    txNeed = cmd.len;
    txReady = true;
    injInFlight = true;
    injInFlightOp = cmd.opcode;
    injInFlightSetsAdv = cmd.setsAdvEnable;
    injInFlightAdvVal = cmd.advEnableVal;
    injSentMs = lastNowMs;
    injHead = (injHead + 1u) % kInjQueueCap;
    --injLen;
    return true;
  }

  // Pulls bytes from the host TX FIFO into one complete H4 frame:
  //   0 = FIFO empty or incomplete frame (or waiting on an in-flight injected command),
  //   1 = forward txBuf[0..txHave) to WCN7860,
  //   2 = intercepted VSC / Erroneous Data Reporting command (reply queued in rxBuf).
  template <class Take>
  int pullFrame(Take &&take)
  {
    if (txReady) return 1;

    // Wait for any in-flight shim-injected command to complete before issuing another command.
    if (injInFlight) return 0;

    // Drain shim-injected LE Advertising commands whenever no host command is in flight.
    if (txHave == 0 && txDiscard == 0) {
      if (popNextInjectedToTxBuf()) return 1;
      if (deferredHostActive && injLen == 0) {
        copyBytes(txBuf, deferredHostBuf, deferredHostLen);
        txHave = deferredHostLen;
        txNeed = deferredHostLen;
        deferredHostActive = false;
        deferredHostLen = 0;
        if (hostCmdInFlight < 255u) ++hostCmdInFlight;
        hostCmdSentMs = lastNowMs;
        hostRandInFlight = true;
        txReady = true;
        return 1;
      }
      if (deferredHostActive) return 0;
    }

    for (;;) {
      while (txDiscard > 0) {
        const uint32_t want = txDiscard < kTxBufBytes ? uint32_t(txDiscard) : uint32_t(kTxBufBytes);
        const size_t got = take(txBuf, want);
        txDiscard -= got;
        if (txDiscard > 0) return 0;
      }
      if (txHave == 0) {
        uint8_t type = 0;
        if (!take(&type, 1u)) return 0;
        const size_t hdr = headerSize(type);
        if (!hdr) continue;  // Drop unknown H4 indicator instead of forwarding to WCN7860.
        txBuf[0] = type;
        txHave = 1;
        txNeed = hdr;
      }
      const size_t hdr = headerSize(txBuf[0]);
      if (txHave < hdr) {
        const size_t got = take(txBuf + txHave, uint32_t(hdr - txHave));
        txHave += got;
        if (txHave < hdr) return 0;
        txNeed = frameTotal(txBuf);
        if (!txNeed || txNeed > kTxBufBytes) {
          txDiscard = txNeed > txHave ? (txNeed - txHave) : 0;
          txHave = 0;
          txNeed = 0;
          continue;  // Drain and drop oversized frame completely so payload never desyncs framing.
        }
      }
      if (txHave < txNeed) {
        const size_t got = take(txBuf + txHave, uint32_t(txNeed - txHave));
        txHave += got;
        if (txHave < txNeed) return 0;
      }
      if (txBuf[0] == 0x01u && txNeed >= 4u) {
        const uint16_t opcode = uint16_t(txBuf[1]) | (uint16_t(txBuf[2]) << 8);
        if ((opcode >> 10) == 0x3fu || opcode == 0x0c5au || opcode == 0x0c5bu) {
          if (handleVsc(opcode, txBuf + 4, txBuf[3])) {
            txHave = 0;
            txNeed = 0;
            return 2;
          }
          return 0;
        }
        sanitizeStandardCmd(opcode, txBuf + 4, txBuf[3]);
        // BT Core Spec Vol 4 Part E 7.8.4 disallows LE_Set_Random_Address (0x2005) while Legacy
        // Advertising is enabled: disable advertising first, forward 0x2005, then re-enable.
        if (opcode == 0x2005u && txNeed == 10u && advWillBeEnabled()) {
          copyBytes(deferredHostBuf, txBuf, txNeed);
          deferredHostLen = txNeed;
          deferredHostActive = true;
          reenableAfterHostRand = (activeAdvSlot >= 0 && advSlots[activeAdvSlot].allocated &&
                                   advSlots[activeAdvSlot].enabled);
          txHave = 0;
          txNeed = 0;
          clearInjQueue();
          enqueueAdvEnable(false);
          if (popNextInjectedToTxBuf()) return 1;
          return 0;
        }
        if (opcode != 0x0c35u) {
          if (hostCmdInFlight < 255u) ++hostCmdInFlight;
          hostCmdSentMs = lastNowMs;
        }
      }
      txReady = true;
      return 1;
    }
  }

  void consumeForwarded()
  {
    txHave = 0;
    txNeed = 0;
    txReady = false;
  }
};

}  // namespace pianobt
