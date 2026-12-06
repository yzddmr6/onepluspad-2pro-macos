// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "ErhaiBtHciShim.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using pianobt::ErhaiBtHciShim;

struct Fifo {
  std::vector<uint8_t> bytes;
  size_t pos = 0;

  void push(const uint8_t *p, size_t n) { bytes.insert(bytes.end(), p, p + n); }
  void push(std::initializer_list<uint8_t> il) { bytes.insert(bytes.end(), il.begin(), il.end()); }

  uint32_t take(uint8_t *out, uint32_t max)
  {
    const size_t avail = bytes.size() - pos;
    const size_t n = avail < max ? avail : max;
    if (n) {
      std::memcpy(out, bytes.data() + pos, n);
      pos += n;
    }
    return uint32_t(n);
  }
};

static void drainAllTx(ErhaiBtHciShim &shim, Fifo &txIn, std::vector<std::vector<uint8_t>> &forwarded,
                       std::vector<uint8_t> &shimRx)
{
  for (;;) {
    const int action = shim.pullFrame([&](uint8_t *dst, uint32_t max) { return txIn.take(dst, max); });
    if (action == 0) break;
    if (action == 2) {
      shim.drainRx([&](const uint8_t *p, size_t n) {
        shimRx.insert(shimRx.end(), p, p + n);
        return n;
      });
      continue;
    }
    assert(action == 1);
    forwarded.emplace_back(shim.txBuf, shim.txBuf + shim.txHave);
    shim.consumeForwarded();
  }
}

