// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from UniXNU-xiaomipad8pro PianoBattery.cpp, commit 3365412e.
// Copyright (c) 2026 Leo Zhang. The OPLUS fields report the complete pack.
#include "PowerSource.h"
#include "PowerSourceMap.h"
#include <libkern/c++/OSString.h>
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>

class AppleSmartBatteryPack : public IOService {
    OSDeclareDefaultStructors(AppleSmartBatteryPack)
};
OSDefineMetaClassAndStructors(AppleSmartBatteryPack, IOService)

class AppleSmartBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(AppleSmartBattery)
    AppleSmartBatteryPack *pack = nullptr;
    erhaipower::Reserve reserveState;
    erhaipower::TelemetryFilter smoother;
    erhaipower::ReserveView reported = {true, false, false, 65535};
    void property(const char *name, OSObject *value) {
        const OSSymbol *key = OSSymbol::withCString(name);
        if (key && value) setPSProperty(key, value);
        OSSafeReleaseNULL(key);
    }
    void number(const char *name, int64_t value) {
        OSNumber *n = OSNumber::withNumber((uint64_t)value, 32);
        property(name, n);
        OSSafeReleaseNULL(n);
    }
    static void adapterNumber(OSDictionary *dict, const char *name, uint32_t value) {
        OSNumber *n = OSNumber::withNumber(value, 32);
        if (n) { dict->setObject(name, n); n->release(); }
    }
