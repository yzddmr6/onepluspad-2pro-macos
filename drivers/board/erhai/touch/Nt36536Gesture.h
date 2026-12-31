// SPDX-License-Identifier: BSD-2-Clause-Patent
// The IRQ worker owns the mailbox and reports even when the panel is dark.
#pragma once
#include "Nt36536Command.h"
#include "Nt36536Protocol.h"

namespace erhaitouch {

// OPPO sm8750@01bbab9d nvt_drivers_nt36536_noflash.h:32-35,53,125-126. SPI strips the address.
constexpr uint8_t kOpenGesture = 0x13, kEnterSleep = 0x11;
constexpr unsigned kReportBytes = 120;

inline bool doubleTap(const uint8_t *frame, unsigned size)
{
    if (size != kReportBytes || nt36536_recovery_report(frame) || nt36536_watchdog_report(frame) ||
        !nt36536_touch_checksum_ok(frame)) return false;
    // nvt_drivers_nt36536_noflash.c:2798-2806,2859-2864. Only ID 15 is a double tap.
    const unsigned id = frame[0] >> 3;
    return (id == 30 && frame[1] == 1 ? frame[2] : id) == 15;
}

struct Gesture {
    // A lost open ACK does not prove that the command never reached the controller.
    bool opened = false, pending = false;
    uint32_t watchdogReports = 0;

    template<class Ops>
    bool command(Ops &ops, uint8_t cmd)
    {
        const bool ok = hostCommand(cmd, [&](uint8_t byte) {
            if (byte == kOpenGesture) {
                if (!ops.gestureValid()) return false;
                opened = true;
            }
            ops.writeCommand(byte);
            return true;
        }, [&] { return ops.readCommand(); }, [&](unsigned ms) { ops.sleepMs(ms); });
        // nvt_drivers_nt36536_noflash.c:918-934,3080-3115. Also settle a possibly delivered 0x13.
        if (ok || (cmd == kOpenGesture && opened)) ops.sleepMs(50);
        return ok;
    }

    template<class Ops>
    void park(Ops &ops, bool &forceReload)
    {
        if (!opened) {
            ops.releaseContacts();
            if (ops.beginGesture()) {
                if (!forceReload && ops.stopPen() && ops.gestureValid()) {
                    ops.maskAndClearIrq(); // Discard contacts before 0x13, keep an edge arriving during it.
                    if (command(ops, kOpenGesture) && ops.prepared()) return;
                }
                forceReload = true;
            }
        }
        if (opened && !forceReload && ops.gestureValid()) {
            if (pending || ops.waitingForPanel()) return;
            bool tap = false;
            if (ops.irqLatched()) {
                ops.maskAndClearIrq();
                uint8_t frame[kReportBytes];
                ops.readGesture(frame, sizeof(frame));
                // A watchdog repeats until reload. Park now and reload on the normal display wake.
                forceReload = nt36536_needs_recovery(frame, &watchdogReports);
                tap = doubleTap(frame, sizeof(frame));
            }
            if (!forceReload && ops.gestureValid()) {
                if (!tap) {
                    ops.armIrq();
                    return;
                }
                if (ops.requestDisplay()) {
                    pending = true; // The display changes asynchronously. Stay masked until then.
                    return;
                }
            }
        }
        if (opened) {
            forceReload = true;
            ops.maskAndClearIrq();
            if (ops.shouldPark() && !command(ops, kEnterSleep)) ops.sleepCommandFailed();
            opened = pending = false;
            watchdogReports = 0;
        }
        ops.endGesture();
        ops.ackSleep();
    }
};

} // namespace erhaitouch
