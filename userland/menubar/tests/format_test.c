/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit tests for userland/menubar/StatusFormat.h. */
#include "StatusFormat.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void test_net_rate_computation(void) {
    /* Zero, negative, NaN, Inf, or sub-50ms intervals return 0. */
    assert(erhai_compute_net_rate(1000, 5000, 0.0) == 0);
    assert(erhai_compute_net_rate(1000, 5000, 0.05) == 0);
    assert(erhai_compute_net_rate(1000, 5000, -1.0) == 0);
    assert(erhai_compute_net_rate(1000, 5000, NAN) == 0);
    assert(erhai_compute_net_rate(1000, 5000, INFINITY) == 0);

    /* Counter reset / interface down (cur < prev) and idle (cur == prev) return 0. */
    assert(erhai_compute_net_rate(5000, 1000, 1.0) == 0);
    assert(erhai_compute_net_rate(5000, 5000, 1.0) == 0);
    assert(erhai_compute_net_rate(UINT64_MAX, 100, 2.0) == 0);

    /* Standard 64-bit deltas including > 4 GiB without 32-bit wraparound. */
    assert(erhai_compute_net_rate(1000, 3048, 2.0) == 1024);
    assert(erhai_compute_net_rate(0, 1500, 2.0) == 750);
    uint64_t five_gib = 5ULL * 1024ULL * 1024ULL * 1024ULL;
    assert(erhai_compute_net_rate(1024, 1024 + five_gib, 5.0) == 1024ULL * 1024ULL * 1024ULL);

    /* Extreme rate near UINT64_MAX does not overflow UBSan float-to-int cast. */
    assert(erhai_compute_net_rate(0, UINT64_MAX, 0.1) == UINT64_MAX);
}

static void test_net_rate_formatting(void) {
    char buf[32];

    /* Null / zero-capacity buffer safety. */
    assert(strcmp(erhai_format_net_rate(1024, NULL, 0), "") == 0);
    assert(strcmp(erhai_format_net_rate(1024, buf, 0), "") == 0);

    /* < 512 B/s noise suppression -> "0 KB/s". */
    assert(strcmp(erhai_format_net_rate(0, buf, sizeof(buf)), "0 KB/s") == 0);
    assert(strcmp(erhai_format_net_rate(1, buf, sizeof(buf)), "0 KB/s") == 0);
    assert(strcmp(erhai_format_net_rate(511, buf, sizeof(buf)), "0 KB/s") == 0);

    /* 512 B/s .. < 1000*1024 B/s -> rounded integer KB/s (1..999 KB/s, width <= 8). */
    assert(strcmp(erhai_format_net_rate(512, buf, sizeof(buf)), "1 KB/s") == 0);
    assert(strcmp(erhai_format_net_rate(1024, buf, sizeof(buf)), "1 KB/s") == 0);
    assert(strcmp(erhai_format_net_rate(1535, buf, sizeof(buf)), "1 KB/s") == 0);
    assert(strcmp(erhai_format_net_rate(1536, buf, sizeof(buf)), "2 KB/s") == 0);
    assert(strcmp(erhai_format_net_rate(18ULL * 1024ULL, buf, sizeof(buf)), "18 KB/s") == 0);
    assert(strcmp(erhai_format_net_rate(999ULL * 1024ULL, buf, sizeof(buf)), "999 KB/s") == 0);
    assert(strlen(buf) <= 8);

    /* Near 1000 KB/s promotes to 1.0 MB/s so "1000 KB/s" (9 chars) is never emitted. */
    assert(strcmp(erhai_format_net_rate(999ULL * 1024ULL + 600ULL, buf, sizeof(buf)), "1.0 MB/s") == 0);
    assert(strlen(buf) <= 8);
    assert(strcmp(erhai_format_net_rate(1000ULL * 1024ULL, buf, sizeof(buf)), "1.0 MB/s") == 0);
    assert(strcmp(erhai_format_net_rate(1024ULL * 1024ULL, buf, sizeof(buf)), "1.0 MB/s") == 0);

    /* < 100 MiB/s -> "%.1f MB/s". */
    const uint64_t mib = 1024ULL * 1024ULL;
    assert(strcmp(erhai_format_net_rate((uint64_t)(4.2 * (double)mib + 0.5), buf, sizeof(buf)), "4.2 MB/s") == 0);
    assert(strcmp(erhai_format_net_rate((uint64_t)(98.5 * (double)mib + 0.5), buf, sizeof(buf)), "98.5 MB/s") == 0);
    assert(strcmp(erhai_format_net_rate((uint64_t)(99.96 * (double)mib), buf, sizeof(buf)), "100 MB/s") == 0);

    /* 100 MiB/s .. < 1024 MiB/s -> "%u MB/s". */
    assert(strcmp(erhai_format_net_rate(100ULL * mib, buf, sizeof(buf)), "100 MB/s") == 0);
    assert(strcmp(erhai_format_net_rate(125ULL * mib, buf, sizeof(buf)), "125 MB/s") == 0);
    assert(strcmp(erhai_format_net_rate(1023ULL * mib, buf, sizeof(buf)), "1023 MB/s") == 0);
    assert(strcmp(erhai_format_net_rate((uint64_t)(1023.7 * (double)mib), buf, sizeof(buf)), "1.00 GB/s") == 0);

    /* >= 1 GiB/s -> "%.2f GB/s". */
    const uint64_t gib = 1024ULL * mib;
    assert(strcmp(erhai_format_net_rate(gib, buf, sizeof(buf)), "1.00 GB/s") == 0);
    assert(strcmp(erhai_format_net_rate((uint64_t)(2.45 * (double)gib + 0.5), buf, sizeof(buf)), "2.45 GB/s") == 0);
}

