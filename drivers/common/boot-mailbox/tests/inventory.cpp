// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for ErhaiBootMailbox installed-OS decoding, property
// derivation (have-android, have-linux) and request-next gating.
#include <assert.h>
#include <stdint.h>

#include "../BootInventory.h"

int main(void)
{
    uint32_t mask = 0xFFFFFFFFu;

    /* Invalid lengths and null pointers decode to 0 and return false. */
    assert(!erhai_boot_decode_installed_os(nullptr, 4, &mask) && mask == 0u);
    const uint8_t short_buf[3] = { 0x0e, 0, 0 };
    assert(!erhai_boot_decode_installed_os(short_buf, 3, &mask) && mask == 0u);
    const uint8_t long_buf[8] = { 0x0e, 0, 0, 0, 0, 0, 0, 0 };
    assert(!erhai_boot_decode_installed_os(long_buf, 8, &mask) && mask == 0u);

    /* Little-endian u32 decoding strips unknown bits outside STAGE0_OS_ALL_MASK. */
    const uint8_t all_plus_junk[4] = { 0xFFu, 0x12u, 0x34u, 0x56u };
    assert(erhai_boot_decode_installed_os(all_plus_junk, 4, &mask));
    assert(mask == STAGE0_OS_ALL_MASK);
    assert(erhai_boot_have_android(mask));
    assert(erhai_boot_have_linux(mask));

    /* macOS + Android only (03:43 case: linux_rootfs empty): have-linux is false,
     * have-android is true, request-next rejects linux and accepts android/macos/menu. */
    const uint8_t mac_and[4] = { static_cast<uint8_t>(STAGE0_OS_MACOS | STAGE0_OS_ANDROID), 0, 0, 0 };
    assert(erhai_boot_decode_installed_os(mac_and, 4, &mask));
    assert(mask == (STAGE0_OS_MACOS | STAGE0_OS_ANDROID));
    assert(erhai_boot_have_android(mask));
    assert(!erhai_boot_have_linux(mask));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_MACOS));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_ANDROID));
    assert(!erhai_boot_request_allowed(mask, STAGE0_ID_LINUX));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_MENU));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_FASTBOOT));
    assert(!erhai_boot_request_allowed(mask, STAGE0_ID_NONE));
    assert(!erhai_boot_request_allowed(mask, 6u));

    /* macOS + Linux only (temp boot / no Android): have-android false, have-linux true. */
    const uint8_t mac_lnx[4] = { static_cast<uint8_t>(STAGE0_OS_MACOS | STAGE0_OS_LINUX), 0, 0, 0 };
    assert(erhai_boot_decode_installed_os(mac_lnx, 4, &mask));
    assert(!erhai_boot_have_android(mask));
    assert(erhai_boot_have_linux(mask));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_MACOS));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_LINUX));
    assert(!erhai_boot_request_allowed(mask, STAGE0_ID_ANDROID));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_MENU));

    /* Empty inventory: no OS target allowed, menu and fastboot still allowed. */
    const uint8_t empty[4] = { 0, 0, 0, 0 };
    assert(erhai_boot_decode_installed_os(empty, 4, &mask) && mask == 0u);
    assert(!erhai_boot_have_android(mask) && !erhai_boot_have_linux(mask));
    assert(!erhai_boot_request_allowed(mask, STAGE0_ID_MACOS));
    assert(!erhai_boot_request_allowed(mask, STAGE0_ID_LINUX));
    assert(!erhai_boot_request_allowed(mask, STAGE0_ID_ANDROID));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_MENU));
    assert(erhai_boot_request_allowed(mask, STAGE0_ID_FASTBOOT));

    /* Power-off clears only pending fastboot requests. */
    assert(erhai_boot_clear_on_poweroff(STAGE0_ID_FASTBOOT));
    assert(!erhai_boot_clear_on_poweroff(STAGE0_ID_NONE));
    assert(!erhai_boot_clear_on_poweroff(STAGE0_ID_ANDROID));
    assert(!erhai_boot_clear_on_poweroff(STAGE0_ID_MACOS));
    assert(!erhai_boot_clear_on_poweroff(STAGE0_ID_LINUX));
    assert(!erhai_boot_clear_on_poweroff(STAGE0_ID_MENU));

    return 0;
}
