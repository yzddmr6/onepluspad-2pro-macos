// SPDX-License-Identifier: GPL-2.0-only
// VESA DSC 1.2 rate-control parameter calculation, 128-byte PPS packing, DPCD DSC/FEC capability parsing, and Qualcomm SM8750 DP
// compressed stream layout. Algorithms and tables follow Linux drivers/gpu/drm/display/drm_dsc_helper.c and Qualcomm
// msm/dp/dp_panel.c (dp_panel_dsc_pclk_param_calc, dp_panel_dsc_prepare_pps_packet). Pure header, no allocation or I/O.
#pragma once
#include <Sm8750DpuOutput.h>
#include <stddef.h>
#include <stdint.h>
#include "DpEdid.h"

namespace sm8750dp {

using DpDscRcRange = Sm8750DpuDscRcRange;
using DpDscConfig = Sm8750DpuDscConfig;

constexpr size_t kDpDscCapBytes = 16;   // DPCD 0x060..0x06F
constexpr size_t kDpDscPpsBytes = 128;
constexpr size_t kDpDscPpsElements = 88;   // DSC_1_1_PPS_PARAMETER_SET_ELEMENTS (bytes 88..127 are 0 for RGB 4:4:4)
constexpr size_t kDpDscPpsWords = kDpDscPpsElements / 4;          // 22
constexpr size_t kDpDscParityWords = (kDpDscPpsWords / 4) + 1;    // 6

struct DpDscSinkCaps {
  bool fecCapable = false;
  bool dscSupport = false;
  uint8_t versionMajor = 0;
  uint8_t versionMinor = 0;
  uint8_t rcBufBlockSize = 0;
  uint8_t rcBufSize = 0;
  uint8_t sliceCaps1 = 0;       // DPCD 0x064
  uint8_t sliceCaps2 = 0;       // DPCD 0x06D
  uint8_t lineBufDepth = 9;     // DPCD 0x065 [3:0] + 8 (clamped)
  bool blockPredSupport = false;
  uint16_t maxSliceWidth = 0;   // DPCD 0x06C * 320
  uint8_t colorFormatCap = 0;   // DPCD 0x069 (bit 0 = RGB)
  uint8_t colorDepthCap = 0;    // DPCD 0x06A (bit 1 = 8 bpc)
  uint8_t peakThroughput0 = 0;  // DPCD 0x06B [3:0]

