// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// User-space RAW10 software ISP; no floating point executes in the kernel.
#pragma once
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
  float mean[3];      // the linear means above black before the gains (R, G, B)
  float gain[3];      // the white balance gains
  float digital;      // the digital gain
  uint32_t width, height;
} PianoIspStats;

// One 10-bit pixel of a MIPI-packed RAW10 line.
static inline uint32_t pianoRaw10(const uint8_t *line, uint32_t x)
{
  const uint8_t *g = line + (size_t)(x / 4) * 5;
  const uint32_t k = x & 3u;
  return (uint32_t)g[k] << 2 | ((uint32_t)(g[4] >> (2 * k)) & 3u);
}

// The channel (0 R, 1 G, 2 B) at row y, column x (PianoCameraABI.h: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR).
static inline int pianoBayerChannel(uint32_t bayer, uint32_t y, uint32_t x)
{
  static const int order[4][4] = {{0, 1, 1, 2}, {1, 0, 2, 1}, {1, 2, 0, 1}, {2, 1, 1, 0}};
  return order[bayer & 3u][(y & 1u) * 2 + (x & 1u)];
}

static inline uint8_t pianoSrgb8(float v)
{
  if (!(v > 0.f)) return 0;  // Also maps NaN to black before the integer conversion.
  if (v >= 1.f) return 255;
  const float s = v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1.f / 2.4f) - 0.055f;
  return (uint8_t)(s * 255.f + 0.5f);
}

// IEC 61966-2-1 sRGB max slope is 12.92 * 255 = 3294.6 codes/unit on [0, 0.0031308];
// 4095 steps cap nearest-entry input error at 1/8190 (~0.402 code), guaranteeing <= 1 LSB.
enum { kPianoSrgbSteps = 4095 };
static uint8_t pianoSrgbLut[kPianoSrgbSteps + 1];
static inline void pianoSrgbInit(void)
{
  for (uint32_t i = 0; i <= kPianoSrgbSteps; ++i) pianoSrgbLut[i] = pianoSrgb8((float)i / (float)kPianoSrgbSteps);
}
static inline const uint8_t *pianoSrgbTable(void)
{
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, pianoSrgbInit);
  return pianoSrgbLut;
}
static inline uint32_t pianoSrgbIndex(float v)  // NaN and negatives map to 0, >= 1 to kPianoSrgbSteps.
{
  return !(v > 0.f) ? 0u : v >= 1.f ? (uint32_t)kPianoSrgbSteps : (uint32_t)(v * (float)kPianoSrgbSteps + 0.5f);
}

typedef struct {
  uint32_t width, height;
  size_t samples;  // elements in each output, with three channels per pixel
} PianoIspLayout;

static inline int pianoIspLayout(uint32_t width, uint32_t height, uint32_t stride, size_t rawBytes,
                                 uint32_t scale, PianoIspLayout *out)
{
  const uint64_t packed = (uint64_t)(width / 4) * 5;
  // Complete RAW10 groups per row and at least one complete output pixel.
  // Incomplete Bayer quads/scale blocks at the bottom or right are cropped.
  if (!out || !scale || (width & 3u) || scale > width / 2 || scale > height / 2 || packed > stride ||
      (uint64_t)stride * (height - 1) + packed > rawBytes) return -1;
  const uint32_t ow = width / 2 / scale, oh = height / 2 / scale;
  const uint64_t pixels = (uint64_t)ow * oh;
  if (pixels > UINT32_MAX || pixels > SIZE_MAX / 3 / sizeof(float)) return -1;
  out->width = ow;
  out->height = oh;
  out->samples = (size_t)pixels * 3;
  return 0;
}

