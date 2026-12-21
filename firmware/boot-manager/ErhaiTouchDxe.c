// SPDX-License-Identifier: BSD-2-Clause-Patent
// NT36536 GPIO bit-bang SPI touch screen driver for the UEFI boot menu.
// Loaded on demand from the FV by UniXNU.efi only when the picker menu is displayed;
// publishes EFI_ABSOLUTE_POINTER_PROTOCOL in landscape GOP coordinates.
// Hardware reference: drivers/board/erhai/touch/{Nt36536.cpp,TouchSpiTiming.h,ErhaiTouchWake.h,ErhaiBoard.h}
// and Linux drivers/input/touchscreen/nt36536.
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/DevicePath.h>

#include "ErhaiBootBoard.h"
#include "TouchFirmware.h"
#include "TouchLogic.h"

#define TOUCH_TLMM_STRIDE       0x1000UL
#define TOUCH_IDX_CFG           0U
#define TOUCH_IDX_IN_OUT        1U
#define TOUCH_IDX_INTR_CFG      2U
#define TOUCH_IDX_INTR_STATUS   3U

/* SPI max clock from boards/erhai/board.toml [touch].spi_max_hz (TouchSpiTiming.h:11);
 * 20 ms poll period matches kFallbackPollMs in drivers/board/erhai/touch/ErhaiTouchWake.h:38. */
#define TOUCH_HALF_CYCLE_NS     ((500000000ULL + (UINT64)ERHAI_TOUCH_SPI_MAX_HZ - 1ULL) / (UINT64)ERHAI_TOUCH_SPI_MAX_HZ)
#define TOUCH_POLL_100NS        (20ULL * 10000ULL)

#define TOUCH_INLINE            STATIC __attribute__((always_inline)) inline

STATIC_ASSERT(ERHAI_TOUCH_TLMM != 0UL, "ERHAI_TOUCH_TLMM must be configured");
STATIC_ASSERT(ERHAI_TOUCH_SPI_MAX_HZ != 0U, "ERHAI_TOUCH_SPI_MAX_HZ must be configured");
STATIC_ASSERT(sizeof(mTouchFirmware) == ERHAI_TOUCH_FW_SIZE, "Unexpected NT36536 image size");

#pragma pack(1)
typedef struct {
    VENDOR_DEVICE_PATH       Vendor;
    EFI_DEVICE_PATH_PROTOCOL End;
} TOUCH_DEVICE_PATH;
#pragma pack()

