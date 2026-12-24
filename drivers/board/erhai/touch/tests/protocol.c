/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The NT36536 protocol against a model of the controller that sees only the pins. Built as C: the headers serve C and C++. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Nt36536Protocol.h"

enum { IMAGE_BYTES = 258048, SRAM_BYTES = 0x115bf8 };

struct touch_spi {
    int level[4];
    uint8_t rx[8 + 1024];       /* the bytes of this chip select */
    unsigned bytes, bits, shift;
    uint32_t page;
    int paced;                  /* since the last clock edge: 1 queued, 2 behind a barrier */
    int needs_barrier;          /* the transfer returns data */
    int select_out, select_held;        /* the last chip select edge: behind a barrier, then held for 2 us */
    unsigned slept_ms, resets, copy_reads, state_reads;
    /* What the controller does. */
    uint8_t trim[6], cascade, version_bar;
    unsigned copy_polls, state_polls;
    /* What it was given. */
    uint8_t crc[2][12], host_command, reset_state, boot_ready;
    int trim_cleared, copy_armed;
    uint32_t uploaded;
};

static uint8_t image[IMAGE_BYTES], sram[SRAM_BYTES], written[SRAM_BYTES];

static uint8_t chip_read(struct touch_spi *s, uint32_t address)
{
    static const uint8_t info[14] = {0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xf1, 0};
    if (address >= 0x1fb104 && address < 0x1fb10a) return s->trim[address - 0x1fb104];
    if (address == 0x1fb12c) return s->cascade;
    if (address == 0x1fc825) {
        assert(!s->copy_reads || s->slept_ms >= 1);
        s->slept_ms = 0;
        return ++s->copy_reads >= s->copy_polls ? 0 : 0x56;
    }
    if (address == 0x130960) {
        assert(s->slept_ms >= 10);
        s->slept_ms = 0;
        return ++s->state_reads >= s->state_polls ? 0xa1 : s->reset_state;
    }
    if (address == 0x130979) return s->version_bar;
    if (address >= 0x130978 && address < 0x130978 + sizeof(info)) return info[address - 0x130978];
    return 0;
}

static void chip_write(struct touch_spi *s, uint32_t address, uint8_t value)
{
    if (address < SRAM_BYTES) {
        assert(s->copy_armed && !written[address]);
        written[address] = 1;
        sram[address] = value;
        ++s->uploaded;
    } else if (address == 0x1fb43e) {
        assert(value == 0x69);
        ++s->resets;
        s->slept_ms = 0;
    } else if (address >= 0x1fb104 && address < 0x1fb10a) {
        assert(!value && s->slept_ms >= 5);
        s->trim_cleared = 1;
    } else if (address >= 0x1fcc30 && address < 0x1fcc50) {
        assert(s->resets == 2 && s->slept_ms >= 5 && !s->copy_armed && (address & 15) < 12);
        s->crc[(address - 0x1fcc30) / 16][address & 15] = value;
    } else if (address == 0x1fc825) {
        assert(value == 0x56);
        s->copy_armed = 1;
    } else if (address == 0x130960) {
        s->reset_state = value;
    } else if (address == 0x130950) {
        s->host_command = value;
    } else {
        assert(address == 0x1fb50d && value == 1 && s->host_command == 0xae);
        s->boot_ready = 1;
        s->slept_ms = 0;
    }
}

static void chip_deselect(struct touch_spi *s)
{
    assert(!s->bits && s->bytes);
    if (s->rx[0] == 0xff) {
        assert(s->bytes == 3);
        s->page = (uint32_t)s->rx[1] << 15 | (uint32_t)s->rx[2] << 7;
    } else if (s->rx[0] & 0x80) {
        for (unsigned n = 1; n < s->bytes; ++n) chip_write(s, s->page + (s->rx[0] & 0x7fu) + n - 1, s->rx[n]);
    }
}

