// SPDX-License-Identifier: BSD-2-Clause-Patent
// 4-LM dual-split DPU 12.0 hardware cursor plane (DMA4 on LM0+LM1, DMA5 on LM2+LM3, stage 6).
// Register facts: Linux drm/msm/disp/dpu1/{catalog/dpu_12_0_sm8750.h,dpu_hw_lm.c,dpu_hw_mdss.h,dpu_hw_sspp.c,dpu_crtc.c}.
#pragma once
#include <stdint.h>
#include "DpuSurvey.h"

namespace sm8750dpu {
namespace cursor {

constexpr unsigned kPipeIndex[2] = {8, 9};       // kPipes[8]=DMA4 (left LM0+LM1), kPipes[9]=DMA5 (right LM2+LM3)
constexpr unsigned kStage = 6;                   // blend stage 6, above desktop stage 5
constexpr int32_t kHalfWidth = int32_t(kPanelWidth / 2);
constexpr uint32_t kMaxDim = 512;
constexpr uint32_t kFormat = 0x000237ffu;        // linear BGRA8888 with SRCC3_EN (per-pixel alpha)
constexpr uint32_t kUnpackVal = 0x03020001u;     // B, G, R, A byte order
constexpr uint32_t kOpModeVal = 1u << 31;        // MDSS_MDP_OP_PE_OVERRIDE
constexpr uint32_t kConstAlpha = 0x03ff0000u;    // DPU v12 combined 10-bit alpha: fg=0x3ff (1.0), bg=0
// DPU v12 premultiplied blend (dpu_hw_mdss.h + dpu_crtc.c DRM_MODE_BLEND_PREMULTI + dpu_hw_lm.c color_out3):
// FG_ALPHA=FG_CONST(0), BG_ALPHA=FG_PIXEL(2<<8), BG_INV_ALPHA(1<<10), COLOR_OUT3(1<<30).
constexpr uint32_t kBlendOp = 0x40000600u;
constexpr uint32_t kNoSource = 0xc0c0u;
constexpr uint32_t kSideSource[2] = {0xc000u | kPipes[kPipeIndex[0]].id, 0xc000u | kPipes[kPipeIndex[1]].id};
constexpr uint32_t kFetchBit[2] = {1u << kPipes[kPipeIndex[0]].activeBit, 1u << kPipes[kPipeIndex[1]].activeBit};
constexpr uint32_t kFlushBit[2] = {1u << kPipes[kPipeIndex[0]].flushBit, 1u << kPipes[kPipeIndex[1]].flushBit};
constexpr uint32_t kCtlFlushBit = 1u << 17;
constexpr uint32_t kStageFlush[2] = {
    kFlushBit[0] | kCtlFlushBit | (1u << kLmFlushBit[0]) | (1u << kLmFlushBit[1]),
    kFlushBit[1] | kCtlFlushBit | (1u << kLmFlushBit[2]) | (1u << kLmFlushBit[3]),
};
constexpr uint32_t kPixExt[3] = {0x100, 0x110, 0x120};  // SSPP_SW_PIX_EXT C0, C1/C2, C3

struct PipeDefaults {
  uint32_t ubwcStatic = 0xc0000101u;
  uint32_t fetchConfig = 0x00000087u;
  uint32_t qosCtrl = 0x00000001u;
};

struct HalfTarget {
  bool active = false;
  uint32_t addr = 0, stride = 0;
  uint16_t srcX = 0, srcY = 0, outX = 0, outY = 0, w = 0, h = 0;
  bool operator==(const HalfTarget &o) const
  {
    if (!active && !o.active) return true;
    return active == o.active && addr == o.addr && stride == o.stride &&
           srcX == o.srcX && srcY == o.srcY && outX == o.outX && outY == o.outY && w == o.w && h == o.h;
  }
  uint32_t srcSize() const { return (uint32_t(h) << 16) | w; }
  uint32_t srcXy() const { return (uint32_t(srcY) << 16) | srcX; }
  uint32_t outSize() const { return (uint32_t(h) << 16) | w; }
  uint32_t outXy() const { return (uint32_t(outY) << 16) | outX; }
};

struct Target {
  HalfTarget half[2]{};
  bool dirtyPixels = false;  // force pipe flush even when geometry/addr match (in-place glyph redraw)
  bool visible() const { return half[0].active || half[1].active; }
  bool sameGeometry(const Target &o) const { return half[0] == o.half[0] && half[1] == o.half[1]; }
};

// Verify CTL0 drives 4-LM dual-split (LM0+LM1 on INTF1, LM2+LM3 on INTF2) with idle DMA4/DMA5 and free stage 6.
inline bool capable(const Survey &s, int ctl, PipeDefaults *defaults)
{
  if (ctl != 0) return false;
  const CtlRegs &c = s.ctls[0];
  if ((c.layerActive & 0xfu) != 0xfu) return false;
  if ((c.fetchActive | c.pipeActive) & (kFetchBit[0] | kFetchBit[1])) return false;
  for (unsigned m = 0; m < 4; ++m)
    if (s.lms[m].src[kStage] != kNoSource) return false;
  if (defaults) {
    defaults->ubwcStatic = s.pipes[0].ubwcStatic;
    defaults->fetchConfig = s.pipes[0].fetchConfig;
    defaults->qosCtrl = s.pipes[0].qos;
  }
  return true;
}

// Clip a cursor glyph to the panel and split across the center seam (x = kHalfWidth) into DMA4 (left) and DMA5 (right).
inline Target plan(uint32_t iova, uint32_t stride, uint32_t surfaceW, uint32_t surfaceH,
                   int32_t panelX, int32_t panelY, int32_t glyphX, int32_t glyphY, int32_t glyphW, int32_t glyphH,
                   bool dirtyPixels = true)
{
  Target out{};
  if (!iova || !stride || !surfaceW || !surfaceH || glyphW <= 0 || glyphH <= 0 ||
      glyphX < 0 || glyphY < 0 || uint64_t(glyphX) + uint64_t(glyphW) > surfaceW ||
      uint64_t(glyphY) + uint64_t(glyphH) > surfaceH)
    return out;
  const int64_t rawL = int64_t(panelX) + glyphX;
  const int64_t rawT = int64_t(panelY) + glyphY;
  const int64_t rawR = rawL + glyphW;
  const int64_t rawB = rawT + glyphH;
  const int64_t l = rawL < 0 ? 0 : rawL;
  const int64_t t = rawT < 0 ? 0 : rawT;
  const int64_t r = rawR > int64_t(kPanelWidth) ? int64_t(kPanelWidth) : rawR;
  const int64_t b = rawB > int64_t(kPanelHeight) ? int64_t(kPanelHeight) : rawB;
  if (l >= r || t >= b) return out;
  const uint16_t h = uint16_t(b - t);
  const uint16_t sy = uint16_t(t - panelY);
  const uint16_t oy = uint16_t(t);
  if (l < kHalfWidth) {
    const int64_t lr = r < kHalfWidth ? r : kHalfWidth;
    out.half[0] = HalfTarget{true, iova, stride, uint16_t(l - panelX), sy, uint16_t(l), oy, uint16_t(lr - l), h};
  }
  if (r > kHalfWidth) {
    const int64_t rl = l > kHalfWidth ? l : kHalfWidth;
    out.half[1] = HalfTarget{true, iova, stride, uint16_t(rl - panelX), sy, uint16_t(rl - kHalfWidth), oy, uint16_t(r - rl), h};
  }
  out.dirtyPixels = dirtyPixels && out.visible();
  return out;
}

// Compute the exact CTL0_FLUSH bits required to transition from `prev` to `next`.
inline uint32_t flushMask(const Target &prev, bool prevValid, const Target &next)
{
  uint32_t mask = 0;
  for (unsigned s = 0; s < 2; ++s) {
    if (!prevValid) {
      mask |= kStageFlush[s];
      continue;
    }
    if (prev.half[s].active != next.half[s].active)
      mask |= kStageFlush[s];
    else if (next.half[s].active && (!(prev.half[s] == next.half[s]) || next.dirtyPixels))
      mask |= kFlushBit[s];
  }
  return mask;
}

// Program DMA4/DMA5 SSPP registers, LM0..LM3 stage 6 blend/source registers, and CTL0 fetch/pipe active masks.
// Caller issues CTL0_FLUSH with flushMask(prev, prevValid, next) after barrier().
template <class Hw>
void program(Hw &hw, uint64_t ctlPa, const Target &prev, bool prevValid, const Target &next, const PipeDefaults &defs)
{
  for (unsigned s = 0; s < 2; ++s) {
    const HalfTarget &p = prev.half[s];
    const HalfTarget &n = next.half[s];
    const bool wasActive = prevValid && p.active;
    const uint64_t lm0 = kMdp + kLmBase + kLmStride * (2u * s) + lmStage(kStage);
    const uint64_t lm1 = kMdp + kLmBase + kLmStride * (2u * s + 1u) + lmStage(kStage);
    if (n.active) {
      const uint64_t pipePa = kMdp + kPipes[kPipeIndex[s]].base;
      const bool start = !wasActive;
      if (start) {
        hw.wr(pipePa + kSrc1Addr, 0);
        hw.wr(pipePa + kSrc2Addr, 0);
        hw.wr(pipePa + kSrc3Addr, 0);
        hw.wr(pipePa + kYStride1, 0);
        hw.wr(pipePa + kMultirect, 0);
        hw.wr(pipePa + kUbwcStatic, defs.ubwcStatic);
        hw.wr(pipePa + kFetchConfig, defs.fetchConfig);
        hw.wr(pipePa + kQosCtrl, defs.qosCtrl);
        hw.wr(pipePa + kSrcFormat, kFormat);
        hw.wr(pipePa + sm8750dpu::kUnpack, kUnpackVal);
        hw.wr(pipePa + sm8750dpu::kOpMode, kOpModeVal);
        for (uint32_t ext : kPixExt) {
          hw.wr(pipePa + ext, 0);
          hw.wr(pipePa + ext + 4, 0);
        }
      }
      if (start || p.addr != n.addr) hw.wr(pipePa + kSrc0Addr, n.addr);
      if (start || p.stride != n.stride) hw.wr(pipePa + kYStride0, n.stride);
      if (start || p.srcSize() != n.srcSize()) {
        hw.wr(pipePa + kSrcSize, n.srcSize());
        for (uint32_t ext : kPixExt) hw.wr(pipePa + ext + 8, n.srcSize());
      }
      if (start || p.srcXy() != n.srcXy()) hw.wr(pipePa + kSrcXy, n.srcXy());
      if (start || p.outSize() != n.outSize()) hw.wr(pipePa + kOutSize, n.outSize());
      if (start || p.outXy() != n.outXy()) hw.wr(pipePa + kOutXy, n.outXy());
      if (start) {
        const uint64_t lms[2] = {lm0, lm1};
        for (uint64_t lm : lms) {
          hw.wr(lm + kLmConstAlpha, kConstAlpha);
          hw.wr(lm + kLmBlendOp, kBlendOp);
          hw.wr(lm + kLmFgSrcSel, kSideSource[s]);
        }
        hw.wr(ctlPa + kCtlFetchActive, hw.rd(ctlPa + kCtlFetchActive) | kFetchBit[s]);
        hw.wr(ctlPa + kCtlPipeActive, hw.rd(ctlPa + kCtlPipeActive) | kFetchBit[s]);
      }
    } else if (wasActive || !prevValid) {
      const uint64_t lms[2] = {lm0, lm1};
      for (uint64_t lm : lms) {
        hw.wr(lm + kLmFgSrcSel, kNoSource);
        hw.wr(lm + kLmBlendOp, 0);
        hw.wr(lm + kLmConstAlpha, 0);
      }
      hw.wr(ctlPa + kCtlFetchActive, hw.rd(ctlPa + kCtlFetchActive) & ~kFetchBit[s]);
      hw.wr(ctlPa + kCtlPipeActive, hw.rd(ctlPa + kCtlPipeActive) & ~kFetchBit[s]);
    }
  }
}

}  // namespace cursor
}  // namespace sm8750dpu