static void test_refresh_interval_clamping(void) {
    assert(erhai_clamp_refresh_interval(0.0) == 2.0);
    assert(erhai_clamp_refresh_interval(-3.0) == 2.0);
    assert(erhai_clamp_refresh_interval(NAN) == 2.0);
    assert(erhai_clamp_refresh_interval(-INFINITY) == 2.0);
    assert(erhai_clamp_refresh_interval(INFINITY) == 10.0);

    assert(erhai_clamp_refresh_interval(0.3) == 1.0);
    assert(erhai_clamp_refresh_interval(1.0) == 1.0);
    assert(erhai_clamp_refresh_interval(1.4) == 1.0);
    assert(erhai_clamp_refresh_interval(1.6) == 2.0);
    assert(erhai_clamp_refresh_interval(2.0) == 2.0);
    assert(erhai_clamp_refresh_interval(3.4) == 2.0);
    assert(erhai_clamp_refresh_interval(3.6) == 5.0);
    assert(erhai_clamp_refresh_interval(5.0) == 5.0);
    assert(erhai_clamp_refresh_interval(7.4) == 5.0);
    assert(erhai_clamp_refresh_interval(7.6) == 10.0);
    assert(erhai_clamp_refresh_interval(10.0) == 10.0);
    assert(erhai_clamp_refresh_interval(60.0) == 10.0);
}

