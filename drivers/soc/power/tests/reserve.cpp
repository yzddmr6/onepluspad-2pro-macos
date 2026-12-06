// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the battery reports to macOS's low-battery policy (PowerValues.h reserve()), sample by sample. Build:
// c++ -std=c++17 -fsanitize=address,undefined -I.. reserve.cpp
#include "PowerValues.h"
#include <assert.h>
#include <stdio.h>
using namespace erhaipower;

struct Run {
    Reserve r;
    uint64_t now = 1000;
    ReserveView v{};
    // One sample every 5 s, as the battery manager cycles while the system is awake.
    ReserveView at(int percent, int ma, bool online, bool charging, uint64_t forMs = 0) {
        PowerValues p = {};
        p.percent = percent; p.amperageMa = ma; p.online = online; p.charging = charging;
        p.toEmpty = 40; p.toFull = 90;
        const uint64_t end = now + forMs;
        do { v = reserve(r, p, now); now += 5000; } while (now <= end);
        return v;
    }
};

static void onBattery() {
    Run t;
    auto v = t.at(11, -900, false, false);
    assert(!v.external && !v.warn && !v.critical && v.remaining == 40);
    v = t.at(10, -900, false, false);
    assert(!v.external && v.warn && !v.critical);
    v = t.at(3, -900, false, false);
    assert(v.warn && !v.critical);
    v = t.at(2, -900, false, false);   // no settling time on the battery alone
    assert(v.warn && v.critical);
    v = t.at(0, -900, false, false);
    assert(v.critical);
    puts("on battery: warned at 10 %, critical at 2 % at once");
}

static void weakSource() {
    Run t;
    // A computer port under a heavy load: online, the battery discharges, nothing charges it.
    auto v = t.at(50, -1500, true, false, 600000);
    assert(v.external && !v.warn && !v.critical && v.remaining == 65535);   // a Mac on a weak adapter: still "AC"
    v = t.at(10, -1500, true, false);
    assert(!v.external && v.warn);          // it has drained for minutes: on the battery at the first warning
    t = Run();
    v = t.at(10, -1500, true, false, 25000);
    assert(v.external && !v.warn);          // under 30 s of drain, still the source's
    v = t.at(10, -1500, true, false, 5000);
    assert(!v.external && v.warn && !v.critical && v.remaining == 40);   // on the battery: powerd warns
    v = t.at(9, -50, true, false);          // a lighter load that the source still does not carry
    assert(!v.external && v.warn);
    v = t.at(9, 0, true, false);            // the source carries it, nothing charges: stays on the battery until it charges
    assert(!v.external && v.warn && !v.critical);
    v = t.at(3, -1500, true, false, 30000);
    assert(!v.external && v.warn && !v.critical);
    v = t.at(2, -1500, true, false);
    assert(!v.external && v.critical);      // critical on a weak source too
    v = t.at(3, 400, true, true);           // a load light enough to charge: the source powers the system again
    assert(v.external && !v.warn && !v.critical && v.remaining == 90);
    v = t.at(3, -400, true, false, 25000);
    assert(v.external);
    puts("weak source: AC above 10 %, on the battery after 30 s of drain at 10 %, critical at 2 %");
}

static void plugAtCritical() {
    Run t;
    auto v = t.at(1, -900, false, false);
    assert(v.critical);
    // A charger negotiating: online, discharging for a few samples, then charging.
    v = t.at(1, -900, true, false, 15000);
    assert(v.external && !v.critical);
    v = t.at(1, 1200, true, true, 60000);
    assert(v.external && !v.critical && !v.warn);
    // A source too weak for the load: critical again once the drain has settled.
    t = Run();
    v = t.at(1, -900, true, false, 25000);
    assert(!v.critical);
    v = t.at(1, -900, true, false, 5000);
    assert(v.critical && !v.external);
    v = t.at(1, -900, false, false);       // unplugged
    assert(v.critical && !v.external);
    puts("plugged at 1 %: a charger clears critical, a weak source keeps it after 30 s");
}

