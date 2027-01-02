// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "ColdMmcxRuntime.h"

namespace {

volatile uint32_t gLock = 0;
volatile uint32_t gWords[32] = {};

uint32_t stubAddr(void *, unsigned) { return 0x3000u; }
int stubArcLevel(void *, unsigned, uint32_t vlvl, uint32_t *hlvl) { *hlvl = vlvl; return 0; }
int stubSend(void *, const Sm8750MmCmd *, unsigned) { return 0; }
void stubSleep(void *, uint32_t) {}

const Sm8750MmVotesOps gOps = {nullptr, stubAddr, stubArcLevel, stubSend, stubSleep, nullptr};

Sm8750MmVotes makeVotes(uint32_t mmcxSent) {
  gLock = 0;
  for (uint32_t i = 0; i < 32; ++i) gWords[i] = 0;
  gWords[sm8750_mm_sent_index(SM8750_MM_MMCX)] = mmcxSent;
  gWords[SM8750_MM_SENT_VALID] = (1u << SM8750_MM_MMCX);
  gWords[sm8750_mm_need_index(SM8750_MM_MMCX, SM8750_MM_DISPLAY)] = mmcxSent;
  Sm8750MmVotes v = {};
  v.words = gWords;
  v.lock = &gLock;
  v.tag = 0x44505530u;  // "DPU0"
  v.client = SM8750_MM_DISPLAY;
  v.bound_ms = 5;
  v.ops = &gOps;
  return v;
}

}  // namespace

int main() {
  // 1. Dark drop clears SENT0 to 0 and saves runtimeHeld; restore brings SENT0 back to saved level.
  Sm8750MmVotes ctx = makeVotes(7u);
  uint32_t runtimeHeld = 0, held = 0, writes = 0, lastVal = 99;
  auto writer = [&](uint32_t, uint32_t v) { ++writes; lastVal = v; return 0; };
  assert(dpu_cold_mmcx::updateRuntimeMmcx(&ctx, 0x3000u, &runtimeHeld, true, &held, writer) == Sm8750MmOk);
  assert(held == 7u && runtimeHeld == 7u && writes == 1 && lastVal == 0u);
  assert(gWords[sm8750_mm_sent_index(SM8750_MM_MMCX)] == 0u);
  assert(dpu_cold_mmcx::updateRuntimeMmcx(&ctx, 0x3000u, &runtimeHeld, false, &held, writer) == Sm8750MmOk);
  assert(held == 7u && runtimeHeld == 0u && writes == 2 && lastVal == 7u);
  assert(gWords[sm8750_mm_sent_index(SM8750_MM_MMCX)] == 7u);

  // 2. Concurrent client wakes while dark, observes SENT0 == 0, raises MMCX to 9;
  //    display restore sees cur (9) >= target (7) and does not downgrade MMCX.
  ctx = makeVotes(7u);
  runtimeHeld = 0; writes = 0;
  assert(dpu_cold_mmcx::updateRuntimeMmcx(&ctx, 0x3000u, &runtimeHeld, true, &held, writer) == Sm8750MmOk);
  assert(gWords[sm8750_mm_sent_index(SM8750_MM_MMCX)] == 0u);
  gWords[sm8750_mm_sent_index(SM8750_MM_MMCX)] = 9u;
  assert(dpu_cold_mmcx::updateRuntimeMmcx(&ctx, 0x3000u, &runtimeHeld, false, &held, writer) == Sm8750MmOk);
  assert(writes == 1);
  assert(gWords[sm8750_mm_sent_index(SM8750_MM_MMCX)] == 9u);
  assert(runtimeHeld == 0u);

  // 3. Another client already holds MMCX -> drop returns Sm8750MmBusy without touching SENT0.
  ctx = makeVotes(7u);
  gWords[sm8750_mm_need_index(SM8750_MM_MMCX, SM8750_MM_VIDEO)] = 5u;
  runtimeHeld = 0; writes = 0;
  assert(dpu_cold_mmcx::updateRuntimeMmcx(&ctx, 0x3000u, &runtimeHeld, true, &held, writer) == Sm8750MmBusy);
  assert(writes == 0 && runtimeHeld == 0u);
  assert(gWords[sm8750_mm_sent_index(SM8750_MM_MMCX)] == 7u);

  // 4. RPMh write failure preserves SENT0 and runtimeHeld cleanly.
  ctx = makeVotes(7u);
  runtimeHeld = 0;
  auto failingWriter = [&](uint32_t, uint32_t) { return -1; };
  assert(dpu_cold_mmcx::updateRuntimeMmcx(&ctx, 0x3000u, &runtimeHeld, true, &held, failingWriter) == Sm8750MmSend);
  assert(runtimeHeld == 0u && gWords[sm8750_mm_sent_index(SM8750_MM_MMCX)] == 7u);

  std::puts("cold_mmcx_runtime: 4/4 PASS");
  return 0;
}