static void testVscAndRxFramerAcrossSessions()
{
  ErhaiBtHciShim shim;
  shim.resetController();

  Fifo txIn;
  txIn.push({0x01, 0x03, 0x0c, 0x00});              // HCI_Reset -> forwarded
  txIn.push({0x01, 0x79, 0xfc, 0x00});              // Broadcom verbose config -> 0x85
  txIn.push({0x01, 0x5a, 0x0c, 0x00});              // Read_Default_Erroneous_Data_Reporting -> 0x00 (disabled)
  txIn.push({0x01, 0x5b, 0x0c, 0x01, 0x01});        // Write_Default_Erroneous_Data_Reporting -> 0x00
  txIn.push({0x01, 0x5a, 0xfc, 0x00});              // Broadcom extended config -> 0x85
  txIn.push({0x01, 0x01, 0xfc, 0x06, 1, 2, 3, 4, 5, 6});  // Broadcom Write_BD_ADDR -> 0x00
  txIn.push({0x01, 0x2e, 0xfc, 0x00});              // Broadcom Download_Minidriver -> 0x01 Unknown Command
  txIn.push({0x01, 0x01, 0x10, 0x00});              // Read_Local_Version_Information -> forwarded

  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);

  assert(toCtrl.size() == 2);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x03, 0x0c, 0x00}));
  assert((toCtrl[1] == std::vector<uint8_t>{0x01, 0x01, 0x10, 0x00}));
  assert(shim.vscCount == 6);

  const std::vector<uint8_t> expectedVsc = {
      0x04, 0x0e, 0x0a, 0x01, 0x79, 0xfc, 0x00, 0x85, 0x01, 0x00, 0x01, 0x01, 0x00,
      0x04, 0x0e, 0x05, 0x01, 0x5a, 0x0c, 0x00, 0x00,
      0x04, 0x0e, 0x04, 0x01, 0x5b, 0x0c, 0x00,
      0x04, 0x0e, 0x0c, 0x01, 0x5a, 0xfc, 0x00, 0x85, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x04, 0x0e, 0x04, 0x01, 0x01, 0xfc, 0x00,
      0x04, 0x0e, 0x04, 0x01, 0x2e, 0xfc, 0x01,
  };
  assert(toHost == expectedVsc);

  // Read_Local_Version_Information (0x1001) passes WCN7860's real 0x7fab LMP_Subversion unchanged.
  const uint8_t wcnVersionReply[15] = {
      0x04, 0x0e, 0x0c, 0x01, 0x01, 0x10, 0x00,
      0x0e, 0x00, 0x00, 0x0e, 0x1d, 0x00, 0xab, 0x7f,
  };
  std::vector<uint8_t> verOut;
  shim.forwardRealRx(wcnVersionReply, sizeof(wcnVersionReply), [&](const uint8_t *p, size_t n) {
    verOut.insert(verOut.end(), p, p + n);
    return n;
  });
  assert(verOut.size() == sizeof(wcnVersionReply));
  assert(std::memcmp(verOut.data(), wcnVersionReply, sizeof(wcnVersionReply)) == 0);

  // Read_Local_Supported_Commands (0x1002) split across resetSession() (BlueTool close -> bluetoothd open),
  // followed by an ACL packet embedding a look-alike 0x1002 Command Complete that must stay untouched.
  std::vector<uint8_t> rxStream(71, 0x00);
  rxStream[0] = 0x04;
  rxStream[1] = 0x0e;
  rxStream[2] = 0x44;
  rxStream[3] = 0x01;
  rxStream[4] = 0x02;
  rxStream[5] = 0x10;
  rxStream[6] = 0x00;
  rxStream[25] = 0x83;
  std::vector<uint8_t> fakeAcl(5 + 71, 0x00);
  fakeAcl[0] = 0x02;
  fakeAcl[1] = 0x40;
  fakeAcl[2] = 0x20;
  fakeAcl[3] = 71;
  std::memcpy(fakeAcl.data() + 5, rxStream.data(), 71);
  rxStream.insert(rxStream.end(), fakeAcl.begin(), fakeAcl.end());

  std::vector<uint8_t> out;
  shim.forwardRealRx(rxStream.data(), 5, [&](const uint8_t *p, size_t n) {
    out.insert(out.end(), p, p + n);
    return n;
  });
  shim.resetSession();  // Must NOT reset rxFramer mid-packet.
  for (size_t i = 5; i < rxStream.size(); ++i) {
    shim.forwardRealRx(rxStream.data() + i, 1, [&](const uint8_t *p, size_t n) {
      out.insert(out.end(), p, p + n);
      return n;
    });
  }
  assert(out.size() == rxStream.size());
  assert(out[25] == 0x8fu);
  assert(std::memcmp(out.data() + 71, fakeAcl.data(), fakeAcl.size()) == 0);
}

