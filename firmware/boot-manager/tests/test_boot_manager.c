// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the menu policy (BootHandoff.h), the button state machine
// (ButtonsLogic.h) and, when UNIXNU_TOML_SRC names upstream UniXNUPkg's Toml.c,
// that the generated unixnu.toml samples parse with the firmware's parser.
// The mailbox record format itself is tested with stage 0 (tests/boot).
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../BootHandoff.h"
#include "../ButtonsLogic.h"
#include "../PickerLogic.h"
#include "ErhaiBootBoard.h"
#include "../TouchLogic.h"

#define STATIC        static
#define CONST         const
#define PICKER_CHAR16 wchar_t
typedef uint8_t       UINT8;
typedef int8_t        INT8;
typedef uint16_t      UINT16;
typedef uint32_t      UINT32;
#include "../generated/PickerAssets.h"

#ifdef UNIXNU_TOML_SRC
#include <stdarg.h>
typedef void      VOID;
typedef char      CHAR8;
typedef uint16_t  CHAR16;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef size_t    UINTN;
typedef ptrdiff_t INTN;
typedef uint8_t   BOOLEAN;
typedef uint64_t  EFI_STATUS;
#define TRUE  ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)
#define IN
#define OUT
#define OPTIONAL
#define EFIAPI
#define EFI_SUCCESS           0ULL
#define EFI_INVALID_PARAMETER 0x8000000000000002ULL
#define EFI_OUT_OF_RESOURCES  0x8000000000000009ULL
#define EFI_COMPROMISED_DATA  0x8000000000000021ULL
#define EFI_ERROR(s)          (((s) & 0x8000000000000000ULL) != 0)

static inline void *AllocatePool(UINTN n) { return malloc(n ? n : 1); }
static inline void *AllocateZeroPool(UINTN n) { return calloc(1, n ? n : 1); }
static inline void *ReallocatePool(UINTN old_n, UINTN new_n, void *old_p)
{
    void *p = calloc(1, new_n ? new_n : 1);
    if (p && old_p && old_n) {
        memcpy(p, old_p, old_n < new_n ? old_n : new_n);
    }
    free(old_p);
    return p;
}
static inline void FreePool(void *p) { free(p); }
static inline void *CopyMem(void *d, const void *s, UINTN n) { return memcpy(d, s, n); }
static inline void *ZeroMem(void *d, UINTN n) { return memset(d, 0, n); }
static inline INTN AsciiStrCmp(const char *a, const char *b) { return strcmp(a, b); }
static inline INTN AsciiStrnCmp(const char *a, const char *b, UINTN n) { return strncmp(a, b, n); }
static inline UINTN AsciiSPrint(char *out, UINTN sz, const char *fmt, ...)
{
    (void)fmt;
    va_list ap;
    va_start(ap, fmt);
    unsigned line = va_arg(ap, unsigned);
    const char *msg = va_arg(ap, const char *);
    va_end(ap);
    int r = snprintf(out, sz, "line %u: %s", line, msg ? msg : "");
    return r > 0 ? (UINTN)r : 0;
}

typedef enum {
    TomlString,
    TomlInteger,
    TomlBoolean,
    TomlArray,
    TomlTable
} TOML_TYPE;

typedef struct TOML_NODE TOML_NODE;
struct TOML_NODE {
    TOML_TYPE  Type;
    CHAR8     *Key;
    UINTN      Line;
    CHAR8     *String;
    INT64      Integer;
    BOOLEAN    Boolean;
    BOOLEAN    Defined;
    BOOLEAN    TableArray;
    TOML_NODE *Child;
    TOML_NODE *LastChild;
    TOML_NODE *Next;
};

#define UNIXNU_INTERNAL_H_
#include UNIXNU_TOML_SRC
#endif

static void test_handoff_menu_policy(void)
{
    const char *triple_ids[] = { "macos", "linux", "android", "reset", "shutdown", "fastboot" };
    const char *single_ids[] = { "macos", "reset", "shutdown", "fastboot" };

    /* Absent handoff keeps unixnu.toml's default and countdown. */
    struct boot_menu_decision d = boot_apply_handoff_policy(triple_ids, 6, 0, 3, NULL);
    assert(d.default_index == 0 && d.menu_countdown_sec == 3 && d.notice == NULL);

    /* One-shot Linux selects index 1 and boots immediately without countdown. */
    struct stage0_record h;
    memset(&h, 0, sizeof(h));
    h.target = STAGE0_ID_LINUX;
    d = boot_apply_handoff_policy(triple_ids, 6, 0, 3, &h);
    assert(d.default_index == 1 && d.menu_countdown_sec == 0 && d.notice == NULL);

    /* One-shot Linux on a macOS-only layout pauses at the menu with an explanation. */
    d = boot_apply_handoff_policy(single_ids, 4, 0, 0, &h);
    assert(d.default_index == 0 && d.menu_countdown_sec == -1 && d.notice != NULL);

    /* Volume key held at boot forces the menu even on a single-OS (timeout=0) layout. */
    memset(&h, 0, sizeof(h));
    h.target = STAGE0_ID_NONE;
    h.keys   = STAGE0_KEY_VOL_DOWN;
    d = boot_apply_handoff_policy(single_ids, 4, 0, 0, &h);
    assert(d.default_index == 0 && d.menu_countdown_sec == -1 && d.notice == NULL);

    /* Explicit STAGE0_ID_MENU request forces the menu on Mac-style timeout=0 multi-OS. */
    memset(&h, 0, sizeof(h));
    h.target = STAGE0_ID_MENU;
    d = boot_apply_handoff_policy(triple_ids, 6, 2, 0, &h);
    assert(d.default_index == 2 && d.menu_countdown_sec == -1 && d.notice == NULL);

    /* A request that stage 0 could not clear pauses at the menu with an explanation
     * and never switches default_index to the uncleared request target. */
    memset(&h, 0, sizeof(h));
    h.flags  = STAGE0_HF_REQ_CLEAR_ERR;
    h.target = STAGE0_ID_LINUX;
    d = boot_apply_handoff_policy(triple_ids, 6, 0, 0, &h);
    assert(d.default_index == 0 && d.menu_countdown_sec == -1 && d.notice != NULL);

    /* Two consecutive unconfirmed boot attempts pause automatic boot for that OS,
     * while an unaffected OS can still boot normally. */
    memset(&h, 0, sizeof(h));
    h.target                      = STAGE0_ID_MACOS;
    h.attempts[STAGE0_ID_MACOS]   = 2U;
    d = boot_apply_handoff_policy(triple_ids, 6, 0, 0, &h);
    assert(d.default_index == 0 && d.menu_countdown_sec == -1 && d.notice != NULL);
    assert(strstr(d.notice, "macOS") != NULL);

    h.target = STAGE0_ID_LINUX;
    d = boot_apply_handoff_policy(triple_ids, 6, 0, 3, &h);
    assert(d.default_index == 1 && d.menu_countdown_sec == 0 && d.notice == NULL);

    /* Android is not counted and never pauses at the menu. */
    memset(&h, 0, sizeof(h));
    h.attempts[STAGE0_ID_ANDROID] = 2U;
    d = boot_apply_handoff_policy(triple_ids, 6, 2, 3, &h);
    assert(d.default_index == 2 && d.menu_countdown_sec == 3 && d.notice == NULL);

    /* All four wait (-1) cases resolve to bounded auto-targets; not-installed and
     * clear_err never target the requested OS. */
    struct boot_auto_target at;

    memset(&h, 0, sizeof(h));
    h.attempts[STAGE0_ID_LINUX] = 2U;
    d = boot_apply_handoff_policy(triple_ids, 6, 1, 3, &h);
    assert(d.menu_countdown_sec == -1);
    at = boot_select_auto_target(triple_ids, 6, d.default_index, 0ULL, &h, 0, STAGE0_OS_ALL_MASK);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 0U);

    memset(&h, 0, sizeof(h));
    h.target = STAGE0_ID_LINUX;
    d = boot_apply_handoff_policy(single_ids, 4, 0, 0, &h);
    assert(d.menu_countdown_sec == -1 && d.default_index == 0U);
    at = boot_select_auto_target(single_ids, 4, d.default_index, 0ULL, &h, 0, STAGE0_OS_MACOS);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 0U);

    memset(&h, 0, sizeof(h));
    h.flags  = STAGE0_HF_REQ_CLEAR_ERR;
    h.target = STAGE0_ID_LINUX;
    d = boot_apply_handoff_policy(triple_ids, 6, 0, 3, &h);
    assert(d.menu_countdown_sec == -1 && d.default_index == 0U);
    at = boot_select_auto_target(triple_ids, 6, d.default_index, 0ULL, &h, 0, STAGE0_OS_ALL_MASK);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 0U);

    memset(&h, 0, sizeof(h));
    h.target = STAGE0_ID_MENU;
    d = boot_apply_handoff_policy(triple_ids, 6, 0, 0, &h);
    assert(d.menu_countdown_sec == -1);
    at = boot_select_auto_target(triple_ids, 6, d.default_index, 0ULL, &h, 0, STAGE0_OS_ALL_MASK);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 0U);
}

