// SPDX-License-Identifier: BSD-2-Clause-Patent
// The boot menu's touch input: starts the NT36536 with the protocol the system driver uses and reports presses through
// EFI_ABSOLUTE_POINTER_PROTOCOL in the display's landscape pixels.
// Pins as in drivers/board/erhai/touch/Nt36536.cpp ErhaiTouchHID::start(). There is no timer: gBS->WaitForEvent runs the notify
// function of WaitForInput on every pass, and that reads a report once GPIO162's falling edge is latched.
#include "Internal.h"

#include "Checkpoint.h"
#include "ErhaiBootBoard.h"
#include "TouchFirmware.h"
#include "TouchSpiTlmm.h"

static inline void touch_delay_us(unsigned us)
{
    gBS->Stall(us);
}

static inline void touch_sleep_ms(unsigned ms)
{
    gBS->Stall((UINTN)ms * 1000U);
}

#include "Nt36536Protocol.h"

#define PIN_IRQ    4U
#define PIN_COUNT  5U

// drivers/common/irq/Sm8750Irq.h: enable, polarity, detection, raw status and wakeup enable; latched on a falling edge, not enabled.
#define INTR_CFG_OWNED    0x9fU
#define INTR_CFG_FALLING  0x1aU

STATIC struct {
    volatile uint32_t *Regs;
    UINT32             Control, Output;
} mPins[PIN_COUNT];

STATIC UINT32                     mIrqIntr;
STATIC struct touch_spi           mSpi;
STATIC BOOLEAN                    mTried, mReady, mClaimed;
STATIC BOOLEAN                    mWide, mDown, mChanged;
STATIC EFI_ABSOLUTE_POINTER_STATE mState;

STATIC VOID ClaimPins(VOID)
{
    STATIC CONST UINT32 Gpio[PIN_COUNT] = {
        ERHAI_TOUCH_MISO_GPIO, ERHAI_TOUCH_MOSI_GPIO, ERHAI_TOUCH_CLK_GPIO, ERHAI_TOUCH_CS_GPIO, ERHAI_TOUCH_IRQ_GPIO
    };
    STATIC CONST UINT32 Drive[PIN_COUNT] = { 2, 1, 2, 1, 3 };

    for (UINTN i = 0; i < PIN_COUNT; ++i) {
        volatile uint32_t *Regs = (volatile uint32_t *)(ERHAI_TOUCH_TLMM + (UINTN)Gpio[i] * 0x1000U);
        mPins[i].Regs    = Regs;
        mPins[i].Control = Regs[0];
        mPins[i].Output  = Regs[1] & 2U;
        Regs[0]          = touch_tlmm_gpio(mPins[i].Control, Drive[i], 0);
        if (i < PIN_IRQ) {
            mSpi.regs[i] = Regs;
        }
    }
    // The idle levels first, then the outputs, chip select before the others.
    touch_spi_barrier(&mSpi);
    touch_spi_set(&mSpi, TOUCH_SPI_CS, 1);
    touch_spi_set(&mSpi, TOUCH_SPI_CLK, 0);
    touch_spi_set(&mSpi, TOUCH_SPI_MOSI, 0);
    touch_spi_barrier(&mSpi);
    for (UINTN i = TOUCH_SPI_CS; i > TOUCH_SPI_MISO; --i) {
        mPins[i].Regs[0] = touch_tlmm_gpio(mPins[i].Control, Drive[i], 1);
    }
    mIrqIntr               = mPins[PIN_IRQ].Regs[2];
    mPins[PIN_IRQ].Regs[2] = (mIrqIntr & ~INTR_CFG_OWNED) | INTR_CFG_FALLING;
    mPins[PIN_IRQ].Regs[3] = 0;
    touch_spi_barrier(&mSpi);
    mClaimed = TRUE;
    mDown    = FALSE;
    mChanged = FALSE;
}

VOID ErhaiTouchRelease(VOID)
{
    if (!mClaimed) {
        return;
    }
    mPins[PIN_IRQ].Regs[2] = mIrqIntr;
    mPins[PIN_IRQ].Regs[3] = 0;
    for (UINTN i = 0; i < PIN_COUNT; ++i) {
        mPins[i].Regs[1] = mPins[i].Output;
        mPins[i].Regs[0] = mPins[i].Control;
    }
    touch_spi_barrier(&mSpi);
    mClaimed = FALSE;
}

