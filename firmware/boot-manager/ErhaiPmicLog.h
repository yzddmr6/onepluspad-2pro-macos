/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Read-only parser for PMK8550's PON log FIFO in SDAM5 (0x7400, PPID 0x074) and
 * SDAM6 (0x7500, PPID 0x075). Layout and event/trigger codes match
 * osfmk/arm64/erhai_pmic_log.h and the OnePlus kernel's
 * drivers/soc/qcom/pmic-pon-log.c; Gen3 PON has no legacy reason registers.
 * Freestanding C11 with no headers beyond handoff.h.
 */
#ifndef ERHAI_PMIC_LOG_H
#define ERHAI_PMIC_LOG_H

#if defined(__has_include)
#  if __has_include("../../boot/stage0/handoff.h")
#    include "../../boot/stage0/handoff.h"
#  elif __has_include("stage0_handoff.h")
#    include "stage0_handoff.h"
#  else
#    include "../../../../package/UniXNUPkg/Library/UniXNULib/stage0_handoff.h"
#  endif
#else
#  include "stage0_handoff.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* OnePlus sun-pmic-overlay.dtsi / drivers/soc/qcom/pmic-pon-log.c (0x45..0xbf). */
#define ERHAI_PMIC_LOG_BLOCKS       2U
#define ERHAI_PMIC_LOG_FIRST        0x45U
#define ERHAI_PMIC_LOG_BYTES        123U
#define ERHAI_PMIC_LOG_HEAD         6U
#define ERHAI_PMIC_LOG_RING         (ERHAI_PMIC_LOG_BYTES - ERHAI_PMIC_LOG_HEAD)

#define ERHAI_PMIC_PON_TRIGGER      0x01U
#define ERHAI_PMIC_RESET_TRIGGER    0x06U
#define ERHAI_PMIC_RESET_TYPE       0x07U
#define ERHAI_PMIC_FUNDAMENTAL      0x0CU
#define ERHAI_PMIC_ON               0x0EU

/* Reset types (include/dt-bindings/input/qcom,qpnp-power-on.h). */
#define ERHAI_PMIC_RESET_SHUTDOWN   0x0004U
#define ERHAI_PMIC_RESET_HARD       0x0007U

/* Trigger codes (osfmk/arm64/erhai_pmic_log.h, tests/kernel/test_pmic_log.c). */
#define ERHAI_PMIC_TRIG_PS_HOLD     0x0084U
#define ERHAI_PMIC_TRIG_HARD_RESET  0x0085U
#define ERHAI_PMIC_TRIG_VOL_KEY     0x0086U
#define ERHAI_PMIC_TRIG_POWER_KEY   0x0087U
#define ERHAI_PMIC_TRIG_CHARGER     0x71C2U /* USB power on charger PMIC (SID 7) */

struct erhai_pmic_log {
    stage0_u8 bytes[ERHAI_PMIC_LOG_BLOCKS][ERHAI_PMIC_LOG_BYTES];
};

struct erhai_pmic_record {
    stage0_u8  event;
    stage0_u16 data;
};

struct erhai_pmic_start {
    int        valid;
    int        charger_start;
    stage0_u16 reset_type;
    stage0_u16 last_trigger;
    stage0_u8  blocks;
    stage0_u8  push;
    stage0_u8  active_block;
};

static inline int erhai_pmic_log_ring(
    const struct erhai_pmic_log *log,
    unsigned *size_out,
    unsigned *end_out)
{
    if (!log || !size_out || !end_out) {
        return 0;
    }
    unsigned blocks = (unsigned)log->bytes[0][0] + 1U;
    unsigned push   = (unsigned)log->bytes[0][1];
    unsigned block  = (unsigned)log->bytes[0][2];
    unsigned first  = ERHAI_PMIC_LOG_FIRST + ERHAI_PMIC_LOG_HEAD;
    if (blocks > ERHAI_PMIC_LOG_BLOCKS || block >= blocks ||
        push < first || push >= first + ERHAI_PMIC_LOG_RING) {
        return 0;
    }
    *size_out = blocks * ERHAI_PMIC_LOG_RING;
    *end_out  = block * ERHAI_PMIC_LOG_RING + push - first;
    return 1;
}

