// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for Sm8750Wifi's read-only PCIe PM probe and live transition-counter sampler (WifiBringup.h).
#include "WifiBringup.h"
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

using namespace sm8750wifi;

static int failures;
#define CHECK(c)                                                                               \
  do {                                                                                         \
    if (!(c)) {                                                                                \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                 \
      ++failures;                                                                              \
    }                                                                                          \
  } while (0)

namespace {

struct Access {
  unsigned win;
  uint32_t off;
};

struct RegModel {
  std::map<uint64_t, uint32_t> regs;
  std::vector<Access> reads, writes;

  static uint64_t key(unsigned win, uint32_t off) { return (uint64_t(win) << 32) | off; }
  void set(unsigned win, uint32_t off, uint32_t v) { regs[key(win, off)] = v; }
  uint32_t read(unsigned win, uint32_t off)
  {
    reads.push_back({win, off});
    auto it = regs.find(key(win, off));
    return it == regs.end() ? 0u : it->second;
  }
  void write(unsigned win, uint32_t off, uint32_t v, const char *)
  {
    writes.push_back({win, off});
    regs[key(win, off)] = v;
  }
  Hw hw()
  {
    Hw h;
    h.ctx = this;
    h.read = [](void *p, unsigned w, uint32_t o) { return static_cast<RegModel *>(p)->read(w, o); };
    h.write = [](void *p, unsigned w, uint32_t o, uint32_t v, const char *s) {
      static_cast<RegModel *>(p)->write(w, o, v, s);
    };
    return h;
  }
  bool readAtOrAbove(unsigned win, uint32_t minOff) const
  {
    for (const Access &a : reads)
      if (a.win == win && a.off >= minOff) return true;
    return false;
  }
  bool readWindow(unsigned win) const
  {
    for (const Access &a : reads)
      if (a.win == win) return true;
    return false;
  }
  bool readOffset(unsigned win, uint32_t off) const
  {
    for (const Access &a : reads)
      if (a.win == win && a.off == off) return true;
    return false;
  }
};

constexpr uint32_t extHeader(uint16_t id, uint8_t ver, uint16_t next)
{
  return uint32_t(id) | (uint32_t(ver) << 16) | (uint32_t(next) << 20);
}

constexpr uint32_t pcieCapHeader(uint8_t ver)
{
  return 0x10u | (uint32_t(ver) << 16);
}

static void testProbeAndLiveSample()
{
  RegModel m;
  LinkState link;
  link.expCap = 0x70;
  link.endpointCap = 0x70;

  // Root port: PCIe Cap v2 (0x70), AER (0x100) -> VSEC (0x148) -> L1SS (0x1c0).
  m.set(kWinDbi, 0x70, pcieCapHeader(2));
  m.set(kWinDbi, 0x70 + kExpLinkCap, 0x00434c12u);
  m.set(kWinDbi, 0x70 + kExpLinkCtlSta, 0x10220040u);
  m.set(kWinDbi, 0x70 + kExpDevCap2, 0x00000810u);
  m.set(kWinDbi, 0x70 + kExpDevCtl2, 0x00000400u);
  m.set(kWinDbi, 0x100, extHeader(kExtCapAer, 2, 0x148));
  m.set(kWinDbi, 0x148, extHeader(kExtCapVendor, 1, 0x1c0));
  m.set(kWinDbi, 0x1c0, extHeader(kExtCapL1ss, 1, 0));
  m.set(kWinDbi, 0x1c0 + kL1ssCap, 0x00280a1fu);
  m.set(kWinDbi, 0x1c0 + kL1ssCtl1, 0x400a0000u);
  m.set(kWinDbi, 0x1c0 + kL1ssCtl2, 0x00000028u);

  // Endpoint: PCIe Cap v2 (0x70), AER (0x100) -> VSEC (0x160) -> L1SS (0x240).
  m.set(kWinCfg, 0x70, pcieCapHeader(2));
  m.set(kWinCfg, 0x70 + kExpLinkCap, 0x00474c22u);
  m.set(kWinCfg, 0x70 + kExpLinkCtlSta, 0x10220142u);
  m.set(kWinCfg, 0x70 + kExpDevCap2, 0x00000800u);
  m.set(kWinCfg, 0x70 + kExpDevCtl2, 0x00000400u);
  m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 2, 0x160));
  m.set(kWinCfg, 0x160, extHeader(kExtCapVendor, 1, 0x240));
  m.set(kWinCfg, 0x240, extHeader(kExtCapL1ss, 1, 0));
  m.set(kWinCfg, 0x240 + kL1ssCap, 0x003c141fu);
  m.set(kWinCfg, 0x240 + kL1ssCtl1, 0x4014000fu);
  m.set(kWinCfg, 0x240 + kL1ssCtl2, 0x0000003cu);

  m.set(kWinParf, kParfPmCtrl, 0x00000010u);
  m.set(kWinParf, kParfPmStts, 0x00000001u);

  const Hw hw = m.hw();
  PciePmState caps;
  pciePmProbe(hw, link, caps);
  CHECK(caps.valid);
  CHECK(caps.parfPmCtrl == 0x00000010u && caps.parfPmStts == 0x00000001u);
  CHECK(caps.root.expCap == 0x70 && caps.root.expVer == 2 && caps.root.hasDev2);
  CHECK(caps.root.linkCap == 0x00434c12u && caps.root.linkCtlSta == 0x10220040u);
  CHECK(caps.root.devCap2 == 0x00000810u && caps.root.devCtl2 == 0x00000400u);
  CHECK(caps.root.l1ssCapOff == 0x1c0 && caps.root.l1ssCap == 0x00280a1fu);
  CHECK(caps.root.l1ssCtl1 == 0x400a0000u && caps.root.l1ssCtl2 == 0x00000028u);
  CHECK(caps.endpoint.expCap == 0x70 && caps.endpoint.expVer == 2 && caps.endpoint.hasDev2 &&
        caps.endpoint.linkCap == 0x00474c22u);
  CHECK(caps.endpoint.linkCtlSta == 0x10220142u && caps.endpoint.devCap2 == 0x00000800u);
  CHECK(caps.endpoint.l1ssCapOff == 0x240 && caps.endpoint.l1ssCap == 0x003c141fu);
  CHECK(caps.endpoint.l1ssCtl1 == 0x4014000fu && caps.endpoint.l1ssCtl2 == 0x0000003cu);
  CHECK(m.writes.empty());

  // Live counters must be read before endpoint config accesses.
  m.reads.clear();
  m.set(kWinParf, kParfLtssm, kParfLtssmEnable | kLtssmL0);
  m.set(kWinDbi, kPortDebug0, kLtssmL0);
  m.set(kWinDbi, kPortDebug1, kPortDebug1LinkUp);
  m.set(kWinDbi, 0x70 + kExpLinkCtlSta, 0x10220042u);
  m.set(kWinCfg, 0x240 + kL1ssCtl1, 0x4014000au);
  m.set(kWinMhi, kParfDebugCntL0s, 11u);
  m.set(kWinMhi, kParfDebugCntL1, 22u);
  m.set(kWinMhi, kParfDebugCntL1SubL1, 33u);
  m.set(kWinMhi, kParfDebugCntL1SubL2, 44u);
  m.set(kWinMhi, kParfDebugCntL2, 55u);

  PciePmLive live;
  pciePmSampleLive(hw, caps, live, true);
  CHECK(live.live && live.epLive && live.hasMhi);
  CHECK(live.ltssm == (kParfLtssmEnable | kLtssmL0));
  CHECK(live.debug0 == kLtssmL0 && live.debug1 == kPortDebug1LinkUp);
  CHECK(live.rootLinkCtlSta == 0x10220042u && live.epL1ssCtl1 == 0x4014000au);
  CHECK(live.cntL0s == 11u && live.cntL1 == 22u && live.cntL1Sub1 == 33u && live.cntL1Sub2 == 44u && live.cntL2 == 55u);
  CHECK(m.reads.size() >= 5);
  for (size_t i = 0; i < 5 && i < m.reads.size(); ++i) CHECK(m.reads[i].win == kWinMhi);
  CHECK(m.writes.empty());
}