// Takes the latched report, if any: a change is a first contact, with its position, or the last one lifted.
STATIC VOID ReadReport(VOID)
{
    if ((mPins[PIN_IRQ].Regs[3] & 1U) == 0) {
        return;
    }
    mPins[PIN_IRQ].Regs[3] = 0;
    touch_spi_barrier(&mSpi);

    UINT8                  Report[NT36536_TOUCH_BYTES];
    struct nt36536_contact Contacts[NT36536_MAX_CONTACTS];
    touch_spi_read(&mSpi, NT36536_REPORT, Report, sizeof(Report));
    if (!nt36536_touch_checksum_ok(Report)) {
        return;
    }
    // The sensor's axes are the panel's, turned to portrait.
    BOOLEAN Down = nt36536_contacts(Report, mWide, ERHAI_PANEL_HEIGHT, ERHAI_PANEL_WIDTH, Contacts) != 0;
    if (Down == mDown) {
        return;
    }
    mDown    = Down;
    mChanged = TRUE;
    if (Down) {
        mState.CurrentX = (UINT64)Contacts[0].x;
        mState.CurrentY = (UINT64)Contacts[0].y;
    }
    mState.ActiveButtons = Down ? EFI_ABSP_TouchActive : 0;
}

STATIC VOID EFIAPI TouchWaitNotify(EFI_EVENT Event, VOID *Context)
{
    (VOID)Context;
    if (!mChanged) {
        ReadReport();
    }
    if (mChanged) {
        gBS->SignalEvent(Event);
    }
}

STATIC EFI_STATUS EFIAPI TouchGetState(EFI_ABSOLUTE_POINTER_PROTOCOL *This, EFI_ABSOLUTE_POINTER_STATE *State)
{
    (VOID)This;
    if (!mChanged) {
        return EFI_NOT_READY;
    }
    *State   = mState;
    mChanged = FALSE;
    return EFI_SUCCESS;
}

// A finger whose report has come in counts as held: only its release is still reported. One that has not been reported yet, as when
// it rested on the screen while the firmware was loaded, is a press when it is.
STATIC EFI_STATUS EFIAPI TouchReset(EFI_ABSOLUTE_POINTER_PROTOCOL *This, BOOLEAN ExtendedVerification)
{
    (VOID)This;
    (VOID)ExtendedVerification;
    ReadReport();
    mChanged = FALSE;
    return EFI_SUCCESS;
}

STATIC EFI_ABSOLUTE_POINTER_MODE mMode = {
    .AbsoluteMaxX = ERHAI_PANEL_WIDTH - 1,
    .AbsoluteMaxY = ERHAI_PANEL_HEIGHT - 1
};
STATIC EFI_ABSOLUTE_POINTER_PROTOCOL mPointer = { .Reset = TouchReset, .GetState = TouchGetState, .Mode = &mMode };

// Null, or the step that failed.
STATIC CONST CHAR8 *StartController(VOID)
{
    STATIC struct nt36536_reply Reply;
    struct nt36536_trim         Trim;
    struct touch_spi_levels     Levels = { 0, 0, 0 };

    mSpi.half_cycle_ticks = touch_spi_half_cycle_ticks(frequency(), ERHAI_TOUCH_SPI_MAX_HZ);
    ClaimPins();
    // When the panel was powered up is not known here.
    touch_sleep_ms(NT36536_SETTLE_MS);
    if (!nt36536_read_trim(&mSpi, &Trim, &Levels)) {
        return "trim";
    }
    CONST CHAR8 *Failed = nt36536_load(&mSpi, mTouchFirmware, &Reply);
    if (Failed != NULL) {
        return Failed;
    }
    mWide = nt36536_wide_contacts(Reply.bytes) != 0;
    if (EFI_ERROR(gBS->CreateEvent(EVT_NOTIFY_WAIT, TPL_CALLBACK, TouchWaitNotify, NULL, &mPointer.WaitForInput))) {
        return "event";
    }
    return NULL;
}

EFI_ABSOLUTE_POINTER_PROTOCOL *ErhaiEnsureTouchReady(UINTN *LoadMs)
{
    *LoadMs = 0;
    if (!mTried) {
        diag_u64     Start  = counter();
        CONST CHAR8 *Failed = StartController();
        mTried  = TRUE;
        mReady  = Failed == NULL;
        *LoadMs = (UINTN)((counter() - Start) * 1000U / frequency());
        CHAR8 Line[64];
        AsciiSPrint(Line, sizeof(Line), "Menu touch %a%a (%u ms)\n", mReady ? "ready" : "failed: ", mReady ? "" : Failed,
                    (UINT32)*LoadMs);
        MenuCheckpoint(Line);
        if (!mReady) {
            ErhaiTouchRelease();
        }
    } else if (mReady && !mClaimed) {
        ClaimPins();
    }
    return mReady ? &mPointer : NULL;
}
