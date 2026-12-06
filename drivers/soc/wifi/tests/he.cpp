// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "WifiSta.h"
#include "WifiDp.h"
#include "WifiLink.h"
#include <vector>
#include <cassert>
#include <cstring>

using namespace pianowifi;

// All fixed command sizes below exclude the 4-byte WMI tag/length header.
// Wire expectations are from the WCN7860 Linux driver, commit
// 7f8d6bedde479a01f4a05d6d0581b43c7fd20a01, ath12k/wmi.h.
static_assert(kWmiPeerAssocWords * 4 == 244 && kWmiVdevStartWords * 4 == 112);
static_assert(kWmiChannelWords * 4 == 24);
static_assert(kDpTxBuffers + 1 == kDpTxCompEntries && kDpTxCompEntries == kDpTclEntries);

static void firmware()
{
  uint8_t msg[512]{};
  WmiWriter w;
  wmiBegin(w, msg, sizeof msg, 0);
  assert(wmiStruct(w, kWmiTagServiceReadyEvent, 32));
  auto *bitmap = wmiStruct(w, kWmiTagArrayUint32, 32);
  wmiPut(bitmap, 3, 4);  // would indicate 98 with the wrong (dense) layout
  WmiServiceReady caps;
  assert(wmiParseServiceReady(caps, msg + 4, w.length - 4) && caps.axBitmapSeen && !caps.ax);
  wmiPut(bitmap, 24, 4);
  assert(wmiParseServiceReady(caps, msg + 4, w.length - 4) && caps.ax);
}

using Bytes = std::vector<uint8_t>;

static void tlv(Bytes &out, unsigned tag, const Bytes &body)
{
  const auto i = out.size();
  out.resize(i + 4);
  wmiPut(out.data() + i, 0, (tag << 16) | unsigned(body.size()));
  out.insert(out.end(), body.begin(), body.end());
}

static Bytes words(std::initializer_list<uint32_t> values)
{
  Bytes b(values.size() * 4);
  unsigned i = 0;
  for (auto v : values) wmiPut(b.data(), i++, v);
  return b;
}

// Single logical pdev, two physical radios. Follow the SM8750 fw-api EXT
// table and the target Linux ABI. These field values are controlled inputs.
struct ExtEvent {
  unsigned preferred = 5, declaredModes = 2;
  Bytes high = Bytes(59 * 4), low = Bytes(59 * 4);
  bool duplicate = false, secondHigh = false;
  uint32_t halLow = 4900, halHigh = 7125;

  ExtEvent()
  {
    wmiPut(high.data(), 1, 0x12340002); // link id above the pdev id
    wmiPut(high.data(), 2, 1);
    wmiPut(high.data(), 3, 32);
    wmiPut(high.data(), 4, 2);
    wmiPut(high.data(), 14, 9); // WMI_CHAN_WIDTH_320; HE advertises 80/160 only
    wmiPut(high.data(), 18, 0xff0c07);
    wmiPut(high.data(), 19, 0xfffafff6); // NSS2 up to 9 at 80, up to 11 at 160
    wmiPut(high.data(), 20, 12);
    wmiPut(high.data(), 21, 12);
    wmiPut(high.data(), 25, 12);
    wmiPut(high.data(), 26, 0x00800000);
    wmiPut(high.data(), 39, 1);
    wmiPut(high.data(), 40, 1);
    wmiPut(high.data(), 51, 0x1211);
    wmiPut(high.data(), 56, 4900);
    wmiPut(high.data(), 57, 7125);
    wmiPut(high.data(), 58, 5);
    wmiPut(low.data(), 1, 1);
    wmiPut(low.data(), 4, 1);
  }

