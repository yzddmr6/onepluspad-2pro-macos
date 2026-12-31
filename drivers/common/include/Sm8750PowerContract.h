// SPDX-License-Identifier: BSD-2-Clause-Patent
// The power contract: what a driver does for system sleep and idle, and what the kernel offers it (osfmk/arm64/sm8750_pm.c:
// sm8750-cpuidle, and sm8750-sleep = suspend-to-idle).
//
// The sequence a driver sees:
//   1. IOPMrootDomain decides to sleep (idle, Apple menu, lid via ErhaiKeyboard, power key via ErhaiButtons).
//   2. kIOMessageSystemWillSleep to interested clients; then every driver in the power tree gets setPowerState(kOff) and
//      acknowledges (here: returns kIOPMAckImplied once done, synchronously, within 1 s).
//   3. The kernel freezes: every CPU parked, no thread runs, no polling thread wakes, nothing of the driver runs at all until
//      the wake. mach_absolute_time() does not advance across it (as on a Mac), so the driver's timeouts and deadlines are
//      not consumed by the time asleep; hardware that changed meanwhile (cover, USB-C, charger) must be read again on wake.
//   4. The kernel takes the wake sources' interrupts itself (power key, cover, the keyboard cover's line, a timer) and reads the
//      USB-C port: a driver arms nothing, except ErhaiKeyboard's wake line (below). The power key press that woke the tablet is
//      held by the kernel until released, so ErhaiButtons sees no press.
//   5. setPowerState(kOn) for every driver, then kIOMessageSystemHasPoweredOn; a full wake (display on).
//
// What kOff means (each driver, for what it owns; Sm8750Gpu: below, "Votes other blocks depend on"): no activity that costs power
// (panel and backlight off, touch and keyboard scanning stopped, GPU in slumber, links in their low-power state), and every RPMh
// vote, interconnect bandwidth vote, clock
// and GDSC the driver holds released or at its floor: the APPS RSC replays its sleep set only when the CPU subsystem goes
// down, so any active vote left in place keeps CX and DDR up for the whole sleep (Ubuntu's v0.8.0 list; docs/ubuntu-history/
// kernel.md §2.1). Never touch a register block whose clocks the driver just gated (DWC3's QSCRATCH with the glue clocks off
// resets the SoC). Interrupts a driver enabled at the GIC: disabled in kOff unless they are its wake line.
#ifndef SM8750_POWER_CONTRACT_H
#define SM8750_POWER_CONTRACT_H

#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSBoolean.h>
#include <pexpert/pexpert.h>

extern "C" {
// osfmk/arm64/sm8750_pm.c. The KC builder resolves these by name in the kernel.

// While held, no CPU idle state slower than MAX_EXIT_US to leave is entered. ErhaiTouch's DMA (GPI) SPI reads: hold 2000 for
// the transfer (Linux holds the same around each GPI message: the CPU subsystem state's 4400 us exit stalls the DMA and
// washes out a frame). Returns a handle, -1 when all 8 slots are taken (then go on without one). Any context.
int sm8750_cpuidle_latency_hold(uint32_t max_exit_us);
void sm8750_cpuidle_latency_release(int handle);

// sm8750-sleep=1: system sleep is suspend-to-idle (false: the ADT's sleep-disabled holds and macOS never sleeps).
bool sm8750_sleep_enabled(void);
// A sleep ends at this second of wall time at the latest, 0 none.
void sm8750_sleep_alarm(uint32_t utc);
// The last wake's source, as a name ("power-key", "lid", "usb", "keyboard", "timer", "irq", "aborted", or "cancelled" by a driver).
int sm8750_s2idle_last_reason(void);
const char *sm8750_s2idle_reason_name(int reason);
}