static int bm_sdam_read8(void *ctx, stage0_u8 reg, stage0_u8 *val)
{
    const stage0_u8 *buf = (const stage0_u8 *)ctx;
    if (reg >= 128U) return -1;
    *val = buf[reg];
    return 0;
}

static int bm_sdam_write8(void *ctx, stage0_u8 reg, stage0_u8 val)
{
    stage0_u8 *buf = (stage0_u8 *)ctx;
    if (reg < 0x40U || reg >= 128U) return -1;
    buf[reg] = val;
    return 0;
}

static void emit_handoff_from_sdam(
    volatile void *mailbox,
    const struct stage0_sdam_io *sdam,
    const struct stage0_in *in,
    const struct stage0_out *out,
    stage0_u32 flags)
{
    struct stage0_guard g;
    (void)stage0_sdam_guard_read(sdam, &g);
    stage0_emit_handoff(mailbox, in, out, flags, &g);
}

static void test_launcher_and_darwin_fallback_guard(void)
{
    const char *triple_ids[] = { "macos", "linux", "android", "reset", "shutdown", "fastboot" };
    stage0_u8 mailbox[STAGE0_MAILBOX_BYTES];
    stage0_u8 sdam_regs[128];
    struct stage0_sdam_io sdam = { bm_sdam_read8, bm_sdam_write8, sdam_regs, 0x60U };
    struct stage0_guard g;
    struct stage0_record h;
    struct stage0_in in_uefi = { 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, 0U };
    struct stage0_out out_uefi;

    /* 1. UniXNULaunchDxe plan:
     *    - 1st failure (prior=0 -> after=1): 30 s cold reset (BOOT_LAUNCHER_COLD_RESET);
     *    - 2nd consecutive failure (prior=1 -> after=2): 30 s wait then terminal state;
     *    - After 2 hangs of UniXNU.efi (prior=2): skip UniXNU.efi, try UniXNU.prev.efi;
     *    - After 2 hangs of UniXNU.prev.efi too (prior=4): skip both, enter terminal state. */
    struct boot_launcher_plan p0 = boot_launcher_plan_for(0U);
    assert(p0.try_primary == 1 && p0.try_prev == 1 && p0.on_timeout == BOOT_LAUNCHER_COLD_RESET);

    struct boot_launcher_plan p1 = boot_launcher_plan_for(1U);
    assert(p1.try_primary == 1 && p1.try_prev == 1 && p1.on_timeout == BOOT_LAUNCHER_TERMINAL);

    struct boot_launcher_plan p2 = boot_launcher_plan_for(2U);
    assert(p2.try_primary == 0 && p2.try_prev == 1 && p2.on_timeout == BOOT_LAUNCHER_TERMINAL);

    struct boot_launcher_plan p4 = boot_launcher_plan_for(4U);
    assert(p4.try_primary == 0 && p4.try_prev == 0 && p4.on_timeout == BOOT_LAUNCHER_TERMINAL);

    /* 2. BOOT.BIN -> BOOT.PREV.BIN fallback lifecycle across simulated warm resets: */
    memset(mailbox, 0, sizeof(mailbox));
    memset(sdam_regs, 0, sizeof(sdam_regs));
    sdam_regs[0x44] = 0x04U;
    stage0_decide(&in_uefi, &out_uefi);

    /* Boot 1: primary BOOT.BIN selected and recorded (attempts: boot_bin=1, macos=1). */
    assert(stage0_sdam_guard_note_launcher(&sdam) == 1U);
    assert(stage0_sdam_guard_read(&sdam, &g) == 1 && g.launcher == 1U && g.boot_bin == 0U);
    assert(boot_darwin_select_bundle(0U) == BOOT_DARWIN_TRY_PRIMARY);
    assert(boot_darwin_record_attempt(&sdam, 0) == 0);
    assert(stage0_sdam_guard_read(&sdam, &g) == 1 && g.launcher == 0U &&
           g.boot_bin == 1U && g.macos == 1U);

    /* Boot 2 (after 1st XNU hang): primary BOOT.BIN tried a 2nd time (attempts: boot_bin=2, macos=2). */
    emit_handoff_from_sdam(mailbox, &sdam, &in_uefi, &out_uefi, STAGE0_HF_HAVE_ANDROID);
    assert(stage0_handoff_consume(mailbox, &h) == 1);
    struct boot_menu_decision d = boot_apply_handoff_policy_ex(triple_ids, 6, 0, 0, &h, 1);
    assert(d.default_index == 0 && d.menu_countdown_sec == 0 && d.notice == NULL);
    assert(boot_darwin_select_bundle(h.attempts[STAGE0_ATTEMPT_BOOT_BIN]) == BOOT_DARWIN_TRY_PRIMARY);
    assert(boot_darwin_record_attempt(&sdam, 0) == 0);

    /* Boot 3 (after 2nd XNU hang):
     *   - Without BOOT.PREV.BIN: menu pauses immediately!
     *   - With BOOT.PREV.BIN: menu allows boot with fallback notice, DarwinLoader selects BOOT.PREV.BIN! */
    emit_handoff_from_sdam(mailbox, &sdam, &in_uefi, &out_uefi, STAGE0_HF_HAVE_ANDROID);
    assert(stage0_handoff_consume(mailbox, &h) == 1);
    assert(h.attempts[STAGE0_ATTEMPT_BOOT_BIN] == 2U && h.attempts[STAGE0_ID_MACOS] == 2U);

    struct boot_menu_decision d_no_prev = boot_apply_handoff_policy_ex(triple_ids, 6, 0, 0, &h, 0);
    assert(d_no_prev.menu_countdown_sec == -1 && d_no_prev.notice != NULL);

    struct boot_menu_decision d_with_prev = boot_apply_handoff_policy_ex(triple_ids, 6, 0, 0, &h, 1);
    assert(d_with_prev.default_index == 0 && d_with_prev.menu_countdown_sec == 0);
    assert(d_with_prev.notice != NULL && strstr(d_with_prev.notice, "previous BOOT.BIN") != NULL);
    assert(boot_darwin_select_bundle(h.attempts[STAGE0_ATTEMPT_BOOT_BIN]) == BOOT_DARWIN_USE_PREV);
    assert(boot_darwin_record_attempt(&sdam, 1) == 0);

    /* Suppose BOOT.PREV.BIN ALSO hangs twice (Boot 3 above -> macos=3, Boot 4 below -> macos=4): */
    emit_handoff_from_sdam(mailbox, &sdam, &in_uefi, &out_uefi, STAGE0_HF_HAVE_ANDROID);
    assert(stage0_handoff_consume(mailbox, &h) == 1);
    d_with_prev = boot_apply_handoff_policy_ex(triple_ids, 6, 0, 0, &h, 1);
    assert(d_with_prev.menu_countdown_sec == 0);
    assert(boot_darwin_select_bundle(h.attempts[STAGE0_ATTEMPT_BOOT_BIN]) == BOOT_DARWIN_USE_PREV);
    assert(boot_darwin_record_attempt(&sdam, 1) == 0);

    /* Boot 5: both BOOT.BIN and BOOT.PREV.BIN failed twice -> menu pauses automatic boot! */
    emit_handoff_from_sdam(mailbox, &sdam, &in_uefi, &out_uefi, STAGE0_HF_HAVE_ANDROID);
    assert(stage0_handoff_consume(mailbox, &h) == 1);
    assert(h.attempts[STAGE0_ID_MACOS] == 4U);
    d_with_prev = boot_apply_handoff_policy_ex(triple_ids, 6, 0, 0, &h, 1);
    assert(d_with_prev.menu_countdown_sec == -1 && d_with_prev.notice != NULL &&
           strstr(d_with_prev.notice, "macOS failed twice") != NULL);

    /* Once Linux/macOS clears attempts, stage0_sdam_guard_clear resets everything to 0. */
    assert(stage0_sdam_guard_note_linux(&sdam) == 1U);
    assert(stage0_sdam_guard_read(&sdam, &g) == 1 && g.linux_os == 1U);
    assert(stage0_sdam_guard_clear(&sdam) == 0);
    emit_handoff_from_sdam(mailbox, &sdam, &in_uefi, &out_uefi, STAGE0_HF_HAVE_ANDROID);
    assert(stage0_handoff_consume(mailbox, &h) == 1);
    assert(h.attempts[0] == 0U && h.attempts[2] == 0U && h.attempts[3] == 0U);
    d_with_prev = boot_apply_handoff_policy_ex(triple_ids, 6, 0, 0, &h, 1);
    assert(d_with_prev.menu_countdown_sec == 0 && d_with_prev.notice == NULL);
}

