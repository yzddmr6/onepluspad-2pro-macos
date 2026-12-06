// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "BatteryWire.h"
#include "ChargeContract.h"
#include "PowerValues.h"
namespace erhaipower {
inline PowerValues mapPower(const PbmState &b, const PianoChargeContract &c, const ChargeView &view, uint64_t now) {
    const int32_t *v = b.value;
    PowerValues p = {};
    p.percent = (int64_t(v[PbmCapacity]) + 50) / 100;
    p.fullMah = v[PbmFull] / 1000; p.designMah = v[PbmDesign] / 1000;
    p.rawMah = v[PbmChargeCounter] / 1000; p.voltageMv = v[PbmVoltage] / 1000;
    p.valid = p.percent >= 0 && p.percent <= 100 && p.fullMah >= 4000 && p.fullMah <= 20000 &&
        p.designMah >= 4000 && p.designMah <= 20000 && p.rawMah >= 0 &&
        p.rawMah <= p.fullMah + p.fullMah / 20 && p.voltageMv >= 2500 && p.voltageMv <= 5000;
    p.online = view.modelKnown ? view.online : v[PbmUsbOnline] != 0;
    p.pump = p.online && view.pump;
    p.amperageMa = int(-int64_t(v[PbmCurrent]) / 1000);
    p.full = p.online && (view.supervised ? view.full : v[PbmStatus] == 4 || p.percent >= 100);
    p.charging = p.online && !p.full && view.enabled && (view.holding ||
        (-int64_t(v[PbmCurrent]) > 0 && (view.supervised || view.pump || v[PbmStatus] == 1)));
    p.qbgToEmptySec = pagani_bm_has(&b, PbmTimeToEmpty) ? v[PbmTimeToEmpty] : -1;
    p.qbgToFullSec = pagani_bm_has(&b, PbmTimeToFull) ? v[PbmTimeToFull] : -1;
    p.toEmpty = p.amperageMa < 0 ? minutes(p.rawMah, -int64_t(p.amperageMa)) : 65535;
    p.toFull = p.charging && p.fullMah > p.rawMah ? minutes(p.fullMah - p.rawMah, p.amperageMa) : 65535;
    p.contractKnown = p.online && piano_contract_fresh(&c, now);
    p.adapterKind = classifyAdapter(p.online, view.pump, view.pps, view.raised, view.qc,
        p.contractKnown && c.pd, pagani_bm_has(&b, PbmUsbAdapter) ? uint32_t(v[PbmUsbAdapter]) : 0u);
    if (p.online && c.pdos) {
        p.hvcCount = decodeUsbHvcMenu(c.source_pdo, c.pdos, p.hvcMenu);
        p.hvcIndex = c.object > 0 && c.object <= p.hvcCount ? c.object - 1 : 0;
    }
    if (p.online && view.pump && view.pumpMv && view.pumpMa) {
        p.mv = view.pumpMv; p.ma = view.pumpMa;
        p.watts = view.pumpW ? view.pumpW : (uint64_t(p.mv) * p.ma + 500000ULL) / 1000000ULL;
    } else if (p.online && view.raised) {
        p.mv = view.mv; p.ma = view.ma;
        p.watts = (uint64_t(p.mv) * p.ma + 500000ULL) / 1000000ULL;
    } else if (p.online) {
        p.mv = p.contractKnown && c.mv > 0 ? c.mv : v[PbmUsbVoltage] >= 3500000 ? v[PbmUsbVoltage] / 1000 : 5000;
        p.ma = p.contractKnown && c.ma > 0 ? c.ma : v[PbmUsbCurrentMax] > 0 ? v[PbmUsbCurrentMax] / 1000 :
            v[PbmUsbInputLimit] > 0 ? v[PbmUsbInputLimit] / 1000 : 500;
        p.watts = (uint64_t(p.mv) * p.ma + 500000ULL) / 1000000ULL;
    }
    return p;
}
}
