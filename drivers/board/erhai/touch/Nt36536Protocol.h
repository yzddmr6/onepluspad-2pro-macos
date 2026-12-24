/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The NT36536 (XN242, two cascaded chips without flash): identification, firmware download and touch report.
 * Header only, C and C++, no C library; TouchSpiTiming.h says what the including file provides.
 * Register sequence references drivers/input/touchscreen/nt36536/nt36536.c (linux-sm8750
 * e87020348141086978e542fcd9661fbf4359e82a) and the XN242 cascade SRAM layout in
 * linux0922/UniXNU-erhai@5d1f305549cb2c5376f583e08a628546efca064b. */
#ifndef ERHAI_NT36536_PROTOCOL_H
#define ERHAI_NT36536_PROTOCOL_H
#include "TouchSpiTiming.h"

/* nt36536.c msleep(500): from the panel's power-up or reset to the first transfer. */
#define NT36536_SETTLE_MS       500u

#define NT36536_REPORT          0x130900u
#define NT36536_HOST_COMMAND    0x130950u
#define NT36536_RESET_STATE     0x130960u
#define NT36536_FIRMWARE_INFO   0x130978u
#define NT36536_BOOTLOADER      0x1fb43eu
#define NT36536_AUTO_COPY       0x1fc825u

#define NT36536_INFO_BYTES      38u
/* Ten contacts of six bytes, four more bytes and the checksum; the pen's tail follows. */
#define NT36536_TOUCH_BYTES     65u
#define NT36536_MAX_CONTACTS    10u

struct nt36536_trim {
    uint8_t id[6];
    uint8_t address_rx, dummy_rx;
};

/* What the controller answered last. */
struct nt36536_reply {
    uint8_t bytes[NT36536_INFO_BYTES];
    unsigned length;
};

struct nt36536_contact {
    uint8_t id;
    int32_t x, y;
};

/* nt36536.c nvt_bootloader_reset. */
static inline void nt36536_bootloader_reset(struct touch_spi *spi)
{
    touch_spi_write_word(spi, NT36536_BOOTLOADER, 0x69, 1);
    touch_sleep_ms(5);
}

/* The first step after NT36536_SETTLE_MS; 0 if the chip is another one. levels collects the bus during the address byte,
 * the idle chip select included. */
static inline int nt36536_read_trim(struct touch_spi *spi, struct nt36536_trim *trim, struct touch_spi_levels *levels)
{
    const uint8_t zeros[6] = {0, 0, 0, 0, 0, 0};
    nt36536_bootloader_reset(spi);
    touch_spi_write(spi, 0x1fb104, zeros, sizeof(zeros));
    /* Linux leaves the trim page selected between the dummy write and read. */
    touch_spi_sample(spi, levels, 1u << TOUCH_SPI_CS);
    touch_spi_begin(spi);
    trim->address_rx = touch_spi_exchange_byte(spi, 0x04, levels);
    trim->dummy_rx = touch_spi_exchange_byte(spi, 0, 0);
    for (unsigned n = 0; n < sizeof(trim->id); ++n) trim->id[n] = touch_spi_exchange_byte(spi, 0, 0);
    touch_spi_end(spi);
    /* Byte two is unmasked in the silicon trim table. */
    return trim->id[0] == 0x15 && trim->id[1] == 0x0e && trim->id[3] == 0x23 && trim->id[4] == 0x65 && trim->id[5] == 0x03;
}

/* nt36536.h RST_COMPLETE_STATE: RESET_STATE_INIT..RESET_STATE_MAX. */
static inline int nt36536_reset_complete(uint8_t state)
{
    return state >= 0xa0 && state <= 0xaf;
}

/* Downloads the 258048-byte image after nt36536_read_trim() and starts it. Returns null with NT36536_FIRMWARE_INFO in reply,
 * or the name of the step that failed with the answer it failed on. */
