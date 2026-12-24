/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ErhaiTouch.c against the model of the controller and a page of registers for each pin. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <sys/mman.h>
#include "controller.h"

typedef uint8_t UINT8, BOOLEAN;
typedef uint32_t UINT32;
typedef unsigned long long UINT64, diag_u64;
typedef uintptr_t UINTN, EFI_STATUS;
typedef char CHAR8;
typedef void VOID, *EFI_EVENT;
#define CONST const
#define STATIC static
#define EFIAPI
#define TRUE 1
#define FALSE 0
#define EFI_SUCCESS 0
#define EFI_NOT_READY ((UINTN)1 << 63 | 6)
#define EFI_ERROR(status) ((intptr_t)(status) < 0)
#define EVT_NOTIFY_WAIT 0x100
#define TPL_CALLBACK 8
#define EFI_ABSP_TouchActive 1

typedef struct {
    UINT64 AbsoluteMinX, AbsoluteMinY, AbsoluteMinZ, AbsoluteMaxX, AbsoluteMaxY, AbsoluteMaxZ;
    UINT32 Attributes;
} EFI_ABSOLUTE_POINTER_MODE;
typedef struct {
    UINT64 CurrentX, CurrentY, CurrentZ;
    UINT32 ActiveButtons;
} EFI_ABSOLUTE_POINTER_STATE;
typedef struct pointer {
    EFI_STATUS (*Reset)(struct pointer *, BOOLEAN);
    EFI_STATUS (*GetState)(struct pointer *, EFI_ABSOLUTE_POINTER_STATE *);
    EFI_EVENT WaitForInput;
    EFI_ABSOLUTE_POINTER_MODE *Mode;
} EFI_ABSOLUTE_POINTER_PROTOCOL;

static UINT64 now_us;
static int signalled, event_fails;
static void (*notify)(EFI_EVENT, void *);
static char logged[96];

static EFI_STATUS stall(UINTN us);
static EFI_STATUS signal_event(EFI_EVENT event)
{
    assert(event == &signalled);
    signalled = 1;
    return EFI_SUCCESS;
}
static EFI_STATUS create_event(UINT32 type, UINTN tpl, void (*function)(EFI_EVENT, void *), void *context, EFI_EVENT *event)
{
    assert(type == EVT_NOTIFY_WAIT && tpl == TPL_CALLBACK && !context);
    notify = function;
    *event = &signalled;
    return event_fails ? EFI_NOT_READY : EFI_SUCCESS;
}
static const struct {
    EFI_STATUS (*Stall)(UINTN);
    EFI_STATUS (*SignalEvent)(EFI_EVENT);
    EFI_STATUS (*CreateEvent)(UINT32, UINTN, void (*)(EFI_EVENT, void *), void *, EFI_EVENT *);
} services = {stall, signal_event, create_event}, *gBS = &services;

static diag_u64 frequency(void) { return 19200000; }
static diag_u64 counter(void) { return now_us * 96 / 5; }
static void MenuCheckpoint(const char *message) { snprintf(logged, sizeof(logged), "%s", message); }
static void AsciiSPrint(char *out, size_t size, const char *format, const char *a, const char *b, UINT32 ms)
{
    assert(!strcmp(format, "Menu touch %a%a (%u ms)\n"));
    snprintf(out, size, "%s%s %u", a, b, ms);
}

#include "../ErhaiTouch.c"

static EFI_STATUS stall(UINTN us)
{
    now_us += us;
    mSpi.slept_ms += (unsigned)(us / 1000);
    mSpi.select_held = mSpi.select_out && us >= 2;
    return EFI_SUCCESS;
}

enum { TLMM_WORDS = 163 * 1024 };
static uint32_t *tlmm, found[TLMM_WORDS];

static uint32_t *pin(unsigned gpio) { return tlmm + gpio * 1024; }