public:
    static uint32_t familyCode(erhaipower::AdapterKind k) {
        switch (k) {
        case erhaipower::AdapterKind::UsbHost: return kIOPSFamilyCodeUSBHost;
        case erhaipower::AdapterKind::UsbCdp: return kIOPSFamilyCodeUSBChargingPortDownstream;
        case erhaipower::AdapterKind::Dedicated:
        case erhaipower::AdapterKind::QuickCharge: return kIOPSFamilyCodeUSBChargingPortDedicated;
        case erhaipower::AdapterKind::Supervooc: return kIOPSFamilyCodeUSBCBrick;
        case erhaipower::AdapterKind::UsbPd:
        case erhaipower::AdapterKind::UsbPdPps: return kIOPSFamilyCodeUSBCPD;
        case erhaipower::AdapterKind::TypeC: return kIOPSFamilyCodeUSBCTypeC;
        case erhaipower::AdapterKind::None: default: return kIOPSFamilyCodeDisconnected;
        }
    }
    void adapter(const erhaipower::PowerValues &p) {
        OSDictionary *details = OSDictionary::withCapacity(10);
        if (!details) return;
        if (p.online) {
            adapterNumber(details, kIOPMPSAdapterDetailsFamilyKey, familyCode(p.adapterKind));
            adapterNumber(details, kIOPMPSAdapterDetailsVoltage, p.mv);
            adapterNumber(details, kIOPMPSAdapterDetailsAmperageKey, p.ma);
            adapterNumber(details, kIOPMPSAdapterDetailsWattsKey, p.watts);
            adapterNumber(details, kIOPMPSAdapterDetailsPMUConfigurationKey, p.ma);
            adapterNumber(details, kIOPMPSAdapterDetailsIDKey, 0);
            details->setObject("IsWireless", kOSBooleanFalse);
            const char *desc = erhaipower::adapterDescription(p.adapterKind);
            if (desc && desc[0]) {
                if (OSString *s = OSString::withCString(desc)) {
                    details->setObject(kIOPMPSAdapterDetailsDescriptionKey, s);
                    s->release();
                }
            }
            if (p.hvcCount) {
                if (OSArray *menu = OSArray::withCapacity(p.hvcCount)) {
                    for (unsigned i = 0; i < p.hvcCount; ++i) {
                        if (OSDictionary *entry = OSDictionary::withCapacity(3)) {
                            adapterNumber(entry, "Index", i);
                            adapterNumber(entry, "MaxCurrent", p.hvcMenu[i].maxMa);
                            adapterNumber(entry, "MaxVoltage", p.hvcMenu[i].maxMv);
                            menu->setObject(entry);
                            entry->release();
                        }
                    }
                    details->setObject("UsbHvcMenu", menu);
                    adapterNumber(details, "UsbHvcHvcIndex", p.hvcIndex);
                    menu->release();
                }
            }
        }
        property("AdapterContractKnown", p.contractKnown ? kOSBooleanTrue : kOSBooleanFalse);
        property(kIOPMPSAdapterDetailsKey, details);
        if (OSArray *raw = OSArray::withCapacity(p.online ? 1 : 0)) {
            if (p.online) raw->setObject(details);
            property("AppleRawAdapterDetails", raw);
            raw->release();
        }
        details->release();
    }
    void apply(const PbmState &b, const PianoChargeContract &c, const erhaipower::ChargeView &view, uint64_t now) {
        uint32_t wantPack = 0;
        if (!pack && PE_parse_boot_argn("erhai-battery-pack", &wantPack, sizeof(wantPack)) && wantPack == 1) {
            pack = OSTypeAlloc(AppleSmartBatteryPack);
            if (pack && pack->init() && pack->attach(this)) pack->registerService();
            else OSSafeReleaseNULL(pack);
        }
        const int32_t *v = b.value;
        auto p = erhaipower::mapPower(b, c, view, now);
        // Development only (never in the default boot-args): erhai-battery-percent=N reports N % in place of the
        // gauge, to test the low-battery path without draining the pack. Voltage, current and charge stay the gauge's.
        uint32_t testPercent = 0;
        if (PE_parse_boot_argn("erhai-battery-percent", &testPercent, sizeof(testPercent)) && testPercent <= 100) {
            p.percent = testPercent;
            number("TestPercent", testPercent);
        }
        const bool online = p.online;
        const int64_t net = -(int64_t)v[PbmCurrent];
        const bool charging = p.charging;
        const auto sm = smoother.update(p, now);
        p.toEmpty = sm.toEmpty;
        p.toFull = sm.toFull;
        setBatteryInstalled(v[PbmPresent] != 0);
        const auto r = erhaipower::reserve(reserveState, p, now);
        setExternalConnected(r.external);
        setExternalChargeCapable(online && ((pagani_bm_has(&b, PbmUsbCurrent) && v[PbmUsbCurrent] > 0)
            || (pagani_bm_has(&b, PbmUsbCurrentMax) && v[PbmUsbCurrentMax] > 0)
            || charging || (piano_contract_status_fresh(&c, now) && c.connected && c.sink)));
        setIsCharging(charging);
        setAtWarnLevel(r.warn);
        setAtCriticalLevel(r.critical);
        OSString *device = OSString::withCString("oplus-battmgr");
        OSString *manufacturer = OSString::withCString("OnePlus");
        property("DeviceName", device); property("Manufacturer", manufacturer);
        OSSafeReleaseNULL(device); OSSafeReleaseNULL(manufacturer);
        setCurrentCapacity((unsigned)p.percent);
        setMaxCapacity(100);
        setVoltage(v[PbmVoltage] / 1000);
        setAmperage(sm.avgMa);
        number("InstantAmperage", net / 1000);
        number(kIOPMPSInvalidWakeSecondsKey, 30);
        number("Temperature", v[PbmTemperature]);
        if (OSDictionary *batteryData = OSDictionary::withCapacity(11)) {
            adapterNumber(batteryData, "Temperature", (uint32_t)v[PbmTemperature]);
            adapterNumber(batteryData, "VirtualTemperature", (uint32_t)v[PbmTemperature]);
            adapterNumber(batteryData, "Voltage", (uint32_t)(v[PbmVoltage] / 1000));
            adapterNumber(batteryData, "StateOfCharge", (uint32_t)p.percent);
            adapterNumber(batteryData, "DesignCapacity", (uint32_t)(v[PbmDesign] / 1000));
            adapterNumber(batteryData, "FullChargeCapacity", (uint32_t)(v[PbmFull] / 1000));
            adapterNumber(batteryData, "RemainingCapacity", (uint32_t)(v[PbmChargeCounter] / 1000));
            adapterNumber(batteryData, "NominalChargeCapacity", (uint32_t)(v[PbmFull] / 1000));
            adapterNumber(batteryData, "AppleRawCurrentCapacity", (uint32_t)(v[PbmChargeCounter] / 1000));
            adapterNumber(batteryData, "AppleRawMaxCapacity", (uint32_t)(v[PbmFull] / 1000));
            adapterNumber(batteryData, "AvgTimeToEmpty", p.toEmpty);
            property("BatteryData", batteryData);
            if (pack) {
                pack->setProperty("BatteryData", batteryData);
                pack->setProperty("Temperature", (uint64_t)v[PbmTemperature], 32);
            }
            batteryData->release();
        }
        number("DesignCapacity", v[PbmDesign] / 1000);
        number("AppleRawCurrentCapacity", v[PbmChargeCounter] / 1000);
        number("AppleRawMaxCapacity", v[PbmFull] / 1000);
        number("NominalChargeCapacity", v[PbmFull] / 1000);
        if (pagani_bm_has(&b, PbmCycles) && v[PbmCycles] >= 0) setCycleCount(v[PbmCycles]);
        number("AvgTimeToFull", p.toFull);
        number("AvgTimeToEmpty", p.toEmpty);
        setTimeRemaining(r.remaining);
        property("FullyCharged", p.full ? kOSBooleanTrue : kOSBooleanFalse);
        property("AppleRawExternalConnected", online ? kOSBooleanTrue : kOSBooleanFalse);
        property("built-in", kOSBooleanTrue);
        property("TelemetryValid", kOSBooleanTrue);
        adapter(p);
        clock_sec_t sec; clock_usec_t usec;
        clock_get_calendar_microtime(&sec, &usec);
        if (sec > 0) number("UpdateTime", sec);
        if (r.external != reported.external || r.critical != reported.critical)
            IOLog("ErhaiPower: battery %lld%%, %d mA: %s%s\n", p.percent, p.amperageMa,
                  r.external ? "external power" : online ? "on battery, the source does not carry the load" : "on battery",
                  r.critical ? ", critical: emergency sleep" : "");
        reported = r;
        // As AppleSmartBattery does on every poll at the critical level: IOPMrootDomain drops the repeats.
        if (r.critical)
            if (IOPMrootDomain *root = getPMRootDomain()) root->receivePowerNotification(kIOPMPowerEmergency);
    }
    void stale() {
        smoother = {};
        property("TelemetryValid", kOSBooleanFalse);
        adapter({});
        updateStatus();
    }
};
OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource)

namespace erhaipower {
static AppleSmartBattery *published;

void invalidate() { if (published) published->stale(); }

bool publish(IOService *owner, const PbmState &b, const PianoChargeContract &c, const ChargeView &view, uint64_t now) {
    const int fields[] = {PbmStatus, PbmPresent, PbmCapacity, PbmVoltage, PbmCurrent, PbmTemperature,
                          PbmChargeCounter, PbmDesign, PbmFull, PbmUsbOnline};
    for (int field : fields) if (!pagani_bm_has(&b, field)) return false;
    if (!mapPower(b, c, view, now).valid) return false;
    if (published) {
        published->apply(b, c, view, now);
        published->updateStatus();
        return true;
    }
    AppleSmartBattery *battery = OSTypeAlloc(AppleSmartBattery);
    if (!battery || !battery->init()) { OSSafeReleaseNULL(battery); return false; }
    if (!battery->attach(owner)) { battery->release(); return false; }
    battery->apply(b, c, view, now);
    battery->updateStatus();
    published = battery;
    battery->registerService();
    return true;
}
}