namespace sm8750power {

enum : unsigned long { kOff = 0, kOn = 1, kStateCount = 2 };

// The two states every piano driver registers: kOff (nothing it owns powered or voted) and kOn (usable; needs the system on).
inline IOPMPowerState *
powerStates()
{
	static IOPMPowerState states[kStateCount] = {
		{ kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ kIOPMPowerStateVersion1, kIOPMPowerOn | kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
	};
	return states;
}

// In start(), once the hardware is up: joins the power tree where the platform expert puts the provider (as NativeGopDisplay
// does) and asks for kOn, so that IOPMrootDomain takes the driver down before a sleep and up after it. PMstop() in stop().
inline IOReturn
join(IOService *driver)
{
	driver->PMinit();
	IOService::getPlatform()->PMRegisterDevice(driver->getProvider(), driver);
	IOReturn r = driver->registerPowerDriver(driver, powerStates(), kStateCount);
	if (r == kIOReturnSuccess) {
		driver->changePowerStateTo(kOn);
	}
	return r;
}

// A driver whose kOff/kOn takes longer than 1 s returns the worst case in microseconds from setPowerState instead of
// kIOPMAckImplied and calls acknowledgeSetPowerState() when done (at most 30 s, or IOPMrootDomain's watchdog fires).
constexpr IOReturn kAckNow = kIOPMAckImplied;

// Votes other blocks depend on (2026-11-11, Sm8750Gpu's sm8750-gpu-suspend=1): the GPU's host CX/MX/DDR votes on apps DRV-2 are the
// only HLOS votes for those resources (the DDR's by what the display and the CPU say they need, Sm8750Bandwidth.h), and the power
// tree's drivers go down in no fixed order. So Sm8750Gpu powers the GPU down in its kOff and lowers those votes only in an IOPlatformSleepAction (IOCPUSleepKernel's
// PreSleep, after every driver of the power tree acknowledged kOff and after Sm8750Dpu's own action powered the display down), and puts
// them back in its IOPlatformWakeAction (PostResume, before any driver's kOn). In between CX and MX are gone, and MMCX with them: only
// blocks already off in their kOff or their PreSleep are safe.
// Refusing a suspend: a driver that cannot go down puts itself back up as it was (never half down: no gated clock with its users still
// running, no vote dropped that its hardware still needs) and acknowledges; the suspend goes on without its saving (Sm8750Gpu does so
// and stops taking part for the boot after a failed entry). It may also cancel the whole suspend
// (cancelSystemSleep below, from its kOff or its PreSleep platform action): nothing is suspended, PostResume and every driver's kOn
// follow at once (a normal wake, reason "erhai_board.cancelled"). Only for a state the system must not sleep in (a disk link that would not
// come back, data not yet safe), not for a lost saving: a cancelled sleep costs the whole suspend.

// The bandwidth vote stays conservative on a fault. It cannot tell the backlight whether the panel came back.
inline bool
panelFault(IOService *dpu)
{
	OSObject *value = dpu ? dpu->copyProperty("sm8750-dpu-panel") : nullptr;
	OSString *panel = OSDynamicCast(OSString, value);
	const bool fault = panel && panel->isEqualTo("fault");
	OSSafeReleaseNULL(value);
	return fault;
}

// Whether the ADSP's slice of the system cache (ISLAND1, SCID 12) is reserved, which releasing the LPASS votes needs. The kernel
// reserves it at boot; Sm8750Gpu reads it. False without Sm8750Gpu. Lock-free, any thread.
inline bool
llccIslandReady()
{
	OSDictionary *matching = IOService::serviceMatching("Sm8750Gpu");
	IOService *a830 = matching ? IOService::copyMatchingService(matching) : nullptr;
	OSSafeReleaseNULL(matching);
	if (a830 == nullptr) {
		return false;
	}
	bool ready = false;
	const IOReturn r = a830->callPlatformFunction("sm8750-llcc-island-ready", false, &ready, nullptr, nullptr, nullptr);
	a830->release();
	return r == kIOReturnSuccess && ready;
}

// Cancel the system sleep in progress. From the driver's kOff (setPowerState) or
// its IOPlatformSleepAction (PreSleep), thread context; WHO (its class name is fine, at most 31 bytes shown) and WHY (at most 95) go to
// the console. Through IOPMrootDomain's platform function, so a kext calling it links with any kernel: kIOReturnSuccess this suspend
// will not happen (asked now or by an earlier driver); kIOReturnUnsupported refused (no sm8750-sleep, or a kernel
// before 0064): the sleep goes on, so the driver must still be in a state it can sleep in; kIOReturnNotReady no system sleep in
// progress; kIOReturnBusy too late.
inline IOReturn
cancelSystemSleep(const char *who, const char *why)
{
	IOService *root = IOService::getPMRootDomain();
	if (root == nullptr) {
		return kIOReturnNotReady;
	}
	return root->callPlatformFunction("sm8750-sleep-cancel", false, const_cast<char *>(who), const_cast<char *>(why), nullptr, nullptr);
}

// The keyboard's wake line (ErhaiKeyboard; board.toml [sleep] kbd_gpio): the cover's UART. A cover that is asleep with its supply on
// sends on it at a key, and when its battery changes. Before acknowledging kOff the driver leaves the line's TLMM INTR_CFG latching
// falling edges (raw status, bit 4, set; enable, bit 0, clear) if a key may end this sleep, and with bit 4 clear if not. With bit 4
// set, the cover open and sm8750-sleep-wake bit 16, the kernel routes the line through the PDC for the suspend and wakes at a key,
// which the cover sends twice (sm8750_pm_policy.h sm8750_pm_wake_key); it takes the line off the PDC again before kOn.

} // namespace sm8750power

#endif
