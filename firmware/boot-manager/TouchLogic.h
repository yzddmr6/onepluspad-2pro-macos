/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure NT36536 touch frame decoding, coordinate transform, queue, and timing
 * helpers shared by ErhaiTouchDxe, UniXNULib, and host unit tests.
 * Hardware reference: drivers/board/erhai/touch/{Nt36536.cpp,ErhaiBoard.h,ErhaiTouchWake.h}
 * and Linux drivers/input/touchscreen/nt36536. */
#ifndef ERHAI_TOUCH_LOGIC_H
#define ERHAI_TOUCH_LOGIC_H

#ifdef __UINT32_TYPE__
typedef __UINT8_TYPE__   tl_u8;
typedef __UINT16_TYPE__  tl_u16;
typedef __UINT32_TYPE__  tl_u32;
typedef __UINT64_TYPE__  tl_u64;
typedef __INT64_TYPE__   tl_i64;
typedef __SIZE_TYPE__    tl_size;
#else
typedef unsigned char       tl_u8;
typedef unsigned short      tl_u16;
typedef unsigned int        tl_u32;
typedef unsigned long long  tl_u64;
typedef long long           tl_i64;
typedef unsigned long       tl_size;
#endif

/* NT36536 touch packet size (65 bytes without pen tail) and slot count (Nt36536.cpp:927,975). */
#define ERHAI_TOUCH_FRAME_BYTES  65U
#define ERHAI_TOUCH_MAX_SLOTS    10U

/* Remaining microsecond wait to satisfy the NT36536 panel power-on settle window
 * (Linux nt36536.c msleep(500), Nt36536.cpp:861-862) given architected counter uptime. */
static inline tl_u32 erhai_touch_settle_remain_us(tl_u64 cntvct, tl_u64 cntfrq, tl_u32 required_us)
{
    if (required_us == 0U) {
        return 0U;
    }
    if (cntfrq == 0ULL) {
        return required_us;
    }
    tl_u64 whole_sec = cntvct / cntfrq;
    if (whole_sec > (tl_u64)(required_us / 1000000U)) {
        return 0U;
    }
    tl_u64 rem_ticks = cntvct % cntfrq;
    tl_u64 rem_us;
    if (cntfrq <= (~(tl_u64)0ULL) / 1000000ULL) {
        rem_us = (rem_ticks * 1000000ULL) / cntfrq;
    } else {
        rem_us = rem_ticks / (cntfrq / 1000000ULL + 1ULL);
    }
    tl_u64 elapsed_us = whole_sec * 1000000ULL + rem_us;
    if (elapsed_us >= (tl_u64)required_us) {
        return 0U;
    }
    return (tl_u32)((tl_u64)required_us - elapsed_us);
}

/* Whole milliseconds elapsed between two cntvct_el0 samples (overflow-safe). */
static inline tl_u64 erhai_touch_elapsed_ms(tl_u64 start_ticks, tl_u64 end_ticks, tl_u64 cntfrq)
{
    if (cntfrq == 0ULL || end_ticks <= start_ticks) {
        return 0ULL;
    }
    tl_u64 delta = end_ticks - start_ticks;
    tl_u64 whole_sec = delta / cntfrq;
    tl_u64 rem_ticks = delta % cntfrq;
    tl_u64 rem_ms;
    if (cntfrq <= (~(tl_u64)0ULL) / 1000ULL) {
        rem_ms = (rem_ticks * 1000ULL) / cntfrq;
    } else {
        rem_ms = rem_ticks / (cntfrq / 1000ULL);
    }
    if (whole_sec > ((~(tl_u64)0ULL) - rem_ms) / 1000ULL) {
        return ~(tl_u64)0ULL;
    }
    return whole_sec * 1000ULL + rem_ms;
}

/* Absorb on-demand touch init latency into an active positive menu countdown so normal
 * multi-OS boots do not add wall-clock boot time; clamps to 1 ms so pending key input
 * is still checked on the first wait iteration. */
static inline tl_i64 erhai_touch_deduct_countdown(tl_i64 remaining_ms, tl_u64 elapsed_ms)
{
    if (remaining_ms <= 0) {
        return remaining_ms;
    }
    if (elapsed_ms >= (tl_u64)remaining_ms) {
        return 1;
    }
    return remaining_ms - (tl_i64)elapsed_ms;
}