static void test_incident_replay_and_failure_fallback(void)
{
    const char *triple_ids[] = { "macos", "linux", "android", "reset", "shutdown", "fastboot" };
    stage0_u8 mailbox[STAGE0_MAILBOX_BYTES];
    stage0_u8 sdam_regs[128];
    struct stage0_sdam_io sdam = { bm_sdam_read8, bm_sdam_write8, sdam_regs, 0x60U };
    struct stage0_guard g;
    struct stage0_record h;
    struct stage0_in in;
    struct stage0_out out;
    stage0_u32 flags;

    /* 1. Incident replay: one-shot LINUX request fails before StartImage -> count + cold reset;
     *    next boot has cleared request and boots default macOS. */
    memset(mailbox, 0, sizeof(mailbox));
    memset(sdam_regs, 0, sizeof(sdam_regs));
    assert(stage0_sdam_request_write(&sdam, STAGE0_ID_LINUX) == 0);

    in = (struct stage0_in){ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_LINUX, 0U };
    stage0_decide(&in, &out);
    flags = stage0_finalize_decision(&in, &out, stage0_sdam_request_clear(&sdam));
    emit_handoff_from_sdam(mailbox, &sdam, &in, &out, flags);
    assert(stage0_handoff_consume(mailbox, &h) == 1);

    struct boot_menu_decision d = boot_apply_handoff_policy_ex(triple_ids, 6, 0, 3, &h, 0);
    assert(d.default_index == 1U && d.menu_countdown_sec == 0);
    assert(boot_record_entry_failure(&sdam, "linux", 0) == 0);
    assert(stage0_sdam_guard_read(&sdam, &g) == 1 && g.linux_os == 1U);
    assert(boot_decide_after_failure("linux", 1U, d.default_index, 0, 0) == BOOT_FAIL_COLD_RESET);

    /* Next boot: request is clear, default macOS is bootable and selected. */
    in = (struct stage0_in){ 1, 1, 1, STAGE0_MODE_NORMAL, STAGE0_ID_NONE, 0U };
    stage0_decide(&in, &out);
    flags = stage0_finalize_decision(&in, &out, 0);
    emit_handoff_from_sdam(mailbox, &sdam, &in, &out, flags);
    assert(stage0_handoff_consume(mailbox, &h) == 1);
    assert(h.target == STAGE0_ID_NONE && h.attempts[STAGE0_ID_LINUX] == 1U);
    d = boot_apply_handoff_policy_ex(triple_ids, 6, 0, 3, &h, 0);
    assert(d.default_index == 0U && d.menu_countdown_sec == 3);
    struct boot_auto_target at = boot_select_auto_target(triple_ids, 6, d.default_index, 0ULL, &h, 0, STAGE0_OS_ALL_MASK);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 0U);

    /* 2. Default linux failing twice pauses linux and switches auto target to macos -> android -> terminal. */
    assert(boot_record_entry_failure(&sdam, "linux", 0) == 0);
    assert(stage0_sdam_guard_read(&sdam, &g) == 1 && g.linux_os == 2U);
    /* Already-counted post-StartImage failure does not double-count. */
    assert(boot_record_entry_failure(&sdam, "linux", 1) == 0);
    assert(stage0_sdam_guard_read(&sdam, &g) == 1 && g.linux_os == 2U);

    emit_handoff_from_sdam(mailbox, &sdam, &in, &out, STAGE0_HF_HAVE_ANDROID);
    assert(stage0_handoff_consume(mailbox, &h) == 1);
    d = boot_apply_handoff_policy_ex(triple_ids, 6, 1, 3, &h, 0);
    assert(d.default_index == 1U && d.menu_countdown_sec == -1 && d.notice != NULL);

    /* Paused default linux fails manually -> menu fallback (no infinite reset loop). */
    assert(boot_decide_after_failure("linux", 1U, d.default_index, 0, 1) == BOOT_FAIL_MENU_FALLBACK);
    at = boot_select_auto_target(triple_ids, 6, d.default_index, (1ULL << 1), &h, 0, STAGE0_OS_ALL_MASK);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 0U);

    /* Non-default macOS fails -> menu fallback, counter increments once, next target is Android. */
    assert(boot_decide_after_failure("macos", 0U, d.default_index, 0, 0) == BOOT_FAIL_MENU_FALLBACK);
    assert(boot_record_entry_failure(&sdam, "macos", 0) == 0);
    assert(stage0_sdam_guard_read(&sdam, &g) == 1 && g.macos == 1U && g.boot_bin == 1U);
    at = boot_select_auto_target(triple_ids, 6, d.default_index, (1ULL << 0) | (1ULL << 1), &h, 0, STAGE0_OS_ALL_MASK);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 2U);

    /* Action failure (android/fastboot) is uncounted and falls back to menu; once no OS remains -> terminal. */
    assert(boot_record_entry_failure(&sdam, "android", 0) == 0);
    assert(stage0_sdam_guard_read(&sdam, &g) == 1 && g.macos == 1U && g.linux_os == 2U);
    assert(boot_decide_after_failure("android", 2U, 2U, 1, 0) == BOOT_FAIL_MENU_FALLBACK);
    at = boot_select_auto_target(triple_ids, 6, d.default_index, (1ULL << 0) | (1ULL << 1) | (1ULL << 2), &h, 0, STAGE0_OS_ALL_MASK);
    assert(at.kind == BOOT_AUTO_TERMINAL);
    assert(boot_terminal_action_for(BOOT_VBUS_PRESENT) == BOOT_TERMINAL_FASTBOOT);
    assert(boot_terminal_action_for(BOOT_VBUS_UNKNOWN) == BOOT_TERMINAL_FASTBOOT);
    assert(boot_terminal_action_for(BOOT_VBUS_ABSENT) == BOOT_TERMINAL_SHUTDOWN);
}

