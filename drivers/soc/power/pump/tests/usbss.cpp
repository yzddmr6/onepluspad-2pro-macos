// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for WCD939x-USBSS DisplayPort AUX / SBU switching, settling timing,
// SUPERVOOC mutual exclusion, and mid-sequence I2C error rollback.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
#include "UsbssSwitch.h"
#include "Wcd9390.h"

namespace {

using namespace erhaipump::usbss;

struct MockUsbss {
    std::map<uint16_t, uint8_t> regs;
    std::vector<uint32_t> delays;
    std::vector<std::pair<uint16_t, uint8_t>> writes;
    int failOnWriteIndex = -1;
    int failOnReadReg = -1;
    int failErr = -5;  // -EIO
    int writeCount = 0;

    MockUsbss()
    {
        // Boot state: USB routed to SoC, RCO_EN enabled in kUsbSsCntl, spare bits set to test RMW.
        regs[kSwitchEnable] = kSwitchDpdmOn;
        regs[kSwitchSelect0] = kSelectSoc;
        regs[kSwitchSelect1] = 0xfe;
        regs[kUsbSsCntl] = kUsbSsUsbModeFull;
        regs[kRegSbu1] = 0xa0;
        regs[kRegSbu2] = 0x50;
        regs[kRegDpdmPull] = 0x05;
        regs[kRegDpCtrl0] = 0x13;
        regs[kRegDpCtrl1] = 0xb0;
    }

    void clearTrace()
    {
        delays.clear();
        writes.clear();
        failOnWriteIndex = -1;
        failOnReadReg = -1;
        writeCount = 0;
    }

    UsbssIo io()
    {
        return {this,
            [](void *ctx, uint16_t reg, uint8_t *value) -> int {
                auto *m = static_cast<MockUsbss *>(ctx);
                if (m->failOnReadReg >= 0 && int(reg) == m->failOnReadReg) return m->failErr;
                auto it = m->regs.find(reg);
                *value = it == m->regs.end() ? 0 : it->second;
                return 0;
            },
            [](void *ctx, uint16_t reg, uint8_t value) -> int {
                auto *m = static_cast<MockUsbss *>(ctx);
                const int idx = m->writeCount++;
                if (m->failOnWriteIndex >= 0 && idx == m->failOnWriteIndex) return m->failErr;
                m->regs[reg] = value;
                m->writes.push_back({reg, value});
                return 0;
            },
            [](void *ctx, uint32_t us) {
                static_cast<MockUsbss *>(ctx)->delays.push_back(us);
            }};
    }

    bool matchesDpPlan(bool dp, bool usb, unsigned orientation) const
    {
        const pianodp::WcdPlan plan = pianodp::wcdPlan(dp, usb, orientation);
        return pianodp::wcdMatches(plan, [&](uint16_t reg, uint8_t &val) {
            auto it = regs.find(reg);
            val = it == regs.end() ? 0 : it->second;
            return true;
        });
    }
};

static int gFailures = 0;

static void check(bool cond, const char *msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    }
}

static void testNormalToDpAndBack()
{
    MockUsbss m;
    // 1. 4-lane DP, normal orientation (dp=true, usb=false, orientation=0)
    check(applyDpMode(m.io(), true, false, 0, false) == 0, "4-lane DP normal succeeds");
    check(m.delays.size() == 2 && m.delays[0] == 35 && m.delays[1] == 15, "settling delays 35us off / 15us on");
    check(m.matchesDpPlan(true, false, 0), "4-lane DP normal matches PianoDp wcdPlan");
    check(m.regs[kSwitchEnable] == 0xe0, "4-lane DP sets DEVICE_ENABLE | DP_AUX");
    check(m.regs[kSwitchSelect0] == 0x40, "4-lane DP normal selects SBU normal");
    check((m.regs[kUsbSsCntl] & 0x08) == 0x08, "RCO_EN preserved in kUsbSsCntl");
    check((m.regs[kRegSbu1] & 0xf7) == 0xa0 && (m.regs[kRegSbu2] & 0xf7) == 0x50, "RMW preserves SBU spare bits");
    check((m.regs[kSwitchSelect1] & 0xfe) == 0xfe, "RMW preserves kSwitchSelect1 upper bits");

    // 2. 2-lane DP + USB3, flipped orientation (dp=true, usb=true, orientation=1)
    m.clearTrace();
    check(applyDpMode(m.io(), true, true, 1, false) == 0, "2-lane DP + USB flipped succeeds");
    check(m.delays.size() == 2 && m.delays[0] == 35 && m.delays[1] == 15, "2-lane DP settling delays 35us / 15us");
    check(m.matchesDpPlan(true, true, 1), "2-lane DP + USB flipped matches PianoDp wcdPlan");
    check(m.regs[kSwitchEnable] == 0xf8, "2-lane DP + USB sets DEVICE_ENABLE | DPDM | DP_AUX");
    check(m.regs[kSwitchSelect0] == 0x94, "2-lane DP + USB flipped selects SoC + SBU reverse");

    // 3. Return to normal USB-only mode (dp=false, usb=true, orientation=0)
    m.clearTrace();
    check(applyDpMode(m.io(), false, true, 0, false) == 0, "restore normal USB succeeds");
    check(m.delays.size() == 2 && m.delays[0] == 35 && m.delays[1] == 15, "restore USB settling delays 35us / 15us");
    check(m.matchesDpPlan(false, true, 0), "normal USB matches PianoDp wcdPlan");
    check(m.regs[kSwitchEnable] == kSwitchDpdmOn, "normal USB restores kSwitchDpdmOn");
    check(m.regs[kSwitchSelect0] == kSelectSoc, "normal USB restores kSelectSoc");
}

