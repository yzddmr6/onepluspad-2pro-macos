// SPDX-License-Identifier: BSD-2-Clause-Patent
// Boot options for the writing slices. The caller supplies the boot-argument reader.
#pragma once
#include <stdint.h>
#include "ErhaiDpuBoard.h"

namespace sm8750dpu::slices {

struct SliceArgs {
  unsigned level = 0;
  bool nightShift = false, panel = kPanelCommand;
  unsigned ahbVote = 0;   // sm8750-dpu-ahb-vote: 1 = the gate's Linux rule for GCC's display AHB (DpuAhbVote.h)

  bool wanted() const { return panel || nightShift; }
};

template <class ReadNumber>
SliceArgs readStartupArgs(ReadNumber readNumber)
{
  const auto argNumber = [&](const char *name, uint32_t fallback, uint32_t lo, uint32_t hi) {
    uint32_t v = fallback;
    if (!readNumber(name, &v, sizeof v)) v = fallback;
    return v < lo ? lo : v > hi ? hi : v;
  };
  SliceArgs args;
  args.level = argNumber("sm8750-dpu", 0, 0, 100);
  uint32_t nightShift = 0;
  readNumber("native-gop-display-night-shift", &nightShift, sizeof nightShift);
  args.nightShift = nightShift == 1;
  args.panel = kPanelCommand || (args.level >= 2 && argNumber("sm8750-dpu-panel", 0, 0, UINT32_MAX) == 1);
  args.ahbVote = argNumber("sm8750-dpu-ahb-vote", (args.nightShift || args.panel) && args.level >= 2 ? 1 : 0, 0, 2);
  return args;
}

}  // namespace sm8750dpu::slices