static void testPcieCapVersion1SkipsDev2()
{
  RegModel m;
  m.set(kWinDbi, 0x70, pcieCapHeader(1));
  m.set(kWinDbi, 0x70 + kExpLinkCap, 0x00434c12u);
  m.set(kWinDbi, 0x70 + kExpLinkCtlSta, 0x10220040u);
  m.set(kWinDbi, 0x70 + kExpDevCap2, 0xdeadbeefu);
  m.set(kWinDbi, 0x70 + kExpDevCtl2, 0xdeadbeefu);

  PciePmEnd end;
  pciePmProbeEnd(m.hw(), kWinDbi, 0x70, kDbiExtCapLimit, end);
  CHECK(end.expCap == 0x70 && end.expVer == 1 && !end.hasDev2);
  CHECK(end.devCap2 == 0 && end.devCtl2 == 0);
  CHECK(!m.readOffset(kWinDbi, 0x70 + kExpDevCap2) && !m.readOffset(kWinDbi, 0x70 + kExpDevCtl2));
}

static void testLiveSampleLinkDownAndAllOnes()
{
  PciePmState caps;
  caps.valid = true;
  caps.root.expCap = 0x70;
  caps.root.hasDev2 = true;
  caps.endpoint.expCap = 0x70;
  caps.endpoint.hasDev2 = true;
  caps.endpoint.l1ssCapOff = 0x240;

  // Link down (debug1 == 0): must not touch endpoint config space.
  {
    RegModel m;
    m.set(kWinDbi, kPortDebug1, 0);
    PciePmLive live;
    pciePmSampleLive(m.hw(), caps, live, true);
    CHECK(live.live && !live.epLive && live.hasMhi);
    CHECK(!m.readWindow(kWinCfg));
  }
  // All-ones debug1: must report live=false and avoid endpoint reads.
  {
    RegModel m;
    m.set(kWinDbi, kPortDebug1, 0xffffffffu);
    PciePmLive live;
    pciePmSampleLive(m.hw(), caps, live, true);
    CHECK(!live.live && !live.epLive);
    CHECK(!m.readWindow(kWinCfg));
  }
  // Absent MHI window: must skip kWinMhi reads and report hasMhi=false.
  {
    RegModel m;
    m.set(kWinDbi, kPortDebug1, kPortDebug1LinkUp);
    PciePmLive live;
    pciePmSampleLive(m.hw(), caps, live, false);
    CHECK(live.live && live.epLive && !live.hasMhi);
    CHECK(!m.readWindow(kWinMhi));
  }
}