static inline void touch_spi_set(struct touch_spi *s, enum touch_spi_pin pin, int high)
{
    assert(pin != TOUCH_SPI_MISO);
    if (pin == TOUCH_SPI_MOSI) assert(!s->level[TOUCH_SPI_CLK]);
    if (pin == TOUCH_SPI_CS) {
        assert(!s->level[TOUCH_SPI_CLK]);
        if (high) {
            assert(s->paced == 2);
            chip_deselect(s);
        } else {
            assert(s->select_held);
        }
        s->bytes = s->bits = 0;
        s->needs_barrier = s->select_out = s->select_held = 0;
    }
    if (pin == TOUCH_SPI_CLK) {
        assert(high != s->level[pin] && s->paced && !s->level[TOUCH_SPI_CS] && s->select_held);
        /* Once the first byte asks for data, a bit is sampled on this side: its clock edge has to be out before the wait. */
        if (s->needs_barrier) assert(s->paced == 2);
        /* A barrier for each edge of a write makes the upload four times as long. */
        if (s->bytes && (s->rx[0] & 0x80)) assert(s->paced == 1);
        if (high) {
            if (!s->bits && s->bytes >= 2 && !(s->rx[0] & 0x80)) {
                const uint32_t address = s->page + s->rx[0] + s->bytes - 2;
                s->shift = (unsigned)chip_read(s, address) << 8;
            }
            s->level[TOUCH_SPI_MISO] = s->shift >> 15 & 1;
            s->shift = (s->shift << 1 & 0xff00u) | (s->shift << 1 & 0xfeu) | (unsigned)s->level[TOUCH_SPI_MOSI];
            if (++s->bits == 8) {
                assert(s->bytes < sizeof(s->rx));
                s->rx[s->bytes++] = (uint8_t)s->shift;
                s->bits = 0;
                s->needs_barrier = !(s->rx[0] & 0x80);
                s->shift = 0;
            }
        }
        s->paced = 0;
    }
    s->level[pin] = high;
}

static inline uint32_t touch_spi_get(struct touch_spi *s, enum touch_spi_pin pin) { return (uint32_t)s->level[pin] | 2u; }
static inline void touch_spi_barrier(struct touch_spi *s) { s->select_out = 1; }
static inline void touch_spi_pace(struct touch_spi *s) { s->paced = 2; }
static inline void touch_spi_pace_queued(struct touch_spi *s) { s->paced = 1; }
static inline void touch_spi_pace_loaded(struct touch_spi *s, uint32_t sample)
{
    assert(sample == touch_spi_get(s, TOUCH_SPI_MISO));
    s->paced = 2;
}
static struct touch_spi *waiting;
static inline void touch_delay_us(unsigned us) { waiting->select_held = waiting->select_out && us >= 2; }
static inline void touch_sleep_ms(unsigned ms) { waiting->slept_ms += ms; }

static struct touch_spi chip(void)
{
    struct touch_spi s = {.trim = {0x15, 0x0e, 0x7a, 0x23, 0x65, 0x03}, .version_bar = 0xed, .copy_polls = 3, .state_polls = 4};
    s.level[TOUCH_SPI_CS] = s.select_held = 1;
    memset(written, 0, sizeof(written));
    return s;
}

static const char *load(struct touch_spi *s, struct nt36536_reply *reply)
{
    struct nt36536_trim trim;
    struct touch_spi_levels levels = {0, 0, 0};
    waiting = s;
    assert(nt36536_read_trim(s, &trim, &levels) && s->trim_cleared);
    assert(!memcmp(trim.id, s->trim, sizeof(trim.id)));
    assert(!levels.mismatched && (levels.high & 0xe) == 0xe && (levels.low & 0xe) == 0xe);
    return nt36536_load(s, image, reply);
}

static void test_download(void)
{
    /* Start, last offset and CRC of the two images, little endian. */
    static const uint8_t crc[2][12] = {
        {0x00, 0x00, 0x00, 0, 0x43, 0xfe, 0x01, 0, 0xae, 0x63, 0xb8, 0xa6},
        {0x00, 0x00, 0x10, 0, 0xf7, 0x59, 0x01, 0, 0x7e, 0xad, 0x14, 0xdf},
    };
    struct nt36536_reply reply;
    struct touch_spi s = chip();
    for (unsigned n = 0; n < IMAGE_BYTES; ++n) image[n] = (uint8_t)(n * 2654435761u >> 13);
    assert(!load(&s, &reply));
    assert(s.boot_ready && s.uploaded == 0x1fe44 + 0x159f8 + 0x200);
    assert(!memcmp(s.crc, crc, sizeof(crc)));
    assert(!memcmp(sram, image + 0x250, 0x1fe44));
    assert(!memcmp(sram + 0x100000, image + 0x22000, 0x159f8));
    assert(!memcmp(sram + 0x1159f8, image, 0x200));
    assert(reply.length == NT36536_INFO_BYTES && reply.bytes[0] == 0x12 && nt36536_wide_contacts(reply.bytes));
}

