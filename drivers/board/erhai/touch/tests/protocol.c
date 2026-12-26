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
        assert(!nt36536_recovery_report(report) && !nt36536_watchdog_report(report));
        memset(report, 0xfd, sizeof(report));
        assert(nt36536_watchdog_report(report) && !nt36536_recovery_report(report));
        report[5] = 0xfe;
        assert(nt36536_watchdog_report(report));
        report[5] = 0;
        assert(!nt36536_watchdog_report(report));
    }
}

static void test_host_command(void)
{
    struct touch_spi s = chip();
    waiting = &s;
    /* Zero command is rejected without writing the bus. */
    assert(!nt36536_host_command(&s, 0) && !s.cmd_writes && !s.cmd_reads);

    /* Immediate ACK on first poll. */
    s = chip();
    waiting = &s;
    s.cmd_polls = 1;
    assert(nt36536_host_command(&s, NT36536_CMD_WAKEUP_GESTURE));
    assert(s.host_command == NT36536_CMD_WAKEUP_GESTURE && s.cmd_writes == 1 && s.cmd_reads == 1);

    /* Delayed ACK on third poll does not re-write while register still holds cmd. */
    s = chip();
    waiting = &s;
    s.cmd_polls = 3;
    assert(nt36536_host_command(&s, NT36536_CMD_WAKEUP_GESTURE));
    assert(s.cmd_writes == 1 && s.cmd_reads == 3);

    /* Non-zero status distinct from cmd triggers re-write on subsequent polls. */
    s = chip();
    waiting = &s;
    s.cmd_polls = 3;
    s.cmd_busy_value = 0xff;
    assert(nt36536_host_command(&s, NT36536_CMD_WAKEUP_GESTURE));
    assert(s.cmd_writes == 3 && s.cmd_reads == 3);

    /* Timeout after 5 attempts fails cleanly. */
    s = chip();
    waiting = &s;
    s.cmd_polls = 6;
    assert(!nt36536_host_command(&s, NT36536_CMD_WAKEUP_GESTURE));
    assert(s.cmd_writes == 1 && s.cmd_reads == NT36536_CMD_RETRIES);
}

static void test_gesture(void)
{
    uint8_t frame[NT36536_REPORT_BYTES] = {0};
    uint8_t id = 0xff;

    /* Short length and NULL pointer rejected before touching frame. */
    assert(nt36536_gesture_decode(NULL, sizeof(frame), &id) == NT36536_GESTURE_INVALID && id == 0);
    assert(nt36536_gesture_decode(frame, NT36536_TOUCH_BYTES - 1, &id) == NT36536_GESTURE_INVALID && id == 0);

    /* Standard double tap (id 15 -> frame[0] = 15 << 3 = 0x78). */
    memset(frame, 0, sizeof(frame));
    frame[0] = (uint8_t)(NT36536_GESTURE_DOUBLE_TAP << 3);
    seal(frame);
    assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_DTAP && id == 15);
    assert(nt36536_gesture_decode(frame, sizeof(frame), NULL) == NT36536_GESTURE_DTAP);

    /* Extended double tap (raw id 30, func_type 1, frame[2] = 15). */
    memset(frame, 0, sizeof(frame));
    frame[0] = (uint8_t)(NT36536_GESTURE_EXTENDED << 3);
    frame[1] = 1;
    frame[2] = NT36536_GESTURE_DOUBLE_TAP;
    seal(frame);
    assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_DTAP && id == 15);

    /* Other standard and extended gesture IDs (including stock LEFT_VEE..DOUSWIP 31..34) are OTHER. */
    memset(frame, 0, sizeof(frame));
    frame[0] = (uint8_t)(21u << 3);
    seal(frame);
    assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_OTHER && id == 21);

    static const uint8_t valid_ext[] = {17, 31, 32, 33, 34};
    for (unsigned i = 0; i < sizeof(valid_ext); ++i) {
        memset(frame, 0, sizeof(frame));
        frame[0] = (uint8_t)(NT36536_GESTURE_EXTENDED << 3);
        frame[1] = 1;
        frame[2] = valid_ext[i];
        seal(frame);
        assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_OTHER && id == valid_ext[i]);
    }

    /* Invalid boundaries: raw id 0, raw id 31 (> 30), extended func_type != 1, extended payload 0 / 30. */
    memset(frame, 0, sizeof(frame));
    seal(frame);
    assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_INVALID && id == 0);

    memset(frame, 0, sizeof(frame));
    frame[0] = (uint8_t)(31u << 3);
    seal(frame);
    assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_INVALID && id == 0);

    memset(frame, 0, sizeof(frame));
    frame[0] = (uint8_t)(NT36536_GESTURE_EXTENDED << 3);
    frame[1] = 2;
    frame[2] = NT36536_GESTURE_DOUBLE_TAP;
    seal(frame);
    assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_INVALID && id == 0);

    static const uint8_t bad_ext[] = {0, 30};
    for (unsigned i = 0; i < sizeof(bad_ext); ++i) {
        memset(frame, 0, sizeof(frame));
        frame[0] = (uint8_t)(NT36536_GESTURE_EXTENDED << 3);
        frame[1] = 1;
        frame[2] = bad_ext[i];
        seal(frame);
        assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_INVALID && id == 0);
    }

    /* Bad checksum rejected. */
    memset(frame, 0, sizeof(frame));
    frame[0] = (uint8_t)(NT36536_GESTURE_DOUBLE_TAP << 3);
    seal(frame);
    frame[64] ^= 1;
    assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_BAD_CHECKSUM && id == 0);

    /* Recovery frame (six 0x77 bytes) distinguished even if checksum fails. */
    memset(frame, 0x77, 6);
    assert(nt36536_gesture_decode(frame, sizeof(frame), &id) == NT36536_GESTURE_RECOVERY && id == 0);
}

int main(void)
{
    test_download();
    test_failures();
    test_running();
    test_report();
    test_host_command();
    test_gesture();
    puts("touch protocol: passed");
    return 0;
}