static void testRootPortDbiBoundary()
{
  // 0xf0c + 16 = 0xf1c <= 0xf1d (accepted); 0xf10 + 16 = 0xf20 > 0xf1d (rejected); 0xf20 rejected on DBI, accepted on CFG.
  {
    RegModel m;
    m.set(kWinDbi, 0x100, extHeader(kExtCapAer, 2, 0xf0c));
    m.set(kWinDbi, 0xf0c, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinDbi, uint16_t(kExtCapL1ss), kL1ssCtl2 + 4, kDbiExtCapLimit) == 0xf0c);
  }
  {
    RegModel m;
    m.set(kWinDbi, 0x100, extHeader(kExtCapAer, 2, 0xf10));
    m.set(kWinDbi, 0xf10, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinDbi, uint16_t(kExtCapL1ss), kL1ssCtl2 + 4, kDbiExtCapLimit) == 0);
  }
  {
    RegModel m;
    m.set(kWinDbi, 0x100, extHeader(kExtCapAer, 2, 0xf20));
    m.set(kWinDbi, 0xf20, extHeader(kExtCapL1ss, 1, 0));
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 2, 0xf20));
    m.set(kWinCfg, 0xf20, extHeader(kExtCapL1ss, 1, 0));
    const Hw hw = m.hw();
    CHECK(findExtCap(hw, kWinDbi, uint16_t(kExtCapL1ss), kL1ssCtl2 + 4, kDbiExtCapLimit) == 0);
    CHECK(!m.readAtOrAbove(kWinDbi, kDbiExtCapLimit));
    CHECK(findExtCap(hw, kWinCfg, uint16_t(kExtCapL1ss), kL1ssCtl2 + 4, kCfgExtCapLimit) == 0xf20);
  }
}

