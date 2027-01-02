/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The NT36536 (XN242, two cascaded chips without flash): identification, firmware download and touch report.
 * Header only, C and C++, no C library; TouchSpiTiming.h says what the including file provides, and touch_spi_engine() below.
 * Register sequence references drivers/input/touchscreen/nt36536/nt36536.c (linux-sm8750
 * e87020348141086978e542fcd9661fbf4359e82a) and the XN242 cascade SRAM layout in
 * linux0922/UniXNU-erhai@5d1f305549cb2c5376f583e08a628546efca064b. */
#ifndef ERHAI_NT36536_PROTOCOL_H
#define ERHAI_NT36536_PROTOCOL_H
#include "TouchSpiTiming.h"

/* nt36536.c msleep(500): from the panel's power-up or reset to the first transfer. */
#define NT36536_SETTLE_MS       500u
/* nt36536.c nvt_bootloader_reset. */
#define NT36536_RESET_MS        5u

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

enum nt36536_step {
    NT36536_RESET, NT36536_IDENTIFY, NT36536_DESCRIBE, NT36536_UPLOAD, NT36536_COPY, NT36536_BOOT, NT36536_STARTED
};

/* How far nt36536_start_step() has got: all zero at first. */
struct nt36536_start {
    enum nt36536_step step;     /* the next one */
    unsigned part, count;       /* of the image; bytes of that part sent, or polls made */
    const char *failed;         /* the step that failed, with the answer it failed on in reply */
    struct nt36536_trim trim;
    struct touch_spi_levels levels;
    struct nt36536_reply reply; /* NT36536_FIRMWARE_INFO of a controller that has started */
};

struct nt36536_contact {
    uint8_t id;
    int32_t x, y;
};

/* One whole chip select over a serial engine: first and size bytes of tx, or first, one byte of 0 and size bytes into rx.
 * 0: there is none, or it failed, and the pins have to do it. */
static inline int touch_spi_engine(struct touch_spi *spi, uint8_t first, const uint8_t *tx, uint8_t *rx, unsigned size);

static inline void nt36536_select_page(struct touch_spi *spi, uint32_t address)
{
    const uint8_t page[2] = {(uint8_t)(address >> 15), (uint8_t)(address >> 7)};
    int mosi_high = 1;
    if (touch_spi_engine(spi, 0xff, page, 0, sizeof(page))) return;
    touch_spi_begin(spi);
    touch_spi_set(spi, TOUCH_SPI_MOSI, 1);
    touch_spi_write_byte(spi, 0xff, &mosi_high, 1);
    for (unsigned n = 0; n < sizeof(page); ++n) touch_spi_write_byte(spi, page[n], &mosi_high, 1);
    touch_spi_end(spi);
}

static inline void nt36536_write(struct touch_spi *spi, uint32_t address, const uint8_t *data, unsigned size)
{
    const uint8_t first = (uint8_t)(0x80u | (address & 0x7fu));
    int mosi_high = 1;
    nt36536_select_page(spi, address);
    if (touch_spi_engine(spi, first, data, 0, size)) return;
    touch_spi_begin(spi);
    touch_spi_set(spi, TOUCH_SPI_MOSI, 1);
    touch_spi_write_byte(spi, first, &mosi_high, 1);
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
    const uint8_t first = (uint8_t)(address & 0x7fu);
    int mosi_high = 0;
    nt36536_select_page(spi, address);
    if (touch_spi_engine(spi, first, 0, data, size)) return;
    touch_spi_begin(spi);
    touch_spi_set(spi, TOUCH_SPI_MOSI, 0);
    touch_spi_write_byte(spi, first, &mosi_high, 0);
    touch_spi_write_byte(spi, 0, &mosi_high, 0);
    touch_spi_pace(spi);
    for (unsigned n = 0; n < size; ++n) data[n] = touch_spi_read_byte(spi);
    touch_spi_end(spi);
}

/* After a reset; 0 if the chip is another one. levels collects the bus during the address byte, the idle chip select
 * included. */