STATIC TOUCH_DEVICE_PATH mDevicePath = {
    {
        { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof(VENDOR_DEVICE_PATH), 0 } },
        { 0x6b3f2c48, 0x9a14, 0x4e72, { 0x8f, 0x15, 0x3c, 0x9e, 0x0b, 0x71, 0xa6, 0x2d } }
    },
    { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof(EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

typedef struct {
    volatile UINT32 *Regs;
    UINT32           OrigCfg;
    UINT32           OrigOut;
    UINT32           OrigIntr;
} TOUCH_PIN;

STATIC TOUCH_PIN                     mBus[4];
STATIC TOUCH_PIN                     mIrqPin;
STATIC BOOLEAN                       mPinsConfigured;
STATIC BOOLEAN                       mWide;
STATIC UINT64                        mCntFrq;
STATIC UINT64                        mHalfCycleTicks = 2ULL;

STATIC EFI_ABSOLUTE_POINTER_MODE     mMode;
STATIC EFI_ABSOLUTE_POINTER_PROTOCOL mAbsPtr;
STATIC struct erhai_touch_queue      mQueue;
STATIC struct erhai_touch_tracker    mTracker;
STATIC EFI_HANDLE                    mHandle;
STATIC EFI_EVENT                     mPollEvent;
STATIC EFI_EVENT                     mExitBsEvent;
STATIC volatile BOOLEAN              mStopped;

TOUCH_INLINE UINT64 ReadCntvct(VOID)
{
    UINT64 Val;
    __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(Val) :: "memory");
    return Val;
}

TOUCH_INLINE UINT64 ReadCntvctAfterLoad(UINT32 Anchor)
{
    UINT64 Val;
    __asm__ volatile("cbz %w1, 1f\n1: isb\n mrs %0, cntvct_el0" : "=&r"(Val) : "r"(Anchor) : "memory");
    return Val;
}

TOUCH_INLINE VOID WaitHalfCycle(VOID)
{
    __asm__ volatile("dsb sy" ::: "memory");
    UINT64 Start = ReadCntvct();
    while (ReadCntvct() - Start < mHalfCycleTicks) {
    }
}

/* Pure-TX pacing for Device-nGnRnE TLMM writes: Device-nGnRnE already preserves strict
 * program order for writes to the same peripheral without a per-half-cycle DMB/DSB
 * fabric stall; cntvct_el0 bounds the bit rate and SpiEnd/SpiRead issue full DSB SY. */
TOUCH_INLINE VOID WaitHalfCycleTx(VOID)
{
    UINT64 Start = ReadCntvct();
    while (ReadCntvct() - Start < mHalfCycleTicks) {
    }
}

TOUCH_INLINE VOID WaitHalfCycleFrom(UINT64 Start)
{
    while (ReadCntvct() - Start < mHalfCycleTicks) {
    }
}

STATIC VOID PinOpen(TOUCH_PIN *Pin, UINT32 Gpio)
{
    Pin->Regs     = (volatile UINT32 *)(ERHAI_TOUCH_TLMM + (UINTN)Gpio * TOUCH_TLMM_STRIDE);
    Pin->OrigCfg  = Pin->Regs[TOUCH_IDX_CFG];
    Pin->OrigOut  = Pin->Regs[TOUCH_IDX_IN_OUT] & 2U;
    Pin->OrigIntr = Pin->Regs[TOUCH_IDX_INTR_CFG];
}

STATIC VOID PinConfigure(CONST TOUCH_PIN *Pin, UINT32 Drive, BOOLEAN Out)
{
    UINT32 Cfg = (Pin->OrigCfg & ~0x3FFU) | (Drive << 6) | (Out ? (1U << 9) : 0U) |
                 (((Pin->OrigCfg & (1U << 11)) != 0U) ? (1U << 12) : 0U);
    Pin->Regs[TOUCH_IDX_CFG] = Cfg;
}

STATIC BOOLEAN PinHasDirection(CONST TOUCH_PIN *Pin, BOOLEAN Out)
{
    UINT32 Cfg = Pin->Regs[TOUCH_IDX_CFG];
    return ((Cfg & (0xFU << 2)) == 0U) &&
           (((Cfg & (1U << 9)) != 0U) == Out) &&
           (((Cfg & (1U << 11)) == 0U) || ((Cfg & (1U << 12)) != 0U));
}

TOUCH_INLINE VOID PinSet(CONST TOUCH_PIN *Pin, BOOLEAN High)
{
    Pin->Regs[TOUCH_IDX_IN_OUT] = High ? 2U : 0U;
    __asm__ volatile("dsb sy" ::: "memory");
}

TOUCH_INLINE VOID PinSetRaw(CONST TOUCH_PIN *Pin, BOOLEAN High)
{
    Pin->Regs[TOUCH_IDX_IN_OUT] = High ? 2U : 0U;
}

STATIC VOID RestorePins(VOID)
{
    if (!mPinsConfigured) {
        return;
    }
    mIrqPin.Regs[TOUCH_IDX_INTR_CFG]    = mIrqPin.OrigIntr;
    mIrqPin.Regs[TOUCH_IDX_INTR_STATUS] = 0U;
    mIrqPin.Regs[TOUCH_IDX_CFG]         = mIrqPin.OrigCfg;
    for (UINTN i = 0; i < 4; ++i) {
        mBus[i].Regs[TOUCH_IDX_INTR_CFG] = mBus[i].OrigIntr;
        mBus[i].Regs[TOUCH_IDX_IN_OUT]   = mBus[i].OrigOut;
        mBus[i].Regs[TOUCH_IDX_CFG]      = mBus[i].OrigCfg;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    mPinsConfigured = FALSE;
}

STATIC VOID SpiBegin(VOID)
{
    // 2 us CS setup/hold matches Nt36536.cpp:347-348.
    PinSet(&mBus[3], FALSE);
    gBS->Stall(2);
}

STATIC VOID SpiEnd(VOID)
{
    WaitHalfCycle();
    PinSet(&mBus[3], TRUE);
    gBS->Stall(2);
}

/* Pure-TX Mode 0 byte: skips redundant MOSI writes when consecutive bits match
 * (drivers/board/erhai/touch/TouchSpiTiming.h:19-32). */
TOUCH_INLINE VOID SpiWriteByte(UINT8 Tx, BOOLEAN *MosiHigh)
{
    for (UINTN i = 0; i < 8; ++i) {
        BOOLEAN Bit = (Tx & 0x80U) != 0U;
        if (Bit != *MosiHigh) {
            PinSetRaw(&mBus[1], Bit);
            *MosiHigh = Bit;
        }
        WaitHalfCycleTx();
        PinSetRaw(&mBus[2], TRUE);
        WaitHalfCycleTx();
        PinSetRaw(&mBus[2], FALSE);
        Tx <<= 1;
    }
}

/* Pure-RX Mode 0 byte anchored on the Device-nGnRnE MISO load
 * (drivers/board/erhai/touch/TouchSpiTiming.h:41-52). */
TOUCH_INLINE UINT8 SpiReadByte(VOID)
{
    UINT8 Rx = 0U;
    for (UINTN i = 0; i < 8; ++i) {
        PinSetRaw(&mBus[2], TRUE);
        UINT32 Sample = mBus[0].Regs[TOUCH_IDX_IN_OUT];
        UINT64 T0     = ReadCntvctAfterLoad(Sample);
        WaitHalfCycleFrom(T0);
        Rx = (UINT8)((Rx << 1) | (Sample & 1U));
        PinSetRaw(&mBus[2], FALSE);
        WaitHalfCycle();
    }
    return Rx;
}

STATIC VOID SpiSelectPage(UINT32 Addr)
{
    SpiBegin();
    BOOLEAN MosiHigh = TRUE;
    PinSetRaw(&mBus[1], TRUE);
    SpiWriteByte(0xFFU, &MosiHigh);
    SpiWriteByte((UINT8)(Addr >> 15), &MosiHigh);
    SpiWriteByte((UINT8)(Addr >> 7), &MosiHigh);
    SpiEnd();
}

STATIC VOID SpiWrite(UINT32 Addr, CONST UINT8 *Data, UINTN Size)
{
    SpiSelectPage(Addr);
    SpiBegin();
    BOOLEAN MosiHigh = TRUE;
    PinSetRaw(&mBus[1], TRUE);
    SpiWriteByte((UINT8)(0x80U | (Addr & 0x7FU)), &MosiHigh);
    for (UINTN i = 0; i < Size; ++i) {
        SpiWriteByte(Data[i], &MosiHigh);
    }
    SpiEnd();
}

STATIC VOID SpiWriteWord(UINT32 Addr, UINT32 Value, UINTN Size)
{
    UINT8 Data[4];
    for (UINTN i = 0; i < Size; ++i) {
        Data[i] = (UINT8)(Value >> (8U * i));
    }
    SpiWrite(Addr, Data, Size);
}

STATIC VOID SpiRead(UINT32 Addr, UINT8 *Data, UINTN Size)
{
    SpiSelectPage(Addr);
    SpiBegin();
    BOOLEAN MosiHigh = FALSE;
    PinSetRaw(&mBus[1], FALSE);
    SpiWriteByte((UINT8)(Addr & 0x7FU), &MosiHigh);
    SpiWriteByte(0U, &MosiHigh);
    WaitHalfCycle();
    for (UINTN i = 0; i < Size; ++i) {
        Data[i] = SpiReadByte();
    }
    SpiEnd();
}

STATIC BOOLEAN CheckFirmwareAlive(VOID)
{
    UINT8 ResetState = 0U;
    UINT8 Info[38];
    SpiRead(0x130960U, &ResetState, 1U);
    SpiRead(0x130978U, Info, sizeof(Info));
    if (!erhai_touch_boot_alive(ResetState, Info[0], Info[1])) {
        return FALSE;
    }
    mWide = (Info[12] == 0xF1U);
    return TRUE;
}

STATIC BOOLEAN DownloadFirmware(CONST UINT8 *Image)
{
    /* Cascade SRAM image layout and hardware CRCs from Nt36536.cpp:888-891. */
    static CONST struct {
        UINT32 Addr;
        UINT32 Offset;
        UINT32 Size;
        UINT32 Crc;
    } Parts[4] = {
        { 0x000000U, 0x00250U, 0x1FE44U, 0xA6B863AEU },
        { 0x100000U, 0x22000U, 0x159F8U, 0xDF14AD7EU },
        { 0x1159F8U, 0x00000U, 0x00100U, 0x00000000U },
        { 0x115AF8U, 0x00100U, 0x00100U, 0x00000000U },
    };

    // Match Nt36536.cpp:865 (5 ms settle after soft-reset command 0x69 to 0x1FB43E).
    SpiWriteWord(0x1FB43EU, 0x69U, 1U);
    gBS->Stall(5000);
    UINT8 Zeros[6];
    ZeroMem(Zeros, sizeof(Zeros));
    SpiWrite(0x1FB104U, Zeros, sizeof(Zeros));
    SpiBegin();
    BOOLEAN MosiHigh = FALSE;
    PinSetRaw(&mBus[1], FALSE);
    SpiWriteByte(0x04U, &MosiHigh);
    SpiWriteByte(0x00U, &MosiHigh);
    WaitHalfCycle();
    UINT8 Id[6];
    for (UINTN i = 0; i < 6; ++i) {
        Id[i] = SpiReadByte();
    }
    SpiEnd();
    if (!erhai_touch_trim_ok(Id)) {
        return FALSE;
    }

    UINT8 CascadeMode = 0U;
    SpiRead(0x1FB12CU, &CascadeMode, 1U);
    if ((CascadeMode & 1U) != 0U) {
        return FALSE;
    }

    // Match Nt36536.cpp:886 (5 ms settle after second soft-reset before programming CRC table).
    SpiWriteWord(0x1FB43EU, 0x69U, 1U);
    gBS->Stall(5000);
    for (UINTN i = 0; i < 2; ++i) {
        UINT32 Reg = 0x1FCC30U + 16U * (UINT32)i;
        SpiWriteWord(Reg, Parts[i].Addr, 3U);
        SpiWriteWord(Reg + 4U, Parts[i].Size - 1U, 3U);
        SpiWriteWord(Reg + 8U, Parts[i].Crc, 4U);
    }
    SpiWriteWord(0x1FC825U, 0x56U, 1U);

    for (UINTN p = 0; p < 4; ++p) {
        for (UINT32 n = 0; n < Parts[p].Size; n += 1024U) {
            UINT32 Chunk = Parts[p].Size - n;
            if (Chunk > 1024U) {
                Chunk = 1024U;
            }
            SpiWrite(Parts[p].Addr + n, Image + Parts[p].Offset + n, Chunk);
        }
    }

    // Wait up to 200 x 1 ms for SRAM copy and hardware CRC completion (Nt36536.cpp:901).
    UINT8 State = 0xFFU;
    for (UINTN n = 0; n < 200 && State != 0U; ++n) {
        SpiRead(0x1FC825U, &State, 1U);
        if (State != 0U) {
            gBS->Stall(1000);
        }
    }
    if (State != 0U) {
        return FALSE;
    }

    // Boot firmware and wait up to 11 x 10 ms for reset-complete state (Nt36536.cpp:903-907).
    SpiWriteWord(0x130960U, 0U, 1U);
    SpiWriteWord(0x130950U, 0xAEU, 1U);
    SpiWriteWord(0x1FB50DU, 1U, 1U);
    for (UINTN n = 0; n < 11; ++n) {
        gBS->Stall(10000);
        SpiRead(0x130960U, &State, 1U);
        if (State >= 0xA0U && State <= 0xAFU) {
            break;
        }
    }
    if (State < 0xA0U || State > 0xAFU) {
        return FALSE;
    }

    UINT8 Info[38];
    SpiRead(0x130978U, Info, sizeof(Info));
    if (!erhai_touch_boot_alive(State, Info[0], Info[1])) {
        return FALSE;
    }
    mWide = (Info[12] == 0xF1U);
    return TRUE;
}

STATIC VOID EFIAPI PollTouch(EFI_EVENT Event, VOID *Context)
{
    (VOID)Event;
    (VOID)Context;
    if (mStopped) {
        return;
    }
    // Rely exclusively on TLMM INTR_STATUS falling-edge latch (ErhaiTouchWake.h:8-10,143).
    BOOLEAN Latched = (mIrqPin.Regs[TOUCH_IDX_INTR_STATUS] & 1U) != 0U;
    if (!Latched) {
        return;
    }
    mIrqPin.Regs[TOUCH_IDX_INTR_STATUS] = 0U;
    __asm__ volatile("dsb sy" ::: "memory");

    UINT8 Frame[ERHAI_TOUCH_FRAME_BYTES];
    SpiRead(0x130900U, Frame, sizeof(Frame));

    tl_u32 X = 0U, Y = 0U;
    tl_u8  Active = 0U;
    int    Rc = erhai_touch_decode_frame(
        &mTracker, Frame, mWide ? 1 : 0, ERHAI_TOUCH_RAW_W, ERHAI_TOUCH_RAW_H, &X, &Y, &Active);
    if (Rc < 0 && erhai_touch_is_recovery(Frame, sizeof(Frame)) && mTracker.active != 0U) {
        // Release active contact on a 0x77*6 recovery frame; firmware reload is left to the OS.
        X = mTracker.x;
        Y = mTracker.y;
        Active = 0U;
        erhai_touch_tracker_reset(&mTracker);
        Rc = 1;
    }
    if (Rc == 1) {
        EFI_TPL OldTpl = gBS->RaiseTPL(TPL_NOTIFY);
        erhai_touch_queue_push(&mQueue, X, Y, Active);
        gBS->RestoreTPL(OldTpl);
        gBS->SignalEvent(mAbsPtr.WaitForInput);
    }
}

STATIC VOID EFIAPI WaitForInputCallback(EFI_EVENT Event, VOID *Context)
{
    (VOID)Context;
    if (!mStopped && mQueue.count != 0U) {
        gBS->SignalEvent(Event);
    }
}

STATIC VOID EFIAPI OnExitBootServices(EFI_EVENT Event, VOID *Context)
{
    (VOID)Event;
    (VOID)Context;
    mStopped = TRUE;
    RestorePins();
}

STATIC EFI_STATUS EFIAPI TouchReset(
    IN EFI_ABSOLUTE_POINTER_PROTOCOL *This,
    IN BOOLEAN                        ExtendedVerification)
{
    (VOID)ExtendedVerification;
    if (This != &mAbsPtr) {
        return EFI_INVALID_PARAMETER;
    }
    EFI_TPL OldTpl = gBS->RaiseTPL(TPL_NOTIFY);
    erhai_touch_queue_reset(&mQueue);
    gBS->RestoreTPL(OldTpl);
    return mStopped ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI TouchGetState(
    IN  EFI_ABSOLUTE_POINTER_PROTOCOL *This,
    OUT EFI_ABSOLUTE_POINTER_STATE    *State)
{
    if (This != &mAbsPtr || State == NULL) {
        return EFI_INVALID_PARAMETER;
    }
    EFI_TPL OldTpl = gBS->RaiseTPL(TPL_NOTIFY);
    EFI_STATUS Status = mStopped ? EFI_DEVICE_ERROR : EFI_NOT_READY;
    struct erhai_touch_sample Sample;
    if (!mStopped && erhai_touch_queue_pop(&mQueue, &Sample)) {
        State->CurrentX      = Sample.x;
        State->CurrentY      = Sample.y;
        State->CurrentZ      = 0ULL;
        State->ActiveButtons = Sample.active ? EFI_ABSP_TouchActive : 0U;
        Status               = EFI_SUCCESS;
    }
    gBS->RestoreTPL(OldTpl);
    return Status;
}

EFI_STATUS EFIAPI ErhaiTouchEntry(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
    (VOID)ImageHandle;
    (VOID)SystemTable;

    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(mCntFrq));
    // Overflow-safe half-cycle tick count matching drivers/board/erhai/touch/TouchSpiTiming.h:9-14.
    if (mCntFrq == 0ULL || mCntFrq > (MAX_UINT64 - 999999999ULL) / TOUCH_HALF_CYCLE_NS) {
        mHalfCycleTicks = 2ULL;
    } else {
        mHalfCycleTicks = (mCntFrq * TOUCH_HALF_CYCLE_NS + 999999999ULL) / 1000000000ULL + 1ULL;
    }

    PinOpen(&mIrqPin, ERHAI_TOUCH_IRQ_GPIO);
    PinOpen(&mBus[0], ERHAI_TOUCH_MISO_GPIO);
    PinOpen(&mBus[1], ERHAI_TOUCH_MOSI_GPIO);
    PinOpen(&mBus[2], ERHAI_TOUCH_CLK_GPIO);
    PinOpen(&mBus[3], ERHAI_TOUCH_CS_GPIO);
    mPinsConfigured = TRUE;

    // Drive strengths (MOSI/CS=1, MISO/CLK=2, IRQ=3) and INTR_CFG mask match Nt36536.cpp:1237-1246.
    for (UINTN i = 0; i < 4; ++i) {
        PinConfigure(&mBus[i], (i % 2U != 0U) ? 1U : 2U, FALSE);
        mBus[i].Regs[TOUCH_IDX_INTR_CFG] = mBus[i].OrigIntr & ~0x81U;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    PinSet(&mBus[3], TRUE);
    PinSet(&mBus[2], FALSE);
    PinSet(&mBus[1], FALSE);
    PinConfigure(&mBus[3], 1U, TRUE);
    PinConfigure(&mBus[2], 2U, TRUE);
    PinConfigure(&mBus[1], 1U, TRUE);
    PinConfigure(&mIrqPin, 3U, FALSE);
    __asm__ volatile("dsb sy" ::: "memory");

    BOOLEAN Ready = PinHasDirection(&mIrqPin, FALSE);
    for (UINTN i = 0; i < 4; ++i) {
        Ready = Ready && PinHasDirection(&mBus[i], i != 0);
    }
    if (!Ready) {
        RestorePins();
        return EFI_DEVICE_ERROR;
    }

    // Ensure at least the 500 ms TDDI power-on settle window (Nt36536.cpp:861-862 / Linux
    // nt36536.c msleep(500)) has elapsed since SoC boot before issuing any SPI traffic.
    UINT32 SettleUs = erhai_touch_settle_remain_us(ReadCntvct(), mCntFrq, 500000U);
    if (SettleUs != 0U) {
        gBS->Stall(SettleUs);
    }

    if (!CheckFirmwareAlive() && !DownloadFirmware(mTouchFirmware)) {
        RestorePins();
        return EFI_DEVICE_ERROR;
    }

    // Latch falling-edge IRQ in RAW_STATUS only (0x1A = falling edge + RAW_STATUS_EN, ENABLE bit 0
    // clear so OS summary IRQ stays clean; matches Nt36536.cpp:1254 / ErhaiTouchWake.h:9-10).
    mIrqPin.Regs[TOUCH_IDX_INTR_CFG]    = (mIrqPin.OrigIntr & ~0x1FU) | 0x1AU;
    mIrqPin.Regs[TOUCH_IDX_INTR_STATUS] = 0U;
    __asm__ volatile("dsb sy" ::: "memory");

    erhai_touch_tracker_reset(&mTracker);
    erhai_touch_queue_reset(&mQueue);

    mMode.AbsoluteMinX = 0ULL;
    mMode.AbsoluteMinY = 0ULL;
    mMode.AbsoluteMinZ = 0ULL;
    mMode.AbsoluteMaxX = ERHAI_TOUCH_DISP_W - 1ULL;
    mMode.AbsoluteMaxY = ERHAI_TOUCH_DISP_H - 1ULL;
    mMode.AbsoluteMaxZ = 0ULL;
    mMode.Attributes   = 0U;

    mAbsPtr.Reset    = TouchReset;
    mAbsPtr.GetState = TouchGetState;
    mAbsPtr.Mode     = &mMode;

    EFI_STATUS Status = gBS->CreateEvent(EVT_NOTIFY_WAIT, TPL_NOTIFY, WaitForInputCallback, NULL, &mAbsPtr.WaitForInput);
    if (EFI_ERROR(Status)) {
        RestorePins();
        return Status;
    }

    Status = gBS->CreateEvent(EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, OnExitBootServices, NULL, &mExitBsEvent);
    if (!EFI_ERROR(Status)) {
        Status = gBS->CreateEvent(EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollTouch, NULL, &mPollEvent);
    }
    if (!EFI_ERROR(Status)) {
        Status = gBS->SetTimer(mPollEvent, TimerPeriodic, TOUCH_POLL_100NS);
    }
    if (!EFI_ERROR(Status)) {
        Status = gBS->InstallMultipleProtocolInterfaces(
            &mHandle,
            &gEfiAbsolutePointerProtocolGuid, &mAbsPtr,
            &gEfiDevicePathProtocolGuid, &mDevicePath,
            NULL);
    }
    if (EFI_ERROR(Status)) {
        if (mPollEvent != NULL) {
            gBS->CloseEvent(mPollEvent);
            mPollEvent = NULL;
        }
        if (mExitBsEvent != NULL) {
            gBS->CloseEvent(mExitBsEvent);
            mExitBsEvent = NULL;
        }
        gBS->CloseEvent(mAbsPtr.WaitForInput);
        RestorePins();
        return Status;
    }

    gBS->ConnectController(mHandle, NULL, NULL, TRUE);

    return EFI_SUCCESS;
}
