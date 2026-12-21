// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C frame validation and BGRA conversion shared by CameraClient.m and host tests.
#pragma once

#include "ErhaiCameraIsp.h"
#include "Sm8750CameraABI.h"

#include <stddef.h>
#include <stdint.h>

static inline int erhaiCameraFrameValid(const Sm8750CameraLiveFrame *f, size_t rawAvail)
{
  if (!f) return 0;
  if (f->version != kSm8750CameraLiveVersion || f->slot >= kSm8750CameraSlots) return 0;
  if (f->width < 8u || f->height < 8u || (f->width & 3u) != 0u || (f->height & 1u) != 0u) return 0;
  if (f->bayer >= 4u || f->black >= 1023u) return 0;
  if (f->stride < (uint64_t)(f->width / 4u) * 5u) return 0;
  if ((uint64_t)f->stride * f->height > f->bytes) return 0;
  if (f->bytes > kSm8750CameraSlotBytes || f->bytes > rawAvail) return 0;
  return 1;
}

// Even-aligned half-resolution output matching the sensor's 4:3 aspect (816x612 front, 1052x780 rear).
static inline int erhaiCameraDefaultSize(const Sm8750CameraLiveFrame *f, uint32_t *dstW, uint32_t *dstH)
{
  if (!f || !dstW || !dstH) return -1;
  if (f->width < 8u || f->height < 8u || (f->width & 3u) != 0u || (f->height & 1u) != 0u) return -1;
  const uint32_t w = (f->width / 2u) & ~1u;
  const uint32_t h = (f->height / 2u) & ~1u;
  *dstW = w;
  *dstH = h;
  return 0;
}

// Validate a live frame description and render its MIPI RAW10 payload into 32BGRA using the
// single shared ErhaiCameraIsp.h pipeline with the same parameters as ErhaiCameraExtension.
static inline int erhaiCameraRenderBgra(const Sm8750CameraLiveFrame *f,
                                        const uint8_t *raw, size_t rawAvail,
                                        uint16_t *lin, size_t linCap,
                                        ErhaiIspAwbState *awb,
                                        uint8_t *bgra, size_t bgraStride,
                                        uint32_t dstW, uint32_t dstH)
{
  if (!raw || !lin || !awb || !bgra || !erhaiCameraFrameValid(f, rawAvail)) return -1;
  if (dstW < 4u || dstH < 4u || (dstW & 1u) != 0u || (dstH & 1u) != 0u) return -1;
  if (bgraStride < (uint64_t)dstW * 4u) return -1;
  const float sensorGain = erhaiIspSensorGain(f->gain, f->gainUnit);
  return erhaiIspRenderEx(raw, f->bytes, f->width, f->height, f->stride, f->bayer, f->black,
                          1 /* rotate180 */, lin, linCap, awb, sensorGain, NULL,
                          0 /* BGRA */, bgra, bgraStride, NULL, 0, dstW, dstH);
}
