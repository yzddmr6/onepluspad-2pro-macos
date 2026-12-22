// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 DPU 12.0 external-display scanout pipeline: CTL1 + LM4 + DMA0 + INTF0
// scanning the external framebuffer at 0xE4000000 (2560x1440 BGRA, stride
// 10240; fix6 double buffer: A 0xE4000000, B 0xE4E10000). Only the external
// (DP) pipeline is touched: CTL0/LM0..3/VIG0..1/INTF1..2/DMA4..5 (the internal
// panel) are never written.
#pragma once
#include <stdint.h>
#include "DpExternalModes.h"

namespace sm8750dpout {

// Program and start the external scanout pipeline with the given DP stream timing (the same DpExternalTiming
// the DP controller's MSA/TU are programmed from, so INTF0 and MSA cannot drift apart). The raster is always
// 2560x1440; only the vertical totals (and therefore the frame period) change between 120 / 100 / 60 Hz
// (fix7). Idempotent when already running at the same timing: true when the pipeline is running (already
// started or latched now); false on a refusal or a timeout, with nothing left enabled. Never panics.
bool start(const sm8750dp::DpExternalTiming &timing);

// Stop the external pipeline only (INTF0 disable + CTL1 active bits cleared).
// Idempotent; a no-op when start() never touched the hardware.
void stop();

// Double-buffer interplay (fix6/fix7): start() re-arms DMA0 SRC0 to the frame the pipeline last scanned (the front
// that flipTo() last latched; A before any flip), so a retime at 120/100/60 keeps scanning the same buffer the
// copy thread considers front. resetFront() returns it to A (DpExt.h kFramebufferPhys), for a teardown or mode
// 3 -> 2 change where NativeGopDisplay also re-attaches at A (externalPlugPoll's plug transition).
void resetFront();

// Whether the external pipeline is started and INTF0 reports running.
bool active();

// Double buffer (fix6): stage DMA0 SRC0 (0x0ae25014) to another frame store and wait for INTF0 to latch it at the next
// frame boundary (CTL_FLUSH bit 11 clears when the DPU latched SRC0). Does not touch timing, INTF_EN or the other blocks;
// safe while INTF0 scans the old buffer. Returns true once latched; *latchUs (optional) gets the time from the write to the
// flush clearing. Refuses (false) when the pipeline is not running or the flush does not clear within 25 ms.
bool flipTo(uint32_t fbPhys, uint32_t *latchUs = nullptr);

// Single-buffer mitigation (fix6, native-gop-display-ext-vbl=1): busy-wait until the next frame boundary is `leadUs` away,
// using INTF0's line counter (LINE_COUNT 0x0ae340b0, 0..vtotal-1 within the frame). fix7: the line time and vtotal come
// from the running timing (120 Hz: 5.464 us a line / 1525 lines; 100 Hz: 6.626 / 1510; 60 Hz: 11.261 / 1481). Returns
// false without waiting when the counter does not read an in-frame value, so a wrong guess cannot stall a copy.
bool waitFrameLead(uint32_t leadUs, uint32_t *waitedUs = nullptr);

// INTF0's frame counter (0x0ae340ac), for diagnostics.
uint32_t frameCount();

}  // namespace sm8750dpout