static void test_sparkline_ring_and_helpers(void) {
    double ring[kErhaiSparklineCap];
    unsigned count = 0;

    /* Safe no-ops on null or zero capacity. */
    erhai_sparkline_push(NULL, kErhaiSparklineCap, &count, 10.0);
    erhai_sparkline_push(ring, 0, &count, 10.0);
    erhai_sparkline_push(ring, kErhaiSparklineCap, NULL, 10.0);
    assert(count == 0);

    /* Invalid / negative values clamp to 0.0. */
    erhai_sparkline_push(ring, kErhaiSparklineCap, &count, -15.0);
    erhai_sparkline_push(ring, kErhaiSparklineCap, &count, NAN);
    erhai_sparkline_push(ring, kErhaiSparklineCap, &count, INFINITY);
    assert(count == 3);
    assert(ring[0] == 0.0 && ring[1] == 0.0 && ring[2] == 0.0);

    /* Fill past 28 samples and verify FIFO shift ordering. */
    count = 0;
    for (unsigned i = 1; i <= 35; ++i) {
        erhai_sparkline_push(ring, kErhaiSparklineCap, &count, (double)i);
        assert(count == (i < kErhaiSparklineCap ? i : kErhaiSparklineCap));
    }
    assert(count == 28);
    for (unsigned i = 0; i < 28; ++i) {
        assert(ring[i] == (double)(i + 8));
    }
    assert(erhai_sparkline_peak(ring, count, 10.0) == 35.0);
    assert(erhai_sparkline_peak(ring, count, 65536.0) == 65536.0);

    /* Cap == 1 edge case. */
    double single = 0.0;
    unsigned sc = 0;
    erhai_sparkline_push(&single, 1, &sc, 42.0);
    assert(sc == 1 && single == 42.0);
    erhai_sparkline_push(&single, 1, &sc, 99.0);
    assert(sc == 1 && single == 99.0);

    /* Percent clamping. */
    assert(erhai_clamp_percent(-1.0) == 0.0);
    assert(erhai_clamp_percent(NAN) == 0.0);
    assert(erhai_clamp_percent(42.5) == 42.5);
    assert(erhai_clamp_percent(140.0) == 100.0);

    /* Interface double-count exclusion. */
    assert(!erhai_is_counted_net_interface(NULL));
    assert(!erhai_is_counted_net_interface(""));
    assert(!erhai_is_counted_net_interface("lo0"));
    assert(!erhai_is_counted_net_interface("utun0"));
    assert(!erhai_is_counted_net_interface("awdl0"));
    assert(!erhai_is_counted_net_interface("llw0"));
    assert(!erhai_is_counted_net_interface("bridge0"));
    assert(!erhai_is_counted_net_interface("anpi0"));
    assert(!erhai_is_counted_net_interface("ap1"));
    assert(!erhai_is_counted_net_interface("gif0"));
    assert(!erhai_is_counted_net_interface("stf0"));
    assert(!erhai_is_counted_net_interface("pktap0"));
    assert(!erhai_is_counted_net_interface("ipsec0"));
    assert(!erhai_is_counted_net_interface("XHC0"));
    assert(erhai_is_counted_net_interface("en0"));
    assert(erhai_is_counted_net_interface("en1"));
    assert(erhai_is_counted_net_interface("pdp_ip0"));
    assert(erhai_is_counted_net_interface("usb0"));
}

static size_t append_fake_rtmsg(uint8_t *dst, uint16_t msglen, uint8_t type,
                                size_t hdr_size, uint8_t af_link,
                                const char *ifname, uint64_t ibytes, uint64_t obytes) {
    memset(dst, 0, msglen);
    memcpy(dst, &msglen, sizeof(msglen));
    dst[2] = 5; /* RTM_VERSION */
    dst[3] = type;
    if (ifname && msglen >= hdr_size + 8u + strlen(ifname)) {
        /* Store 64-bit byte counters inside the synthetic if_msghdr2 body. */
        memcpy(dst + 40u, &ibytes, sizeof(ibytes));
        memcpy(dst + 48u, &obytes, sizeof(obytes));
        /* Synthetic sockaddr_dl: sdl_len(0), sdl_family(1), sdl_index(2..3),
         * sdl_type(4), sdl_nlen(5), sdl_alen(6), sdl_slen(7), sdl_data(8..). */
        uint8_t nlen = (uint8_t)strlen(ifname);
        dst[hdr_size + 0u] = (uint8_t)(8u + nlen);
        dst[hdr_size + 1u] = af_link;
        dst[hdr_size + 5u] = nlen;
        memcpy(dst + hdr_size + 8u, ifname, nlen);
    }
    return msglen;
}