static void test_terminal_and_launcher_outcomes(void)
{
    assert(boot_terminal_action_for(BOOT_VBUS_PRESENT) == BOOT_TERMINAL_FASTBOOT);
    assert(boot_terminal_action_for(BOOT_VBUS_UNKNOWN) == BOOT_TERMINAL_FASTBOOT);
    assert(boot_terminal_action_for(BOOT_VBUS_ABSENT) == BOOT_TERMINAL_SHUTDOWN);

    /* 1st launcher failure always cold-resets after 30 s regardless of VBUS. */
    assert(boot_launcher_timeout_outcome(0U, BOOT_VBUS_PRESENT) == BOOT_OUTCOME_COLD_RESET);
    assert(boot_launcher_timeout_outcome(0U, BOOT_VBUS_ABSENT) == BOOT_OUTCOME_COLD_RESET);
    assert(boot_launcher_timeout_outcome(0U, BOOT_VBUS_UNKNOWN) == BOOT_OUTCOME_COLD_RESET);

    /* From the 2nd consecutive failure onward, timeout enters Fastboot or shuts down. */
    for (stage0_u32 prior = 1U; prior <= 4U; ++prior) {
        assert(boot_launcher_timeout_outcome(prior, BOOT_VBUS_PRESENT) == BOOT_OUTCOME_FASTBOOT);
        assert(boot_launcher_timeout_outcome(prior, BOOT_VBUS_UNKNOWN) == BOOT_OUTCOME_FASTBOOT);
        assert(boot_launcher_timeout_outcome(prior, BOOT_VBUS_ABSENT) == BOOT_OUTCOME_SHUTDOWN);
    }
}

static void test_erhai_buttons_logic(void)
{
    /* boards/erhai/board.toml [input]: KPDPWR 0x80, RESIN (vol_up) 0x40, GPIO6 (vol_down, active-low) 0x01. */
    const struct erhai_btn_board erhai = { 0x80U, 0x40U, 0x00U, 0x01U, 0x00U };

    assert(erhai_buttons_decode(0x00U, 0x01U, &erhai) == 0U);
    assert(erhai_buttons_decode(0x80U, 0x01U, &erhai) == ERHAI_BTN_POWER);
    assert(erhai_buttons_decode(0x40U, 0x01U, &erhai) == ERHAI_BTN_VOL_UP);
    assert(erhai_buttons_decode(0x00U, 0x00U, &erhai) == ERHAI_BTN_VOL_DOWN);
    assert(erhai_buttons_decode(0xC0U, 0x00U, &erhai) == (ERHAI_BTN_POWER | ERHAI_BTN_VOL_UP | ERHAI_BTN_VOL_DOWN));

    /* Power and Volume Up held from Stage 0 into UEFI must not fire spurious Up or Enter. */
    struct erhai_btn_state st;
    erhai_buttons_init(&st, ERHAI_BTN_POWER | ERHAI_BTN_VOL_UP);
    assert(erhai_buttons_step(&st, ERHAI_BTN_POWER | ERHAI_BTN_VOL_UP) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);

    /* Single noisy bounce does not fire; 2 consecutive matching samples emit Up / Down. */
    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_UP) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_UP) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_UP) == ERHAI_BTN_EVENT_UP);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);

    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_DOWN) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_DOWN) == ERHAI_BTN_EVENT_DOWN);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);

    /* Short power tap (< 50 polls) emits Enter on release. */
    assert(erhai_buttons_step(&st, ERHAI_BTN_POWER) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, ERHAI_BTN_POWER) == ERHAI_BTN_EVENT_NONE);
    for (int i = 0; i < 5; ++i) {
        assert(erhai_buttons_step(&st, ERHAI_BTN_POWER) == ERHAI_BTN_EVENT_NONE);
    }
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_ENTER);

    /* Long power hold (>= 50 polls, hardware reset) must not emit Enter on release. */
    assert(erhai_buttons_step(&st, ERHAI_BTN_POWER) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, ERHAI_BTN_POWER) == ERHAI_BTN_EVENT_NONE);
    for (unsigned i = 0; i < ERHAI_BTN_POWER_HOLD_TICKS + 2U; ++i) {
        assert(erhai_buttons_step(&st, ERHAI_BTN_POWER) == ERHAI_BTN_EVENT_NONE);
    }
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);

    /* Volume Up + Volume Down chord emits Escape once and suppresses staggered release. */
    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_BOTH) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_BOTH) == ERHAI_BTN_EVENT_ESC);
    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_UP) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, ERHAI_BTN_VOL_UP) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);
    assert(erhai_buttons_step(&st, 0U) == ERHAI_BTN_EVENT_NONE);
}

