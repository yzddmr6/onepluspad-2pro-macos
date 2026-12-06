// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the menu policy (BootHandoff.h), the button state machine
// (ButtonsLogic.h) and, when UNIXNU_TOML_SRC names upstream UniXNUPkg's Toml.c,
// that the generated unixnu.toml samples parse with the firmware's parser.
// The mailbox record format itself is tested with stage 0 (tests/boot).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../BootHandoff.h"
#include "../ButtonsLogic.h"

#ifdef UNIXNU_TOML_SRC
#include <stdarg.h>
#include <stddef.h>
typedef void      VOID;
typedef char      CHAR8;
typedef uint16_t  CHAR16;
typedef uint8_t   UINT8;
typedef uint32_t  UINT32;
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
#define CONST const
#define STATIC static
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

    /* A request that stage 0 could not clear pauses at the menu with an explanation. */
    memset(&h, 0, sizeof(h));
    h.flags = STAGE0_HF_REQ_CLEAR_ERR;
    d = boot_apply_handoff_policy(single_ids, 4, 0, 0, &h);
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
     *    - 1st failure (prior=0 -> after=1): 30 s reset (hold_on_failure=0);
     *    - 2nd consecutive failure (prior=1 -> after=2): stay on prompt page waiting for key (hold_on_failure=1);
     *    - After 2 hangs of UniXNU.efi (prior=2): skip UniXNU.efi, try UniXNU.prev.efi;
     *    - After 2 hangs of UniXNU.prev.efi too (prior=4): skip both, hold on prompt page. */
    struct boot_launcher_plan p0 = boot_launcher_plan_for(0U);
    assert(p0.try_primary == 1 && p0.try_prev == 1 && p0.hold_on_failure == 0);

    struct boot_launcher_plan p1 = boot_launcher_plan_for(1U);
    assert(p1.try_primary == 1 && p1.try_prev == 1 && p1.hold_on_failure == 1);

    struct boot_launcher_plan p2 = boot_launcher_plan_for(2U);
    assert(p2.try_primary == 0 && p2.try_prev == 1 && p2.hold_on_failure == 1);

    struct boot_launcher_plan p4 = boot_launcher_plan_for(4U);
    assert(p4.try_primary == 0 && p4.try_prev == 0 && p4.hold_on_failure == 1);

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

    TOML_NODE *entries = TomlGet(root, "entry");
    assert(entries != NULL && TomlCount(entries) == expected_entries);

    TomlFree(root);
    free(buf);
}
#endif

int main(int argc, char **argv)
{
    test_handoff_menu_policy();
    test_launcher_and_darwin_fallback_guard();
    test_erhai_buttons_logic();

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
