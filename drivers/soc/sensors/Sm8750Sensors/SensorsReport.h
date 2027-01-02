/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The light's report interval: IOHIDKeys.h kIOHIDSensorPropertyReportIntervalKey, "the Report Interval in us", which the HID event
 * system sets on a sensor service for its clients (IOHIDEventDriver::setProperties hands it to the device's
 * kHIDUsage_Snsr_Property_ReportInterval). A HID sensor reports at most once an interval: readings that come sooner are merged, and
 * the newest goes out when the interval ends. 0, until one is set: every reading at once. Header only, plain C; host-tested
 * (tests/report.c). */
#ifndef SENSORS_REPORT_H
#define SENSORS_REPORT_H
#include <stdint.h>

typedef struct {
    uint64_t interval_us;
    uint64_t last_us;   /* when the last report went out */
    int reported;       /* a report went out */
    int held;           /* a reading waits for the interval's end */
} SrGate;

/* Whether a report at now_us comes at the interval's end or later; otherwise *due_us is that end. */
static inline int sr_open(const SrGate *g, uint64_t now_us, uint64_t *due_us)
{
    if (!g->interval_us || !g->reported || now_us - g->last_us >= g->interval_us)
        return 1;
    *due_us = g->last_us + g->interval_us;
    return 0;
}

/* A reading at now_us: 1 to report it now; 0 while it is held, to be reported at *due_us (sr_due). */
static inline int sr_reading(SrGate *g, uint64_t now_us, uint64_t *due_us)
{
    if (!sr_open(g, now_us, due_us)) {
        g->held = 1;
        return 0;
    }
    g->reported = 1;
    g->held = 0;
    g->last_us = now_us;
    return 1;
}

/* The timer at now_us: 1 to report the held reading now; 0 with nothing held, or with *due_us set when it fired early. */
static inline int sr_due(SrGate *g, uint64_t now_us, uint64_t *due_us)
{
    *due_us = 0;
    if (!g->held)
        return 0;
    return sr_reading(g, now_us, due_us);
}

/* A new interval: a held reading now goes out at the new interval's end (at once when that has passed; 1, as sr_due). */
static inline int sr_interval(SrGate *g, uint64_t interval_us, uint64_t now_us, uint64_t *due_us)
{
    g->interval_us = interval_us;
    return sr_due(g, now_us, due_us);
}

/* The light went invalid: nothing of it is reported any more. */
static inline void sr_drop(SrGate *g)
{
    g->held = 0;
}
#endif