#ifdef UNIXNU_TOML_SRC
static void verify_toml_file(const char *path, const char *expected_default, int64_t expected_timeout, size_t expected_entries)
{
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    assert(sz > 0);
    fseek(fp, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
    buf[sz] = '\0';
    fclose(fp);

    TOML_NODE *root = NULL;
    char err[160] = {0};
    EFI_STATUS st = TomlParse(buf, (UINTN)sz, &root, err, sizeof(err));
    assert(!EFI_ERROR(st) && root != NULL && err[0] == '\0');
    assert(TomlGetInteger(root, "version", 0) == 1);

    TOML_NODE *boot = TomlGet(root, "boot");
    assert(boot != NULL);
    const char *def = TomlGetString(boot, "default", "");
    assert(strcmp(def, expected_default) == 0);
    assert(TomlGetInteger(boot, "timeout", -99) == expected_timeout);
    assert(TomlGetInteger(boot, "fallback_timeout", -99) == 15);

    TOML_NODE *entries = TomlGet(root, "entry");
    assert(entries != NULL && TomlCount(entries) == expected_entries);

    TomlFree(root);
    free(buf);
}
#endif

static void test_installed_os_inventory_and_filtering(void)
{
    /* 1. Probe combinations -> installed-os bitmap. */
    struct boot_os_probe p;
    memset(&p, 0, sizeof(p));
    assert(boot_compute_installed_os(NULL) == 0U);
    assert(boot_compute_installed_os(&p) == 0U);

    /* Android depends solely on Stage 0 have_android flag. */
    p.have_android = 1;
    assert(boot_compute_installed_os(&p) == STAGE0_OS_ANDROID);

    /* macOS counts if any of RAM bundle, BOOT.BIN, or BOOT.PREV.BIN is present. */
    memset(&p, 0, sizeof(p));
    p.has_macos_bin = 1;
    assert(boot_compute_installed_os(&p) == STAGE0_OS_MACOS);
    memset(&p, 0, sizeof(p));
    p.has_macos_prev = 1;
    assert(boot_compute_installed_os(&p) == STAGE0_OS_MACOS);
    memset(&p, 0, sizeof(p));
    p.has_macos_ram = 1;
    assert(boot_compute_installed_os(&p) == STAGE0_OS_MACOS);

    /* Linux requires partition + all 4 files (vmlinuz, initrd, dtb, cmdline); missing any one drops it. */
    memset(&p, 0, sizeof(p));
    p.has_linux_part = p.has_linux_kernel = p.has_linux_initrd = p.has_linux_dtb = p.has_linux_cmdline = 1;
    assert(boot_compute_installed_os(&p) == STAGE0_OS_LINUX);
    for (int drop = 0; drop < 5; ++drop) {
        struct boot_os_probe q = p;
        if (drop == 0) q.has_linux_part = 0;
        if (drop == 1) q.has_linux_kernel = 0;
        if (drop == 2) q.has_linux_initrd = 0;
        if (drop == 3) q.has_linux_dtb = 0;
        if (drop == 4) q.has_linux_cmdline = 0;
        assert(boot_compute_installed_os(&q) == 0U);
    }

    /* All three present. */
    p.have_android = 1;
    p.has_macos_bin = 1;
    assert(boot_compute_installed_os(&p) == STAGE0_OS_ALL_MASK);

    /* 2. Menu filtering and default index adjustment. */
    const char *triple_ids[] = { "macos", "linux", "android", "reset", "shutdown", "fastboot" };
    unsigned keep[6];
    unsigned def = 2U; /* android */
    unsigned n = boot_filter_installed_indices(triple_ids, 6, STAGE0_OS_MACOS | STAGE0_OS_ANDROID, &def, keep);
    assert(n == 5U && def == 1U);
    assert(strcmp(triple_ids[keep[0]], "macos") == 0);
    assert(strcmp(triple_ids[keep[1]], "android") == 0);
    assert(strcmp(triple_ids[keep[2]], "reset") == 0);

    /* Dropped default resets to 0. */
    def = 1U; /* linux */
    n = boot_filter_installed_indices(triple_ids, 6, STAGE0_OS_MACOS | STAGE0_OS_ANDROID, &def, keep);
    assert(n == 5U && def == 0U);

    /* No OS installed leaves only utility actions; auto-target enters terminal. */
    def = 0U;
    n = boot_filter_installed_indices(triple_ids, 6, 0U, &def, keep);
    assert(n == 3U && def == 0U);
    const char *filtered_none[3] = { triple_ids[keep[0]], triple_ids[keep[1]], triple_ids[keep[2]] };
    struct boot_auto_target at = boot_select_auto_target(filtered_none, n, def, 0ULL, NULL, 0, 0U);
    assert(at.kind == BOOT_AUTO_TERMINAL);

    /* Auto-target never selects an OS missing from installed_os even if still listed. */
    at = boot_select_auto_target(triple_ids, 6, 1U, 0ULL, NULL, 0, STAGE0_OS_ANDROID);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 2U);

    /* 3. 03:43 incident replay: linux_rootfs partition exists but /boot/erhai is empty.
     *    Linux is absent from the inventory and filtered out of the menu; a one-shot
     *    STAGE0_ID_LINUX request is treated as "not installed" and bounded auto-target
     *    resumes to default macOS. */
    memset(&p, 0, sizeof(p));
    p.have_android   = 1;
    p.has_macos_bin  = 1;
    p.has_linux_part = 1; /* partition present, all 4 files missing */
    stage0_u32 inv = boot_compute_installed_os(&p);
    assert(inv == (STAGE0_OS_MACOS | STAGE0_OS_ANDROID));
    assert(!stage0_os_installed(inv, STAGE0_ID_LINUX));

    def = 0U;
    n = boot_filter_installed_indices(triple_ids, 6, inv, &def, keep);
    assert(n == 5U && def == 0U);
    const char *filtered_ids[6];
    for (unsigned i = 0U; i < n; ++i) {
        filtered_ids[i] = triple_ids[keep[i]];
        assert(strcmp(filtered_ids[i], "linux") != 0);
    }

    struct stage0_record h;
    memset(&h, 0, sizeof(h));
    h.flags  = STAGE0_HF_HAVE_ANDROID | STAGE0_HF_REQ_CLEARED;
    h.target = STAGE0_ID_LINUX;
    struct boot_menu_decision d = boot_apply_handoff_policy_ex(filtered_ids, n, def, 3, &h, 0);
    assert(d.default_index == 0U && d.menu_countdown_sec == -1 && d.notice != NULL);
    assert(strstr(d.notice, "not installed") != NULL);

    at = boot_select_auto_target(filtered_ids, n, d.default_index, 0ULL, &h, 0, inv);
    assert(at.kind == BOOT_AUTO_ENTRY && at.entry_index == 0U);
    assert(strcmp(filtered_ids[at.entry_index], "macos") == 0);
}

static unsigned decode_rle_count(const UINT8 *rle, size_t max_bytes, unsigned expected_pixels)
{
    unsigned pixels = 0U;
    size_t pos = 0U;
    while (pixels < expected_pixels) {
        assert(pos < max_bytes);
        UINT8 b = rle[pos++];
        pixels += (unsigned)(b >> 2) + 1U;
    }
    return pixels;
}