/* A new boot: every register holds something else, and the interrupts of the five pins are off or on as left by someone. */
static void boot(void)
{
    for (unsigned n = 0; n < TLMM_WORDS; ++n) tlmm[n] = n * 2654435761u;
    for (unsigned gpio = 48; gpio < 52; ++gpio) pin(gpio)[1] &= 2;
    /* Exercise touch_tlmm_gpio()'s eGPIO present (bit 11) -> enable (bit 12) rule on GPIO 48 vs 49. */
    pin(48)[0] = (pin(48)[0] | (1u << 11)) & ~(1u << 12);
    pin(49)[0] &= ~(3u << 11);
    pin(162)[1] &= 2;
    pin(162)[2] |= 1;
    pin(162)[3] = 0;
    memcpy(found, tlmm, sizeof(found));
    mSpi = chip();
    mTried = mReady = mClaimed = FALSE;
    now_us = 0;
}

static void check_pins_back(void) { assert(!memcmp(tlmm, found, sizeof(found))); }

/* What gBS->WaitForEvent does with the event on each pass. */
static int waited(void)
{
    signalled = 0;
    notify(&signalled, NULL);
    return signalled;
}

static void report(unsigned contacts, unsigned x, unsigned y)
{
    memset(mSpi.report, 0, sizeof(mSpi.report));
    for (unsigned n = 0; n < contacts; ++n) put(mSpi.report, n, n + 1, 2, x + n, y + n, 1);
    seal(mSpi.report);
    pin(162)[3] = 1;
}

static EFI_ABSOLUTE_POINTER_PROTOCOL *start(void)
{
    UINTN ms = 1;
    EFI_ABSOLUTE_POINTER_PROTOCOL *touch = ErhaiEnsureTouchReady(&ms);
    /* The waits alone: this clock does not count the transfers, 219708 bytes of 16 half cycles, which take 0.4 s or more. */
    assert(ms == now_us / 1000 && ms >= 500 && ms < 1000);
    assert(mSpi.settled_ms >= 500);
    return touch;
}

static void test_start(void)
{
    boot();
    EFI_ABSOLUTE_POINTER_PROTOCOL *touch = start();
    assert(touch && !strncmp(logged, "ready 5", 7));
    assert(mSpi.boot_ready && !memcmp(sram, mTouchFirmware + 0x250, 0x1fe44));
    assert(touch->Mode->AbsoluteMaxX == 3391 && touch->Mode->AbsoluteMaxY == 2399);
    for (unsigned gpio = 48; gpio < 52; ++gpio) assert((pin(gpio)[0] & 0x23f) == (gpio == 48 ? 0 : 0x200));
    assert((pin(48)[0] & (1u << 12)) && !(pin(49)[0] & (1u << 12)));
    assert(!(pin(162)[0] & 0x23f));
    /* Latched on a falling edge, but never on the interrupt line. */
    assert((pin(162)[2] & 0x9f) == 0x1a);

    /* Once only; the pins come back as they were and are claimed again without another start. */
    UINTN ms = 1;
    const UINT64 before = now_us;
    assert(ErhaiEnsureTouchReady(&ms) == touch && !ms);
    for (unsigned gpio = 48; gpio < 52; ++gpio) pin(gpio)[1] ^= 2;      /* the model drives its own levels */
    ErhaiTouchRelease();
    check_pins_back();
    ErhaiTouchRelease();
    check_pins_back();
    assert(ErhaiEnsureTouchReady(&ms) == touch && !ms && now_us == before && mSpi.resets == 2);
    assert((pin(162)[2] & 0x9f) == 0x1a && (pin(51)[0] & 0x200));
}