// `workCount` is in floats and `rgbBytes` is in bytes. Returns -1 before accessing invalid buffers or geometry.
static inline int pianoIsp(const uint8_t *raw, size_t rawBytes, uint32_t width, uint32_t height, uint32_t stride,
                           uint32_t bayer, uint32_t black, uint32_t scale, float *work, size_t workCount,
                           uint8_t *rgb, size_t rgbBytes, PianoIspStats *st)
{
  PianoIspLayout layout;
  if (!raw || !work || !rgb || !st || bayer > 3 || black >= 1023 ||
      pianoIspLayout(width, height, stride, rawBytes, scale, &layout) ||
      workCount < layout.samples || rgbBytes < layout.samples) return -1;
  const uint32_t ow = layout.width, oh = layout.height;
  const float area = (float)((uint64_t)scale * scale);
  const float full = (float)(1023u - black);
  double sum[3] = {0, 0, 0};
  for (uint32_t oy = 0; oy < oh; ++oy)
    for (uint32_t ox = 0; ox < ow; ++ox) {
      float c[3] = {0, 0, 0};
      for (uint32_t qy = 0; qy < scale; ++qy) {
        const uint32_t y = (oy * scale + qy) * 2;
        const uint8_t *l0 = raw + (uint64_t)y * stride, *l1 = l0 + stride;
        for (uint32_t qx = 0; qx < scale; ++qx) {
          const uint32_t x = (ox * scale + qx) * 2;
          const uint32_t v[4] = {pianoRaw10(l0, x), pianoRaw10(l0, x + 1), pianoRaw10(l1, x), pianoRaw10(l1, x + 1)};
          for (uint32_t k = 0; k < 4; ++k) {
            const float a = v[k] > black ? (float)(v[k] - black) : 0.f;
            const int ch = pianoBayerChannel(bayer, k / 2, k % 2);
            c[ch] += ch == 1 ? a * 0.5f : a;
          }
        }
      }
      float *w = work + ((uint64_t)oy * ow + ox) * 3;
      for (int ch = 0; ch < 3; ++ch) {
        w[ch] = c[ch] / area;
        sum[ch] += w[ch];
      }
    }
  const uint64_t n = (uint64_t)ow * oh;
  for (int ch = 0; ch < 3; ++ch) st->mean[ch] = (float)(sum[ch] / n);
  for (int ch = 0; ch < 3; ++ch) {
    float g = st->mean[ch] > 0.01f ? st->mean[1] / st->mean[ch] : 1.f;
    st->gain[ch] = g < 0.25f ? 0.25f : g > 4.f ? 4.f : g;
  }
  st->gain[1] = 1.f;
  // the 99th percentile of luma after white balance, from a histogram of 1024 bins over full scale
  uint32_t hist[1024];
  memset(hist, 0, sizeof hist);
  for (uint64_t i = 0; i < n; ++i) {
    const float *w = work + i * 3;
    const float y = 0.2126f * w[0] * st->gain[0] + 0.7152f * w[1] + 0.0722f * w[2] * st->gain[2];
    uint32_t b = (uint32_t)(y / full * 1023.f);
    hist[b > 1023 ? 1023 : b]++;
  }
  const uint64_t at = n - n / 100;  // Nearest rank, ceil(0.99 * n).
  uint64_t acc = 0;
  uint32_t p99 = 1023;
  for (uint32_t b = 0; b < 1024; ++b)
    if ((acc += hist[b]) >= at) {
      p99 = b;
      break;
    }
  float k = 0.92f * 1023.f / (float)(p99 + 1);
  st->digital = k < 1.f ? 1.f : k > 16.f ? 16.f : k;
  const uint8_t *lut = pianoSrgbTable();
  for (uint64_t i = 0; i < n; ++i)
    for (int ch = 0; ch < 3; ++ch)
      rgb[i * 3 + ch] = lut[pianoSrgbIndex(work[i * 3 + ch] * st->gain[ch] * st->digital / full)];
  st->width = ow;
  st->height = oh;
  return 0;
}

// A box-averaged thumbnail of an RGB image (tw x th, RGB bytes).
static inline void pianoThumb(const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t tw, uint32_t th, uint8_t *out)
{
  const uint64_t pixels = (uint64_t)w * h;
  if (!rgb || !out || !pixels || pixels > SIZE_MAX / 3 || pixels > UINT64_MAX / 255 ||
      (uint64_t)tw * th > SIZE_MAX / 3) return;
  for (uint32_t ty = 0; ty < th; ++ty)
    for (uint32_t tx = 0; tx < tw; ++tx) {
      const uint32_t x0 = (uint64_t)tx * w / tw, x1 = (uint64_t)(tx + 1) * w / tw,
                     y0 = (uint64_t)ty * h / th, y1 = (uint64_t)(ty + 1) * h / th;
      uint64_t s[3] = {0, 0, 0}, c = 0;
      for (uint32_t y = y0; y < y1; ++y)
        for (uint32_t x = x0; x < x1; ++x, ++c)
          for (int ch = 0; ch < 3; ++ch) s[ch] += rgb[((uint64_t)y * w + x) * 3 + ch];
      for (int ch = 0; ch < 3; ++ch) out[((uint64_t)ty * tw + tx) * 3 + ch] = (uint8_t)(c ? s[ch] / c : 0);
    }
}
