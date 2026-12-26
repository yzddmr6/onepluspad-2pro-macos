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
/* Stock nvt_drivers_nt36536_noflash.h:35 POINT_DATA_LEN (touch, pen and gesture payload). */
#define NT36536_REPORT_BYTES    120u
#define NT36536_MAX_CONTACTS    10u
/* Stock nvt_drivers_nt36536_noflash.h:125 CMD_OPEN_BLACK_GESTURE, .c:2589,2603. */
#define NT36536_CMD_WAKEUP_GESTURE 0x13u
#define NT36536_CMD_RETRIES     5u
#define NT36536_CMD_POLL_MS     20u
/* Stock nvt_drivers_nt36536_noflash.c:3109 msleep(50); linux-sm8750 nt36536.c:1980. */
#define NT36536_GESTURE_SETTLE_MS 50u
/* Stock nvt_drivers_nt36536_noflash.h:53 DTAP_DETECT, .c:2798-2807 extended prefix 30. */
#define NT36536_GESTURE_DOUBLE_TAP 15u
#define NT36536_GESTURE_EXTENDED 30u

enum nt36536_gesture_result {
    NT36536_GESTURE_INVALID = 0,
    NT36536_GESTURE_BAD_CHECKSUM,
    NT36536_GESTURE_RECOVERY,
    NT36536_GESTURE_OTHER,
    NT36536_GESTURE_DTAP,
};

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

static inline void nt36536_select_page(struct touch_spi *spi, uint32_t address)
{
    int mosi_high = 1;
    touch_spi_begin(spi);
    touch_spi_set(spi, TOUCH_SPI_MOSI, 1);
    touch_spi_write_byte(spi, 0xff, &mosi_high, 1);
    touch_spi_write_byte(spi, (uint8_t)(address >> 15), &mosi_high, 1);
    touch_spi_write_byte(spi, (uint8_t)(address >> 7), &mosi_high, 1);
    touch_spi_end(spi);
}

static inline void nt36536_write(struct touch_spi *spi, uint32_t address, const uint8_t *data, unsigned size)
{
    int mosi_high = 1;
    nt36536_select_page(spi, address);
    touch_spi_begin(spi);
    touch_spi_set(spi, TOUCH_SPI_MOSI, 1);
    touch_spi_write_byte(spi, (uint8_t)(0x80u | (address & 0x7fu)), &mosi_high, 1);
    for (unsigned n = 0; n < size; ++n) touch_spi_write_byte(spi, data[n], &mosi_high, 1);
    touch_spi_end(spi);
}

/* The low size bytes of value, least significant first. */
static inline void nt36536_write_word(struct touch_spi *spi, uint32_t address, uint32_t value, unsigned size)
{
    uint8_t data[4];
    for (unsigned i = 0; i < size; ++i) data[i] = (uint8_t)(value >> (8 * i));
    nt36536_write(spi, address, data, size);
}

static inline void nt36536_read(struct touch_spi *spi, uint32_t address, uint8_t *data, unsigned size)
{
    int mosi_high = 0;
    nt36536_select_page(spi, address);
    touch_spi_begin(spi);
    touch_spi_set(spi, TOUCH_SPI_MOSI, 0);
    touch_spi_write_byte(spi, (uint8_t)(address & 0x7fu), &mosi_high, 0);
    touch_spi_write_byte(spi, 0, &mosi_high, 0);
    touch_spi_pace(spi);
    for (unsigned n = 0; n < size; ++n) data[n] = touch_spi_read_byte(spi);
    touch_spi_end(spi);
}

/* nt36536.c nvt_bootloader_reset. */
static inline void nt36536_bootloader_reset(struct touch_spi *spi)
{
    nt36536_write_word(spi, NT36536_BOOTLOADER, 0x69, 1);
    touch_sleep_ms(5);
}

/* The first step after NT36536_SETTLE_MS; 0 if the chip is another one. levels collects the bus during the address byte,
 * the idle chip select included. */