static void test_picker_layout_touch_and_assets(void)
{
    /* 1. Layout non-overlap across 1..4 OS entries at native 3392x2400 and min 1600x900. */
    const pkr_u32 sizes[2][2] = { { 3392U, 2400U }, { 1600U, 900U } };
    for (unsigned s = 0U; s < 2U; ++s) {
        for (pkr_u32 os_n = 1U; os_n <= PICKER_MAX_OS; ++os_n) {
            pkr_u32 total_entries = os_n + 3U; /* OSes + Reset/Shutdown/Fastboot */
            pkr_u32 util_mask = ((1U << 3U) - 1U) << os_n;
            struct picker_layout lay;
            assert(picker_compute_layout(sizes[s][0], sizes[s][1], total_entries, util_mask, &lay) == 1);
            assert(lay.count == total_entries + 1U);
            assert(lay.os_count == os_n);
            assert(lay.lang_slot == total_entries);
            assert(lay.top_h < lay.notice_y);
            assert(lay.notice_y + PICKER_FONT_HEIGHT + 8U <= lay.slots[0].y);
            assert(lay.slots[0].y + lay.slots[0].h < lay.status_y);
            assert(lay.status_y + PICKER_FONT_HEIGHT + 8U <= lay.slots[os_n].y);
            assert(lay.slots[os_n].h >= PICKER_FONT_HEIGHT);
            assert(lay.slots[os_n].w >= 270U);
            assert(lay.slots[os_n].y + lay.slots[os_n].h < lay.hint_y);
            assert(lay.hint_y + PICKER_FONT_HEIGHT + 8U <= lay.h);

            for (pkr_u32 i = 0U; i < lay.count; ++i) {
                const struct picker_slot *a = &lay.slots[i];
                assert(a->x + a->w <= lay.w && a->y + a->h <= lay.h);
                /* Center & corner hit-tests return exact slot index. */
                assert(picker_hit_test(&lay, a->x + a->w / 2U, a->y + a->h / 2U) == (int)i);
                assert(picker_hit_test(&lay, a->x, a->y) == (int)i);
                assert(picker_hit_test(&lay, a->x + a->w - 1U, a->y + a->h - 1U) == (int)i);
                for (pkr_u32 j = i + 1U; j < lay.count; ++j) {
                    const struct picker_slot *b = &lay.slots[j];
                    int sep = (a->x + a->w <= b->x) || (b->x + b->w <= a->x) ||
                              (a->y + a->h <= b->y) || (b->y + b->h <= a->y);
                    assert(sep);
                }
            }
            assert(picker_hit_test(&lay, 0U, 0U) == -1);
        }
    }

    /* 2. Rejection / fallback cases (portrait, small screen, 0 OS, >4 OS, overflow). */
    struct picker_layout bad;
    assert(picker_compute_layout(1080U, 2400U, 4U, 0x0EU, &bad) == 0);
    assert(picker_compute_layout(1280U, 720U, 4U, 0x0EU, &bad) == 0);
    assert(picker_compute_layout(3392U, 2400U, 3U, 0x07U, &bad) == 0); /* 0 OS */
    assert(picker_compute_layout(3392U, 2400U, 5U, 0x00U, &bad) == 0); /* 5 OS > 4 */
    assert(picker_compute_layout(3392U, 2400U, PICKER_MAX_SLOTS, 0U, &bad) == 0);
    assert(picker_compute_layout(3392U, 2400U, UINT32_MAX, 0U, &bad) == 0);

    /* 3. Touch/key parity tap resolution and absolute pointer coordinate scaling. */
    assert(picker_resolve_tap(0U, -1, 6U) == PICKER_TAP_NONE);
    assert(picker_resolve_tap(0U, 2, 6U) == PICKER_TAP_SELECT);
    assert(picker_resolve_tap(2U, 2, 6U) == PICKER_TAP_ACTIVATE);
    assert(picker_resolve_tap(0U, 6, 6U) == PICKER_TAP_LANG);
    assert(picker_resolve_tap(6U, 6, 6U) == PICKER_TAP_LANG);

    assert(picker_scale_coord(0ULL, 0ULL, 1000ULL, 3392U) == 0U);
    assert(picker_scale_coord(1000ULL, 0ULL, 1000ULL, 3392U) == 3391U);
    assert(picker_scale_coord(500ULL, 0ULL, 1000ULL, 3392U) == 1695U);
    assert(picker_scale_coord(2000ULL, 0ULL, 1000ULL, 3392U) == 3391U);
    assert(picker_scale_coord(10ULL, 100ULL, 100ULL, 3392U) == 0U);
    assert(picker_scale_coord(10ULL, 0ULL, 100ULL, 0U) == 0U);

    /* Confirm touch zones: left=prev, middle=ok, right=next (with choices); outer=cancel (no choices). */
    assert(picker_confirm_zone(100U, 3392U, 1) == PICKER_CFM_PREV);
    assert(picker_confirm_zone(1696U, 3392U, 1) == PICKER_CFM_OK);
    assert(picker_confirm_zone(3200U, 3392U, 1) == PICKER_CFM_NEXT);
    assert(picker_confirm_zone(100U, 3392U, 0) == PICKER_CFM_CANCEL);
    assert(picker_confirm_zone(1696U, 3392U, 0) == PICKER_CFM_OK);
    assert(picker_confirm_zone(3200U, 3392U, 0) == PICKER_CFM_CANCEL);
    assert(picker_confirm_zone(0U, 2U, 1) == PICKER_CFM_CANCEL);

    /* 4. Generated PickerAssets.h integrity: sorted glyphs, RLE counts, full glyph & BootHandoff coverage. */
    for (unsigned i = 0U; i < 4U; ++i) {
        size_t off = gPickerOsIconOff[i];
        assert(off < sizeof(gPickerIconRle));
        assert(decode_rle_count(&gPickerIconRle[off], sizeof(gPickerIconRle) - off,
               PICKER_OS_ICON_PX * PICKER_OS_ICON_PX) == PICKER_OS_ICON_PX * PICKER_OS_ICON_PX);
    }
    for (unsigned i = 0U; i < 4U; ++i) {
        size_t off = gPickerUtilIconOff[i];
        assert(off < sizeof(gPickerIconRle));
        assert(decode_rle_count(&gPickerIconRle[off], sizeof(gPickerIconRle) - off,
               PICKER_UT_ICON_PX * PICKER_UT_ICON_PX) == PICKER_UT_ICON_PX * PICKER_UT_ICON_PX);
    }
    for (unsigned i = 0U; i < PICKER_GLYPH_COUNT; ++i) {
        if (i > 0U) assert(gPickerGlyphs[i - 1U].Cp < gPickerGlyphs[i].Cp);
        unsigned expect = (unsigned)gPickerGlyphs[i].W * (unsigned)gPickerGlyphs[i].H;
        if (expect > 0U) {
            size_t off = gPickerGlyphs[i].Off;
            assert(off < sizeof(gPickerGlyphRle));
            assert(decode_rle_count(&gPickerGlyphRle[off], sizeof(gPickerGlyphRle) - off, expect) == expect);
        }
    }
    /* Verify every codepoint in gPickerStr and gPickerNotices exists in gPickerGlyphs. */
    for (unsigned lang = 0U; lang < 2U; ++lang) {
        for (unsigned i = 0U; i < PICKER_STR_COUNT; ++i) {
            for (const PICKER_CHAR16 *p = gPickerStr[lang][i]; *p != 0; ++p) {
                unsigned lo = 0U, hi = PICKER_GLYPH_COUNT, found = 0U;
                while (lo < hi) {
                    unsigned mid = lo + (hi - lo) / 2U;
                    if (gPickerGlyphs[mid].Cp == (UINT16)*p) { found = 1U; break; }
                    if (gPickerGlyphs[mid].Cp < (UINT16)*p) lo = mid + 1U; else hi = mid;
                }
                assert(found == 1U);
            }
        }
    }
    /* Verify all 6 actual BootHandoff.h notice strings are translated in gPickerNotices. */
    const char *ids_n[] = { "macos", "android" };
    struct stage0_record hr;
    memset(&hr, 0, sizeof(hr));
    hr.flags = STAGE0_HF_REQ_CLEAR_ERR;
    const char *n_clear = boot_apply_handoff_policy_ex(ids_n, 2U, 0U, 3, &hr, 0).notice;
    memset(&hr, 0, sizeof(hr));
    hr.target = STAGE0_ID_LINUX;
    const char *n_missing = boot_apply_handoff_policy_ex(ids_n, 2U, 0U, 3, &hr, 0).notice;
    memset(&hr, 0, sizeof(hr));
    hr.attempts[STAGE0_ATTEMPT_BOOT_BIN] = BOOT_GUARD_PAUSE_ATTEMPTS;
    const char *n_prev = boot_apply_handoff_policy_ex(ids_n, 2U, 0U, 3, &hr, 1).notice;
    const char *handoff_notices[6] = {
        n_clear, n_missing, n_prev,
        boot_entry_pause_notice("macos"),
        boot_entry_pause_notice("linux"),
        boot_entry_pause_notice("other"),
    };
    for (unsigned i = 0U; i < 6U; ++i) {
        assert(handoff_notices[i] != NULL);
        unsigned matched = 0U;
        for (unsigned j = 0U; j < PICKER_NOTICE_COUNT; ++j) {
            unsigned eq = 1U;
            size_t k = 0U;
            for (; handoff_notices[i][k] != '\0'; ++k) {
                if ((unsigned char)handoff_notices[i][k] != (unsigned)gPickerNotices[j].En[k]) {
                    eq = 0U;
                    break;
                }
            }
            if (eq && gPickerNotices[j].En[k] == 0) {
                assert(gPickerNotices[j].Zh != NULL && gPickerNotices[j].Zh[0] != 0);
                for (const PICKER_CHAR16 *p = gPickerNotices[j].Zh; *p != 0; ++p) {
                    unsigned lo = 0U, hi = PICKER_GLYPH_COUNT, found = 0U;
                    while (lo < hi) {
                        unsigned mid = lo + (hi - lo) / 2U;
                        if (gPickerGlyphs[mid].Cp == (UINT16)*p) { found = 1U; break; }
                        if (gPickerGlyphs[mid].Cp < (UINT16)*p) lo = mid + 1U; else hi = mid;
                    }
                    assert(found == 1U);
                }
                matched = 1U;
                break;
            }
        }
        assert(matched == 1U);
    }
}

