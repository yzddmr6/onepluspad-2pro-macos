// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 DPU 12.0 DSC 1.2 encoder programming for the external DisplayPort path (DSC 4 and DSC 5 in dce_2 at 0x82000).
// Built-in panel owns DSC 0..3 (dce_0 at 0x80000, dce_1 at 0x81000) and CTL0; external DP MUST NEVER touch DSC 0..3.
// Register offsets and formulas: Linux drm/msm/disp/dpu1 dpu_hw_dsc_1_2.c and dpu_encoder.c (dpu_encoder_dsc_initial_line_calc).
#pragma once
#include "DpuHw.h"
#include "Sm8750DpuOutput.h"

namespace sm8750dpu {
namespace dsc {

// DSC_MODE flags (dpu_hw_dsc.h).
constexpr uint32_t kModeSplitPanel = 1u << 0;
constexpr uint32_t kModeMultiplex  = 1u << 1;
constexpr uint32_t kModeVideo      = 1u << 2;

// Common block offset.
constexpr uint32_t kCmnMainCnf = 0x00;

// DPU_DSC_ENC register offsets (from kDscEnc[sub]).
constexpr uint32_t kEncDfCtrl           = 0x00;
constexpr uint32_t kDscMainConf         = 0x30;
constexpr uint32_t kDscPictureSize      = 0x34;
constexpr uint32_t kDscSliceSize        = 0x38;
constexpr uint32_t kDscMiscSize         = 0x3c;
constexpr uint32_t kDscHrdDelays        = 0x40;
constexpr uint32_t kDscRcScale          = 0x44;
constexpr uint32_t kDscRcScaleIncDec    = 0x48;
constexpr uint32_t kDscRcOffsets1       = 0x4c;
constexpr uint32_t kDscRcOffsets2       = 0x50;
constexpr uint32_t kDscRcOffsets3       = 0x54;
constexpr uint32_t kDscRcOffsets4       = 0x58;
constexpr uint32_t kDscFlatnessQp       = 0x5c;
constexpr uint32_t kDscRcModelSize      = 0x60;
constexpr uint32_t kDscRcConfig         = 0x64;
constexpr uint32_t kDscRcBufThresh0     = 0x68;
constexpr uint32_t kDscRcBufThresh1     = 0x6c;
constexpr uint32_t kDscRcBufThresh2     = 0x70;
constexpr uint32_t kDscRcBufThresh3     = 0x74;
constexpr uint32_t kDscRcMinQp0         = 0x78;
constexpr uint32_t kDscRcMinQp1         = 0x7c;
constexpr uint32_t kDscRcMinQp2         = 0x80;
constexpr uint32_t kDscRcMaxQp0         = 0x84;
constexpr uint32_t kDscRcMaxQp1         = 0x88;
constexpr uint32_t kDscRcMaxQp2         = 0x8c;
constexpr uint32_t kDscRcRangeBpgOff0   = 0x90;
constexpr uint32_t kDscRcRangeBpgOff1   = 0x94;
constexpr uint32_t kDscRcRangeBpgOff2   = 0x98;

// DPU_DSC_CTL register offsets (from kDscCtl[sub]).
constexpr uint32_t kCtlMux          = 0x00;   // DSC_CTL: input PINGPONG index 2:0, 0xf disabled
constexpr uint32_t kCtlCfg          = 0x04;   // DSC_CFG
constexpr uint32_t kCtl4hsMergeEn   = 0x10;   // DSC_4HS_MERGE_EN
constexpr uint32_t kCtl4hsMergeCfg  = 0x14;   // DSC_4HS_MERGE_CFG

constexpr uint32_t kPingpongNone = 0xfu;

constexpr uint64_t cmnBase(unsigned dscIdx) { return kMdp + kDscBase + kDscStride * (dscIdx / 2u); }
constexpr uint64_t encBase(unsigned dscIdx) { return cmnBase(dscIdx) + kDscEnc[dscIdx & 1u]; }
constexpr uint64_t ctlBase(unsigned dscIdx) { return cmnBase(dscIdx) + kDscCtl[dscIdx & 1u]; }

// SM8750 DSC_4 / DSC_5 have DPU_DSC_NATIVE_42x_EN (dpu_12_0_sm8750.h).
constexpr uint32_t outputBufMaxAddr(uint32_t numSoftSlice)
{
  const uint32_t n = numSoftSlice ? numSoftSlice : 1u;
  return (2400u / n) / 2u - 1u;
}

// Linux dpu_encoder.c dpu_encoder_dsc_initial_line_calc().
constexpr uint32_t initialLines(const Sm8750DpuDscConfig &cfg, uint32_t encIpWidth, uint32_t mode)
{
  if (!cfg.sliceWidth || !cfg.bitsPerPixel) return cfg.initialLines ? cfg.initialLines : 2u;
  constexpr uint32_t kMaxSsmDelay = 4u * (10u + 1u) + 48u - 1u;
  constexpr uint32_t kObDataWidth = 64u;
  const uint32_t softSlicePerEnc = encIpWidth / cfg.sliceWidth;
  const uint32_t muxWordSize = cfg.bitsPerComponent >= 12 ? 64u : 48u;
  const uint32_t bpp = cfg.bitsPerPixel >> 4;
  if (!bpp) return 2u;
  const uint32_t chunkBits = 8u * cfg.sliceChunkSize;
  const uint32_t baseHsLatency =
      uint32_t(cfg.initialXmitDelay) + 28u + 3u * (kMaxSsmDelay + 2u) * softSlicePerEnc +
      (9u * kObDataWidth + muxWordSize + bpp - 1u) / bpp + 1u;
  uint32_t extraBits = 0;
  if (((mode & kModeSplitPanel) && (mode & kModeMultiplex)) ||
      (softSlicePerEnc > 1u && kObDataWidth > bpp))
    extraBits = chunkBits;
  else
    extraBits = ((kObDataWidth - bpp) * chunkBits) >> 6;
  const uint32_t total = baseHsLatency + (extraBits + bpp - 1u) / bpp;
  return (total + cfg.sliceWidth - 1u) / cfg.sliceWidth;
}

template <class Hw>
void config(Hw &hw, unsigned dscIdx, const Sm8750DpuDscConfig &cfg, uint32_t mode, uint32_t initLines)
{
  const uint64_t cmn = cmnBase(dscIdx);
  const uint64_t enc = encBase(dscIdx);
  const uint64_t ctl = ctlBase(dscIdx);

  uint32_t data = 0;
  if (mode & kModeSplitPanel) data |= 1u << 0;
  if (mode & kModeMultiplex) data |= 1u << 1;
  uint32_t numActiveSlicePerEnc = cfg.sliceCount;
  if (mode & kModeMultiplex) numActiveSlicePerEnc = cfg.sliceCount / 2u;
  data |= (numActiveSlicePerEnc & 0x3u) << 7;
  hw.wr(cmn + kCmnMainCnf, data);

  data = initLines & 0xffu;
  if (mode & kModeVideo) data |= 1u << 9;
  data |= outputBufMaxAddr(numActiveSlicePerEnc) << 18;
  if (cfg.bitsPerComponent > 8) data |= 1u << 12;
  hw.wr(enc + kEncDfCtrl, data);

  data = (uint32_t(cfg.dscVersionMinor) & 0xfu) << 28;
  data |= uint32_t(cfg.bitsPerPixel) << 10;
  if (cfg.blockPredEnable) data |= 1u << 20;
  if (cfg.convertRgb) data |= 1u << 4;
  data |= (uint32_t(cfg.lineBufDepth) & 0xfu) << 6;
  data |= uint32_t(cfg.bitsPerComponent) & 0xfu;
  hw.wr(enc + kDscMainConf, data);

  hw.wr(enc + kDscPictureSize, (uint32_t(cfg.picWidth) & 0xffffu) | (uint32_t(cfg.picHeight) << 16));
  hw.wr(enc + kDscSliceSize, (uint32_t(cfg.sliceWidth) & 0xffffu) | (uint32_t(cfg.sliceHeight) << 16));
  hw.wr(enc + kDscMiscSize, uint32_t(cfg.sliceChunkSize) & 0xffffu);
  hw.wr(enc + kDscHrdDelays, (uint32_t(cfg.initialXmitDelay) & 0xffffu) | (uint32_t(cfg.initialDecDelay) << 16));
  hw.wr(enc + kDscRcScale, uint32_t(cfg.initialScaleValue) & 0x3fu);
  hw.wr(enc + kDscRcScaleIncDec,
        (uint32_t(cfg.scaleIncrementInterval) & 0xffffu) | ((uint32_t(cfg.scaleDecrementInterval) & 0x7ffu) << 16));
  hw.wr(enc + kDscRcOffsets1, uint32_t(cfg.firstLineBpgOffset) & 0x1fu);
  hw.wr(enc + kDscRcOffsets2, (uint32_t(cfg.nflBpgOffset) & 0xffffu) | (uint32_t(cfg.sliceBpgOffset) << 16));
  hw.wr(enc + kDscRcOffsets3, (uint32_t(cfg.initialOffset) & 0xffffu) | (uint32_t(cfg.finalOffset) << 16));
  hw.wr(enc + kDscRcOffsets4, 0u);

  const uint32_t detThreshFlatness = 2u << (cfg.bitsPerComponent > 8 ? cfg.bitsPerComponent - 8u : 0u);
  data = (uint32_t(cfg.flatnessMinQp) & 0x1fu) |
         ((uint32_t(cfg.flatnessMaxQp) & 0x1fu) << 5) |
         ((detThreshFlatness & 0xffu) << 10);
  hw.wr(enc + kDscFlatnessQp, data);

  hw.wr(enc + kDscRcModelSize, uint32_t(cfg.rcModelSize) & 0xffffu);

  data = (uint32_t(cfg.rcEdgeFactor) & 0xfu) |
         ((uint32_t(cfg.rcQuantIncrLimit0) & 0x1fu) << 8) |
         ((uint32_t(cfg.rcQuantIncrLimit1) & 0x1fu) << 13) |
         ((uint32_t(cfg.rcTgtOffsetHigh) & 0xfu) << 20) |
         ((uint32_t(cfg.rcTgtOffsetLow) & 0xfu) << 24);
  hw.wr(enc + kDscRcConfig, data);

  // DSC wrapper control (DSC_CFG).
  data = 1u << 0;   // encoder enable
  if (!cfg.convertRgb) data |= 1u << 10;
  if (cfg.bitsPerComponent == 8) data |= 1u << 11;
  if (mode & kModeSplitPanel) data |= 1u << 12;
  if (mode & kModeMultiplex) data |= 1u << 13;
  if (!(mode & kModeVideo)) data |= 1u << 17;
  hw.wr(ctl + kCtlCfg, data);

  // Clear 4HS merge explicitly (not used by 2-encoder DP DSC).
  hw.wr(ctl + kCtl4hsMergeCfg, 0u);
  hw.wr(ctl + kCtl4hsMergeEn, 0u);
}

template <class Hw>
void configThresh(Hw &hw, unsigned dscIdx, const Sm8750DpuDscConfig &cfg)
{
  const uint64_t enc = encBase(dscIdx);
  const auto &t = cfg.rcBufThresh;
  const auto &rc = cfg.rcRangeParams;

  hw.wr(enc + kDscRcBufThresh0, uint32_t(t[0]) | (uint32_t(t[1]) << 8) | (uint32_t(t[2]) << 16) | (uint32_t(t[3]) << 24));
  hw.wr(enc + kDscRcBufThresh1, uint32_t(t[4]) | (uint32_t(t[5]) << 8) | (uint32_t(t[6]) << 16) | (uint32_t(t[7]) << 24));
  hw.wr(enc + kDscRcBufThresh2, uint32_t(t[8]) | (uint32_t(t[9]) << 8) | (uint32_t(t[10]) << 16) | (uint32_t(t[11]) << 24));
  hw.wr(enc + kDscRcBufThresh3, uint32_t(t[12]) | (uint32_t(t[13]) << 8));

  auto packQp = [&](unsigned base, uint8_t Sm8750DpuDscRcRange::*field) {
    return (uint32_t(rc[base + 0].*field & 0x1fu) << 0) |
           (uint32_t(rc[base + 1].*field & 0x1fu) << 5) |
           (uint32_t(rc[base + 2].*field & 0x1fu) << 10) |
           (uint32_t(rc[base + 3].*field & 0x1fu) << 15) |
           (uint32_t(rc[base + 4].*field & 0x1fu) << 20);
  };
  auto packBpg = [&](unsigned base) {
    return (uint32_t(rc[base + 0].bpgOffset & 0x3fu) << 0) |
           (uint32_t(rc[base + 1].bpgOffset & 0x3fu) << 6) |
           (uint32_t(rc[base + 2].bpgOffset & 0x3fu) << 12) |
           (uint32_t(rc[base + 3].bpgOffset & 0x3fu) << 18) |
           (uint32_t(rc[base + 4].bpgOffset & 0x3fu) << 24);
  };

  hw.wr(enc + kDscRcMinQp0, packQp(0, &Sm8750DpuDscRcRange::minQp));
  hw.wr(enc + kDscRcMaxQp0, packQp(0, &Sm8750DpuDscRcRange::maxQp));
  hw.wr(enc + kDscRcRangeBpgOff0, packBpg(0));

  hw.wr(enc + kDscRcMinQp1, packQp(5, &Sm8750DpuDscRcRange::minQp));
  hw.wr(enc + kDscRcMaxQp1, packQp(5, &Sm8750DpuDscRcRange::maxQp));
  hw.wr(enc + kDscRcRangeBpgOff1, packBpg(5));

  hw.wr(enc + kDscRcMinQp2, packQp(10, &Sm8750DpuDscRcRange::minQp));
  hw.wr(enc + kDscRcMaxQp2, packQp(10, &Sm8750DpuDscRcRange::maxQp));
  hw.wr(enc + kDscRcRangeBpgOff2, packBpg(10));
}

template <class Hw>
void bindPingpong(Hw &hw, unsigned dscIdx, unsigned ppIdx)
{
  hw.wr(ctlBase(dscIdx) + kCtlMux, ppIdx == kPingpongNone ? kPingpongNone : (ppIdx & 0x7u));
}

template <class Hw>
void disable(Hw &hw, unsigned dscIdx)
{
  const uint64_t enc = encBase(dscIdx);
  const uint64_t ctl = ctlBase(dscIdx);
  hw.wr(ctl + kCtlCfg, 0u);
  hw.wr(enc + kEncDfCtrl, 0u);
  hw.wr(enc + kDscMainConf, 0u);
  hw.wr(ctl + kCtlMux, kPingpongNone);
}

}  // namespace dsc
}  // namespace sm8750dpu
