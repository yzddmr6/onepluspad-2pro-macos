// SPDX-License-Identifier: BSD-2-Clause-Patent
// NativeGopDisplay's colour matrix entry points on 27.3 and their helpers (tests/gop_host.cpp).
//   - set_matrix(location, const uint64_t (*)[3][3]) (slot 309): QuartzCore's update_color_matrix calls
//     IOMobileFramebufferSetMatrix(handle, 9, matrix) (user client selector 0x37) with nine words of two's-complement S31.32, row-major
//     out = M x in (1.0 = 0x0000000100000000, -1.0 = 0xffffffff00000000);
//   - setBrightnessCorrection(value) (slot 314): IOMobileFramebufferSetBrightnessCorrection, an unsigned 16.16 scale (selector 0x32);
//   - swap_set_color_matrix(matrix, function, arg): IOMobileFramebufferSwapSetColorMatrix (user client selector 0x45), whose 27.3 ABI-2
//     payload is 120 bytes: pre_offset[3], 3x3 S31.32 at +24, post_offset[3] at +96.
#pragma once
#include <stdint.h>
#include <string.h>

namespace gopcolor {

constexpr uint32_t kNightShiftLocation = 9;
constexpr bool nightShiftEnabled(uint32_t arg) { return arg == 1; }

// A two's-complement S31.32 word in thousandths, rounded to nearest (exact for any 64-bit value: the integer part separately).
inline int64_t s3132ToMilli(uint64_t raw)
{
  const int64_t v = static_cast<int64_t>(raw);
  const int64_t whole = v >> 32;                                  // floor
  const uint64_t frac = static_cast<uint64_t>(v) & 0xffffffffull;  // 0 .. 2^32-1, adds to the floor
  return whole * 1000 + static_cast<int64_t>((frac * 1000 + 0x80000000ull) >> 32);
}

// An unsigned 16.16 value in thousandths.
inline uint32_t u1616ToMilli(uint32_t v) { return static_cast<uint32_t>((static_cast<uint64_t>(v) * 1000 + 0x8000) >> 16); }

// FNV-1a over the location and the nine words: the same matrix again (it may come with every frame) is only counted.
inline uint32_t matrixHash(uint32_t location, const uint64_t m[9])
{
  uint32_t h = 2166136261u;
  auto mix = [&](uint32_t w) { h = (h ^ w) * 16777619u; };
  mix(location);
  for (unsigned k = 0; k < 9; ++k) {
    mix(static_cast<uint32_t>(m[k]));
    mix(static_cast<uint32_t>(m[k] >> 32));
  }
  return h;
}

// What a matrix is, for the log: the identity, a diagonal (Night Shift's warm white point is close to one), or general.
enum class Shape : uint8_t { zero, identity, diagonal, general };
inline Shape shape(const uint64_t m[9])
{
  bool diag = true, ident = true, zero = true;
  for (unsigned r = 0; r < 3; ++r)
    for (unsigned c = 0; c < 3; ++c) {
      const uint64_t v = m[3 * r + c];
      zero &= v == 0;
      if (r != c && v) diag = ident = false;
      if (r == c && v != 0x0000000100000000ull) ident = false;
    }
  return zero ? Shape::zero : ident ? Shape::identity : diag ? Shape::diagonal : Shape::general;
}
inline const char *shapeName(Shape s)
{
  switch (s) {
    case Shape::zero: return "zero";
    case Shape::identity: return "identity";
    case Shape::diagonal: return "diagonal";
    case Shape::general: return "general";
  }
  return "unknown";
}

// Whether a call is logged: the first 16 changes, then every 100th (the console stays readable on a Night Shift ramp).
inline bool logged(uint32_t changes) { return changes <= 16 || changes % 100 == 0; }

// Decision for NativeGopDisplay::swap_set_color_matrix before DPU PCC dispatch.
enum class SwapColorMatrixAction : uint8_t { unsupported, noopIdentity, forwardToPcc };
constexpr uint32_t kSwapColorFunctions = 16;   // matches sm8750dpu::pcc::State::kFunctions (DpuPcc.h:334, DpuSlices.cpp:1444)

// Unpacks an IOMFBColorFixedMatrix into 9 row-major S31.32 words (null defaults to identity) and decides whether to
// reject it, accept it as a hardware no-op, or forward it to Sm8750Dpu's PCC.
// When hasOffsets is true (NATIVE_GOP_IOMFB_ABI == 2: 120-byte struct with pre_offset[3] at +0, 3x3 S31.32 at +24,
// post_offset[3] at +96), any non-zero offset is rejected because Sm8750Dpu's 3x3 PCC interface does not program
// constant offsets.
inline SwapColorMatrixAction planSwapColorMatrix(const void *matrix, bool hasOffsets, bool hasPcc,
                                                 uint32_t function, unsigned int arg, uint64_t raw[9])
{
  const uint64_t identity[9] = {
    1ull << 32, 0, 0,
    0, 1ull << 32, 0,
    0, 0, 1ull << 32,
  };
  if (!matrix) {
    memcpy(raw, identity, sizeof(identity));
  } else {
    const uint8_t *bytes = static_cast<const uint8_t *>(matrix);
    if (hasOffsets) {
      uint64_t offsets[6];
      memcpy(offsets, bytes, 24);
      memcpy(offsets + 3, bytes + 96, 24);
      for (uint64_t o : offsets)
        if (o)
          return SwapColorMatrixAction::unsupported;
      memcpy(raw, bytes + 24, sizeof(identity));
    } else {
      memcpy(raw, bytes, sizeof(identity));
    }
  }
  if (!hasPcc)
    return (function < kSwapColorFunctions && arg == 0 && shape(raw) == Shape::identity)
               ? SwapColorMatrixAction::noopIdentity
               : SwapColorMatrixAction::unsupported;
  return SwapColorMatrixAction::forwardToPcc;
}

}  // namespace gopcolor
