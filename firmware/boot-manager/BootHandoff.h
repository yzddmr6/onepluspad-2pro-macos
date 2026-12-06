/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Boot launcher, menu and DarwinBoot fallback policies over the Stage 0
 * mailbox records (boot/stage0/handoff.h).
 *
 * Freestanding C11 / C++17 with no headers beyond stage0/handoff.h, so the
 * firmware and the host tests compile the exact same logic.
 */
#ifndef ERHAI_BOOT_HANDOFF_H
#define ERHAI_BOOT_HANDOFF_H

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

/* An entry or payload that failed this many times in a row is not retried automatically. */
#define BOOT_GUARD_PAUSE_ATTEMPTS    STAGE0_MAX_ATTEMPTS

/* Launcher (UniXNULaunchDxe) execution plan from prior `launcher_attempts` (`guard.target`). */
struct boot_launcher_plan {
    int try_primary;     /* 1: attempt \EFI\UniXNU\UniXNU.efi */
    int try_prev;        /* 1: attempt \EFI\UniXNU\UniXNU.prev.efi */
    int hold_on_failure; /* 1: Stop() stays on prompt page waiting for keys instead of 30 s reset */
};

static inline struct boot_launcher_plan boot_launcher_plan_for(stage0_u32 prior_launcher_attempts)
{
    struct boot_launcher_plan p;
    /* One boot adds 1 to launcher_attempts before reaching Stop(); on the 2nd consecutive
     * failure (`prior >= 1`, so `after >= 2`), Stop() waits for a key instead of resetting. */
    p.try_primary     = prior_launcher_attempts < BOOT_GUARD_PAUSE_ATTEMPTS;
    p.try_prev        = prior_launcher_attempts < (2U * BOOT_GUARD_PAUSE_ATTEMPTS);
    p.hold_on_failure = (prior_launcher_attempts + 1U) >= BOOT_GUARD_PAUSE_ATTEMPTS;
    return p;
}

/* DarwinBoot bundle selection from `attempts[STAGE0_ATTEMPT_BOOT_BIN]`. */
enum boot_darwin_bundle_choice {
    BOOT_DARWIN_TRY_PRIMARY = 0, /* load BOOT.BIN (fall back to BOOT.PREV.BIN on pre-exit error) */
    BOOT_DARWIN_USE_PREV    = 1  /* BOOT.BIN failed twice in a row; load BOOT.PREV.BIN directly */
};

static inline enum boot_darwin_bundle_choice boot_darwin_select_bundle(stage0_u32 boot_bin_attempts)
{
    return (boot_bin_attempts >= BOOT_GUARD_PAUSE_ATTEMPTS)
        ? BOOT_DARWIN_USE_PREV
        : BOOT_DARWIN_TRY_PRIMARY;
}

/*
 * Record a DarwinBoot launch in PMIC SDAM2 right before ExitBootServices:
 *   - Clears `launcher` because UniXNU.efi reached OS handoff;
 *   - Increments `boot_bin` when booting primary BOOT.BIN, or latches it to
 *     at least BOOT_GUARD_PAUSE_ATTEMPTS when falling back to BOOT.PREV.BIN;
 *   - Increments `macos` on every macOS boot attempt.
 */
static inline int boot_darwin_record_attempt(const struct stage0_sdam_io *sdam, int used_prev)
{
    struct stage0_guard g;

    if (!sdam) {
        return -1;
    }
    (void)stage0_sdam_guard_read(sdam, &g);
    g.launcher = 0U;
    if (used_prev) {
        if (g.boot_bin < BOOT_GUARD_PAUSE_ATTEMPTS) {
            g.boot_bin = BOOT_GUARD_PAUSE_ATTEMPTS;
        }
    } else {
        g.boot_bin = stage0_sat_inc_u8(g.boot_bin);
    }
    g.macos = stage0_sat_inc_u8(g.macos);
    return stage0_sdam_guard_write(sdam, &g);
}

/* Result of applying the handoff record to the loaded menu configuration. */
struct boot_menu_decision {
    unsigned    default_index;
    int         menu_countdown_sec; /* <0 waits in the menu, 0 boots at once, >0 counts down */
    const char *notice;             /* NULL if none */
};

