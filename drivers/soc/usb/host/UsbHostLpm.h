// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 USB 2.0 hardware LPM disable (snps,usb2-lpm-disable / XHCI_HW_LPM_DISABLE) and UCSI wake policy helpers.
#pragma once
#include <stdint.h>

namespace pianousbhost {

// IOUSBHostFamilyDefinitions.h kUSBHostControllerPropertyUSB2LPMPolicy: 0 disables USB 2.0 LPM.
constexpr const char *kUsb2LpmPolicyKey = "UsbHostControllerUSB2LPMPolicy";
constexpr uint32_t kUsb2LpmPolicyDisabled = 0;

// xHCI 1.2 Supported Protocol Capability dword 2 USB 2.0 LPM capability bits (sm8750.dtsi snps,usb2-lpm-disable).
constexpr uint32_t kProtoHlcMask = 1u << 19;
constexpr uint32_t kProtoBlcMask = 1u << 20;

// xHCI 1.2 USB 2.0 PORTPMSC (PORTSC + 0x04) and PORTHLPMC (PORTSC + 0x0c) register offsets and bits.
constexpr uint32_t kPortPmscOffset = 0x04;
constexpr uint32_t kPortHlpmcOffset = 0x0c;
constexpr uint32_t kPmscRweBit = 1u << 3;
constexpr uint32_t kPmscHleBit = 1u << 16;

// Fallback polling interval when ErhaiPower UCSI wake callback (piano_usbc_wake_attach) is unavailable.
constexpr uint32_t kUcsiFallbackPollMs = 1000;

// Masks HLC and BLC on USB 2.0 protocol capability dword 2 (XHCI_HW_LPM_DISABLE); leaves USB 3.x untouched.
inline uint32_t maskUsb2LpmCaps(uint8_t major, uint32_t portsDword2)
{
    if (major != 2) return portsDword2;
    return portsDword2 & ~(kProtoHlcMask | kProtoBlcMask);
}

// Clears hardware LPM enable (HLE) and remote wake enable (RWE) in USB 2.0 PORTPMSC while preserving status bits.
inline uint32_t clearPortPmscHle(uint32_t pmsc)
{
    return pmsc & ~(kPmscHleBit | kPmscRweBit);
}

// Clears any pre-existing USB 2.0 hardware LPM state on a root port before handing the xHCI core to AppleUSBXHCI.
template <class Hal>
bool disableUsb2PortLpm(Hal &h, uint64_t portscPa)
{
    const uint32_t pmsc = h.rd(portscPa + kPortPmscOffset);
    const uint32_t hlpmc = h.rd(portscPa + kPortHlpmcOffset);
    const uint32_t nextPmsc = clearPortPmscHle(pmsc);
    if (nextPmsc == pmsc && hlpmc == 0) return false;
    if (nextPmsc != pmsc) h.wr(portscPa + kPortPmscOffset, nextPmsc);
    if (hlpmc != 0) h.wr(portscPa + kPortHlpmcOffset, 0);
    return true;
}

// Event-driven wake from ErhaiPower eliminates the 1 s poll timer once attached; falls back to 1 s if unattached.
inline uint32_t ucsiPollIntervalMs(bool ucsiOn, bool wakeAttached)
{
    return (ucsiOn && !wakeAttached) ? kUcsiFallbackPollMs : 0;
}

}  // namespace pianousbhost