  Bytes encode() const
  {
    Bytes out, modes, macs, regs;
    tlv(out, 0x1ac, Bytes(19 * 4));
    tlv(out, 0x212, words({declaredModes,0}));
    tlv(modes, 0x211, words({0,1,0}));
    tlv(modes, 0x211, words({preferred,3,0x10000005}));
    tlv(out, 0x12, modes);
    tlv(macs, 0x210, low);
    auto b = high;
    wmiPut(b.data(), 0, preferred);
    tlv(macs, 0x210, b);
    b = secondHigh ? high : low;
    wmiPut(b.data(), 0, preferred);
    wmiPut(b.data(), 1, 1);
    wmiPut(b.data(), 2, duplicate ? 1 : 0);
    tlv(macs, 0x210, b);
    tlv(out, 0x12, macs);
    tlv(out, 0x214, words({2}));
    tlv(regs, 0x213, words({1,0,0,0x11,0x22,0x1f80d,0,0,halLow,halHigh}));
    tlv(regs, 0x213, words({0,0,0,7,8,9,2300,2500,0,0}));
    tlv(out, 0x12, regs);
    tlv(out, 0x12, {}); // unused chainmask groups do not supply MAC/PHYs
    tlv(out, 0x12, {});
    return out;
  }
};

static void extFirmware()
{
  ExtEvent f;
  Link link;
  link.step = kLinkCapability;
  link.endpoint = 2;
  link.htc.ep[2].used = true;
  Bytes captured;
  link.options.extCtx = &captured;
  link.options.extBytes = [](void *ctx, uint32_t, const uint8_t *p, uint32_t n) {
    static_cast<Bytes *>(ctx)->assign(p, p + n);
  };
  auto send = [&](unsigned id, const Bytes &b) {
    Bytes frame(8 + 4 + b.size() + 4);
    wmiPut(frame.data(), 0, 2 | (kHtcFlagTrailerPresent << kHtcHdrFlagsShift) | (unsigned(frame.size()-8) << 16));
    wmiPut(frame.data(), 1, 4);
    wmiPut(frame.data(), 2, id);
    std::memcpy(frame.data()+12, b.data(), b.size());
    linkReceive(link, frame.data(), unsigned(frame.size()), 10);
    assert(captured == b); // excludes HTC, WMI identifier and credit trailer
  };
  auto parse = [&] { send(0x4009, f.encode()); };
  const auto &c = link.caps;
  parse();
  assert(link.macConfigSeen && link.extEvents == 1 && !std::strcmp(c.ext.reason, "ok"));
  assert(c.ext.bytes == f.encode().size() && c.ext.tlvs == 8 && c.ext.heads[0] == 0x01ac004c);
  assert(c.topology.modeRows == 2 && c.topology.macRows == 3 && c.topology.regRows == 2);
  assert(c.topology.candidates == 1 && c.radio.mode == 5 && c.radio.pdev == 2 && c.radio.phyId == 1);
  assert(c.regCapsSeen && c.regCap1 == 0x11 && c.regCap2 == 0x22 && c.regModes == 0x1f80d);
  assert(c.radio.caps.seen && c.radio.mac5Ext == 0x1211 && c.radio.caps.mac[0] == 1);
  assert(c.radio.maxWidth == 9 && c.radio.mcs == 0xfffafff6 && c.radio.caps.rx[0] == 0xfff6);
  assert(c.radio.caps.tx[1] == 0xfffa && c.radio.caps.ppeBytes == 2 && c.radio.caps.ppe[1] == 2);
  assert(c.radio.covers(5250,160) && !c.radio.covers(4880,80));

  Bytes ext2, fixed(52), eht;
  wmiPut(fixed.data(), 0, 0x12d);
  wmiPut(fixed.data(), 8, 0xb7);
  tlv(ext2, 0x334, fixed);
  tlv(ext2, 0x12, {});
  tlv(ext2, 0x12, {});
  tlv(eht, 0x36f, Bytes(64 * 4));
  tlv(ext2, 0x12, eht);
  send(0x4022, ext2);
  assert(c.ext2.bytes == ext2.size() && c.ext2MacSeen && c.ext2MacRows == 1);
  assert(c.ext2RegDb == 0x12d && c.ext2Mac[0] == 0xb7 && c.radio.mode == 5);
  ext2.pop_back();
  send(0x4022, ext2);
  assert(!c.ext2MacSeen && !c.ext2RegDb && !std::strcmp(c.ext2.reason,"truncated_tlv") && c.radio.caps.seen);

  // The command was DBS in both cases. Isolate the width enum from the
  // preferred-mode mismatch using an explicitly advertised DBS profile.
  f.preferred = 1;
  parse();
  assert(c.radio.caps.seen && c.radio.mode == 1 && c.radio.maxWidth == 9);
  wmiPut(f.high.data(),14,3);
  parse();
  assert(c.radio.caps.seen && c.radio.mode == 1 && c.radio.maxWidth == 3);
  f.preferred = 5;
  parse();
  assert(c.radio.caps.seen && c.radio.mode == 5 && c.radio.maxWidth == 3);
  f.secondHigh = true;
  parse();
  assert(c.topology.candidates == 2 && c.radio.caps.seen && c.radio.phyId == 1);
  f.secondHigh = false;
  wmiPut(f.high.data(), 58, 1); // half NSS for 160
  parse();
  assert(c.radio.caps.tx[1] == 0xfffe);
  wmiPut(f.high.data(), 14, 5); // narrow 5 MHz enum, not a wide channel
  parse();
  assert(!c.radio.caps.seen && c.regCapsSeen && !std::strcmp(c.ext.reason,"width"));
  wmiPut(f.high.data(), 14, 3);
  wmiPut(f.high.data(), 3, 0);
  parse();
  assert(!c.radio.caps.seen && c.regCapsSeen && c.radio.mac5 && !std::strcmp(c.ext.reason,"no_ax_flag"));
  wmiPut(f.high.data(), 3, 32);
  wmiPut(f.high.data(), 19, 0xffffffff);
  parse();
  assert(!c.radio.caps.seen && c.radio.mcs == 0xffffffff && !std::strcmp(c.ext.reason,"mcs80"));
  wmiPut(f.high.data(), 19, 0xfffafff6);
  wmiPut(f.high.data(), 39, 0x10);
  parse();
  assert(!c.radio.caps.seen && !std::strcmp(c.ext.reason,"ppe"));
  wmiPut(f.high.data(), 39, 1);
  f.high.resize(52 * 4); // earlier EXT has no NSS ratio, preserve HE80
  parse();
  assert(c.radio.caps.seen && c.radio.caps.rx[0] == 0xfff6 && !(c.radio.caps.phy[0] & kHe160Width));
  // A device advertising only the SINGLE capability profile still uses
  // the independent DBS operating command in the single-pdev boot sequence.
  Bytes only, modeRows, macRows, regRows;
  tlv(only, 0x1ac, Bytes(19 * 4));
  tlv(only, 0x212, words({1,0}));
  tlv(modeRows, 0x211, words({0,1,0}));
  tlv(only, 0x12, modeRows);
  Bytes single = f.high;
  wmiPut(single.data(), 0, 0);
  wmiPut(single.data(), 1, 1);
  wmiPut(single.data(), 2, 0);
  tlv(macRows, 0x210, single);
  tlv(only, 0x12, macRows);
  tlv(only, 0x214, words({1}));
  tlv(regRows, 0x213, words({0,0,0,7,8,9,2300,2500,4900,7125}));
  tlv(only, 0x12, regRows);
  send(0x4009, only);
  assert(c.radio.caps.seen && c.radio.mode == 0 && c.regCapsSeen && c.regModes == 9);
  // Legacy DBS index 0 and EXT mode ID 0 coincide. Only our successful
  // SET_HW_MODE may confirm operation, even with a single EXT mode.
  assert(c.topology.modeRows == 1 && c.defaultHwMode == 0 && c.dbsHwModes == 0);
  link.options.pre = 0;
  link.hwModeAnswered = true;
  assert(!linkStationRadio(link));
  link.options.pre = kPreHwMode;
  assert(!linkStationRadio(link));
  link.hwModeSent = true;
  link.hwModeAnswered = false;
  assert(!linkStationRadio(link));
  link.hwModeAnswered = true;
  link.hwModeStatus = 1;
  assert(!linkStationRadio(link));
  link.hwModeStatus = 0;
  assert(linkStationRadio(link) == &c.radio);
  link.options.pre = 0;
  assert(!linkStationRadio(link));
  f.duplicate = true;
  parse();
  assert(!c.radio.caps.seen && !c.regCapsSeen && !std::strcmp(c.ext.reason,"mac_phy_id"));
  f.duplicate = false;
  f.declaredModes++;
  parse();
  assert(!c.radio.caps.seen && !std::strcmp(c.ext.reason,"mode_count"));
  f.declaredModes--;
  auto broken = f.encode();
  broken.pop_back();
  send(0x4009, broken);
  assert(!c.radio.caps.seen && !c.regCapsSeen && !std::strcmp(c.ext.reason,"truncated_tlv"));
}

