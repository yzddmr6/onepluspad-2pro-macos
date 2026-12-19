/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure NT36536 touch frame decoding, coordinate transform, and firmware digest
 * verification shared by ErhaiTouchDxe and host unit tests.
 * Hardware reference: drivers/board/erhai/touch/{Nt36536.cpp,ErhaiBoard.h,ErhaiTouchWake.h}
 * and Linux drivers/input/touchscreen/nt36536. */
#ifndef ERHAI_TOUCH_LOGIC_H
#define ERHAI_TOUCH_LOGIC_H

#include "Sm8750Sha256.h"

#ifdef __UINT32_TYPE__
typedef __UINT8_TYPE__   tl_u8;
typedef __UINT16_TYPE__  tl_u16;
typedef __UINT32_TYPE__  tl_u32;
typedef __UINT64_TYPE__  tl_u64;
typedef __SIZE_TYPE__    tl_size;
#else
typedef unsigned char       tl_u8;
typedef unsigned short      tl_u16;
typedef unsigned int        tl_u32;
typedef unsigned long long  tl_u64;
typedef unsigned long       tl_size;
#endif

/* NT36536 touch packet size (65 bytes without pen tail) and slot count (Nt36536.cpp:927,975). */
#define ERHAI_TOUCH_FRAME_BYTES  65U
#define ERHAI_TOUCH_MAX_SLOTS    10U

/* ERHAI_TOUCH_FW_SIZE, ERHAI_TOUCH_FW_SHA256, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H,
 * ERHAI_TOUCH_DISP_W and ERHAI_TOUCH_DISP_H come from ErhaiBootBoard.h, which
 * tools/boot-stage-darwin.py renders from boards/erhai/board.toml [touch] and
 * [display.panel] and pins/vendor-firmware.lock.toml. */
#if !defined(ERHAI_TOUCH_FW_SIZE) || !defined(ERHAI_TOUCH_FW_SHA256) || \
    !defined(ERHAI_TOUCH_RAW_W) || !defined(ERHAI_TOUCH_RAW_H) || \
    !defined(ERHAI_TOUCH_DISP_W) || !defined(ERHAI_TOUCH_DISP_H)
#error "ErhaiBootBoard.h must define the NT36536 firmware and panel constants"
#endif

static inline int erhai_touch_fw_digest_ok(
    const tl_u8 *data,
    tl_size      len,
    tl_size      expected_size,
    const tl_u8  expected_sha256[32])
{
    if (!data || !expected_sha256 || len != expected_size) {
        return 0;
    }
    sm8750_sha_u8 actual[32];
    sm8750_sha256(data, len, actual);
    return sm8750_sha256_equal(actual, expected_sha256);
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

/* Buffer four complete taps across a busy menu redraw. */
#define ERHAI_TOUCH_QUEUE_CAP  8U

struct erhai_touch_sample {
    tl_u32 x;
    tl_u32 y;
    tl_u8  active;
};

/* The picker hit-tests the first press, not the last move before a redraw.
 * Keep the first queued sample of a run. On overflow discard the oldest sample. */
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