static void testSupervoocMutualExclusion()
{
    // Case A: DP holds switch -> SUPERVOOC routeDpdm(true) refused with -EBUSY; routeDpdm(false) is no-op.
    {
        MockUsbss m;
        check(applyDpMode(m.io(), true, true, 0, false) == 0, "enter DP + USB");
        m.clearTrace();
        check(routeDpdm(m.io(), true) == kErrBusy, "routeDpdm(true) refused while DP holds switch");
        check(m.writes.empty(), "refused routeDpdm(true) performs zero writes");
        check(routeDpdm(m.io(), false) == 0, "routeDpdm(false) while DP holds switch returns 0");
        check(m.writes.empty(), "routeDpdm(false) while DP holds switch writes nothing");
    }

    // Case B: SUPERVOOC session active flag -> applyDpMode(dp=true) refused with -EBUSY, zero writes.
    {
        MockUsbss m;
        m.clearTrace();
        check(applyDpMode(m.io(), true, false, 0, true) == kErrBusy, "DP refused while supervoocActive=true");
        check(m.writes.empty() && m.delays.empty(), "refused DP performs zero writes and zero delays");
        check(applyDpMode(m.io(), false, true, 0, true) == kErrBusy, "non-DP reset refused while supervoocActive=true");
        check(m.writes.empty(), "refused non-DP reset does not disturb active SUPERVOOC");
    }

    // Case C: Hardware registers show pump routed (0x28) even if flag is stale -> refused with -EBUSY.
    {
        MockUsbss m;
        check(routeDpdm(m.io(), true) == 0, "SUPERVOOC routes D+/D- to pump");
        check(m.regs[kSwitchSelect0] == kSelectPump, "D+/D- routed to pump");
        m.clearTrace();
        check(applyDpMode(m.io(), true, true, 0, false) == kErrBusy, "DP refused when registers show pump routed");
        check(m.writes.empty(), "pump-routed refusal performs zero writes");
        // After SUPERVOOC releases back to SoC, DP succeeds again.
        check(routeDpdm(m.io(), false) == 0, "SUPERVOOC returns D+/D- to SoC");
        check(applyDpMode(m.io(), true, false, 1, false) == 0, "DP succeeds after SUPERVOOC release");
        check(m.matchesDpPlan(true, false, 1), "DP reverse matches wcdPlan after release");
    }
}

static void testErrorAndRollbackPaths()
{
    // Invalid orientation rejected before touching I2C.
    {
        MockUsbss m;
        check(applyDpMode(m.io(), true, false, 2, false) == kErrInval, "orientation 2 rejected with -EINVAL");
        check(m.writes.empty() && m.delays.empty(), "invalid orientation performs zero I2C writes");
    }

    // Read error during initial status probe returns error cleanly without writes.
    {
        MockUsbss m;
        m.failOnReadReg = kSwitchEnable;
        check(applyDpMode(m.io(), true, false, 0, false) == -5, "initial read error propagated");
        check(m.writes.empty(), "initial read error performs zero writes");
    }

    // Mid-sequence write failure triggers rollback to safe SoC USB-only routing.
    {
        MockUsbss m;
        // Write 0 opens switches (0x403=0x80), write 4 is mid-sequence -> fail write 4, allow rollback writes after.
        m.failOnWriteIndex = 4;
        check(applyDpMode(m.io(), true, true, 0, false) == -5, "mid-sequence write error propagated");
        check(m.regs[kSwitchEnable] == kSwitchDpdmOn, "rollback restores kSwitchDpdmOn");
        check(m.regs[kSwitchSelect0] == kSelectSoc, "rollback restores kSelectSoc");
        check((m.regs[kUsbSsCntl] & kUsbSsModeMask) == kUsbSsModeUsb, "rollback restores USB mode");
        check(m.delays.size() >= 3 && m.delays.back() == 15, "rollback applies 35us off / 15us on settling");
    }
}

}  // namespace

int main()
{
    testNormalToDpAndBack();
    testSupervoocMutualExclusion();
    testErrorAndRollbackPaths();
    if (gFailures) return 1;
    std::printf("pump-usbss: ok\n");
    return 0;
}
