// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <pexpert/pexpert.h>

inline bool pianoAppleOwnsStation()
{
  unsigned own = 0, infra = 0, controller = 0;
  return PE_parse_boot_argn("piano-apple-wifi-bsd-sta", &own, sizeof own) && own == 1 &&
         PE_parse_boot_argn("piano-apple-wifi-native-infra", &infra, sizeof infra) && infra == 1 &&
         PE_parse_boot_argn("piano-apple-wifi-controller", &controller, sizeof controller) && controller == 1;
}