static void testLeOwnAddressSanitization()
{
  ErhaiBtHciShim shim;
  shim.resetController();

  Fifo txIn;
  txIn.push({0x01, 0x0b, 0x20, 0x07, 0x01, 0x10, 0x00, 0x10, 0x00, 0x01, 0x00});  // 0x200b oat[5] 1 -> 0
  txIn.push({0x01, 0x0c, 0x20, 0x02, 0x02, 0x03});                                // 0x200c clamp -> 1, 1
  txIn.push({0x01, 0x41, 0x20, 0x03, 0x03, 0x00, 0x01});                          // 0x2041 oat[0] 3 -> 2

  std::vector<uint8_t> adv2006 = {0x01, 0x06, 0x20, 0x0f};
  adv2006.resize(4 + 15, 0x00);
  adv2006[4 + 5] = 0x01;
  txIn.push(adv2006.data(), adv2006.size());                                      // 0x2006 oat[5] 1 -> 0

  std::vector<uint8_t> conn200d = {0x01, 0x0d, 0x20, 0x19};
  conn200d.resize(4 + 25, 0x00);
  conn200d[4 + 12] = 0x03;
  txIn.push(conn200d.data(), conn200d.size());                                    // 0x200d oat[12] 3 -> 2

  std::vector<uint8_t> extConn2043 = {0x01, 0x43, 0x20, 0x0a};
  extConn2043.resize(4 + 10, 0x00);
  extConn2043[4 + 1] = 0x01;
  txIn.push(extConn2043.data(), extConn2043.size());                              // 0x2043 oat[1] 1 -> 0

  // 0x2036 (hci_cp_le_set_ext_adv_params): own_addr_type is params[10]; tx_power (params[19]) must NOT be modified.
  txIn.push({0x01, 0x35, 0x20, 0x07, 0x02, 0xc1, 0x11, 0x22, 0x33, 0x44, 0xc5});
  std::vector<uint8_t> extAdvSet2 = {0x01, 0x36, 0x20, 0x19};
  extAdvSet2.resize(4 + 25, 0x00);
  extAdvSet2[4 + 0] = 0x02;
  extAdvSet2[4 + 10] = 0x01;  // own_addr_type = random
  extAdvSet2[4 + 19] = 0x03;  // tx_power = +3 dBm (odd bit 0 must stay untouched!)
  txIn.push(extAdvSet2.data(), extAdvSet2.size());

  std::vector<uint8_t> extAdvSet1 = extAdvSet2;
  extAdvSet1[4 + 0] = 0x01;   // set 1 has no random address yet
  txIn.push(extAdvSet1.data(), extAdvSet1.size());

  // Remove set 2 (0x203c): set 2 now strips params[10] 1 -> 0 while keeping params[19] == 0x03.
  txIn.push({0x01, 0x3c, 0x20, 0x01, 0x02});
  txIn.push(extAdvSet2.data(), extAdvSet2.size());

  // Global random address (0x2005) enables random oat; HCI_Reset (0x0c03) clears it.
  txIn.push({0x01, 0x05, 0x20, 0x06, 0xd0, 0x01, 0x02, 0x03, 0x04, 0xd5});
  txIn.push({0x01, 0x0b, 0x20, 0x07, 0x01, 0x10, 0x00, 0x10, 0x00, 0x01, 0x00});
  txIn.push({0x01, 0x03, 0x0c, 0x00});
  txIn.push({0x01, 0x0b, 0x20, 0x07, 0x01, 0x10, 0x00, 0x10, 0x00, 0x01, 0x00});

  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);

  assert(toHost.empty());
  assert(toCtrl.size() == 15);
  assert(toCtrl[0][4 + 5] == 0x00);
  assert(toCtrl[1][4 + 0] == 0x01 && toCtrl[1][4 + 1] == 0x01);
  assert(toCtrl[2][4 + 0] == 0x02);
  assert(toCtrl[3][4 + 5] == 0x00);
  assert(toCtrl[4][4 + 12] == 0x02);
  assert(toCtrl[5][4 + 1] == 0x00);
  assert(toCtrl[7][4 + 10] == 0x01 && toCtrl[7][4 + 19] == 0x03);
  assert(toCtrl[8][4 + 10] == 0x00 && toCtrl[8][4 + 19] == 0x03);
  assert(toCtrl[10][4 + 10] == 0x00 && toCtrl[10][4 + 19] == 0x03);
  assert(toCtrl[12][4 + 5] == 0x01);
  assert(toCtrl[14][4 + 5] == 0x00);
}