static inline int erhai_touch_trim_ok(const tl_u8 id[6])
{
    /* Byte 2 is unmasked in the NT36536 silicon trim table (Nt36536.cpp:866,878). */
    return id && id[0] == 0x15U && id[1] == 0x0eU &&
           id[3] == 0x23U && id[4] == 0x65U && id[5] == 0x03U;
}

static inline int erhai_touch_boot_alive(tl_u8 reset_state, tl_u8 fw_ver, tl_u8 fw_ver_bar)
{
    /* ErhaiTouchWake.h:24-25,58-59 (RST_COMPLETE_STATE 0xA0..0xAF, fwVer + fwVerBar == 0xFF). */
    return reset_state >= 0xa0U && reset_state <= 0xafU &&
           fw_ver != 0U && fw_ver != 0xffU &&
           ((unsigned)fw_ver + (unsigned)fw_ver_bar) == 255U;
}

static inline int erhai_touch_is_recovery(const tl_u8 *frame, tl_size len)
{
    /* Linux nt36536.c nvt_fw_recovery / ErhaiTouchWake.h:27-28 (six 0x77 bytes). */
    if (!frame || len < 6U) {
        return 0;
    }
    for (unsigned i = 0U; i < 6U; ++i) {
        if (frame[i] != 0x77U) {
            return 0;
        }
    }
    return 1;
}

static inline int erhai_touch_checksum_ok(const tl_u8 frame[ERHAI_TOUCH_FRAME_BYTES])
{
    if (!frame) {
        return 0;
    }
    tl_u8 sum = 0U;
    for (unsigned i = 0U; i < ERHAI_TOUCH_FRAME_BYTES; ++i) {
        sum = (tl_u8)(sum + frame[i]);
    }
    return sum == 0U;
}

struct erhai_touch_tracker {
    tl_u8  tracked_id;
    tl_u8  active;
    tl_u32 x;
    tl_u32 y;
};

static inline void erhai_touch_tracker_reset(struct erhai_touch_tracker *tr)
{
    if (!tr) {
        return;
    }
    tr->tracked_id = 0U;
    tr->active     = 0U;
    tr->x          = 0U;
    tr->y          = 0U;
}

/* Decode one 65-byte NT36536 frame into landscape GOP coordinates (raw_h x raw_w).
 * Returns:
 *   -1 : invalid checksum or 0x77*6 recovery frame
 *    0 : valid frame, no change in primary pointer state
 *    1 : valid frame, primary pointer state changed (*out_x, *out_y, *out_active updated)
 */