static inline int bh_str_eq(const char *a, const char *b)
{
    if (!a || !b) {
        return 0;
    }
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

/* Consecutive unconfirmed attempts of `entry_id` ([0]=BOOT.BIN, [2]=macOS, [3]=Linux; Android is not counted). */
static inline unsigned boot_entry_attempts(const char *entry_id, const struct stage0_record *handoff)
{
    if (!entry_id || !handoff) {
        return 0U;
    }
    if (bh_str_eq(entry_id, "macos")) {
        stage0_u32 m = handoff->attempts[STAGE0_ID_MACOS];
        stage0_u32 b = handoff->attempts[STAGE0_ATTEMPT_BOOT_BIN];
        return (unsigned)(m >= b ? m : b);
    }
    if (bh_str_eq(entry_id, "linux")) {
        return (unsigned)handoff->attempts[STAGE0_ID_LINUX];
    }
    return 0U;
}

/*
 * Whether `entry_id` has exhausted its automatic boot budget:
 *   - Linux pauses after 2 consecutive unconfirmed boots;
 *   - macOS without BOOT.PREV.BIN pauses after 2 consecutive unconfirmed boots;
 *   - macOS with BOOT.PREV.BIN lets DarwinBoot fall back on attempts 3..4 and
 *     pauses after 4 consecutive unconfirmed boots (2 on BOOT.BIN + 2 on BOOT.PREV.BIN);
 *   - Android is never counted and never paused here.
 */
static inline int boot_entry_should_pause(
    const char *entry_id,
    const struct stage0_record *handoff,
    int has_macos_prev)
{
    if (!entry_id || !handoff) {
        return 0;
    }
    if (bh_str_eq(entry_id, "macos") && has_macos_prev) {
        return handoff->attempts[STAGE0_ID_MACOS] >= (2U * BOOT_GUARD_PAUSE_ATTEMPTS);
    }
    return boot_entry_attempts(entry_id, handoff) >= BOOT_GUARD_PAUSE_ATTEMPTS;
}

static inline const char *boot_entry_pause_notice(const char *entry_id)
{
    if (bh_str_eq(entry_id, "macos")) {
        return "macOS failed twice in a row; automatic boot paused";
    }
    if (bh_str_eq(entry_id, "linux")) {
        return "Linux failed twice in a row; automatic boot paused";
    }
    return "Boot failed twice in a row; automatic boot paused";
}

static inline const char *boot_target_id(stage0_u32 target)
{
    switch (target) {
    case STAGE0_ID_MACOS:
        return "macos";
    case STAGE0_ID_LINUX:
        return "linux";
    case STAGE0_ID_ANDROID:
        return "android";
    default:
        return (const char *)0;
    }
}

/*
 * Map (entries, configured default and countdown, a valid handoff record, and
 * whether BOOT.PREV.BIN exists on the ESP) to the effective default, countdown
 * and notice.
 */
static inline struct boot_menu_decision boot_apply_handoff_policy_ex(
    const char *const *entry_ids,
    unsigned entry_count,
    unsigned current_default,
    int current_countdown_sec,
    const struct stage0_record *handoff,
    int has_macos_prev)
{
    struct boot_menu_decision d;
    d.default_index      = (entry_count > 0U && current_default < entry_count) ? current_default : 0U;
    d.menu_countdown_sec = current_countdown_sec;
    d.notice             = (const char *)0;

    if (!handoff) {
        return d;
    }

    int clear_err  = (handoff->flags & STAGE0_HF_REQ_CLEAR_ERR) != 0U;
    int force_menu = handoff->target == STAGE0_ID_MENU ||
                     (handoff->keys & STAGE0_KEY_VOL_MASK) != 0U ||
                     (handoff->flags & STAGE0_HF_FORCE_MENU) != 0U;

    if (clear_err) {
        d.menu_countdown_sec = -1;
        d.notice             = "One-shot request could not be cleared";
    }

    const char *wanted = boot_target_id(handoff->target);
    if (wanted) {
        unsigned found = entry_count;
        for (unsigned i = 0U; i < entry_count; ++i) {
            if (bh_str_eq(entry_ids[i], wanted)) {
                found = i;
                break;
            }
        }
        if (found < entry_count) {
            d.default_index      = found;
            d.menu_countdown_sec = (force_menu || clear_err) ? -1 : 0;
        } else {
            d.menu_countdown_sec = -1;
            d.notice             = "Requested system is not installed";
        }
    } else if (force_menu) {
        d.menu_countdown_sec = -1;
    }

    if (entry_count > 0U) {
        const char *chosen_id = entry_ids[d.default_index];
        if (boot_entry_should_pause(chosen_id, handoff, has_macos_prev)) {
            d.menu_countdown_sec = -1;
            d.notice             = boot_entry_pause_notice(chosen_id);
        } else if (bh_str_eq(chosen_id, "macos") && has_macos_prev &&
                   handoff->attempts[STAGE0_ATTEMPT_BOOT_BIN] >= BOOT_GUARD_PAUSE_ATTEMPTS &&
                   d.notice == (const char *)0) {
            d.notice = "BOOT.BIN failed twice; loading previous BOOT.BIN";
        }
    }

    return d;
}

static inline struct boot_menu_decision boot_apply_handoff_policy(
    const char *const *entry_ids,
    unsigned entry_count,
    unsigned current_default,
    int current_countdown_sec,
    const struct stage0_record *handoff)
{
    return boot_apply_handoff_policy_ex(
        entry_ids, entry_count, current_default, current_countdown_sec, handoff, 0);
}

#ifdef __cplusplus
}
#endif

#endif /* ERHAI_BOOT_HANDOFF_H */