static void test_failures(void)
{
    static const char *const steps[] = {"trim", "cascade", "SRAM copy", "boot state", "firmware info", "event"};
    for (unsigned n = 0; n < 6; ++n) {
        boot();
        if (n == 0) mSpi.trim[0] ^= 1;
        if (n == 1) mSpi.cascade = 1;
        if (n == 2) mSpi.copy_polls = 1000;
        if (n == 3) mSpi.state_polls = 1000;
        if (n == 4) mSpi.version_bar ^= 1;
        event_fails = n == 5;
        assert(!start());
        assert(!strncmp(logged, "failed: ", 8) && !strncmp(logged + 8, steps[n], strlen(steps[n])));
        check_pins_back();
        const UINT64 before = now_us;
        UINTN ms = 1;
        assert(!ErhaiEnsureTouchReady(&ms) && !ms && now_us == before);
        check_pins_back();
    }
    event_fails = 0;
}

static void test_reports(void)
{
    EFI_ABSOLUTE_POINTER_STATE state;
    boot();
    EFI_ABSOLUTE_POINTER_PROTOCOL *touch = start();
    assert(!waited() && touch->GetState(touch, &state) == EFI_NOT_READY);

    report(1, 100, 200);
    pin(162)[3] = 0;
    assert(!waited());                  /* not without the edge */
    pin(162)[3] = 1;
    assert(waited() && !pin(162)[3]);
    report(0, 0, 0);
    assert(waited() && pin(162)[3]);    /* the press is not lost to a release before it is taken */
    assert(!touch->GetState(touch, &state));
    assert(state.ActiveButtons == 1 && state.CurrentX == 200 && state.CurrentY == 2299);
    assert(touch->GetState(touch, &state) == EFI_NOT_READY);
    assert(waited() && !touch->GetState(touch, &state) && !state.ActiveButtons);

    /* Moving and a second finger are no new press; a damaged report is none at all. */
    report(1, 0, 0);
    assert(waited() && !touch->GetState(touch, &state) && state.ActiveButtons && state.CurrentY == 2399);
    report(1, 50, 60);
    assert(!waited());
    report(2, 50, 60);
    assert(!waited());
    report(0, 0, 0);
    mSpi.report[64] ^= 1;
    assert(!waited());
    report(0, 0, 0);
    assert(waited() && !touch->GetState(touch, &state) && !state.ActiveButtons);

    /* What a new screen resets: a tap not taken yet, one whose report was not read yet, a finger still down. */
    report(1, 1, 1);
    assert(waited());
    touch->Reset(touch, FALSE);
    assert(!waited() && touch->GetState(touch, &state) == EFI_NOT_READY);
    report(0, 0, 0);
    assert(waited() && !touch->GetState(touch, &state) && !state.ActiveButtons);
    report(1, 1, 1);
    touch->Reset(touch, FALSE);
    assert(!waited());
    report(1, 2, 2);
    assert(!waited());
    report(0, 0, 0);
    assert(waited() && !touch->GetState(touch, &state) && !state.ActiveButtons);
    report(1, 3, 3);
    assert(waited() && !touch->GetState(touch, &state) && state.ActiveButtons);
    report(0, 0, 0);
    assert(waited() && !touch->GetState(touch, &state) && !state.ActiveButtons);

    /* A finger that no good report has shown yet is a press afterwards. */
    touch->Reset(touch, FALSE);
    report(1, 4, 4);
    assert(waited() && !touch->GetState(touch, &state) && state.ActiveButtons);
    report(0, 0, 0);
    assert(waited() && !touch->GetState(touch, &state) && !state.ActiveButtons);
    report(1, 5, 5);
    mSpi.report[64] ^= 1;
    touch->Reset(touch, FALSE);
    report(1, 5, 5);
    assert(waited() && !touch->GetState(touch, &state) && state.ActiveButtons);
}

int main(void)
{
    tlmm = mmap((void *)ERHAI_TOUCH_TLMM, TLMM_WORDS * 4, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    assert(tlmm == (void *)ERHAI_TOUCH_TLMM);
    test_start();
    test_failures();
    test_reports();
    puts("boot menu touch: passed");
    return 0;
}