static inline int nt36536_read_trim(struct touch_spi *spi, struct nt36536_trim *trim, struct touch_spi_levels *levels)
{
    const uint8_t zeros[6] = {0, 0, 0, 0, 0, 0};
    nt36536_bootloader_reset(spi);
    nt36536_write(spi, 0x1fb104, zeros, sizeof(zeros));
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
    nt36536_read(spi, 0x1fb12c, state, 1);
    if (*state & 1) return "cascade";
    nt36536_bootloader_reset(spi);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t reg = 0x1fcc30 + 16 * i;
        nt36536_write_word(spi, reg, parts[i].address, 3);
        nt36536_write_word(spi, reg + 4, parts[i].size - 1, 3);
        nt36536_write_word(spi, reg + 8, parts[i].crc, 4);
    }
    nt36536_write_word(spi, NT36536_AUTO_COPY, 0x56, 1);
    for (unsigned i = 0; i < 4; ++i) {
        for (uint32_t n = 0; n < parts[i].size; n += 1024) {
            const uint32_t left = parts[i].size - n;
            nt36536_write(spi, parts[i].address + n, image + parts[i].offset + n, left < 1024 ? left : 1024);
        }
    }
    /* nt36536.c nvt_check_tx_auto_copy: 200 polls, 1 ms after each that is not done. */
    *state = 0xff;
    for (unsigned n = 0; n < 200 && *state; ++n) {
        nt36536_read(spi, NT36536_AUTO_COPY, state, 1);
        if (*state) touch_sleep_ms(1);
    }
    if (*state) return "SRAM copy";
    /* nt36536.c nvt_fw_crc_enable, then nvt_boot_ready. */
    nt36536_write_word(spi, NT36536_RESET_STATE, 0, 1);
    nt36536_write_word(spi, NT36536_HOST_COMMAND, 0xae, 1);
    nt36536_write_word(spi, 0x1fb50d, 1, 1);
    /* nt36536.c nvt_check_fw_reset_state: 11 polls, 10 ms before each. */
    for (unsigned n = 0; n < 11; ++n) {
        touch_sleep_ms(10);
        nt36536_read(spi, NT36536_RESET_STATE, state, 1);
        if (nt36536_reset_complete(*state)) break;
    }
    if (!nt36536_reset_complete(*state)) return "boot state";
    reply->length = NT36536_INFO_BYTES;
    nt36536_read(spi, NT36536_FIRMWARE_INFO, reply->bytes, NT36536_INFO_BYTES);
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

/* The stock driver's nvt_wdt_fw_recovery: the firmware's watchdog ran out, and it says so until it is loaded again. */
#define NT36536_WATCHDOG_REPORTS 4
static inline int nt36536_watchdog_report(const uint8_t *report)
{
    for (unsigned i = 0; i < 6; ++i)
        if (report[i] != 0xfd && report[i] != 0xfe) return 0;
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

/* Stock nvt_drivers_nt36536_noflash.c:2587-2624 nvt_cmd_store: 5 retries, 20 ms poll until 0x00 ACK. */
static inline int nt36536_host_command(struct touch_spi *spi, uint8_t cmd)
{
    if (!cmd) return 0;
    uint8_t state = 0;
    for (unsigned n = 0; n < NT36536_CMD_RETRIES; ++n) {
        if (state != cmd) nt36536_write_word(spi, NT36536_HOST_COMMAND, cmd, 1);
        touch_sleep_ms(NT36536_CMD_POLL_MS);
        nt36536_read(spi, NT36536_HOST_COMMAND, &state, 1);
        if (!state) return 1;
    }
    return 0;
}

/* Stock nvt_drivers_nt36536_noflash.c:2798-2864, .h:51-66: after SPI prefix, raw id = frame[0] >> 3;
 * raw id 30 with func_type 1 unpacks extended gesture ID from frame[2] (including stock IDs 31..34). */
static inline enum nt36536_gesture_result nt36536_gesture_decode(const uint8_t *frame, unsigned len, uint8_t *out_id)
{
    if (out_id) *out_id = 0;
    if (!frame || len < NT36536_TOUCH_BYTES) return NT36536_GESTURE_INVALID;
    if (nt36536_recovery_report(frame)) return NT36536_GESTURE_RECOVERY;
    if (!nt36536_touch_checksum_ok(frame)) return NT36536_GESTURE_BAD_CHECKSUM;
    uint8_t id = (uint8_t)(frame[0] >> 3);
    if (id == NT36536_GESTURE_EXTENDED) {
        if (frame[1] != 1u) return NT36536_GESTURE_INVALID;
        id = frame[2];
        if (!id || id == NT36536_GESTURE_EXTENDED) return NT36536_GESTURE_INVALID;
    } else if (!id || id > NT36536_GESTURE_EXTENDED) {
        return NT36536_GESTURE_INVALID;
    }
    if (out_id) *out_id = id;
    return id == NT36536_GESTURE_DOUBLE_TAP ? NT36536_GESTURE_DTAP : NT36536_GESTURE_OTHER;
}

#endif
