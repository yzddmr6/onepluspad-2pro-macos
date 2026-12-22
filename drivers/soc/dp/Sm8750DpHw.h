// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 (erhai) DP hardware facts the software model in DpHw.h does not carry:
// clock gates, the DP controller's stream registers and the QMP USB3+DP combo
// PHY's COM / TX offsets. Sources: sm8750-erhai.dts, dispcc-sm8750.c,
// phy-qcom-qmp-combo.c, phy-qcom-qmp-dp-phy.h and the downstream SM8750 DPU.
#pragma once
#include <stdint.h>
#include "DpHw.h"

namespace sm8750dp {

// GCC / TCSR / DISPCC / QMP windows (DT and UsbHostHw.h).
constexpr uint64_t kHwGcc = 0x00100000;
constexpr uint64_t kHwTcsrUsb3ClkRef = 0x0f204008 + 0x3000;
constexpr uint32_t kHwGccUsb3PhyGdsc = 0x50018;
constexpr uint32_t kHwGccUsb3PhyAux = 0x39064;
constexpr uint32_t kHwGccUsb3PhyComAux = 0x39068;
constexpr uint32_t kHwGccUsb3PhyPipe = 0x3906c;
constexpr uint64_t kHwDispCc = 0x0af00000;
constexpr uint32_t kHwDispCcBytes = 0x20000;
constexpr uint64_t kHwQmp = 0x088e8000;
constexpr uint32_t kHwQmpBytes = 0x4000;
constexpr uint32_t kHwRcgUpdate = 1u << 0;
constexpr uint32_t kHwCcMdssGdsc = 0x9000u, kHwCcAhb = 0x80b0u;
constexpr uint32_t kCcMdssGdsc = kHwCcMdssGdsc, kCcAhb = kHwCcAhb;

// DP controller block offsets.
constexpr uint32_t kHwDpAux = 0x200, kHwDpLink = 0x1000, kHwDpP0 = 0x2000;

// Link block registers missing from DpHw.h (msm dp_reg.h).
constexpr uint32_t kHwLinkMvid = 0x010, kHwLinkNvid = 0x018, kHwLinkStartHorVer = 0x020,
                   kHwLinkSyncWidthPol = 0x024, kHwLinkValidBoundary = 0x030,
                   kHwLinkValidBoundary2 = 0x034;

// P0 / stream timing and TPG registers.
constexpr uint32_t kHwP0VsyncPeriodF1 = 0x020, kHwP0VsyncPulseF0 = 0x024,
                   kHwP0VsyncPulseF1 = 0x028, kHwP0DisplayVStartF0 = 0x02c,
                   kHwP0DisplayVEndF0 = 0x034, kHwP0ActiveHctl = 0x050,
                   kHwP0HsyncSkew = 0x058, kHwP0TpgCfgCtrl = 0x064,
                   kHwP0CompressionDto = 0x07c;

// AUX block registers missing from DpHw.h.
constexpr uint32_t kHwAuxData = 0x034, kHwAuxPhyIntClear = 0x04c, kHwAuxPhyIntStatus = 0x0bc;
constexpr uint32_t kHwAuxCtrlEnable = 1u << 0, kHwAuxCtrlReset = 1u << 1,
                   kHwAuxTransI2c = 1u << 8, kHwAuxTransGo = 1u << 9,
                   kHwAuxTransNoStop = 1u << 10, kHwAuxTransNoAddr = 1u << 11;

// DP_INTR_STATUS bits and the ack/mask encoding (b<<1 / b<<2).
constexpr uint32_t kHwIntrAuxDone = 1u << 3, kHwIntrWrongAddr = 1u << 6,
                   kHwIntrTimeout = 1u << 9, kHwIntrNackDefer = 1u << 12,
                   kHwIntrWrongCnt = 1u << 15, kHwIntrI2cNack = 1u << 18,
                   kHwIntrI2cDefer = 1u << 21, kHwIntrPllUnlock = 1u << 24,
                   kHwIntrAuxError = 1u << 27;
constexpr uint32_t kHwIntrStatus1Mask = kHwIntrAuxDone | kHwIntrWrongAddr | kHwIntrTimeout |
                                        kHwIntrNackDefer | kHwIntrWrongCnt | kHwIntrI2cNack |
                                        kHwIntrI2cDefer | kHwIntrPllUnlock | kHwIntrAuxError;
constexpr uint32_t kHwIntrEnables1Mask = kHwIntrStatus1Mask << 2;
constexpr uint32_t kHwIntrRetryMask = kHwIntrTimeout | kHwIntrNackDefer | kHwIntrI2cDefer |
                                      kHwIntrAuxError;
constexpr uint32_t kHwIntr2ReadyVideo = 1u << 0;
constexpr uint32_t kHwIntr2IdleSent = 1u << 3;
constexpr uint32_t kHwIntr2EnablesMask = 0x249u << 2;
constexpr uint32_t kHwPhySpare0 = 0xc8;

// QMP USB3+DP combo PHY DP_COM (UsbHostHw.h, qmp_combo_offsets_v8).
constexpr uint32_t kHwComPhyMode = 0x000, kHwComSwReset = 0x004, kHwComPowerDown = 0x008,
                   kHwComSwi = 0x00c, kHwComTypec = 0x010, kHwComTypecPwrdn = 0x014,
                   kHwComResetOvrd = 0x01c;
constexpr uint32_t kHwTypecPortSelectVal = 1u << 0, kHwTypecPortSelectMux = 1u << 1,
                   kHwTypecInvertCc = 1u << 2;
constexpr uint32_t kHwQmpModeUsb3 = 0x1, kHwQmpModeDp = 0x2, kHwQmpModeUsb3Dp = 0x3;
constexpr uint32_t kHwComPowerOn = 0x1, kHwComFullReset = 0x0a;

// QMP DP PHY registers missing from DpHw.h.
constexpr uint32_t kHwSerdesBiasEn = 0x0dc, kHwSerdesResetsmCtrl = 0x118,
                   kHwPhyAuxIntMask = 0x54, kHwPhyAuxIntClear = 0x58,
                   kHwTxEmpPost1Lvl = 0x00c, kHwTxDrvLvl = 0x014,
                   kHwTxTransceiverBias = 0x054, kHwTxHighzDrvrEn = 0x058,
                   kHwTxLanePol = 0x05c;
constexpr uint32_t kHwPdAll = kPdPwrdn | kPdPsr | kPdAux | kPdPll | kPdClamp; // 0x67

} // namespace sm8750dp
