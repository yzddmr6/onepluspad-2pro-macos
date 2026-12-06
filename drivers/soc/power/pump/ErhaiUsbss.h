// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exported WCD939x USBSS DisplayPort AUX / SBU routing entry point owned by ErhaiPump.
#pragma once
#include <stdint.h>

// Switches the WCD939x-USBSS analog mux between normal USB and DisplayPort Alt-Mode
// (4-lane DP or 2-lane DP + USB3) on ErhaiPump's single I2C owner thread.
// orientation: 0 = normal, 1 = flipped. Returns 0 on success or a negative errno
// (-EINVAL for invalid orientation, -EBUSY if SUPERVOOC holds the switch or another
// request is in flight, -ENODEV if the switch or driver is unavailable, -ETIMEDOUT on timeout).
extern "C" int erhai_usbss_set_dp_mode(bool dp, bool usb, uint8_t orientation);
