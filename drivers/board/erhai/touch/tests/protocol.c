/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The NT36536 protocol against a model of the controller that sees only the pins. Built as C: the headers serve C and C++. */
#include <stdio.h>
#include "controller.h"
#include "Nt36536Protocol.h"

static uint8_t image[IMAGE_BYTES];
static struct touch_spi *waiting;
static inline void touch_delay_us(unsigned us) { waiting->select_held = waiting->select_out && us >= 2; }

static const char *load(struct touch_spi *s, struct nt36536_start *start)
{
    const int pins = !s->engine;
    memset(start, 0, sizeof(*start));
    waiting = s;
    while (start->step != NT36536_STARTED) {
        const unsigned before = s->edges;
        s->slept_ms += nt36536_start_step(s, image, start);
        /* At the most the page, the register and 1 KiB of the image. */
        assert(s->edges - before <= 16 * (3 + 1 + 1024));
    }
    assert(s->trim_cleared && !memcmp(start->trim.id, s->trim, sizeof(s->trim)));
    assert(!pins || (!start->levels.mismatched && (start->levels.high & 0xe) == 0xe && (start->levels.low & 0xe) == 0xe));
    return start->failed;
}

static void test_download(unsigned engine)
{
    /* Start, last offset and CRC of the two images, little endian. */
    static const uint8_t crc[2][12] = {
        {0x00, 0x00, 0x00, 0, 0x43, 0xfe, 0x01, 0, 0xae, 0x63, 0xb8, 0xa6},
        {0x00, 0x00, 0x10, 0, 0xf7, 0x59, 0x01, 0, 0x7e, 0xad, 0x14, 0xdf},
    };
    struct nt36536_start start;
    const struct nt36536_reply *reply = &start.reply;
    struct touch_spi s = chip();
    s.engine = engine;
    for (unsigned n = 0; n < IMAGE_BYTES; ++n) image[n] = (uint8_t)(n * 2654435761u >> 13);
    assert(!load(&s, &start));
    assert(s.boot_ready && s.uploaded == 0x1fe44 + 0x159f8 + 0x200);
    assert(!memcmp(s.crc, crc, sizeof(crc)));
    assert(!memcmp(sram, image + 0x250, 0x1fe44));
    assert(!memcmp(sram + 0x100000, image + 0x22000, 0x159f8));
    assert(!memcmp(sram + 0x1159f8, image, 0x200));
    assert(reply->length == NT36536_INFO_BYTES && reply->bytes[0] == 0x12 && nt36536_wide_contacts(reply->bytes));
}

static void test_failures(void)
{
    struct nt36536_start start;
    const struct nt36536_reply *reply = &start.reply;
    for (unsigned n = 0; n < 6; ++n) {
        struct touch_spi s = chip();
        s.trim[n] ^= 0x40;
        const char *failed = load(&s, &start);
        if (n == 2) assert(!failed);
        else assert(!strcmp(failed, "trim") && !reply->length && s.resets == 1 && !s.uploaded);
    }

    struct touch_spi s = chip();
    s.cascade = 1;
    assert(!strcmp(load(&s, &start), "cascade") && reply->length == 1 && reply->bytes[0] == 1 && s.resets == 1);

    s = chip();
    s.copy_polls = 201;
    assert(!strcmp(load(&s, &start), "SRAM copy") && reply->bytes[0] == 0x56 && s.copy_reads == 200 && !s.boot_ready);
    s = chip();
    s.copy_polls = 200;
    assert(!load(&s, &start));

    s = chip();
    s.state_polls = 12;
    assert(!strcmp(load(&s, &start), "boot state") && reply->length == 1 && s.state_reads == 11);
    s = chip();
    s.state_polls = 11;
    assert(!load(&s, &start));

    s = chip();
    s.version_bar = 0xec;
    assert(!strcmp(load(&s, &start), "firmware info") && reply->length == NT36536_INFO_BYTES && reply->bytes[1] == 0xec);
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
        assert(!nt36536_recovery_report(report) && !nt36536_watchdog_report(report));
        memset(report, 0xfd, sizeof(report));
        assert(nt36536_watchdog_report(report) && !nt36536_recovery_report(report));
        report[5] = 0xfe;
        assert(nt36536_watchdog_report(report));
        report[5] = 0;
        assert(!nt36536_watchdog_report(report));
    }
}

static void put_wide_raw(uint8_t *report, unsigned slot, unsigned id, unsigned status, unsigned x10, unsigned y10)
{
    uint8_t *p = report + 6 * slot;
    p[0] = (uint8_t)(id << 3 | status);
    p[1] = (uint8_t)(x10 >> 8);
    p[2] = (uint8_t)(x10 & 0xffu);
    p[3] = (uint8_t)(y10 >> 8);
    p[4] = (uint8_t)(y10 & 0xffu);
}

static void test_report_subpixel(void)
{
    uint8_t report[NT36536_TOUCH_BYTES] = {0};
    struct nt36536_contact c[NT36536_MAX_CONTACTS];
    int32_t scale = 0;

    /* Wide mode preserves distinct 1/10-pixel positions within the same integer pixel and rejects >= 10x bounds. */
    put_wide_raw(report, 0, 1, 1, 1004, 2007);   /* (100.4, 200.7) -> landscape (2007, 23999 - 1004 = 22995) */
    put_wide_raw(report, 1, 2, 2, 1009, 2001);   /* (100.9, 200.1) -> landscape (2001, 23999 - 1009 = 22990) */
    put_wide_raw(report, 2, 3, 2, 24000, 100);   /* out of bounds: must not claim id 3 */
    put_wide_raw(report, 3, 3, 2, 23999, 33919); /* max valid corner -> landscape (33919, 0) */
    put_wide_raw(report, 4, 4, 1, 0, 33920);     /* out of bounds y */
    put_wide_raw(report, 5, 5, 1, 0, 0);         /* origin -> landscape (0, 23999) */
    assert(nt36536_contacts_scaled(report, 1, 2400, 3392, c, &scale) == 4);
    assert(scale == 10);
    assert(c[0].id == 1 && c[0].x == 2007 && c[0].y == 22995);
    assert(c[1].id == 2 && c[1].x == 2001 && c[1].y == 22990);
    assert(c[2].id == 3 && c[2].x == 33919 && c[2].y == 0);
    assert(c[3].id == 5 && c[3].x == 0 && c[3].y == 23999);

    /* Non-wide mode keeps 1x coordinates identical to nt36536_contacts(). */
    memset(report, 0, sizeof(report));
    put(report, 0, 7, 1, 100, 200, 0);
    assert(nt36536_contacts_scaled(report, 0, 2400, 3392, c, &scale) == 1);
    assert(scale == 1 && c[0].id == 7 && c[0].x == 200 && c[0].y == 2299);
}

int main(void)
{
    test_download(0);
    test_download(~0u);
    test_download(100);     /* fails in the middle of the upload */
    test_failures();
    test_running();
    test_report();
    test_report_subpixel();
    puts("touch protocol: passed");
    return 0;
}
