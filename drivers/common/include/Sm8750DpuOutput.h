// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Sm8750Dpu service's external output, header only: no link dependency. The driver of the DisplayPort controller finds the service
// by its class name and calls
//   service->callPlatformFunction("Sm8750DpuOutput", false, request, nullptr, nullptr, nullptr)
// Hold comes before any register of the display subsystem is touched and release after the last: the display's power stays in between,
// also through a sleep of the panel. Start wants the pixel clock running and stop wants it running still. Between the two the output
// shows black, then what the flips that name it bring (Sm8750DpuFlipClient.h). All block: call them from a thread.
#ifndef SM8750_DPU_OUTPUT_H
#define SM8750_DPU_OUTPUT_H
#include <stdint.h>

#define kSm8750DpuOutputFunction "Sm8750DpuOutput"
#define kSm8750DpuOutputVersion 1u

struct Sm8750DpuTiming {
  uint32_t width, hfp, hsync, hbp;
  uint32_t height, vfp, vsync, vbp;
  uint32_t pixelKhz;
  bool hsyncLow, vsyncLow;   // the pulse is low
  constexpr bool operator==(const Sm8750DpuTiming &) const = default;
  constexpr uint32_t htotal() const { return width + hfp + hsync + hbp; }
  constexpr uint32_t vtotal() const { return height + vfp + vsync + vbp; }
};

// The mixers a timing takes, 0 when two are too few. Linux: DEFAULT_DPU_OUTPUT_LINE_WIDTH a mixer, and its part of the lines at
// dpu_plane.c _dpu_plane_calc_clk's rate with clk_inefficiency_factor 105, under the MDP clock's 575 MHz.
// Layer mixers run pre-DSC at 1 pixel per MDP clock (widebus halves INTF/DP P0 clock, not LM throughput); DSC requires 2 mixers.
constexpr uint32_t kSm8750DpuMixerWidth = 2560, kSm8750DpuMdpKhz = 575000;
constexpr unsigned sm8750DpuMixers(const Sm8750DpuTiming &t, bool dsc = false, bool widebus = false)
{
  (void)widebus;
  if (!t.width || !t.height || !t.pixelKhz) return 0;
  const uint64_t khz = uint64_t(t.pixelKhz) * t.width / t.htotal() * 105 / 100;
  const unsigned minMixers = dsc ? 2u : 1u;
  for (unsigned n = minMixers; n <= 2; ++n)
    if (t.width <= n * kSm8750DpuMixerWidth && khz <= uint64_t(n) * kSm8750DpuMdpKhz && t.width % n == 0) return n;
  return 0;
}

struct Sm8750DpuDscRcRange {
  uint8_t minQp = 0;
  uint8_t maxQp = 0;
  int8_t bpgOffset = 0;
  constexpr bool operator==(const Sm8750DpuDscRcRange &) const = default;
};

struct Sm8750DpuDscConfig {
  bool enabled = false;
  bool widebus = false;
  uint8_t dscVersionMajor = 1;
  uint8_t dscVersionMinor = 2;
  uint8_t bitsPerComponent = 8;
  uint16_t bitsPerPixel = 0;      // 12.4 fixed point, e.g. 128 for 8 bpp
  uint16_t picWidth = 0;
  uint16_t picHeight = 0;
  uint16_t sliceWidth = 0;
  uint16_t sliceHeight = 0;
  uint8_t sliceCount = 0;         // 2 or 4 (across 2 DPU DSC encoders)
  uint16_t sliceChunkSize = 0;
  bool blockPredEnable = true;
  bool convertRgb = true;
  uint8_t lineBufDepth = 9;
  uint16_t initialXmitDelay = 0;
  uint16_t initialDecDelay = 0;
  uint8_t initialScaleValue = 0;
  uint16_t scaleIncrementInterval = 0;
  uint16_t scaleDecrementInterval = 0;
  uint8_t firstLineBpgOffset = 0;
  uint16_t nflBpgOffset = 0;
  uint16_t sliceBpgOffset = 0;
  uint16_t initialOffset = 0;
  uint16_t finalOffset = 0;
  uint8_t flatnessMinQp = 0;
  uint8_t flatnessMaxQp = 0;
  uint16_t rcModelSize = 8192;
  uint8_t rcEdgeFactor = 6;
  uint8_t rcQuantIncrLimit0 = 0;
  uint8_t rcQuantIncrLimit1 = 0;
  uint8_t rcTgtOffsetHigh = 3;
  uint8_t rcTgtOffsetLow = 3;
  uint8_t muxWordSize = 48;
  uint8_t rcBufThresh[14]{};
  Sm8750DpuDscRcRange rcRangeParams[15]{};
  uint32_t initialLines = 2;
  uint32_t pclkPerLine = 0;
  constexpr bool operator==(const Sm8750DpuDscConfig &) const = default;
};

enum Sm8750DpuOutputOp : uint32_t {
  kSm8750DpuOutputHold = 0,    // waits a second for the panel's path, whose translation the output shares: kIOReturnNotReady
  kSm8750DpuOutputStart,       // the timing
  kSm8750DpuOutputStop,        // every window let go when it returns
  kSm8750DpuOutputRelease,
};

struct Sm8750DpuOutputRequest {
  uint32_t size;      // sizeof(Sm8750DpuOutputRequest)
  uint32_t version;   // kSm8750DpuOutputVersion
  uint32_t op;        // Sm8750DpuOutputOp
  Sm8750DpuTiming timing;
  Sm8750DpuDscConfig dsc{};
};

#endif