static void testMalformedExtCapLists()
{
  {
    RegModel m;   // self-loop
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0x100));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == 1);
  }
  {
    RegModel m;   // 2-node loop must terminate within kExtCapMaxSteps
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0x140));
    m.set(kWinCfg, 0x140, extHeader(kExtCapVendor, 1, 0x100));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == kExtCapMaxSteps);
  }
  {
    RegModel m;   // valid capability at hop 50 (> old 48 limit) must be found
    uint32_t at = 0x100;
    for (unsigned i = 0; i < 50; ++i, at += 4) m.set(kWinCfg, at, extHeader(kExtCapVendor, 1, uint16_t(at + 4)));
    m.set(kWinCfg, at, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == at);
  }
  {
    RegModel m;   // misaligned next pointer (0x142) must abort without rounding down to 0x140
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0x142));
    m.set(kWinCfg, 0x140, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == 1 && !m.readOffset(kWinCfg, 0x140));
  }
  {
    RegModel m;   // all ones terminates on first read
    m.set(kWinCfg, 0x100, 0xffffffffu);
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == 1);
  }
  {
    RegModel m;   // all zeros terminates on first read
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == 1);
  }
  {
    RegModel m;   // intermediate 4-byte header at 0xff8 still chains to valid L1SS at 0x200
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0xff8));
    m.set(kWinCfg, 0xff8, extHeader(kExtCapVendor, 1, 0x200));
    m.set(kWinCfg, 0x200, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0x200);
  }
  {
    RegModel m;   // target L1SS truncated at 0xff4 (only 12 bytes remain) returns 0
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0xff4));
    m.set(kWinCfg, 0xff4, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
  }
  {
    RegModel m;   // unaligned expCap must be rejected without touching conventional cap bytes
    PciePmEnd end;
    m.set(kWinCfg, 0x100, 0xffffffffu);
    pciePmProbeEnd(m.hw(), kWinCfg, 0x72, kCfgExtCapLimit, end);
    CHECK(end.expCap == 0 && !m.readOffset(kWinCfg, 0x72) && !m.readOffset(kWinCfg, 0x72 + kExpLinkCap));
  }
}

static void testMissingCapabilitiesClearReusedState()
{
  RegModel m;
  m.set(kWinDbi, 0x04, 0xdeadbeefu);
  m.set(kWinDbi, 0x08, 0xdeadbeefu);
  m.set(kWinDbi, 0x0c, 0xdeadbeefu);
  m.set(kWinCfg, 0x04, 0xdeadbeefu);
  m.set(kWinCfg, 0x08, 0xdeadbeefu);
  m.set(kWinCfg, 0x0c, 0xdeadbeefu);
  m.set(kWinDbi, 0x100, 0xffffffffu);
  m.set(kWinCfg, 0x100, 0);

  LinkState link;
  PciePmState caps;
  std::memset(&caps, 0xaa, sizeof caps);
  pciePmProbe(m.hw(), link, caps);
  CHECK(!caps.valid);
  CHECK(caps.root.expCap == 0 && !caps.root.hasDev2 && caps.root.l1ssCapOff == 0 && caps.root.l1ssCap == 0 &&
        caps.root.l1ssCtl1 == 0 && caps.root.l1ssCtl2 == 0);
  CHECK(caps.endpoint.expCap == 0 && !caps.endpoint.hasDev2 && caps.endpoint.l1ssCapOff == 0 &&
        caps.endpoint.l1ssCap == 0 && caps.endpoint.l1ssCtl1 == 0 && caps.endpoint.l1ssCtl2 == 0);
  CHECK(!m.readOffset(kWinDbi, 0x04) && !m.readOffset(kWinDbi, 0x08) && !m.readOffset(kWinDbi, 0x0c));
  CHECK(!m.readOffset(kWinCfg, 0x04) && !m.readOffset(kWinCfg, 0x08) && !m.readOffset(kWinCfg, 0x0c));
}

}  // namespace

int main()
{
  testProbeAndLiveSample();
  testPcieCapVersion1SkipsDev2();
  testLiveSampleLinkDownAndAllOnes();
  testRootPortDbiBoundary();
  testMalformedExtCapLists();
  testMissingCapabilitiesClearReusedState();
  if (failures) {
    std::printf("pcie_pm_host: %d failures\n", failures);
    return 1;
  }
  std::printf("pcie_pm_host: all passed\n");
  return 0;
}
