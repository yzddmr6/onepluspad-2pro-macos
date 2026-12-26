// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// The timings a display is offered with. No allocation or I/O.
#pragma once
#include <Sm8750DpuOutput.h>
#include "DpDsc.h"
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
  bool dsc = false;
  DpDscConfig dscCfg{};
  constexpr bool operator==(const DpExternalTiming &) const = default;
};

struct DpExternalModes {
  static constexpr size_t kMaxModes = 16;
  static constexpr uint32_t kFirstTimingId = 1000;
  size_t count = 0;
  DpExternalTiming modes[kMaxModes]{};

  constexpr uint32_t timingId(size_t index) const { return index < count ? kFirstTimingId + uint32_t(index) : 0; }
};

constexpr uint32_t kDpMaxPixelKhz = 675000;       // dp_display.c DP_MAX_PIXEL_CLK_KHZ, one pixel a clock
constexpr uint32_t kDpMaxDscPixelKhz = 1350000;   // widebus halves P0 pixel clock (<= 675 MHz)

constexpr Sm8750DpuTiming dpuTiming(const DpExternalTiming &t)
{
  const DpExternalAxis &h = t.horizontal, &v = t.vertical;
  return {h.active, h.frontPorch, h.syncWidth, h.backPorch, v.active, v.frontPorch, v.syncWidth, v.backPorch,
          t.pixelHz / 1000, !h.positiveSync, !v.positiveSync};
}

// Keep detailed timings (including the base preferred timing) before VICs, in EDID
// order within each group. Identical rasters, clocks and syncs share an ID.
// Prefer uncompressed modes when link and DPU allow; fall back to 8 bpp DSC 1.2 + FEC + widebus when the sink supports it.
inline DpExternalModes buildDpExternalModes(const EdidInfo &edid, DpLink link, DpPixelFormat format,
                                            const DpDscSinkCaps *dscSink = nullptr)
{
  DpExternalModes table;
  if (format != DpPixelFormat::Rgb8 || !validDpLink(link) || link.rateKhz > kSm8750DpMaxRateKhz ||
      edid.modeCount > EdidInfo::kMaxModes || edid.tile.multiTile()) return table;

  for (unsigned source = 0; source < 2; ++source) {
    for (size_t i = 0; i < edid.modeCount; ++i) {
      const EdidMode &mode = edid.modes[i];
      const DpTiming &t = mode.timing;
      if (unsigned(mode.vic != 0) != source || !mode.rgb) continue;

      const uint16_t hTotal = uint16_t(t.hActive + t.hBlank), vTotal = uint16_t(t.vActive + t.vBlank);
      const uint32_t pixelHz = t.pixelKhz * 1000;
      const uint32_t framePixels = uint32_t(hTotal) * vTotal;
      if (!framePixels) continue;
      const uint64_t refresh = ((uint64_t(pixelHz) << 16) + framePixels / 2) / framePixels;
      if (refresh > UINT32_MAX) continue;  // not representable in 16.16

      DpExternalTiming timing{
        {hTotal, t.hActive, t.hSyncWidth, uint16_t(t.hBlank - t.hSyncOffset - t.hSyncWidth), t.hSyncOffset, t.hSyncPositive},
        {vTotal, t.vActive, t.vSyncWidth, uint16_t(t.vBlank - t.vSyncOffset - t.vSyncWidth), t.vSyncOffset, t.vSyncPositive},
        pixelHz, uint32_t(refresh),
      };
      const Sm8750DpuTiming dpuT = dpuTiming(timing);

      const bool uncompressedOk = dpStreamFits(t, link) && t.pixelKhz <= kDpMaxPixelKhz && sm8750DpuMixers(dpuT) != 0;
      if (!uncompressedOk) {
        if (!dscSink || !dscSink->supported()) continue;
        if (t.pixelKhz > kDpMaxDscPixelKhz || !dpDscStreamFits(t, link, 8)) continue;
        const uint8_t slices = dpDscChooseSlices(t.hActive, t.pixelKhz, *dscSink);
        if (!slices) continue;
        DpDscConfig cfg{};
        if (!dpDscInit8bpc8bpp(cfg, t.hActive, t.vActive, slices, dscSink->versionMinor, dscSink->lineBufDepth,
                               dscSink->blockPredSupport))
          continue;
        if (!sm8750DpuMixers(dpuT, true, true)) continue;
        const DpDscStreamLayout layout = dpDscComputeStreamLayout(t, cfg, true);
        cfg.pclkPerLine = layout.pclkPerLine;
        timing.dsc = true;
        timing.dscCfg = cfg;
      }

      size_t index = 0;
      while (index < table.count && dpuTiming(table.modes[index]) != dpuT) ++index;
      if (index != table.count) continue;
      table.modes[table.count++] = timing;
      if (table.count == DpExternalModes::kMaxModes) return table;
    }
  }
  return table;
}

} // namespace sm8750dp
