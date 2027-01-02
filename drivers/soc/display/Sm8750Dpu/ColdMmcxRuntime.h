// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>
#include "Sm8750MmVotes.h"

namespace dpu_cold_mmcx {

template <typename WriteFn>
int updateRuntimeMmcx(Sm8750MmVotes *votes, uint32_t addr, uint32_t *runtimeHeld,
                      bool dropActive, uint32_t *held, WriteFn &&writeVote) {
  if (!addr) return Sm8750MmNoLevel;
  if (int rc = sm8750_mm_lock(votes)) return rc;
  int rc = Sm8750MmOk;
  volatile uint32_t *words = votes->words;
  const uint32_t cur = sm8750_mm_load(&words[sm8750_mm_sent_index(SM8750_MM_MMCX)]);
  *held = cur;
  if (!(sm8750_mm_load(&words[SM8750_MM_SENT_VALID]) & (1u << SM8750_MM_MMCX))) {
    rc = Sm8750MmNoLevel;
  } else if (dropActive) {
    if (sm8750_mm_holders(votes, SM8750_MM_MMCX) & ~(1u << SM8750_MM_DISPLAY)) {
      rc = Sm8750MmBusy;
    } else if (writeVote(addr, 0)) {
      rc = Sm8750MmSend;
    } else {
      *runtimeHeld = cur;
      sm8750_mm_store(&words[sm8750_mm_sent_index(SM8750_MM_MMCX)], 0);
    }
  } else {
    const uint32_t target = *runtimeHeld ? *runtimeHeld : cur;
    *held = target;
    if (cur < target && writeVote(addr, target)) {
      rc = Sm8750MmSend;
    } else {
      if (cur < target) sm8750_mm_store(&words[sm8750_mm_sent_index(SM8750_MM_MMCX)], target);
      *runtimeHeld = 0;
    }
  }
  sm8750_mm_unlock(votes);
  return rc;
}

}  // namespace dpu_cold_mmcx
