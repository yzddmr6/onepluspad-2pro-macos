// SPDX-License-Identifier: BSD-2-Clause-Patent
// Parser for the single-byte NVRAM boolean ("0" / "1") storing ErhaiTouchDoubleTapWake.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace erhaitouch {

inline bool parseNvramBool(const uint8_t *bytes, size_t len, bool &out)
{
    if (!bytes || !len) return false;
    if (len == 2 && bytes[1] == '\0') len = 1;
    if (len != 1) return false;
    if (bytes[0] == '0') {
        out = false;
        return true;
    }
    if (bytes[0] == '1') {
        out = true;
        return true;
    }
    return false;
}

}  // namespace erhaitouch