static void test_rt_iflist2_heterogeneous_records(void) {
    /* Mirrors Darwin NET_RT_IFLIST2 layout:
     * [180-byte RTM_IFINFO2 lo0] + [36-byte RTM_NEWMADDR2] +
     * [60-byte RTM_NEWADDR] + [180-byte RTM_IFINFO2 en1]. */
    enum {
        kFakeIfInfo2    = 0x12,
        kFakeNewAddr    = 0x0c,
        kFakeNewMAddr2  = 0x13,
        kFakeHdrSize    = 160,
        kFakeAfLink     = 18,
    };
    uint8_t wire[512];
    size_t total = 0;
    total += append_fake_rtmsg(wire + total, 180, kFakeIfInfo2, kFakeHdrSize, kFakeAfLink,
                               "lo0", 999999ULL, 888888ULL);
    total += append_fake_rtmsg(wire + total, 36, kFakeNewMAddr2, 0, 0, NULL, 0, 0);
    total += append_fake_rtmsg(wire + total, 60, kFakeNewAddr, 0, 0, NULL, 0, 0);
    total += append_fake_rtmsg(wire + total, 180, kFakeIfInfo2, kFakeHdrSize, kFakeAfLink,
                               "en1", 123456789ULL, 9876543ULL);
    assert(total == 456);

    size_t off = 0;
    unsigned records_seen = 0;
    unsigned counted_ifs = 0;
    uint64_t rx_sum = 0;
    uint64_t tx_sum = 0;
    char last_counted[16] = {0};
    ErhaiRtMsgView view;

    while (erhai_rtmsg_next(wire, total, &off, &view)) {
        ++records_seen;
        if (view.type == kFakeIfInfo2) {
            char ifname[16];
            bool ok = erhai_extract_rt_ifname(view.payload, view.msglen,
                                              kFakeHdrSize, 1u, 5u, 8u, kFakeAfLink,
                                              ifname, sizeof(ifname));
            assert(ok);
            if (erhai_is_counted_net_interface(ifname)) {
                uint64_t ib = 0, ob = 0;
                memcpy(&ib, view.payload + 40u, sizeof(ib));
                memcpy(&ob, view.payload + 48u, sizeof(ob));
                rx_sum += ib;
                tx_sum += ob;
                ++counted_ifs;
                snprintf(last_counted, sizeof(last_counted), "%s", ifname);
            }
        }
    }

    assert(off == total);
    assert(records_seen == 4);
    assert(counted_ifs == 1);
    assert(strcmp(last_counted, "en1") == 0);
    assert(rx_sum == 123456789ULL);
    assert(tx_sum == 9876543ULL);

    /* Uptime formatters (minutes, hours, days, zero-safety). */
    char up[32];
    assert(strcmp(erhai_format_uptime_en(0, NULL, 0), "") == 0);
    assert(strcmp(erhai_format_uptime_en(15, up, sizeof(up)), "1m") == 0);
    assert(strcmp(erhai_format_uptime_en(3720, up, sizeof(up)), "1h 2m") == 0);
    assert(strcmp(erhai_format_uptime_en(90000, up, sizeof(up)), "1d 1h") == 0);
    assert(strcmp(erhai_format_uptime_zh(15, up, sizeof(up)), "1 分钟") == 0);
    assert(strcmp(erhai_format_uptime_zh(3720, up, sizeof(up)), "1 小时 2 分") == 0);
    assert(strcmp(erhai_format_uptime_zh(90000, up, sizeof(up)), "1 天 1 小时") == 0);

    /* Malformed msglen < 4 or truncated tail terminates cleanly without over-read. */
    uint8_t bad_zero[8] = { 0, 0, 5, kFakeIfInfo2, 0, 0, 0, 0 };
    size_t bad_off = 0;
    assert(!erhai_rtmsg_next(bad_zero, sizeof(bad_zero), &bad_off, &view));

    uint8_t bad_trunc[16];
    uint16_t oversize = 64;
    memset(bad_trunc, 0, sizeof(bad_trunc));
    memcpy(bad_trunc, &oversize, sizeof(oversize));
    bad_off = 0;
    assert(!erhai_rtmsg_next(bad_trunc, sizeof(bad_trunc), &bad_off, &view));
}

static void test_bar_layer_commit_plan(void) {
    ErhaiBarLayerState st;
    memset(&st, 0, sizeof(st));

    /* Invalid dimensions/scale on initial commit must not poison state. */
    assert(!erhai_bar_should_render(&st, false, false, 0.0));
    assert(!erhai_bar_should_render(&st, false, false, NAN));
    assert(!erhai_bar_commit_needs_resize(&st, NAN, 2.0));
    assert(!erhai_bar_commit_needs_resize(&st, 0.0, 2.0));
    assert(!erhai_bar_commit_needs_resize(&st, 172.0, 0.5));
    assert(!st.committed);

    /* Initial valid commit resizes statusItem.length once. */
    assert(erhai_bar_should_render(&st, true, true, 2.0));
    assert(erhai_bar_commit_needs_resize(&st, 172.0, 2.0));
    assert(st.committed && st.width == 172.0 && st.scale == 2.0);

    /* Identical tick skips rendering completely. */
    assert(!erhai_bar_should_render(&st, true, true, 2.0));

    /* Steady-state 2s metric tick at the same integer width: re-render contents
     * only, never resize statusItem.length. */
    assert(erhai_bar_should_render(&st, false, true, 2.0));
    assert(!erhai_bar_commit_needs_resize(&st, 172.0, 2.0));

    /* Light/Dark appearance change or backing scale change forces re-render
     * even with an unchanged metric signature, without resizing same width. */
    assert(erhai_bar_should_render(&st, true, false, 2.0));
    assert(erhai_bar_should_render(&st, true, true, 1.0));
    assert(!erhai_bar_commit_needs_resize(&st, 172.0, 1.0));
    assert(st.scale == 1.0);

    /* Width change (e.g. Customize toggles item) requests a statusItem resize. */
    assert(erhai_bar_commit_needs_resize(&st, 210.0, 1.0));
    assert(st.width == 210.0);
}