static void test_failures(void)
{
    struct nt36536_reply reply;
    struct nt36536_trim trim;
    struct touch_spi_levels levels = {0, 0, 0};
    for (unsigned n = 0; n < 6; ++n) {
        struct touch_spi s = chip();
        waiting = &s;
        s.trim[n] ^= 0x40;
        assert(nt36536_read_trim(&s, &trim, &levels) == (n == 2));
        assert(!s.uploaded);
    }

    struct touch_spi s = chip();
    s.cascade = 1;
    assert(!strcmp(load(&s, &reply), "cascade") && reply.length == 1 && reply.bytes[0] == 1 && s.resets == 1);

    s = chip();
    s.copy_polls = 201;
    assert(!strcmp(load(&s, &reply), "SRAM copy") && reply.bytes[0] == 0x56 && s.copy_reads == 200 && !s.boot_ready);
    s = chip();
    s.copy_polls = 200;
    assert(!load(&s, &reply));

    s = chip();
    s.state_polls = 12;
    assert(!strcmp(load(&s, &reply), "boot state") && reply.length == 1 && s.state_reads == 11);
    s = chip();
    s.state_polls = 11;
    assert(!load(&s, &reply));

    s = chip();
    s.version_bar = 0xec;
    assert(!strcmp(load(&s, &reply), "firmware info") && reply.length == NT36536_INFO_BYTES && reply.bytes[1] == 0xec);
}

static void test_running(void)
{
    assert(nt36536_running(0xa0, 0x12, 0xed, 0x12));
    assert(nt36536_running(0xaf, 0x12, 0xed, 0));
    /* Reset / unprogrammed SRAM (0x00 or 0xff) is rejected. */
    assert(!nt36536_running(0x00, 0x12, 0xed, 0x12));
    assert(!nt36536_running(0x9f, 0x12, 0xed, 0x12));
    assert(!nt36536_running(0xb0, 0x12, 0xed, 0x12));
    assert(!nt36536_running(0xa3, 0x00, 0xff, 0));
    assert(!nt36536_running(0xa3, 0xff, 0x00, 0));
    assert(!nt36536_running(0xa3, 0x12, 0xec, 0x12));
    assert(!nt36536_running(0xa3, 0x13, 0xec, 0x12));
}

static void put(uint8_t *report, unsigned slot, unsigned id, unsigned status, unsigned x, unsigned y, int wide)
{
    uint8_t *p = report + 6 * slot;
    p[0] = (uint8_t)(id << 3 | status);
    p[1] = (uint8_t)(wide ? x * 10 >> 8 : x >> 4);
    p[2] = (uint8_t)(wide ? x * 10 : y >> 4);
    p[3] = (uint8_t)(wide ? y * 10 >> 8 : (x & 15) << 4 | (y & 15));
    p[4] = (uint8_t)(wide ? y * 10 + 9 : 0);    /* tenths round down */
}

static void test_report(void)
{
    for (int wide = 0; wide < 2; ++wide) {
        uint8_t report[NT36536_TOUCH_BYTES] = {0};
        struct nt36536_contact c[NT36536_MAX_CONTACTS];
        put(report, 0, 3, 1, 100, 200, wide);
        put(report, 1, 4, 2, 2400, 10, wide);   /* beyond the sensor: does not claim its id */
        put(report, 2, 4, 2, 2399, 3391, wide);
        put(report, 3, 3, 1, 5, 5, wide);       /* a second contact 3 */
        put(report, 4, 5, 3, 5, 5, wide);       /* lifted */
        put(report, 5, 11, 1, 5, 5, wide);
        put(report, 6, 0, 1, 5, 5, wide);
        put(report, 7, 6, 1, 5, 3392, wide);
        put(report, 9, 10, 1, 0, 0, wide);
        assert(nt36536_contacts(report, wide, 2400, 3392, c) == 3);
        assert(c[0].id == 3 && c[0].x == 200 && c[0].y == 2299);
        assert(c[1].id == 4 && c[1].x == 3391 && c[1].y == 0);
        assert(c[2].id == 10 && c[2].x == 0 && c[2].y == 2399);

        uint8_t sum = 0;
        for (unsigned n = 0; n < sizeof(report) - 1; ++n) sum = (uint8_t)(sum + report[n]);
        report[64] = (uint8_t)-sum;
        assert(nt36536_touch_checksum_ok(report) && !nt36536_recovery_report(report));
        report[64] ^= 1;
        assert(!nt36536_touch_checksum_ok(report));
        memset(report, 0x77, 6);
        assert(nt36536_recovery_report(report));
        report[5] = 0x76;
        assert(!nt36536_recovery_report(report));
    }
}

int main(void)
{
    test_download();
    test_failures();
    test_running();
    test_report();
    puts("touch protocol: passed");
    return 0;
}