static inline int erhai_pmic_log_record(
    const struct erhai_pmic_log *log,
    unsigned size,
    unsigned end,
    unsigned age,
    struct erhai_pmic_record *r)
{
    stage0_u8 b[4];
    if ((age + 1U) * 4U > size) {
        return 0;
    }
    for (unsigned i = 0U; i < 4U; ++i) {
        unsigned at = (end + size - (age + 1U) * 4U + i) % size;
        b[i] = log->bytes[at / ERHAI_PMIC_LOG_RING][ERHAI_PMIC_LOG_HEAD + at % ERHAI_PMIC_LOG_RING];
    }
    r->event = b[1];
    r->data  = (stage0_u16)(((unsigned)b[2] << 8) | (unsigned)b[3]);
    return (b[0] | b[1] | b[2] | b[3]) != 0U;
}

/*
 * Inspect the newest start cycle (ending at the latest ERHAI_PMIC_ON).
 * A boot counts as a charger start when 0x01:0x71c2 fired with no key, RTC,
 * SMPL or unknown trigger, no stage-3 fundamental reset and no non-shutdown
 * 0x07 reset type. Software triggers 0x0084/0x0085 only pass alongside 0x07:0x0004.
 */
static inline int erhai_pmic_log_inspect(
    const struct erhai_pmic_log *log,
    struct erhai_pmic_start *out)
{
    struct erhai_pmic_start st = { 0, 0, 0U, 0U, 0U, 0U, 0U };
    unsigned size = 0U, end = 0U, on = 0U, before = 0U;
    struct erhai_pmic_record r;
    int have_on = 0, have_before = 0;
    int saw_charger = 0, saw_sw_trigger = 0, saw_other_trigger = 0;
    int saw_shutdown_type = 0, saw_non_shutdown_reset = 0;

    if (out) {
        *out = st;
    }
    if (!erhai_pmic_log_ring(log, &size, &end)) {
        return 0;
    }
    st.blocks       = (stage0_u8)(log->bytes[0][0] + 1U);
    st.push         = log->bytes[0][1];
    st.active_block = log->bytes[0][2];

    while ((have_on = erhai_pmic_log_record(log, size, end, on, &r)) != 0 &&
           r.event != ERHAI_PMIC_ON) {
        ++on;
    }
    if (!have_on) {
        if (out) {
            *out = st;
        }
        return 0;
    }
    before = on + 1U;
    while ((have_before = erhai_pmic_log_record(log, size, end, before, &r)) != 0 &&
           r.event != ERHAI_PMIC_ON) {
        if (r.event == ERHAI_PMIC_PON_TRIGGER) {
            if (st.last_trigger == 0U) {
                st.last_trigger = r.data;
            }
            if (r.data == ERHAI_PMIC_TRIG_CHARGER) {
                saw_charger = 1;
            } else if (r.data == ERHAI_PMIC_TRIG_PS_HOLD ||
                       r.data == ERHAI_PMIC_TRIG_HARD_RESET) {
                saw_sw_trigger = 1;
            } else {
                saw_other_trigger = 1;
            }
        } else if (r.event == ERHAI_PMIC_RESET_TYPE) {
            if (st.reset_type == 0U) {
                st.reset_type = r.data;
            }
            if (r.data == ERHAI_PMIC_RESET_SHUTDOWN) {
                saw_shutdown_type = 1;
            } else {
                saw_non_shutdown_reset = 1;
            }
        } else if (r.event == ERHAI_PMIC_FUNDAMENTAL) {
            saw_non_shutdown_reset = 1;
        }
        ++before;
    }
    if (!have_before && (before == on + 1U || (before + 1U) * 4U > size)) {
        if (out) {
            *out = st;
        }
        return 0;
    }
    st.valid = 1;
    st.charger_start = saw_charger && !saw_other_trigger && !saw_non_shutdown_reset &&
                       (!saw_sw_trigger || saw_shutdown_type);
    if (out) {
        *out = st;
    }
    return 1;
}

static inline int erhai_pmic_log_charger_start(const struct erhai_pmic_log *log)
{
    struct erhai_pmic_start st;
    return erhai_pmic_log_inspect(log, &st) && st.charger_start;
}

#ifdef __cplusplus
}
#endif

#endif /* ERHAI_PMIC_LOG_H */