  constexpr bool supported() const
  {
    return fecCapable && dscSupport && versionMajor == 1 && (versionMinor == 1 || versionMinor == 2) &&
           (colorFormatCap & 0x01u) && (colorDepthCap & 0x02u);
  }
  constexpr bool supportsSlices(unsigned slices) const
  {
    switch (slices) {
      case 1: return sliceCaps1 & (1u << 0);
      case 2: return sliceCaps1 & (1u << 1);
      case 4: return sliceCaps1 & (1u << 3);
      case 6: return sliceCaps1 & (1u << 4);
      case 8: return sliceCaps1 & (1u << 5);
      case 10: return sliceCaps1 & (1u << 6);
      case 12: return sliceCaps1 & (1u << 7);
      case 16: return sliceCaps2 & (1u << 0);
      case 20: return sliceCaps2 & (1u << 1);
      case 24: return sliceCaps2 & (1u << 2);
      default: return false;
    }
  }
  constexpr bool operator==(const DpDscSinkCaps &) const = default;
};

inline bool parseDpDscSinkCaps(const uint8_t *dpcd060, size_t len, uint8_t fecCap090, DpDscSinkCaps &out)
{
  out = {};
  if (!dpcd060 || len < kDpDscCapBytes) return false;
  out.fecCapable = (fecCap090 & 0x01u) != 0;
  out.dscSupport = (dpcd060[0] & 0x01u) != 0;
  out.versionMajor = dpcd060[1] & 0x0fu;
  out.versionMinor = (dpcd060[1] >> 4) & 0x0fu;
  out.rcBufBlockSize = dpcd060[2] & 0x03u;
  out.rcBufSize = dpcd060[3];
  out.sliceCaps1 = dpcd060[4];
  const uint8_t lb = dpcd060[5] & 0x0fu;
  out.lineBufDepth = lb <= 5 ? uint8_t(lb + 8) : 13;
  out.blockPredSupport = (dpcd060[6] & 0x01u) != 0;
  out.colorFormatCap = dpcd060[9];
  out.colorDepthCap = dpcd060[10];
  out.peakThroughput0 = dpcd060[11] & 0x0fu;
  out.maxSliceWidth = uint16_t(dpcd060[12]) * 320u;
  out.sliceCaps2 = dpcd060[13];
  return out.supported();
}

// VESA DP 1.4 FEC overhead is 2.4% (effective link rate * 976 / 1000, matching Linux dp_ctrl.c).
constexpr bool dpDscStreamFits(const DpTiming &timing, DpLink link, uint8_t targetBpp = 8)
{
  if (!validDpTiming(timing) || !validDpLink(link) || timing.interlaced || !timing.separateSync) return false;
  if (timing.hSyncWidth > 0x7fff || timing.vSyncWidth > 0x7fff || !targetBpp) return false;
  const uint64_t requiredKbps = uint64_t(timing.pixelKhz) * targetBpp;
  const uint64_t linkKbps = uint64_t(link.lanes) * link.rateKhz * 8 * 976 / 1000;
  return requiredKbps <= linkKbps;
}

// Pick 4 or 2 slices for DPU 2-DSC (DSC 4 + DSC 5). 4K prefers 4 slices (960 px each) when the sink supports it.
constexpr uint8_t dpDscChooseSlices(uint16_t width, uint32_t pixelKhz, const DpDscSinkCaps &sink)
{
  if (!sink.supported() || !width) return 0;
  constexpr uint8_t kOrder4First[2] = {4, 2};
  constexpr uint8_t kOrder2First[2] = {2, 4};
  const uint8_t (&order)[2] = (width >= 3000 || pixelKhz > 680000) ? kOrder4First : kOrder2First;
  for (const uint8_t slices : order) {
    if (width % slices != 0) continue;
    if (!sink.supportsSlices(slices)) continue;
    const uint16_t sw = uint16_t(width / slices);
    if (sink.maxSliceWidth && sw > sink.maxSliceWidth) continue;
    return slices;
  }
  return 0;
}

// Choose a slice height dividing picHeight cleanly (Qualcomm dp_panel.c prefers 108, then 16, 12, ...).
constexpr uint16_t dpDscChooseSliceHeight(uint16_t height)
{
  constexpr uint16_t kHeights[] = {108, 16, 12, 24, 32, 40, 48, 60, 72, 90, 8, 4, 2, 1};
  for (const uint16_t h : kHeights)
    if (h <= height && height % h == 0) return h;
  return 0;
}

// drm_dsc_compute_rc_parameters (drivers/gpu/drm/display/drm_dsc_helper.c) for 8 bpc RGB, 8 bpp.
inline bool dpDscComputeRcParams(DpDscConfig &cfg)
{
  if (!cfg.picWidth || !cfg.picHeight || !cfg.sliceWidth || !cfg.sliceHeight || !cfg.sliceCount) return false;
  if (cfg.bitsPerComponent != 8 || cfg.bitsPerPixel != (8u << 4)) return false;

  constexpr uint16_t kBufThresh[14] = {
    896, 1792, 2688, 3584, 4480, 5376, 6272, 6720, 7168, 7616, 7744, 7872, 8000, 8064
  };
  constexpr DpDscRcRange kRanges8bpc8bpp[15] = {
    {0, 4, 2},   {0, 4, 0},   {1, 5, 0},   {1, 6, -2},  {3, 7, -4},
    {3, 7, -6},  {3, 7, -8},  {3, 8, -8},  {3, 9, -8},  {3, 10, -10},
    {5, 11, -10},{5, 12, -12},{5, 13, -12},{7, 13, -12},{13, 15, -12},
  };

  cfg.rcModelSize = 8192;
  cfg.rcEdgeFactor = 6;
  cfg.rcTgtOffsetHigh = 3;
  cfg.rcTgtOffsetLow = 3;
  cfg.muxWordSize = 48;
  cfg.initialXmitDelay = 512;
  cfg.firstLineBpgOffset = 12;
  cfg.initialOffset = 6144;
  cfg.flatnessMinQp = 3;
  cfg.flatnessMaxQp = 12;
  cfg.rcQuantIncrLimit0 = 11;
  cfg.rcQuantIncrLimit1 = 11;
  for (size_t i = 0; i < 14; ++i) cfg.rcBufThresh[i] = uint8_t(kBufThresh[i] >> 6);
  for (size_t i = 0; i < 15; ++i) cfg.rcRangeParams[i] = kRanges8bpc8bpp[i];

  // drm_dsc_initial_scale_value
  cfg.initialScaleValue = uint8_t((8u * cfg.rcModelSize) / (cfg.rcModelSize - cfg.initialOffset));

  const uint32_t groupsPerLine = (cfg.sliceWidth + 2u) / 3u;
  cfg.sliceChunkSize = uint16_t(((uint32_t(cfg.sliceWidth) * cfg.bitsPerPixel) + (8u * 16u - 1u)) / (8u * 16u));

  uint32_t numExtraMuxBits = cfg.convertRgb
    ? 3u * (cfg.muxWordSize + (4u * cfg.bitsPerComponent + 4u) - 2u)
    : 3u * cfg.muxWordSize + (4u * cfg.bitsPerComponent + 4u) + 2u * (4u * cfg.bitsPerComponent) - 2u;
  const uint32_t sliceBits = 8u * cfg.sliceChunkSize * cfg.sliceHeight;
  while (numExtraMuxBits > 0 && ((sliceBits - numExtraMuxBits) % cfg.muxWordSize) != 0) --numExtraMuxBits;

  if (groupsPerLine < uint32_t(cfg.initialScaleValue) - 8u)
    cfg.initialScaleValue = uint8_t(groupsPerLine + 8u);

  if (cfg.initialScaleValue > 8u)
    cfg.scaleDecrementInterval = uint16_t(groupsPerLine / (cfg.initialScaleValue - 8u));
  else
    cfg.scaleDecrementInterval = 4095u;

  const uint32_t finalOffset = cfg.rcModelSize - (uint32_t(cfg.initialXmitDelay) * cfg.bitsPerPixel + 8u) / 16u + numExtraMuxBits;
  if (finalOffset >= cfg.rcModelSize) return false;
  cfg.finalOffset = uint16_t(finalOffset);

  const uint32_t finalScale = (uint32_t(cfg.rcModelSize) * 8u) / (cfg.rcModelSize - cfg.finalOffset);
  if (cfg.sliceHeight > 1)
    cfg.nflBpgOffset = uint16_t(((uint32_t(cfg.firstLineBpgOffset) << 11) + (cfg.sliceHeight - 2u)) / (cfg.sliceHeight - 1u));
  else
    cfg.nflBpgOffset = 0;

  const uint32_t groupsTotal = groupsPerLine * cfg.sliceHeight;
  cfg.sliceBpgOffset = uint16_t((((uint32_t(cfg.rcModelSize - cfg.initialOffset) + numExtraMuxBits) << 11) + groupsTotal - 1u) /
                                groupsTotal);

  if (finalScale > 9u)
    cfg.scaleIncrementInterval = uint16_t((uint32_t(cfg.finalOffset) << 11) /
                                          ((uint32_t(cfg.nflBpgOffset) + cfg.sliceBpgOffset) * (finalScale - 9u)));
  else
    cfg.scaleIncrementInterval = 0;

  const uint32_t rbsMin = uint32_t(cfg.rcModelSize - cfg.initialOffset) +
                          (uint32_t(cfg.initialXmitDelay) * cfg.bitsPerPixel + 15u) / 16u +
                          groupsPerLine * cfg.firstLineBpgOffset;
  const uint32_t hrdDelay = (rbsMin * 16u + cfg.bitsPerPixel - 1u) / cfg.bitsPerPixel;
  if (hrdDelay < cfg.initialXmitDelay) return false;
  cfg.initialDecDelay = uint16_t(hrdDelay - cfg.initialXmitDelay);
  return true;
}

inline bool dpDscInit8bpc8bpp(DpDscConfig &cfg, uint16_t width, uint16_t height, uint8_t sliceCount,
                              uint8_t versionMinor = 2, uint8_t lineBufDepth = 9, bool blockPred = true)
{
  cfg = {};
  if (!width || !height || !sliceCount || width % sliceCount != 0) return false;
  const uint16_t sliceHeight = dpDscChooseSliceHeight(height);
  if (!sliceHeight) return false;
  cfg.enabled = true;
  cfg.widebus = true;
  cfg.dscVersionMajor = 1;
  cfg.dscVersionMinor = versionMinor == 1 ? 1 : 2;
  cfg.bitsPerComponent = 8;
  cfg.bitsPerPixel = 8u << 4;
  cfg.picWidth = width;
  cfg.picHeight = height;
  cfg.sliceCount = sliceCount;
  cfg.sliceWidth = uint16_t(width / sliceCount);
  cfg.sliceHeight = sliceHeight;
  cfg.blockPredEnable = blockPred;
  cfg.convertRgb = true;
  cfg.lineBufDepth = lineBufDepth < 8 ? 8 : (lineBufDepth > 13 ? 13 : lineBufDepth);
  cfg.initialLines = 2;
  if (!dpDscComputeRcParams(cfg)) return false;
  const uint32_t bytesPerLine = uint32_t(cfg.sliceChunkSize) * cfg.sliceCount;
  const uint32_t bytesPerClk = cfg.widebus ? 6u : 3u;
  const uint32_t pclks = (bytesPerLine + bytesPerClk - 1u) / bytesPerClk;
  cfg.pclkPerLine = pclks > 0 ? pclks - 1u : 0u;
  return true;
}

// VESA DSC 1.2 Table 4-1 / Linux drm_dsc_pps_payload_pack (big-endian 16-bit fields).
inline void dpDscPackPps(const DpDscConfig &cfg, uint8_t pps[kDpDscPpsBytes])
{
  for (size_t i = 0; i < kDpDscPpsBytes; ++i) pps[i] = 0;
  auto putBe16 = [pps](size_t off, uint16_t v) {
    pps[off] = uint8_t(v >> 8);
    pps[off + 1] = uint8_t(v & 0xffu);
  };

  pps[0] = uint8_t((cfg.dscVersionMajor << 4) | (cfg.dscVersionMinor & 0x0fu));
  pps[3] = uint8_t((cfg.bitsPerComponent << 4) | (cfg.lineBufDepth & 0x0fu));
  pps[4] = uint8_t(((cfg.bitsPerPixel >> 8) & 0x03u) |
                   (cfg.convertRgb ? 0x10u : 0u) |
                   (cfg.blockPredEnable ? 0x20u : 0u));
  pps[5] = uint8_t(cfg.bitsPerPixel & 0xffu);
  putBe16(6, cfg.picHeight);
  putBe16(8, cfg.picWidth);
  putBe16(10, cfg.sliceHeight);
  putBe16(12, cfg.sliceWidth);
  putBe16(14, cfg.sliceChunkSize);
  pps[16] = uint8_t((cfg.initialXmitDelay >> 8) & 0x03u);
  pps[17] = uint8_t(cfg.initialXmitDelay & 0xffu);
  putBe16(18, cfg.initialDecDelay);
  pps[21] = cfg.initialScaleValue;
  putBe16(22, cfg.scaleIncrementInterval);
  pps[24] = uint8_t((cfg.scaleDecrementInterval >> 8) & 0x0fu);
  pps[25] = uint8_t(cfg.scaleDecrementInterval & 0xffu);
  pps[27] = cfg.firstLineBpgOffset;
  putBe16(28, cfg.nflBpgOffset);
  putBe16(30, cfg.sliceBpgOffset);
  putBe16(32, cfg.initialOffset);
  putBe16(34, cfg.finalOffset);
  pps[36] = cfg.flatnessMinQp;
  pps[37] = cfg.flatnessMaxQp;
  putBe16(38, cfg.rcModelSize);
  pps[40] = cfg.rcEdgeFactor;
  pps[41] = cfg.rcQuantIncrLimit0;
  pps[42] = cfg.rcQuantIncrLimit1;
  pps[43] = uint8_t((cfg.rcTgtOffsetLow & 0x0fu) | ((cfg.rcTgtOffsetHigh & 0x0fu) << 4));
  for (size_t i = 0; i < 14; ++i) pps[44 + i] = cfg.rcBufThresh[i];
  for (size_t i = 0; i < 15; ++i) {
    const uint16_t word = uint16_t((uint16_t(cfg.rcRangeParams[i].minQp & 0x1fu) << 11) |
                                   (uint16_t(cfg.rcRangeParams[i].maxQp & 0x1fu) << 6) |
                                   uint16_t(cfg.rcRangeParams[i].bpgOffset & 0x3fu));
    putBe16(58 + 2 * i, word);
  }
}

// Qualcomm dp_header_get_parity(u32 data) for 32-bit PPS words (qcom_dp_catalog.h).
constexpr uint8_t dpDscWordParity(uint32_t data)
{
  unsigned x0 = 0, x1 = 0;
  const unsigned nibbles = data > 0xffu ? 8u : 2u;
  for (unsigned i = 0; i < nibbles; ++i) {
    const unsigned c = ((data >> (i * 4u)) & 0x0fu) ^ x1;
    const unsigned top = c >> 3;
    x1 = x0 ^ ((c ^ (c << 1) ^ (top * 3u)) & 0x0fu);
    x0 = ((c << 1) & 0x0fu) ^ (top * 3u);
  }
  return uint8_t(x1 | (x0 << 4));
}

struct DpDscStreamLayout {
  uint32_t dscByteCount = 0;
  uint32_t bytesPerPkt = 0;
  uint32_t slicePerPkt = 0;
  uint32_t eolByteNum = 0;
  uint32_t pclkPerLine = 0;     // programmed into MMSS_DP_DSC_DTO_COUNT (already decremented by 1 per Qualcomm dp_panel.c)
  uint32_t dtoN = 1;
  uint32_t dtoD = 3;
  uint32_t beInLane = 10;       // SST: 10
  uint32_t initialLines = 2;
  uint32_t ppsWords[kDpDscPpsWords]{};
  uint32_t parityWords[kDpDscParityWords]{};
};

// Qualcomm dp_panel_dsc_pclk_param_calc + dp_panel_dsc_prepare_pps_packet (qcom_dp_panel.c).
inline DpDscStreamLayout dpDscComputeStreamLayout(const DpTiming &timing, const DpDscConfig &cfg, bool widebus)
{
  DpDscStreamLayout out{};
  if (!cfg.enabled || !cfg.sliceWidth || !cfg.sliceCount) return out;

  const uint32_t intfWidth = timing.hActive;
  const uint32_t slicePerIntf = (intfWidth + cfg.sliceWidth - 1u) / cfg.sliceWidth;
  const uint32_t slicePerPkt = slicePerIntf;
  const uint32_t tgtBpp = cfg.bitsPerPixel >> 4;
  const uint32_t srcBpp = uint32_t(cfg.bitsPerComponent) * 3u;
  const uint32_t dscByteCount = (intfWidth * tgtBpp + slicePerPkt * 8u - 1u) / (slicePerPkt * 8u);
  const uint32_t bytesPerLine = dscByteCount * slicePerIntf;
  const uint32_t alignedBytes = bytesPerLine % 3u ? bytesPerLine + (3u - bytesPerLine % 3u) : bytesPerLine;

  out.dscByteCount = dscByteCount;
  out.slicePerPkt = slicePerPkt;
  out.bytesPerPkt = bytesPerLine;
  out.eolByteNum = alignedBytes - bytesPerLine;

  // Widebus transfers 6 bytes (2 pixels * 3B) per clock; non-widebus transfers 3 bytes per clock.
  const uint32_t bytesPerClk = widebus ? 6u : 3u;
  const uint32_t pclks = (bytesPerLine + bytesPerClk - 1u) / bytesPerClk;
  out.pclkPerLine = pclks > 0 ? pclks - 1u : 0u;

  if (tgtBpp == 8 && srcBpp == 24) {
    out.dtoN = 1;
    out.dtoD = 3;
  } else if (tgtBpp == 12 && srcBpp == 24) {
    out.dtoN = 1;
    out.dtoD = 2;
  }
  out.beInLane = 10;
  out.initialLines = cfg.initialLines ? cfg.initialLines : 2u;

  uint8_t pps[kDpDscPpsBytes]{};
  dpDscPackPps(cfg, pps);
  uint8_t parity[kDpDscParityWords * 4]{};
  for (size_t i = 0; i < kDpDscPpsWords; ++i) {
    const size_t idx = i * 4;
    out.ppsWords[i] = uint32_t(pps[idx]) | (uint32_t(pps[idx + 1]) << 8) |
                      (uint32_t(pps[idx + 2]) << 16) | (uint32_t(pps[idx + 3]) << 24);
    parity[i] = dpDscWordParity(out.ppsWords[i]);
  }
  for (size_t i = 0; i < kDpDscParityWords; ++i) {
    const size_t idx = i * 4;
    out.parityWords[i] = uint32_t(parity[idx]) | (uint32_t(parity[idx + 1]) << 8) |
                         (uint32_t(parity[idx + 2]) << 16) | (uint32_t(parity[idx + 3]) << 24);
  }
  return out;
}

}  // namespace sm8750dp