static inline int nt36536_read_trim(struct touch_spi *spi, struct nt36536_trim *trim, struct touch_spi_levels *levels)
{
    const uint8_t zeros[6] = {0, 0, 0, 0, 0, 0};
    nt36536_write(spi, 0x1fb104, zeros, sizeof(zeros));
    /* Linux leaves the trim page selected between the dummy write and read. */
    if (!touch_spi_engine(spi, 0x04, 0, trim->id, sizeof(trim->id))) {
        touch_spi_sample(spi, levels, 1u << TOUCH_SPI_CS);
        touch_spi_begin(spi);
        trim->address_rx = touch_spi_exchange_byte(spi, 0x04, levels);
        trim->dummy_rx = touch_spi_exchange_byte(spi, 0, 0);
        for (unsigned n = 0; n < sizeof(trim->id); ++n) trim->id[n] = touch_spi_exchange_byte(spi, 0, 0);
        touch_spi_end(spi);
    }
    /* Byte two is unmasked in the silicon trim table. */
    return trim->id[0] == 0x15 && trim->id[1] == 0x0e && trim->id[3] == 0x23 && trim->id[4] == 0x65 && trim->id[5] == 0x03;
}

/* nt36536.h RST_COMPLETE_STATE: RESET_STATE_INIT..RESET_STATE_MAX. */
static inline int nt36536_reset_complete(uint8_t state)
{
    return state >= 0xa0 && state <= 0xaf;
}

static inline unsigned nt36536_start_failed(struct nt36536_start *start, const char *step)
{
    start->failed = step;
    start->step = NT36536_STARTED;
    return 0;
}

/* Starts the controller, NT36536_SETTLE_MS after its power-up, with the 258048-byte image: one step per call, none longer than
 * a block of the image takes. Returns how many milliseconds have to pass before the next call. NT36536_STARTED is the end. */