// Read the production VDEV_START channel after parsing both PHY tables.
static void frequencyLimits(const ScanEntry &ap, const RegDomain &reg)
{
  ExtEvent evt;
  Link link;
  link.options.pre = kPreHwMode;
  link.hwModeSent = link.hwModeAnswered = link.caps.ax = true;
  Sta s;
  s.env.reg = &reg;
  s.choice.net = ap;
  s.choice.freq = 5220;
  s.choice.band5 = true;
  s.options.phy = kPhyHe160;
  s.options.flags |= kStaFlagRadarOk;
  auto parse = [&] {
    const auto payload = evt.encode();
    wmiParseHeExt(link.caps, payload.data(), unsigned(payload.size()));
    s.env.radio = linkStationRadio(link);
    s.env.ax = link.caps.ax;
    s.outLength = 0;
  };
  auto start = [&](unsigned mode, unsigned center1, unsigned center2) {
    parse();
    assert(stadetail::postVdevStart(s, 0) && wmiEventId(s.out, s.outLength) == kWmiCmdVdevStart);
    uint32_t length = 0;
    const auto *ch = wmiFind(s.out + 4, s.outLength - 4, kWmiTagChannel, &length);
    assert(ch && length == 24 && wmiGet(ch, 0) == 5220);
    assert((wmiGet(ch, 3) & kWmiChanInfoModeMask) == mode);
    assert(wmiGet(ch, 1) == center1 && wmiGet(ch, 2) == center2);
  };
  start(kHe160Mode, 5210, 5250);
  evt.halHigh = 5240;
  start(kHe80Mode, 5210, 0);
  const auto &radio = link.caps.radio;
  assert(radio.halRange.low == 4900 && radio.halRange.high == 5240 && radio.macRange.high == 7125);
  wmiPut(evt.high.data(), 57, 5240);
  start(kHe80Mode, 5210, 0);
  evt.halHigh = 7125;
  start(kHe80Mode, 5210, 0);
  wmiPut(evt.high.data(), 57, 7125);
  evt.halLow = 5181; // excludes the first 20 MHz center of the primary 80
  start(kWmiModeHt40, 5230, 0);
  evt.halHigh = 5220;
  link.caps.ax = false;
  start(kWmiModeHt20, 5220, 0); // range also constrains non-HE fallback
  evt.halHigh = 5219;
  parse();
  assert(!stadetail::postVdevStart(s, 0) && s.outLength == 0);
  evt.halLow = 5240; // inverted nonzero HAL pair disables every center
  parse();
  assert(!stadetail::postVdevStart(s, 0) && s.outLength == 0);
  link.caps.ax = true;
  evt.halLow = 0;
  start(kHe160Mode, 5210, 5250);
  assert(radio.halRange.low == 0 && radio.halRange.high == 5219);
  evt.halLow = 5955;
  evt.halHigh = 0;
  start(kHe160Mode, 5210, 5250);
  assert(radio.halRange.low == 5955 && radio.halRange.high == 0);
  evt.halLow = 4900;
  evt.halHigh = 7125;
  link.options.pre = 0;
  start(kWmiModeVht80, 5210, 0);
  link.options.pre = kPreHwMode;

  evt.high.resize(57 * 4); // word 56 is present, word 57 and the ratio are absent
  wmiPut(evt.high.data(), 56, 5955);
  start(kWmiModeVht80, 5210, 0);
  assert(!s.env.radio && link.caps.topology.candidates == 0 && !std::strcmp(link.caps.ext.reason, "no_5g"));
  wmiPut(evt.high.data(), 56, 5180);
  start(kHe80Mode, 5210, 0);
  assert(radio.macRange.low == 5180 && radio.macRange.high == 0);
  wmiPut(evt.high.data(), 56, 5181);
  start(kWmiModeHt40, 5230, 0);
}