static void build_nt36536_frame(tl_u8 frame[ERHAI_TOUCH_FRAME_BYTES], int wide,
    unsigned id, unsigned status, unsigned raw_x, unsigned raw_y)
{
    memset(frame, 0, ERHAI_TOUCH_FRAME_BYTES);
    if (id != 0U) {
        frame[0] = (tl_u8)((id << 3) | (status & 7U));
        if (wide) {
            unsigned wx = raw_x * 10U;
            unsigned wy = raw_y * 10U;
            frame[1] = (tl_u8)(wx >> 8);
            frame[2] = (tl_u8)(wx & 0xffU);
            frame[3] = (tl_u8)(wy >> 8);
            frame[4] = (tl_u8)(wy & 0xffU);
        } else {
            frame[1] = (tl_u8)(raw_x >> 4);
            frame[2] = (tl_u8)(raw_y >> 4);
            frame[3] = (tl_u8)(((raw_x & 0xfU) << 4) | (raw_y & 0xfU));
        }
    }
    tl_u8 sum = 0U;
    for (unsigned i = 0U; i < ERHAI_TOUCH_FRAME_BYTES - 1U; ++i) {
        sum = (tl_u8)(sum + frame[i]);
    }
    frame[ERHAI_TOUCH_FRAME_BYTES - 1U] = (tl_u8)(0U - sum);
}