static inline unsigned nt36536_start_step(struct touch_spi *spi, const uint8_t *image, struct nt36536_start *start)
{
    static const struct {
        uint32_t address, offset, size, crc;
    } parts[4] = {
        {0, 0x250, 0x1fe44, 0xa6b863ae}, {0x100000, 0x22000, 0x159f8, 0xdf14ad7e},
        {0x1159f8, 0, 0x100, 0}, {0x115af8, 0x100, 0x100, 0},
    };
    enum { BLOCK_BYTES = 1024 };
    uint8_t *state = start->reply.bytes;

    switch (start->step) {
    case NT36536_RESET:
        nt36536_write_word(spi, NT36536_BOOTLOADER, 0x69, 1);
        start->step = NT36536_IDENTIFY;
        return NT36536_RESET_MS;
    case NT36536_IDENTIFY:
        if (!nt36536_read_trim(spi, &start->trim, &start->levels)) return nt36536_start_failed(start, "trim");
        start->reply.length = 1;
        nt36536_read(spi, 0x1fb12c, state, 1);
        if (*state & 1) return nt36536_start_failed(start, "cascade");
        nt36536_write_word(spi, NT36536_BOOTLOADER, 0x69, 1);
        start->step = NT36536_DESCRIBE;
        return NT36536_RESET_MS;
    case NT36536_DESCRIBE:
        for (unsigned i = 0; i < 2; ++i) {
            const uint32_t reg = 0x1fcc30 + 16 * i;
            nt36536_write_word(spi, reg, parts[i].address, 3);
            nt36536_write_word(spi, reg + 4, parts[i].size - 1, 3);
            nt36536_write_word(spi, reg + 8, parts[i].crc, 4);
        }
        nt36536_write_word(spi, NT36536_AUTO_COPY, 0x56, 1);
        start->step = NT36536_UPLOAD;
        return 0;
    case NT36536_UPLOAD: {
        const uint32_t sent = start->count, left = parts[start->part].size - sent;
        nt36536_write(spi, parts[start->part].address + sent, image + parts[start->part].offset + sent,
                      left < BLOCK_BYTES ? left : BLOCK_BYTES);
        start->count += BLOCK_BYTES;
        if (left <= BLOCK_BYTES) {
            start->count = 0;
            if (++start->part == 4) start->step = NT36536_COPY;
        }
        return 0;
    }
    case NT36536_COPY:
        /* nt36536.c nvt_check_tx_auto_copy: 200 polls, 1 ms apart. */
        nt36536_read(spi, NT36536_AUTO_COPY, state, 1);
        if (*state) return ++start->count < 200 ? 1 : nt36536_start_failed(start, "SRAM copy");
        /* nt36536.c nvt_fw_crc_enable, then nvt_boot_ready. */
        nt36536_write_word(spi, NT36536_RESET_STATE, 0, 1);
        nt36536_write_word(spi, NT36536_HOST_COMMAND, 0xae, 1);
        nt36536_write_word(spi, 0x1fb50d, 1, 1);
        start->count = 0;
        start->step = NT36536_BOOT;
        return 10;
    case NT36536_BOOT:
        /* nt36536.c nvt_check_fw_reset_state: 11 polls, 10 ms before each. */
        nt36536_read(spi, NT36536_RESET_STATE, state, 1);
        if (!nt36536_reset_complete(*state)) return ++start->count < 11 ? 10 : nt36536_start_failed(start, "boot state");
        start->reply.length = NT36536_INFO_BYTES;
        nt36536_read(spi, NT36536_FIRMWARE_INFO, state, NT36536_INFO_BYTES);
        if ((unsigned)state[0] + state[1] != 255) return nt36536_start_failed(start, "firmware info");
        start->step = NT36536_STARTED;
        return 0;
    case NT36536_STARTED:
        break;
    }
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
 * In wide mode (1/10-pixel 16-bit sensor coordinates), preserves full 10x sub-pixel coordinates and writes *scale_out = 10
 * (1 otherwise) so HID scaling avoids whole-pixel quantization. Returns how many. */
static inline unsigned nt36536_contacts_scaled(const uint8_t *report, int wide, int32_t width, int32_t height,
                                               struct nt36536_contact out[NT36536_MAX_CONTACTS], int32_t *scale_out)
{
    const int32_t scale = wide ? 10 : 1;
    if (scale_out) *scale_out = scale;
    if (width <= 0 || height <= 0 || width > INT32_MAX / scale || height > INT32_MAX / scale) return 0;
    const int32_t max_x = width * scale;
    const int32_t max_y = height * scale;
    unsigned count = 0, seen = 0;
    for (unsigned slot = 0; slot < NT36536_MAX_CONTACTS; ++slot) {
        const uint8_t *p = report + 6 * slot;
        const unsigned id = p[0] >> 3, status = p[0] & 7u;
        if (!id || id > NT36536_MAX_CONTACTS || (status != 1 && status != 2) || (seen & (1u << (id - 1)))) continue;
        const int32_t x = wide ? ((p[1] << 8) | p[2]) : ((p[1] << 4) | (p[3] >> 4));
        const int32_t y = wide ? ((p[3] << 8) | p[4]) : ((p[2] << 4) | (p[3] & 15));
        if (x >= max_x || y >= max_y) continue;
        seen |= 1u << (id - 1);
        out[count].id = (uint8_t)id;
        out[count].x = y;
        out[count].y = max_x - 1 - x;
        ++count;
    }
    return count;
}

/* Whole-pixel contacts for callers that work on integer panel coordinates (e.g. UEFI boot manager).
 * Delegates to nt36536_contacts_scaled(): for raw_x in [0, 10*width), (10*width - 1 - raw_x) / 10 == width - 1 - (raw_x / 10). */
static inline unsigned nt36536_contacts(const uint8_t *report, int wide, int32_t width, int32_t height,
                                        struct nt36536_contact out[NT36536_MAX_CONTACTS])
{
    int32_t scale = 1;
    const unsigned count = nt36536_contacts_scaled(report, wide, width, height, out, &scale);
    if (scale > 1) {
        for (unsigned i = 0; i < count; ++i) {
            out[i].x /= scale;
            out[i].y /= scale;
        }
    }
    return count;
}

#endif