static inline int erhai_touch_decode_frame(
    struct erhai_touch_tracker *tr,
    const tl_u8                 frame[ERHAI_TOUCH_FRAME_BYTES],
    int                         wide,
    tl_u32                      raw_w,
    tl_u32                      raw_h,
    tl_u32                     *out_x,
    tl_u32                     *out_y,
    tl_u8                      *out_active)
{
    if (!tr || !frame || !out_x || !out_y || !out_active || raw_w == 0U || raw_h == 0U) {
        return -1;
    }
    if (erhai_touch_is_recovery(frame, ERHAI_TOUCH_FRAME_BYTES) || !erhai_touch_checksum_ok(frame)) {
        return -1;
    }

    tl_u8  first_id = 0U;
    tl_u32 first_x  = 0U, first_y = 0U;
    int    found_tracked = 0;
    tl_u32 tracked_x = 0U, tracked_y = 0U;
    tl_u32 seen_mask = 0U;

    for (unsigned slot = 0U; slot < ERHAI_TOUCH_MAX_SLOTS; ++slot) {
        const tl_u8 *p = frame + 6U * slot;
        unsigned id     = (unsigned)(p[0] >> 3);
        unsigned status = (unsigned)(p[0] & 7U);
        if (id == 0U || id > ERHAI_TOUCH_MAX_SLOTS || (status != 1U && status != 2U)) {
            continue;
        }
        tl_u32 bit = 1U << (id - 1U);
        if ((seen_mask & bit) != 0U) {
            continue;
        }
        tl_u32 raw_x = wide ? ((((tl_u32)p[1] << 8) | p[2]) / 10U)
                            : (((tl_u32)p[1] << 4) | (tl_u32)(p[3] >> 4));
        tl_u32 raw_y = wide ? ((((tl_u32)p[3] << 8) | p[4]) / 10U)
                            : (((tl_u32)p[2] << 4) | (tl_u32)(p[3] & 0x0fU));
        if (raw_x >= raw_w || raw_y >= raw_h) {
            continue;
        }
        seen_mask |= bit;
        /* Match Nt36536.cpp landscape GOP transform: X = raw_y, Y = (raw_w - 1) - raw_x. */
        tl_u32 dx = raw_y;
        tl_u32 dy = (raw_w - 1U) - raw_x;
        if (first_id == 0U) {
            first_id = (tl_u8)id;
            first_x  = dx;
            first_y  = dy;
        }
        if (tr->tracked_id != 0U && id == tr->tracked_id) {
            found_tracked = 1;
            tracked_x     = dx;
            tracked_y     = dy;
        }
    }

    tl_u8  next_active = 0U;
    tl_u8  next_id     = 0U;
    tl_u32 next_x      = tr->x;
    tl_u32 next_y      = tr->y;

    if (found_tracked) {
        next_active = 1U;
        next_id     = tr->tracked_id;
        next_x      = tracked_x;
        next_y      = tracked_y;
    } else if (first_id != 0U) {
        next_active = 1U;
        next_id     = first_id;
        next_x      = first_x;
        next_y      = first_y;
    }

    int changed = (next_active != tr->active) ||
                  (next_active != 0U && (next_x != tr->x || next_y != tr->y));
    tr->tracked_id = next_id;
    tr->active     = next_active;
    tr->x          = next_x;
    tr->y          = next_y;

    *out_x      = tr->x;
    *out_y      = tr->y;
    *out_active = tr->active;
    return changed ? 1 : 0;
}

/* Matches kMaxDrainFrames = 8 in drivers/board/erhai/touch/ErhaiTouchWake.h:29 (4 full taps). */
#define ERHAI_TOUCH_QUEUE_CAP 8U

struct erhai_touch_sample {
    tl_u32 x;
    tl_u32 y;
    tl_u8  active;
};

/* Coalesce consecutive same-state samples so drag moves do not clobber a queued tap-down
 * position while the menu is busy drawing. On overflow discard the oldest sample. */
struct erhai_touch_queue {
    struct erhai_touch_sample items[ERHAI_TOUCH_QUEUE_CAP];
    tl_u32                    head;
    tl_u32                    count;
};

static inline void erhai_touch_queue_reset(struct erhai_touch_queue *q)
{
    if (!q) {
        return;
    }
    q->head  = 0U;
    q->count = 0U;
}

static inline void erhai_touch_queue_push(struct erhai_touch_queue *q, tl_u32 x, tl_u32 y, tl_u8 active)
{
    if (!q) {
        return;
    }
    if (q->count > 0U) {
        tl_u32 last_idx = (q->head + q->count - 1U) % ERHAI_TOUCH_QUEUE_CAP;
        if (q->items[last_idx].active == active) {
            return;
        }
    }
    if (q->count == ERHAI_TOUCH_QUEUE_CAP) {
        /* Drop oldest sample so the latest edge is always retained. */
        q->head  = (q->head + 1U) % ERHAI_TOUCH_QUEUE_CAP;
        q->count = ERHAI_TOUCH_QUEUE_CAP - 1U;
    }
    tl_u32 idx = (q->head + q->count) % ERHAI_TOUCH_QUEUE_CAP;
    q->items[idx].x      = x;
    q->items[idx].y      = y;
    q->items[idx].active = active;
    ++q->count;
}

static inline int erhai_touch_queue_pop(struct erhai_touch_queue *q, struct erhai_touch_sample *out)
{
    if (!q || !out || q->count == 0U) {
        return 0;
    }
    *out    = q->items[q->head];
    q->head = (q->head + 1U) % ERHAI_TOUCH_QUEUE_CAP;
    --q->count;
    return 1;
}

#endif /* ERHAI_TOUCH_LOGIC_H */