static void testOversizedUnknownDropAndA2dpReassembly()
{
  ErhaiBtHciShim shim;
  shim.resetController();

  // 1. Unknown H4 indicator bytes (0x00, 0x04, 0xff) must be dropped, never forwarded.
  Fifo txIn;
  txIn.push({0x00, 0x04, 0xff, 0x01, 0x03, 0x0c, 0x00});
  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 1);
  assert((toCtrl[0] == std::vector<uint8_t>{0x01, 0x03, 0x0c, 0x00}));
  assert(toHost.empty());

  // 2. Oversized 4000-byte ISO packet (0x05) embedding fake HCI_Reset and fake 0xfc79 commands in its payload,
  // followed by an oversized 3000-byte ACL packet (0x02), followed by a real 1029-byte A2DP ACL packet.
  std::vector<uint8_t> bigIso(5 + 4000, 0xaa);
  bigIso[0] = 0x05;
  bigIso[1] = 0x10;
  bigIso[2] = 0x00;
  bigIso[3] = 0xa0;
  bigIso[4] = 0x0f;  // 4000 bytes LE
  const uint8_t embeddedCmds[] = {0x01, 0x03, 0x0c, 0x00, 0x01, 0x79, 0xfc, 0x00};
  std::memcpy(bigIso.data() + 17, embeddedCmds, sizeof(embeddedCmds));

  std::vector<uint8_t> bigAcl(5 + 3000, 0x55);
  bigAcl[0] = 0x02;
  bigAcl[1] = 0x0b;
  bigAcl[2] = 0x20;
  bigAcl[3] = 0xb8;
  bigAcl[4] = 0x0b;  // 3000 bytes LE
  std::memcpy(bigAcl.data() + 9, embeddedCmds, sizeof(embeddedCmds));

  std::vector<uint8_t> a2dp(5 + 1024);
  a2dp[0] = 0x02;
  a2dp[1] = 0x0b;
  a2dp[2] = 0x20;
  a2dp[3] = 0x00;
  a2dp[4] = 0x04;  // 1024 bytes LE
  for (size_t i = 0; i < 1024; ++i) a2dp[5 + i] = uint8_t((i * 37u + 11u) & 0xffu);

  std::vector<uint8_t> stream;
  stream.insert(stream.end(), bigIso.begin(), bigIso.end());
  stream.insert(stream.end(), bigAcl.begin(), bigAcl.end());
  stream.insert(stream.end(), a2dp.begin(), a2dp.end());

  toCtrl.clear();
  for (size_t off = 0; off < stream.size();) {
    const size_t step = (stream.size() - off) < 23 ? (stream.size() - off) : 23;
    txIn.push(stream.data() + off, step);
    off += step;
    drainAllTx(shim, txIn, toCtrl, toHost);
  }
  assert(toHost.empty());
  assert(shim.vscCount == 0);
  assert(toCtrl.size() == 1);
  assert(toCtrl[0] == a2dp);

  // 3. Partial write before client close is discarded cleanly by resetSession().
  txIn.push({0x01, 0x03});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(shim.txPending());
  shim.resetSession();
  assert(!shim.txPending());
  txIn.push({0x01, 0x03, 0x0c, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2);
  assert((toCtrl[1] == std::vector<uint8_t>{0x01, 0x03, 0x0c, 0x00}));
}

