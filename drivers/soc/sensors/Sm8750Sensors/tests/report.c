// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of SensorsReport.h: the light's readings merged to the report interval the HID event system sets (in us).
#include "check.h"
#include "../SensorsReport.h"

static const uint64_t kMs = 1000;

/* Until an interval is set, as before: each reading at once. */
static void test_no_interval(void)
{
    SrGate g = {0};
    uint64_t due = 0;
    for (uint64_t t = 0; t < 10; ++t) CHECK(sr_reading(&g, t * kMs, &due) == 1);
    CHECK(sr_due(&g, 20 * kMs, &due) == 0 && due == 0);
}

/* Readings sooner than the interval are held; the newest goes out at the interval's end, once. */
static void test_merged(void)
{
    SrGate g = {0};
    uint64_t due = 0, sent = 0;
    CHECK(sr_interval(&g, 500 * kMs, 0, &due) == 0);
    sent += sr_reading(&g, 1000 * kMs, &due);
    CHECK(sent == 1);
    for (uint64_t t = 1100; t < 1500; t += 100) {
        CHECK(sr_reading(&g, t * kMs, &due) == 0);
        CHECK(due == 1500 * kMs);
    }
    CHECK(sr_due(&g, 1499 * kMs, &due) == 0 && due == 1500 * kMs);   // a timer a little early
    sent += sr_due(&g, 1500 * kMs, &due);
    CHECK(sent == 2);
    CHECK(sr_due(&g, 2000 * kMs, &due) == 0 && due == 0);            // nothing held: nothing again
    CHECK(sr_reading(&g, 1700 * kMs, &due) == 0 && due == 2000 * kMs);
    sent += sr_due(&g, 2010 * kMs, &due);
    CHECK(sent == 3);
    CHECK(sr_reading(&g, 2600 * kMs, &due) == 1);                    // a reading after a quiet interval: at once
    /* eight readings a second for ten seconds at 500 ms: at most 21 reports */
    SrGate h = {0};
    uint64_t reports = 0, next = 0;
    sr_interval(&h, 500 * kMs, 0, &due);
    for (uint64_t t = 0; t <= 10000; t += 125) {
        if (next && t >= next / kMs) {
            reports += sr_due(&h, next, &due);
            next = 0;
        }
        if (!sr_reading(&h, t * kMs, &due)) next = due;
        else ++reports;
    }
    CHECK(reports >= 20 && reports <= 21);
}

/* Another interval while a reading is held: it goes out at the new interval's end. */
static void test_interval_change(void)
{
    SrGate g = {0};
    uint64_t due = 0;
    sr_interval(&g, 1000 * kMs, 0, &due);
    CHECK(sr_reading(&g, 0, &due) == 1);
    CHECK(sr_reading(&g, 100 * kMs, &due) == 0 && due == 1000 * kMs);
    CHECK(sr_interval(&g, 2000 * kMs, 150 * kMs, &due) == 0 && due == 2000 * kMs);
    CHECK(sr_interval(&g, 100 * kMs, 200 * kMs, &due) == 1);          // passed already: at once
    CHECK(sr_reading(&g, 250 * kMs, &due) == 0 && due == 300 * kMs);
    CHECK(sr_interval(&g, 0, 260 * kMs, &due) == 1);                  // back to every reading
    CHECK(sr_reading(&g, 261 * kMs, &due) == 1);
}

/* A reading held when the light goes invalid is not reported later. */
static void test_drop(void)
{
    SrGate g = {0};
    uint64_t due = 0;
    sr_interval(&g, 500 * kMs, 0, &due);
    CHECK(sr_reading(&g, 0, &due) == 1);
    CHECK(sr_reading(&g, 10 * kMs, &due) == 0);
    sr_drop(&g);
    CHECK(sr_due(&g, 500 * kMs, &due) == 0);
}

int main(void)
{
    test_no_interval();
    test_merged();
    test_interval_change();
    test_drop();
    printf("PASS report: %u checks\n", checks);
    return 0;
}
