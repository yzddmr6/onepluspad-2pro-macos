// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace erhaitouch {

// OPPO sm8750@01bbab9d nvt_drivers_nt36536_noflash.c:2587-2624 (nvt_cmd_store)
// and linux-sm8750@e8702034 nt36536.c:1257-1290 (nvt_ext_cmd). An echo is still in progress.
template<class Write, class Read, class Sleep>
bool hostCommand(uint16_t command, Write write, Read read, Sleep sleep)
{
    uint8_t state = 0;
    for (unsigned i = 0; i < 5; ++i) {
        // Each write, including a retry after a non-echo response, can be vetoed by the caller.
        if (state != uint8_t(command) && !write(command)) return false;
        sleep(20); // nvt_drivers_nt36536_noflash.c:2595-2611, nvt_cmd_store
        state = read();
        if (!state) return true;
    }
    return false;
}

} // namespace erhaitouch
