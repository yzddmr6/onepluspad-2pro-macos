/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The NT36536 protocol against a model of the controller that sees only the pins. Built as C: the headers serve C and C++. */
#include <stdio.h>
#include "controller.h"
#include "Nt36536Protocol.h"

static uint8_t image[IMAGE_BYTES];
static struct touch_spi *waiting;
static inline void touch_delay_us(unsigned us) { waiting->select_held = waiting->select_out && us >= 2; }
static inline void touch_sleep_ms(unsigned ms) { waiting->slept_ms += ms; }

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

        seal(report);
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