static void test_switch_card_layout(void) {
    /* 1. Single macOS (no Ubuntu, no Android): full-width Fastboot button. */
    ErhaiSwitchCardLayout l = erhai_compute_switch_layout(false, false, false);
    assert(l.show_card && !l.show_linux && !l.show_android && l.show_fastboot);
    assert(l.card_height == 48.0 && l.fastboot_x == 12.0 && l.fastboot_y == 9.0 && l.fastboot_w == 312.0);
    l = erhai_compute_switch_layout(false, false, true);
    assert(l.show_card && !l.show_linux && !l.show_android && l.show_fastboot);
    assert(l.card_height == 80.0 && l.fastboot_x == 12.0 && l.fastboot_y == 41.0 && l.fastboot_w == 312.0);

    /* 2. Ubuntu + macOS: side-by-side Ubuntu and Fastboot buttons. */
    l = erhai_compute_switch_layout(true, false, false);
    assert(l.show_card && l.show_linux && !l.show_android && l.show_fastboot);
    assert(l.card_height == 48.0 && l.linux_x == 12.0 && l.linux_y == 9.0 && l.linux_w == 152.0);
    assert(l.fastboot_x == 172.0 && l.fastboot_y == 9.0 && l.fastboot_w == 152.0);
    l = erhai_compute_switch_layout(true, false, true);
    assert(l.show_card && l.show_linux && !l.show_android && l.show_fastboot);
    assert(l.card_height == 80.0 && l.linux_x == 12.0 && l.linux_y == 41.0 && l.linux_w == 152.0);
    assert(l.fastboot_x == 172.0 && l.fastboot_y == 41.0 && l.fastboot_w == 152.0);

    /* 3. Android + macOS: side-by-side Android and Fastboot buttons. */
    l = erhai_compute_switch_layout(false, true, false);
    assert(l.show_card && !l.show_linux && l.show_android && l.show_fastboot);
    assert(l.card_height == 48.0 && l.android_x == 12.0 && l.android_y == 9.0 && l.android_w == 152.0);
    assert(l.fastboot_x == 172.0 && l.fastboot_y == 9.0 && l.fastboot_w == 152.0);
    l = erhai_compute_switch_layout(false, true, true);
    assert(l.show_card && !l.show_linux && l.show_android && l.show_fastboot);
    assert(l.card_height == 80.0 && l.android_x == 12.0 && l.android_y == 41.0 && l.android_w == 152.0);
    assert(l.fastboot_x == 172.0 && l.fastboot_y == 41.0 && l.fastboot_w == 152.0);

    /* 4. Triple-OS: Ubuntu & Android on row 1, full-width Fastboot on row 2. */
    l = erhai_compute_switch_layout(true, true, false);
    assert(l.show_card && l.show_linux && l.show_android && l.show_fastboot);
    assert(l.card_height == 86.0 && l.linux_x == 12.0 && l.linux_y == 9.0 && l.linux_w == 152.0);
    assert(l.android_x == 172.0 && l.android_y == 9.0 && l.android_w == 152.0);
    assert(l.fastboot_x == 12.0 && l.fastboot_y == 47.0 && l.fastboot_w == 312.0);
    l = erhai_compute_switch_layout(true, true, true);
    assert(l.show_card && l.show_linux && l.show_android && l.show_fastboot);
    assert(l.card_height == 118.0 && l.linux_x == 12.0 && l.linux_y == 41.0 && l.linux_w == 152.0);
    assert(l.android_x == 172.0 && l.android_y == 41.0 && l.android_w == 152.0);
    assert(l.fastboot_x == 12.0 && l.fastboot_y == 79.0 && l.fastboot_w == 312.0);
}

int main(void) {
    test_net_rate_computation();
    test_net_rate_formatting();
    test_refresh_interval_clamping();
    test_sparkline_ring_and_helpers();
    test_rt_iflist2_heterogeneous_records();
    test_bar_layer_commit_plan();
    test_switch_card_layout();
    puts("format_test: passed");
    return 0;
}
