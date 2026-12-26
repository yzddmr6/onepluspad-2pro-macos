/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A model of the NT36536 that sees only the pins. The including file defines TouchSpiTiming.h's two delays. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "TouchSpiTiming.h"

enum { IMAGE_BYTES = 258048, SRAM_BYTES = 0x115bf8 };

struct touch_spi {
    volatile uint32_t *regs[4]; /* as TouchSpiTlmm.h's, unused here */
    uint64_t half_cycle_ticks;
    int level[4];
    uint8_t rx[8 + 1024];       /* the bytes of this chip select */
    unsigned bytes, bits, shift;
    uint32_t page;
    int paced;                  /* since the last clock edge: 1 queued, 2 behind a barrier */
    int needs_barrier;          /* the transfer returns data */
    int select_out, select_held;        /* the last chip select edge: behind a barrier, then held for 2 us */
    unsigned slept_ms, resets, copy_reads, state_reads, cmd_reads, cmd_writes;
    int selected;               /* ever, and what had been slept by then */
    unsigned settled_ms;
    /* What the controller does. */
    uint8_t trim[6], cascade, version_bar;
    unsigned copy_polls, state_polls, cmd_polls;
    uint8_t cmd_busy_value;
    uint8_t report[65];
    /* What it was given. */
    uint8_t crc[2][12], host_command, reset_state, boot_ready;
    int trim_cleared, copy_armed;
    uint32_t uploaded;
};

static uint8_t sram[SRAM_BYTES], written[SRAM_BYTES];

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
    if (address == 0x130950) {
        assert(s->slept_ms >= 20);
        s->slept_ms = 0;
        if (++s->cmd_reads >= s->cmd_polls) return 0;
        return s->cmd_busy_value ? s->cmd_busy_value : s->host_command;
    }
    if (address == 0x130960) {
        assert(s->slept_ms >= 10);
        s->slept_ms = 0;
        return ++s->state_reads >= s->state_polls ? 0xa1 : s->reset_state;
    }
    if (address >= 0x130900 && address < 0x130941) return s->report[address - 0x130900];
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
        ++s->cmd_writes;
        s->slept_ms = 0;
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
    if (pin != TOUCH_SPI_MOSI && s->level[TOUCH_SPI_CS] && s->level[pin] == high) return;       /* the idle levels again */
    if (pin == TOUCH_SPI_MOSI) assert(!s->level[TOUCH_SPI_CLK]);
    if (pin == TOUCH_SPI_CS) {
        assert(!s->level[TOUCH_SPI_CLK]);
        if (high) {
            assert(s->paced == 2);
            chip_deselect(s);
        } else {
            assert(s->select_held);
            if (!s->selected) s->settled_ms = s->slept_ms;
            s->selected = 1;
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

static struct touch_spi chip(void)
{
    struct touch_spi s = {.trim = {0x15, 0x0e, 0x7a, 0x23, 0x65, 0x03}, .version_bar = 0xed, .copy_polls = 3, .state_polls = 4};
    s.level[TOUCH_SPI_CS] = s.select_held = 1;
    memset(written, 0, sizeof(written));
    return s;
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

/* Makes the 65 bytes add up to zero. */
static void seal(uint8_t *report)
{
    uint8_t sum = 0;
    for (unsigned n = 0; n < 64; ++n) sum = (uint8_t)(sum + report[n]);
    report[64] = (uint8_t)-sum;
}