static void testHfpScoVscRoutingAndFraming()
{
  ErhaiBtHciShim shim;
  shim.resetController();

  // 1. Wave 5A live-captured Apple/Broadcom VSCs must ALL stay Unknown HCI Command (0x01),
  // never blindly ACKed as 0x00 (PatchRAM 0xfc2e/0xfc4c/0xfc4e, HW filters 0xfce9/0xfd47, etc.).
  struct LiveVsc { uint16_t op; uint8_t plen; };
  const LiveVsc liveUnknowns[] = {
      {0xfc2eu, 0}, {0xfc4cu, 36}, {0xfc4eu, 4}, {0xff5eu, 4},
      {0xfd3cu, 8}, {0xfce9u, 14}, {0xfce2u, 8}, {0xfd47u, 3},
  };
  Fifo txIn;
  for (const auto &v : liveUnknowns) {
    std::vector<uint8_t> cmd(4 + v.plen, 0x11);
    cmd[0] = 0x01; cmd[1] = uint8_t(v.op & 0xffu); cmd[2] = uint8_t(v.op >> 8); cmd[3] = v.plen;
    txIn.push(cmd.data(), cmd.size());
  }
  std::vector<std::vector<uint8_t>> toCtrl;
  std::vector<uint8_t> toHost;
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.empty());
  assert(toHost.size() == 8u * 7u);
  for (size_t i = 0; i < 8u; ++i) {
    const uint8_t *ev = toHost.data() + i * 7u;
    assert(ev[0] == 0x04 && ev[1] == 0x0e && ev[2] == 0x04 && ev[3] == 0x01);
    assert(ev[4] == uint8_t(liveUnknowns[i].op & 0xffu) && ev[5] == uint8_t(liveUnknowns[i].op >> 8));
    assert(ev[6] == 0x01u);  // Unknown HCI Command
  }

  // 2. Documented Broadcom SCO/WBS VSCs (0xfc1c/0xfc1e/0xfc7e): valid lengths return 0x00, bad lengths return 0x12.
  toHost.clear();
  txIn.push({0x01, 0x1c, 0xfc, 0x05, 0x01, 0x02, 0x00, 0x00, 0x00});  // valid Write_SCO_PCM_INT_Param
  txIn.push({0x01, 0x1c, 0xfc, 0x03, 0x01, 0x02, 0x00});              // bad len -> 0x12
  txIn.push({0x01, 0x1e, 0xfc, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00});  // valid Write_PCM_Data_Format
  txIn.push({0x01, 0x1e, 0xfc, 0x04, 0x00, 0x00, 0x00, 0x00});        // bad len -> 0x12
  txIn.push({0x01, 0x7e, 0xfc, 0x03, 0x01, 0x02, 0x00});              // valid Enable_WBS (mSBC on)
  txIn.push({0x01, 0x7e, 0xfc, 0x00});                                // bad len -> 0x12
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.empty() && toHost.size() == 6u * 7u);
  const uint8_t expSt[6] = {0x00, 0x12, 0x00, 0x12, 0x00, 0x12};
  for (size_t i = 0; i < 6u; ++i) assert(toHost[i * 7u + 6u] == expSt[i]);
  assert(shim.scoPcmRoutingReq == 0x01u && shim.wbsEnabled);

  // 3. Enhanced_Setup_Synchronous_Connection (0x043d, 59 B) and Enhanced_Accept (0x043e, 63 B):
  // rewrite Broadcom PCM data path (0x01) -> 0x00 (HCI) and zero PCM/transport-unit bytes while preserving mSBC coding.
  std::vector<uint8_t> setup(4 + 59, 0x00);
  setup[0] = 0x01; setup[1] = 0x3d; setup[2] = 0x04; setup[3] = 59;
  setup[4 + 10] = 0x03;  // tx_coding_format.id = Transparent (mSBC)
  setup[4 + 15] = 0x03;  // rx_coding_format.id = Transparent (mSBC)
  setup[4 + 32] = 0x03;  // in_coding_format.id = Transparent
  setup[4 + 37] = 0x03;  // out_coding_format.id = Transparent
  setup[4 + 46] = 0x02; setup[4 + 47] = 0x02;  // PCM data format
  setup[4 + 48] = 0x03; setup[4 + 49] = 0x03;  // PCM MSB pos
  setup[4 + 50] = 0x01; setup[4 + 51] = 0x01;  // in/out_data_path = PCM -> must become 0x00
  setup[4 + 52] = 0x10; setup[4 + 53] = 0x10;  // transport unit size -> must become 0x00
  setup[4 + 54] = 0x0d; setup[4 + 58] = 0x02;  // max_latency=13 ms, retrans_effort=2 (preserved)

  std::vector<uint8_t> accept(4 + 63, 0x00);
  accept[0] = 0x01; accept[1] = 0x3e; accept[2] = 0x04; accept[3] = 63;
  accept[4 + 14] = 0x02;  // CVSD
  accept[4 + 54] = 0x02; accept[4 + 55] = 0xff;  // in=vendor(->0x00), out=0xff Audio Test (preserved)
  accept[4 + 56] = 0x08; accept[4 + 57] = 0x08;

  txIn.push(setup.data(), setup.size());
  txIn.push(accept.data(), accept.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(toCtrl.size() == 2);
  assert(shim.scoPathRewrites == 3u);
  assert(toCtrl[0][4 + 10] == 0x03 && toCtrl[0][4 + 15] == 0x03 && toCtrl[0][4 + 32] == 0x03 && toCtrl[0][4 + 37] == 0x03);
  assert(toCtrl[0][4 + 46] == 0x00 && toCtrl[0][4 + 47] == 0x00 && toCtrl[0][4 + 48] == 0x00 && toCtrl[0][4 + 49] == 0x00);
  assert(toCtrl[0][4 + 50] == 0x00 && toCtrl[0][4 + 51] == 0x00 && toCtrl[0][4 + 52] == 0x00 && toCtrl[0][4 + 53] == 0x00);
  assert(toCtrl[0][4 + 54] == 0x0d && toCtrl[0][4 + 58] == 0x02);
  assert(toCtrl[1][4 + 14] == 0x02 && toCtrl[1][4 + 54] == 0x00 && toCtrl[1][4 + 56] == 0x00);
  assert(toCtrl[1][4 + 55] == 0xff && toCtrl[1][4 + 57] == 0x08);

  // 4. Read_Buffer_Size (0x1005) RX learns SCO MTU (60 B); H4 0x03 TX drops empty/oversized frames cleanly,
  // forwards valid 60 B eSCO frames intact, and RX 0x03 passes through RxFramer without corruption.
  const uint8_t bufSizeEv[14] = {
      0x04, 0x0e, 0x0b, 0x01, 0x05, 0x10, 0x00,
      0xfd, 0x03,  // ACL len = 1021
      60u,         // SCO MTU = 60 bytes
      0x08, 0x00,  // ACL pkts = 8
      0x08, 0x00,  // SCO pkts = 8
  };
  std::vector<uint8_t> rxOut;
  shim.forwardRealRx(bufSizeEv, sizeof(bufSizeEv), [&](const uint8_t *p, size_t n) {
    rxOut.insert(rxOut.end(), p, p + n);
    return n;
  });
  assert(shim.scoMtu == 60u && rxOut.size() == sizeof(bufSizeEv));

  std::vector<uint8_t> scoEmpty = {0x03, 0x01, 0x00, 0x00};
  std::vector<uint8_t> scoTooBig(4 + 61, 0xee);
  scoTooBig[0] = 0x03; scoTooBig[1] = 0x01; scoTooBig[2] = 0x00; scoTooBig[3] = 61;
  std::vector<uint8_t> scoValid(4 + 60, 0x5a);
  scoValid[0] = 0x03; scoValid[1] = 0x01; scoValid[2] = 0x00; scoValid[3] = 60;
  toCtrl.clear();
  txIn.push(scoEmpty.data(), scoEmpty.size());
  txIn.push(scoTooBig.data(), scoTooBig.size());
  txIn.push(scoValid.data(), scoValid.size());
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(shim.scoDroppedTx == 2u && toCtrl.size() == 1u && toCtrl[0] == scoValid);

  // RX H4 SCO 0x03 frame passes cleanly byte-by-byte through RxFramer.
  rxOut.clear();
  for (uint8_t b : scoValid) {
    shim.forwardRealRx(&b, 1, [&](const uint8_t *p, size_t n) { rxOut.push_back(*p); return n; });
  }
  assert(rxOut == scoValid);

  // HCI_Reset clears learned scoMtu and WBS state.
  txIn.push({0x01, 0x03, 0x0c, 0x00});
  drainAllTx(shim, txIn, toCtrl, toHost);
  assert(shim.scoMtu == 0u && !shim.wbsEnabled);
}

}  // namespace

int main()
{
  testVscAndRxFramerAcrossSessions();
  testLeOwnAddressSanitization();
  testOversizedUnknownDropAndA2dpReassembly();
  testHfpScoVscRoutingAndFraming();
  std::puts("hci_shim: Broadcom VSCs, continuous RX framer, LE address sanitization, HFP/SCO routing, oversized drop and A2DP MTU PASS");
  return 0;
}