static void association()
{
  uint8_t beacon[256]{}, *p = beacon + 36;
  beacon[0] = kDot11SubtypeBeacon;
  auto ie = [&](uint8_t id, unsigned size) {
    *p++ = id;
    *p++ = uint8_t(size);
    p += size;
    return p - size;
  };
  ie(kDot11ElementHtCap, 26)[0] = 2;
  auto *ht = ie(kDot11ElementHtOperation, 22);
  ht[0] = 44; ht[1] = 5;
  auto *vht = ie(kDot11ElementVhtCap, 12);
  vht[4] = vht[8] = 0xfa;
  vht[5] = vht[9] = 0xff;
  auto *vop = ie(kDot11ElementVhtOperation, 5);
  vop[0] = 1; vop[1] = 42; vop[2] = 50;
  const uint8_t wmm[] = {0, 0x50, 0xf2, 2, 0};
  std::memcpy(ie(kDot11ElementVendor, 5), wmm, 5);
  HeCaps local;
  local.seen = true;
  local.phy[0] = kHe160Width | kHe80Width;
  local.rx[0] = local.tx[0] = local.rx[1] = local.tx[1] = 0xfffa;
  HeCaps peer = local;
  peer.mac[0] = 1;
  peer.mac[5] = 0x40;
  peer.rx[1] = 0xfffd; // MCS 0-9, one RX stream on the 160 MHz segment
  peer.phy[6] = 0x80;
  peer.ppeBytes = 2;
  peer.ppe[0] = 0x88; peer.ppe[1] = 2;
  auto *cap = ie(kHeExtension, heIeSize(peer));
  heWriteCap(cap, peer);
  auto *op = ie(kHeExtension, 7);
  op[0] = kHeOperation; op[1] = 7; op[4] = 3;
  op[5] = 0xfc; op[6] = 0xff;
  ScanEntry ap;
  bool probe = false;
  assert(wmiParseBeacon(ap, beacon, unsigned(p - beacon), probe) && !probe && ap.he.seen && ap.heOp.seen);
  HeCaps truncated;
  for (unsigned i = 0; i < heIeSize(peer); ++i) assert(!heParseCap(truncated, cap, i));
  op[2] = 0x40; // optional VHT operation truncated
  HeOperation partial;
  assert(!heParseOp(partial, op, 7));
  RegDomain reg;
  reg.seen = true; reg.maxBw5 = 160; reg.ruleCount = 2;
  reg.rule[0] = RegRule{5150,5250,80,23,0};
  reg.rule[1] = RegRule{5250,5330,80,20,kRegRuleFlagRadar};
  frequencyLimits(ap, reg);
  auto choose = [&](unsigned wish, bool radar = true) {
    RegChannel limits;
    auto c = phyChoose(ap, wish, 2, true, 5220);
    phyChooseHe(c, ap, wish, 5220, &local, &reg, radar, limits);
    if (c.kind == kPhyHe160) assert(limits.passive && limits.powerDbm == 20);
    return c;
  };
  auto c = choose(kPhyHe160);
  assert(c.kind == kPhyHe160 && c.nss == 2 && c.wideNss == 1 && c.peerHe.rx[1] == 0xfffd);
  assert(c.centerFreq == 5210 && c.wideCenter == 5250);
  assert(choose(kPhyHe160, false).kind == kPhyHe80 && choose(kPhyHe80).wideCenter == 0);
  reg.rule[1].flags |= 1u << 8;
  assert(choose(kPhyHe160).kind == kPhyHe80);
  reg.phyBitmap = 32;
  assert(choose(kPhyHe160).kind == kPhyVht);
  reg.phyBitmap = 0;
  ap.he.seen = false;
  assert(choose(kPhyHe160).kind == kPhyVht);
  ap.vhtOpSeen = false;
  assert(choose(kPhyHe160).kind == kPhyHt);

  uint8_t buf[768]{}, addr[6]{}, name[] = {'A'};
  AssocRequest req;
  req.net = &ap; req.ssid = name; req.ssidLength = 1;
  req.own = req.bssid = addr; req.he = &local; req.band5 = true;
  auto length = dot11BuildAssocRequest(buf, sizeof buf, req);
  assert(length > 28 && !dot11BuildAssocRequest(buf, length - 1, req));
  unsigned pos = 28;
  while (pos + 2 <= length && buf[pos] != kHeExtension) pos += 2 + buf[pos + 1];
  HeCaps station;
  assert(pos + 2 < length && heParseCap(station, buf + pos + 2, buf[pos + 1]));
  assert(station.tx[1] == local.tx[1] && station.mac[0] == 0);

  WmiWriter w;
  VdevStart v;
  v.mode = c.phyMode; v.freq = 5220; v.centerFreq = c.centerFreq; v.wideCenter = c.wideCenter;
  v.heOps = 0x03000007;
  assert(assocBuildVdevStart(w, buf, sizeof buf, v));
  uint32_t n = 0;
  auto *cmd = wmiFind(buf + 4, w.length - 4, kWmiTagVdevStartCmd, &n);
  assert(cmd && n == 112 && wmiGet(cmd, 20) == 0x03000007);
  auto *ch = wmiFind(buf + 4, w.length - 4, kWmiTagChannel, &n);
  assert(ch && n == 24 && wmiGet(ch, 0) == 5220 && wmiGet(ch, 1) == 5210 && wmiGet(ch, 2) == 5250);
  assert(wmiGet(ch, 3) == (20 | (1u << 17)));
  PeerAssoc a;
  a.he = &c.peerHe; a.heOps = v.heOps; a.wideNss = c.wideNss; a.phyMode = c.phyMode;
  a.htRateCount = 1; a.htFlags = c.peerFlags; a.qos = true;
  assert(assocBuildPeerAssoc(w, buf, sizeof buf, a));
  cmd = wmiFind(buf + 4, w.length - 4, kWmiTagPeerAssocCmd, &n);
  assert(cmd && n == 244 && wmiGet(cmd, 19) == 0x80000000 && wmiGet(cmd, 14) == 20);
  assert((wmiGet(cmd, 5) & 0x40000400) == 0x40000400);
  assert(wmiGet(cmd, 22) == 5 && wmiGet(cmd, 30) == 1 && wmiGet(cmd, 31) == 7);
  assert(wmiGet(cmd, 32) == 12 && wmiGet(cmd, 35) == 2 && wmiGet(cmd, 36) == 0x4000);
  auto *maps = wmiFind(buf + 4, w.length - 4, kWmiTagArrayStruct, &n);
  assert(maps && n == 24 && wmiGet(maps, 0) == 0x02850008 && wmiGet(maps, 3) == 0x02850008);
  assert(wmiGet(maps, 1) == 0xfffa && wmiGet(maps, 4) == 0xfffd && wmiGet(maps, 5) == 0xfffa);
}

int main()
{
  firmware();
  extFirmware();
  association();
}
