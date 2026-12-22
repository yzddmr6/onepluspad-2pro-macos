// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// D6 timings for a future IOAV/WindowServer publisher. No allocation or I/O.
#pragma once
#include "DpLinkTrain.h"

namespace sm8750dp {

enum class DpPixelFormat : uint8_t { Rgb8, Rgb10, Ycbcr420 };

struct DpExternalAxis {
  uint16_t total, active, syncWidth, backPorch, frontPorch;
  bool positiveSync;
  constexpr bool operator==(const DpExternalAxis &) const = default;
};

struct DpExternalTiming {
  DpExternalAxis horizontal, vertical;
  uint32_t pixelHz, refresh16_16;
  constexpr bool operator==(const DpExternalTiming &) const = default;
};

struct DpExternalModes {
  static constexpr size_t kMaxModes = 16;
  static constexpr uint32_t kFirstTimingId = 1000;
  size_t count = 0;
  DpExternalTiming modes[kMaxModes]{};

  constexpr uint32_t timingId(size_t index) const { return index < count ? kFirstTimingId + uint32_t(index) : 0; }
};

// The timing element IDs the external NativeGopDisplay publishes (DpExt.h kTimings) and the DP side selects
// by. They are explicit, not EDID-order indices: the monitor's EDID lists 60 Hz first, but 1000 stays the
// default 120 Hz mode fix5 ran. 1000 = 120 Hz, 1001 = 100 Hz, 1002 = 60 Hz.
constexpr uint32_t kTimingId120Hz = 1000, kTimingId100Hz = 1001, kTimingId60Hz = 1002;
constexpr uint32_t kDefaultTimingId = kTimingId120Hz;
constexpr bool validDpTimingId(uint32_t id)
{
  return id == kTimingId120Hz || id == kTimingId100Hz || id == kTimingId60Hz;
}
constexpr uint32_t dpTimingRefreshHz(uint32_t id)
{
  return id == kTimingId120Hz ? 120u : id == kTimingId100Hz ? 100u : id == kTimingId60Hz ? 60u : 0u;
}

// Linux's pixel clock bound (DP_MAX_PIXEL_CLK_KHZ 675000 per clock, two pixels a clock on the SM8750 wide bus) lies
// above anything 8 bpc RGB fits on HBR3 x4, so the link budget alone admits a mode.
static_assert(uint64_t(kDpHbr3Khz) * 4 * 8 * kDpTuMaxValidSymbols / (kDpRgb8BitsPerPixel * kDpTuSize) <= 2 * 675000);

// Keep detailed timings (including the base preferred timing) before VICs, in EDID
// order within each group. Identical rasters, clocks and syncs share an ID.
inline DpExternalModes buildDpExternalModes(const EdidInfo &edid, DpLink link, DpPixelFormat format)
{
  DpExternalModes table;
  if (format != DpPixelFormat::Rgb8 || !validDpLink(link) || link.rateKhz > kSm8750DpMaxRateKhz ||
      edid.modeCount > EdidInfo::kMaxModes || edid.tile.multiTile()) return table;

  for (unsigned source = 0; source < 2; ++source) {
    for (size_t i = 0; i < edid.modeCount; ++i) {
      const EdidMode &mode = edid.modes[i];
      const DpTiming &t = mode.timing;
      if (unsigned(mode.vic != 0) != source || !mode.rgb) continue;
      DpMsaTu stream;
      if (!computeDpMsaTu(t, link, stream)) continue;

      const uint32_t pixelHz = t.pixelKhz * 1000;
      const uint32_t framePixels = uint32_t(stream.hTotal) * stream.vTotal;
      const uint64_t refresh = ((uint64_t(pixelHz) << 16) + framePixels / 2) / framePixels;
      if (refresh > UINT32_MAX) continue;  // not representable in 16.16
      const DpExternalTiming timing{
        {stream.hTotal, t.hActive, t.hSyncWidth, uint16_t(stream.hStart - t.hSyncWidth), t.hSyncOffset, t.hSyncPositive},
        {stream.vTotal, t.vActive, t.vSyncWidth, uint16_t(stream.vStart - t.vSyncWidth), t.vSyncOffset, t.vSyncPositive},
        pixelHz, uint32_t(refresh),
      };
      size_t index = 0;
      while (index < table.count && table.modes[index] != timing) ++index;
      if (index != table.count) continue;
      table.modes[table.count++] = timing;
      if (table.count == DpExternalModes::kMaxModes) return table;
    }
  }
  return table;
}

} // namespace sm8750dp
