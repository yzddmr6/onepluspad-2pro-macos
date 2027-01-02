#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
P=$(cd "$(dirname "$0")/.." && pwd)
ROOT=$(cd "$P/../../.." && pwd)
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
python3 "$ROOT/drivers/soc/wifi/board-header.py" "$ROOT/boards/erhai/board.toml" "$T/ErhaiWifiBoard.h"
flags=(-Wall -Wextra -Werror)
if [[ ${1:-} == --sanitize ]]; then
  flags+=(-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
fi
for t in scm_lock_host wcn_rails_host mm_votes_host spmi_lock_host; do
  "${CXX:-c++}" -std=c++20 "${flags[@]}" -I "$P" -I "$P/../rpmh" -I "$T" "$P/tests/$t.cpp" -o "$T/$t"
  "$T/$t"
done
mkdir -p "$T/host/IOKit" "$T/host/libkern/c++"
for h in IOKit/IOService.h IOKit/IOLocks.h IOKit/IOMessage.h libkern/c++/OSBoolean.h libkern/c++/OSNumber.h; do
  echo '#include "display_follow_fixture.h"' > "$T/host/$h"
done
"${CXX:-c++}" -std=c++20 "${flags[@]}" -I "$T/host" -I "$P/tests" -I "$P" "$P/tests/display_follow_host.cpp" -o "$T/display_follow_host"
"$T/display_follow_host"
mkdir -p "$T/bl_host/IOKit" "$T/bl_host/libkern/c++"
for h in IOKit/IOService.h libkern/c++/OSData.h libkern/c++/OSDictionary.h libkern/c++/OSNumber.h; do
  : > "$T/bl_host/$h"
done
"${CXX:-c++}" -std=c++20 "${flags[@]}" -I "$T/bl_host" -I "$P" "$P/tests/backlight_properties_host.cpp" -o "$T/backlight_properties_host"
"$T/backlight_properties_host"
printf '#include "Sm8750ScmLock.h"\n#include "Sm8750WcnRails.h"\n#include "Sm8750MmVotes.h"\n#include "Sm8750Spmi.h"\nint main(void) { return sm8750_scm_lock_owner(0) == 0 && sm8750_wcn_rails_owners(0) == 0 && sm8750_mm_need(0, 0, 0) == 0 && sm8750_spmi_owner(0) == 0 ? 0 : 1; }\n' > "$T/c.c"
"${CC:-cc}" -std=c11 "${flags[@]}" -I "$P" -I "$T" "$T/c.c" -o "$T/c" && "$T/c"