static void test_erhai_touch_logic(void)
{
    /* 1. SHA-256 NIST test vectors (empty, "abc", 56-byte boundary, 64-byte boundary). */
    tl_u8 digest[32];
    static const tl_u8 sha_empty[32] = {
        0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
        0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55
    };
    static const tl_u8 sha_abc[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
    };
    static const tl_u8 sha_56[32] = {
        0x24,0x8d,0x6a,0x61,0xd2,0x06,0x38,0xb8,0xe5,0xc0,0x26,0x93,0x0c,0x3e,0x60,0x39,
        0xa3,0x3c,0xe4,0x59,0x64,0xff,0x21,0x67,0xf6,0xec,0xed,0xd4,0x19,0xdb,0x06,0xc1
    };
    static const tl_u8 sha_64a[32] = {
        0xff,0xe0,0x54,0xfe,0x7a,0xe0,0xcb,0x6d,0xc6,0x5c,0x3a,0xf9,0xb6,0x1d,0x52,0x09,
        0xf4,0x39,0x85,0x1d,0xb4,0x3d,0x0b,0xa5,0x99,0x73,0x37,0xdf,0x15,0x46,0x68,0xeb
    };
    sm8750_sha256((const sm8750_sha_u8 *)"", 0U, digest);
    assert(memcmp(digest, sha_empty, 32U) == 0);
    sm8750_sha256((const sm8750_sha_u8 *)"abc", 3U, digest);
    assert(memcmp(digest, sha_abc, 32U) == 0);
    const char *m56 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sm8750_sha256((const sm8750_sha_u8 *)m56, 56U, digest);
    assert(memcmp(digest, sha_56, 32U) == 0);
    tl_u8 m64[64];
    memset(m64, 'a', sizeof(m64));
    sm8750_sha256(m64, 64U, digest);
    assert(memcmp(digest, sha_64a, 32U) == 0);
    assert(erhai_touch_fw_digest_ok(m64, 64U, 64U, sha_64a) == 1);
    assert(erhai_touch_fw_digest_ok(m64, 64U, 63U, sha_64a) == 0);
    assert(erhai_touch_fw_digest_ok(m64, 64U, 64U, sha_empty) == 0);

    /* 2. Trim ID, boot alive, and recovery frame detection. */
    const tl_u8 good_trim[6] = { 0x15, 0x0e, 0x99, 0x23, 0x65, 0x03 };
    const tl_u8 bad_trim[6]  = { 0x15, 0x0e, 0x00, 0x23, 0x65, 0x04 };
    assert(erhai_touch_trim_ok(good_trim) == 1);
    assert(erhai_touch_trim_ok(bad_trim) == 0);
    assert(erhai_touch_boot_alive(0xa0, 0x42, (tl_u8)(255U - 0x42U)) == 1);
    assert(erhai_touch_boot_alive(0xa0, 0x00, 0xff) == 0);
    assert(erhai_touch_boot_alive(0xa0, 0xff, 0x00) == 0);
    assert(erhai_touch_boot_alive(0x9f, 0x42, (tl_u8)(255U - 0x42U)) == 0);
    assert(erhai_touch_boot_alive(0xa5, 0x42, 0x00) == 0);

    tl_u8 rec[ERHAI_TOUCH_FRAME_BYTES];
    memset(rec, 0x77, sizeof(rec));
    assert(erhai_touch_is_recovery(rec, sizeof(rec)) == 1);

    /* 3. Frame decoding: wide (16-bit/10) and 12-bit, landscape GOP transform, lift & primary tracking. */
    struct erhai_touch_tracker tr;
    erhai_touch_tracker_reset(&tr);
    tl_u8 f[ERHAI_TOUCH_FRAME_BYTES];
    tl_u32 x = 0U, y = 0U;
    tl_u8 active = 0U;

    /* Bad checksum rejected without mutating tracker. */
    build_nt36536_frame(f, 1, 1U, 1U, 100U, 200U);
    f[64] ^= 1U;
    assert(erhai_touch_decode_frame(&tr, f, 1, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &x, &y, &active) == -1);
    assert(tr.active == 0U);

    /* Wide mode down: raw (100, 200) -> landscape (x=200, y=2399-100=2299). */
    build_nt36536_frame(f, 1, 1U, 1U, 100U, 200U);
    assert(erhai_touch_decode_frame(&tr, f, 1, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &x, &y, &active) == 1);
    assert(active == 1U && x == 200U && y == 2299U);

    /* Identical frame -> unchanged (0). */
    assert(erhai_touch_decode_frame(&tr, f, 1, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &x, &y, &active) == 0);

    /* 12-bit mode move on same tracked id -> changed (1). */
    build_nt36536_frame(f, 0, 1U, 2U, 2399U, 1000U);
    assert(erhai_touch_decode_frame(&tr, f, 0, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &x, &y, &active) == 1);
    assert(active == 1U && x == 1000U && y == 0U);

    /* Lift (no active fingers) -> changed (1), active=0. */
    build_nt36536_frame(f, 1, 0U, 0U, 0U, 0U);
    assert(erhai_touch_decode_frame(&tr, f, 1, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &x, &y, &active) == 1);
    assert(active == 0U);
    /* Second idle frame -> unchanged (0). */
    assert(erhai_touch_decode_frame(&tr, f, 1, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &x, &y, &active) == 0);

    /* Out-of-bounds raw coordinates ignored cleanly. */
    build_nt36536_frame(f, 1, 1U, 1U, ERHAI_TOUCH_RAW_W, 100U);
    assert(erhai_touch_decode_frame(&tr, f, 1, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &x, &y, &active) == 0);
    assert(active == 0U);

    /* Native dual-boot picker: encode physical taps independently of the driver dimensions. */
    struct picker_layout lay;
    assert(picker_compute_layout(3392U, 2400U, 5U, 0x1cU, &lay));
    for (int wide = 0; wide <= 1; ++wide) {
        for (unsigned i = 0; i < lay.count; ++i) {
            const struct picker_slot *slot = &lay.slots[i];
            unsigned sx = slot->x + slot->w / 2, sy = slot->y + slot->h / 2;
            erhai_touch_tracker_reset(&tr);
            build_nt36536_frame(f, wide, 1, 1, 2399U - sy, sx);
            assert(erhai_touch_decode_frame(&tr, f, wide, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &x, &y, &active) == 1);
            assert(active && x == sx && y == sy);
            assert(picker_hit_test(&lay, picker_scale_coord(x, 0, ERHAI_TOUCH_DISP_W - 1, lay.w),
                                   picker_scale_coord(y, 0, ERHAI_TOUCH_DISP_H - 1, lay.h)) == (int)i);
        }
    }

    /* 4. Touch event ring queue: coalesces moves, preserves down/up edges and double-taps. */
    struct erhai_touch_queue q;
    struct erhai_touch_sample s;
    erhai_touch_queue_reset(&q);
    assert(erhai_touch_queue_pop(&q, &s) == 0);
    /* Press -> move -> move -> release -> rapid second press -> release:
     * consecutive moves coalesce, all 4 transitions preserved in order. */
    erhai_touch_queue_push(&q, 100U, 200U, 1U);
    erhai_touch_queue_push(&q, 105U, 205U, 1U);
    erhai_touch_queue_push(&q, 110U, 210U, 1U);
    erhai_touch_queue_push(&q, 110U, 210U, 0U);
    erhai_touch_queue_push(&q, 300U, 400U, 1U);
    erhai_touch_queue_push(&q, 300U, 400U, 0U);
    assert(q.count == 4U);
    assert(erhai_touch_queue_pop(&q, &s) == 1 && s.active == 1U && s.x == 100U && s.y == 200U);
    assert(erhai_touch_queue_pop(&q, &s) == 1 && s.active == 0U);
    assert(erhai_touch_queue_pop(&q, &s) == 1 && s.active == 1U && s.x == 300U && s.y == 400U);
    assert(erhai_touch_queue_pop(&q, &s) == 1 && s.active == 0U);
    assert(erhai_touch_queue_pop(&q, &s) == 0);

    /* A slide from the language button onto a system must not boot that system. */
    const struct picker_slot *lang = &lay.slots[lay.lang_slot];
    erhai_touch_queue_push(&q, lang->x + lang->w / 2, lang->y + lang->h / 2, 1);
    erhai_touch_queue_push(&q, lay.slots[0].x + 1, lay.slots[0].y + 1, 1);
    assert(erhai_touch_queue_pop(&q, &s) && s.active);
    assert(picker_resolve_tap(0, picker_hit_test(&lay, s.x, s.y), lay.lang_slot) == PICKER_TAP_LANG);
    assert(!erhai_touch_queue_pop(&q, &s));

    /* Opening a new screen must drain old taps and preserve a held contact. */
    for (unsigned pending = 0; pending <= ERHAI_TOUCH_QUEUE_CAP; ++pending) {
        int held = 0;
        for (unsigned i = 0; i < pending; ++i)
            erhai_touch_queue_push(&q, i, i, (tl_u8)!(i & 1U));
        while (erhai_touch_queue_pop(&q, &s))
            held = s.active;
        assert(held == (int)(pending & 1U));
        assert(!q.count);
    }

    /* Overflow drops oldest while retaining latest edge. */
    for (unsigned i = 0U; i < ERHAI_TOUCH_QUEUE_CAP + 2U; ++i) {
        erhai_touch_queue_push(&q, i, i, (tl_u8)(i & 1U));
    }
    assert(q.count == ERHAI_TOUCH_QUEUE_CAP);
    for (unsigned i = 2; i < ERHAI_TOUCH_QUEUE_CAP + 2U; ++i)
        assert(erhai_touch_queue_pop(&q, &s) && s.x == i && s.active == (i & 1U));
}

int main(int argc, char **argv)
{
    test_handoff_menu_policy();
    test_incident_replay_and_failure_fallback();
    test_launcher_and_darwin_fallback_guard();
    test_terminal_and_launcher_outcomes();
    test_erhai_buttons_logic();
    test_installed_os_inventory_and_filtering();
    test_picker_layout_touch_and_assets();
    test_erhai_touch_logic();

#ifdef UNIXNU_TOML_SRC
    if (argc == 5) {
        verify_toml_file(argv[1], "macos", 0, 4);
        verify_toml_file(argv[2], "macos", 3, 5);
        verify_toml_file(argv[3], "macos", 3, 5);
        verify_toml_file(argv[4], "macos", 3, 6);
    }
#else
    (void)argc;
    (void)argv;
#endif
    return 0;
}