static void adapterClassificationAndHvc() {
    assert(classifyAdapter(false, false, false, false, false, false, 1) == AdapterKind::None);
    assert(classifyAdapter(true, true, true, false, false, true, 0) == AdapterKind::UsbPdPps);
    assert(classifyAdapter(true, true, false, false, false, false, 2) == AdapterKind::Supervooc);
    assert(classifyAdapter(true, false, false, true, true, false, 0x80) == AdapterKind::QuickCharge);
    assert(classifyAdapter(true, false, false, true, false, true, 0) == AdapterKind::UsbPd);
    assert(classifyAdapter(true, false, false, false, false, true, 1) == AdapterKind::UsbPd);
    assert(classifyAdapter(true, false, false, false, false, false, 1) == AdapterKind::UsbHost);
    assert(classifyAdapter(true, false, false, false, false, false, 3) == AdapterKind::UsbCdp);
    assert(classifyAdapter(true, false, false, false, false, false, 2) == AdapterKind::Dedicated);
    assert(classifyAdapter(true, false, false, false, false, false, 5) == AdapterKind::TypeC);

    // Fixed 5V/3A, Fixed 9V/3A, Fixed 20V/3.25A, PPS 3.3-11V/5A.
    const uint32_t pdos[] = {
        (100u << 10) | 300u,
        (180u << 10) | 300u,
        (400u << 10) | 325u,
        (0xcu << 28) | (110u << 17) | (33u << 8) | 100u,
    };
    UsbHvcEntry menu[kMaxHvcEntries]{};
    uint32_t idx = 99;
    const unsigned n = decodeUsbHvcMenu(pdos, 4, menu, 3, &idx);
    assert(n == 4 && idx == 2);
    assert(menu[0].maxMv == 5000 && menu[0].maxMa == 3000);
    assert(menu[1].maxMv == 9000 && menu[1].maxMa == 3000);
    assert(menu[2].maxMv == 20000 && menu[2].maxMa == 3250);
    assert(menu[3].maxMv == 11000 && menu[3].maxMa == 5000);
    // Skipped Battery Supply PDO (01b) before selected Fixed 9V (object 3) must yield compressed index 1.
    const uint32_t withBattery[] = {
        (100u << 10) | 300u,
        (1u << 30) | (180u << 20) | (100u << 10) | 100u,
        (180u << 10) | 300u,
        (300u << 10) | 300u,
    };
    assert(decodeUsbHvcMenu(withBattery, 4, menu, 3, &idx) == 3 && idx == 1);
    assert(menu[1].maxMv == 9000 && menu[1].maxMa == 3000);
    assert(decodeUsbHvcMenu(withBattery, 4, menu, 2, &idx) == 3 && idx == 0);
    assert(decodeUsbHvcMenu(nullptr, 4, menu, 1, &idx) == 0 && idx == 0);
    puts("adapter classification and USB HVC PDO menu PASS");
}

static void firmwareTimeRemaining() {
    assert(firmwareMinutes(false, 21600) == 65535);
    assert(firmwareMinutes(true, -1) == 65535);
    assert(firmwareMinutes(true, 0) == 65535);
    assert(firmwareMinutes(true, 1) == 1);
    assert(firmwareMinutes(true, 29) == 1);
    assert(firmwareMinutes(true, 30) == 1);
    assert(firmwareMinutes(true, 90) == 2);
    assert(firmwareMinutes(true, 21600) == 360);
    assert(firmwareMinutes(true, 65534 * 60) == 65534);
    assert(firmwareMinutes(true, 0x7fffffff) == 65534);
    puts("firmware time remaining conversion PASS");
}

int main() {
    onBattery();
    weakSource();
    plugAtCritical();
    adapterClassificationAndHvc();
    firmwareTimeRemaining();
    return 0;
}