static inline const char *nt36536_load(struct touch_spi *spi, const uint8_t *image, struct nt36536_reply *reply)
{
    static const struct {
        uint32_t address, offset, size, crc;
    } parts[4] = {
        {0, 0x250, 0x1fe44, 0xa6b863ae}, {0x100000, 0x22000, 0x159f8, 0xdf14ad7e},
        {0x1159f8, 0, 0x100, 0}, {0x115af8, 0x100, 0x100, 0},
    };
    uint8_t *state = reply->bytes;

    reply->length = 1;
    touch_spi_read(spi, 0x1fb12c, state, 1);
    if (*state & 1) return "cascade";
    nt36536_bootloader_reset(spi);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t reg = 0x1fcc30 + 16 * i;
        touch_spi_write_word(spi, reg, parts[i].address, 3);
        touch_spi_write_word(spi, reg + 4, parts[i].size - 1, 3);
        touch_spi_write_word(spi, reg + 8, parts[i].crc, 4);
    }
    touch_spi_write_word(spi, NT36536_AUTO_COPY, 0x56, 1);
    for (unsigned i = 0; i < 4; ++i) {
        for (uint32_t n = 0; n < parts[i].size; n += 1024) {
            const uint32_t left = parts[i].size - n;
            touch_spi_write(spi, parts[i].address + n, image + parts[i].offset + n, left < 1024 ? left : 1024);
        }
    }
    /* nt36536.c nvt_check_tx_auto_copy: 200 polls, 1 ms after each that is not done. */
    *state = 0xff;
    for (unsigned n = 0; n < 200 && *state; ++n) {
        touch_spi_read(spi, NT36536_AUTO_COPY, state, 1);
        if (*state) touch_sleep_ms(1);
    }
    if (*state) return "SRAM copy";
    /* nt36536.c nvt_fw_crc_enable, then nvt_boot_ready. */
    touch_spi_write_word(spi, NT36536_RESET_STATE, 0, 1);
    touch_spi_write_word(spi, NT36536_HOST_COMMAND, 0xae, 1);
    touch_spi_write_word(spi, 0x1fb50d, 1, 1);
    /* nt36536.c nvt_check_fw_reset_state: 11 polls, 10 ms before each. */
    for (unsigned n = 0; n < 11; ++n) {
        touch_sleep_ms(10);
        touch_spi_read(spi, NT36536_RESET_STATE, state, 1);
        if (nt36536_reset_complete(*state)) break;
    }
    if (!nt36536_reset_complete(*state)) return "boot state";
    reply->length = NT36536_INFO_BYTES;
    touch_spi_read(spi, NT36536_FIRMWARE_INFO, reply->bytes, NT36536_INFO_BYTES);
    if ((unsigned)reply->bytes[0] + reply->bytes[1] != 255) return "firmware info";
    return 0;
}

/* From NT36536_FIRMWARE_INFO: contacts come in tenths of a panel pixel, 16 bits each, instead of whole pixels in 12. */
static inline int nt36536_wide_contacts(const uint8_t *info)
{
    return info[12] == 0xf1;
}

/* Verifies the boot signature: the reset state, and the firmware version beside its complement (and matching the loaded
 * image's when known: expected_version, else 0). */
static inline int nt36536_running(uint8_t reset_state, uint8_t version, uint8_t version_bar, uint8_t expected_version)
{
    if (!nt36536_reset_complete(reset_state)) return 0;
    if (!version || version == 0xff || (unsigned)version + version_bar != 255) return 0;
    return !expected_version || version == expected_version;
}

/* nt36536.c nvt_fw_recovery: six 0x77 bytes request firmware recovery. */
static inline int nt36536_recovery_report(const uint8_t *report)
{
    for (unsigned i = 0; i < 6; ++i)
        if (report[i] != 0x77) return 0;
    return 1;
}

/* nt36536.c nvt_report_checksum over the touch half. */
static inline int nt36536_touch_checksum_ok(const uint8_t *report)
{
    uint8_t sum = 0;
    for (unsigned i = 0; i < NT36536_TOUCH_BYTES; ++i) sum = (uint8_t)(sum + report[i]);
    return !sum;
}

/* The contacts of a report whose checksum is right, from the sensor's width x height portrait axes to the landscape panel's.
 * Returns how many. */
static inline unsigned nt36536_contacts(const uint8_t *report, int wide, int32_t width, int32_t height,
                                        struct nt36536_contact out[NT36536_MAX_CONTACTS])
{
    unsigned count = 0, seen = 0;
    for (unsigned slot = 0; slot < NT36536_MAX_CONTACTS; ++slot) {
        const uint8_t *p = report + 6 * slot;
        const unsigned id = p[0] >> 3, status = p[0] & 7u;
        if (!id || id > NT36536_MAX_CONTACTS || (status != 1 && status != 2) || (seen & (1u << (id - 1)))) continue;
        const int32_t x = wide ? ((p[1] << 8) | p[2]) / 10 : (p[1] << 4) | (p[3] >> 4);
        const int32_t y = wide ? ((p[3] << 8) | p[4]) / 10 : (p[2] << 4) | (p[3] & 15);
        if (x >= width || y >= height) continue;
        seen |= 1u << (id - 1);
        out[count].id = (uint8_t)id;
        out[count].x = y;
        out[count].y = width - 1 - x;
        ++count;
    }
    return count;
}

#endif
