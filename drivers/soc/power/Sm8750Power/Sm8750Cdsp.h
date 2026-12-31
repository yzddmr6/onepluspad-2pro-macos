// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "ErhaiCdspBoard.h"
#include "QcomGlink.h"
#include "QcomSmp2p.h"
#include "QcomMdt.h"

// Linux-sm8750 v7.2.6 sm8750.dtsi:5826-5876 and qcom_q6v5_pas.c:1567-1583.
// The ErhaiAdsp worker owns this edge. No IRQ callback touches its state.
static_assert(ERHAI_CDSP_PAS == 18 && ERHAI_CDSP_DTB_PAS == 37, "unexpected PAS owner");
static_assert(ERHAI_CDSP_IMAGE_BASE + ERHAI_CDSP_IMAGE_SIZE <= ERHAI_CDSP_DTB_BASE,
              "overlapping compute firmware");
struct Sm8750Cdsp {
    struct Region {
        uint32_t pas;
        uint64_t base, size;
        bool fits(const QcomMdtImage &mdt) const {
            if (!size || (base | size) & 4095 || base + size < base ||
                !mdt.count || mdt.count > QCOM_MDT_MAX_SEGMENTS ||
                !qcom_mdt_span(&mdt) || qcom_mdt_span(&mdt) > size) return false;
            bool any = false;
            for (unsigned i = 0; i < mdt.count; ++i) {
                uint64_t at;
                if (!mdt.segment[i].load) continue;
                if (qcom_mdt_place(&mdt, i, base, size, &at)) return false;
                any = true;
            }
            return any;
        }
    };
    static constexpr Region dtb() { return {ERHAI_CDSP_DTB_PAS, ERHAI_CDSP_DTB_BASE, ERHAI_CDSP_DTB_SIZE}; }
    static constexpr Region image() { return {ERHAI_CDSP_PAS, ERHAI_CDSP_IMAGE_BASE, ERHAI_CDSP_IMAGE_SIZE}; }
    struct ProxyRail {
        const char *name;
        bool preserveOnDrop;
    };
    // Shared global rails such as mxc.lvl (also voted by VPU/Camera/Display on DRV-2)
    // must never be zeroed on CDSP handover or error teardown (see NOTICE).
    static constexpr ProxyRail kProxyRails[3] = {
        {"cx.lvl", false},
        {"mxc.lvl", true},
        {"nsp.lvl", false},
    };
    static_assert(kProxyRails[1].preserveOnDrop, "mxc.lvl must be preserved on drop");
    // Linux drivers/interconnect/qcom/sm8750.c (qxm_nsp -> CO0, enable_mask=0x1),
    // sm8750.dtsi (clocks = <&rpmhcc RPMH_CXO_CLK>), and qcom_q6v5_pas.c
    // sm8650_cdsp_resource (crash_reason_smem=601, region_assign_shared=true, VMID_CDSP=0x1e).
    static constexpr const char *kAuxClockName = "xo.lvl";
    static constexpr const char *kAuxBcmName = "CO0";
    static constexpr uint32_t kAuxBcmOn = 0x60000001u;   // COMMIT | VALID | enable_mask(1)
    static constexpr uint32_t kAuxBcmOff = 0x40000000u;  // COMMIT only (VALID=0)
    static constexpr uint16_t kCrashReasonSmemItem = 601u;
    static constexpr uint32_t kVmidHlos = 0x3u;
    static constexpr uint32_t kVmidCdsp = 0x1eu;
    static constexpr uint32_t kPermRw = 0x6u;
    static constexpr uint32_t kPermRwx = 0x7u;
    enum BringupMode : uint32_t { BringupDisabled = 0, BringupBootTime = 1, BringupOnDemand = 2 };
    static constexpr bool shouldStart(BringupMode mode, bool hasClientRequest, bool verified) {
        if (!verified) return false;
        if (mode == BringupBootTime) return true;
        if (mode == BringupOnDemand) return hasClientRequest;
        return false;
    }
    enum State { Off, Starting, Waiting, Negotiating, Online, Stopping, Stopped, Fault, Quarantined };
    State state;
    uint64_t generation;
    bool ownDtb, ownImage, proxy, auxHeld, handed;
    bool ack, crashed;
    static constexpr uint32_t stopBit = 1u << ERHAI_CDSP_STOP_BIT;
    static constexpr uint32_t ackBit = 1u << ERHAI_CDSP_STOP_ACK_BIT;
    QcomSmp2p signals;
    QcomGlink link;
    QcomGlinkChannel *channel;
    uint8_t *rxStorage;
    uint32_t rxIntentSize, rxIntentCount;
    QcomGlinkClient rxClient;
    void *rxContext;

    template<class Owner> void stop(Owner &owner, bool fault) {
        if (state == Off || state == Fault || state == Stopped || state == Quarantined) return;
        state = Quarantined;
        owner.mask();
        if (ownImage && !owner.shutdown(image().pas)) return;
        ownImage = false;
        if (ownDtb && !owner.shutdown(dtb().pas)) return;
        ownDtb = false;
        if (auxHeld && !owner.dropAux()) return;
        auxHeld = false;
        if (proxy && !owner.drop()) return;
        proxy = false;
        if (!owner.unload()) return;
        state = fault ? Fault : Stopped;
    }

    // A new handshake must not inherit the old channel, ACK or handover.
    bool rearm() {
        if (state != Stopped || ownDtb || ownImage || proxy || auxHeld) return false;
        state = Off;
        handed = ack = crashed = false;
        channel = nullptr;
        return true;
    }

    // Rearm strictly after an SSR fault whose PAS 18/37 shutdown and proxy drops completed.
    // Preserves generation so the next Online transition strictly increments it.
    bool rearmForSsr() {
        if (state != Fault || ownDtb || ownImage || proxy || auxHeld) return false;
        state = Off;
        handed = ack = crashed = false;
        channel = nullptr;
        signals = {};
        link = {};
        return true;
    }

    template<class Owner> bool boot(Owner &owner, bool verified) {
        if (!verified || state != Off || !owner.available()) return false;
        state = Starting;
        bool ok = owner.open() && dtb().fits(owner.dtb.mdt) && image().fits(owner.main.mdt);
        if (ok) {
            proxy = true;
            ok = owner.acquire();
            if (ok) {
                auxHeld = true;
                ok = owner.acquireAux();
            }
            if (ok) {
                ok = owner.prepare(signals) &&
                     owner.start(owner.dtb, dtb(), ownDtb) && owner.start(owner.main, image(), ownImage);
            }
        }
        if (!ok) stop(owner, true);
        else state = Waiting;
        if (state != Quarantined) owner.close();
        return ok;
    }

    // qcom_q6v5_pas.c:334 and qcom_glink_native.c:1260-1265. Give the
    // whole OPEN exchange one bounded interval, including VERSION and handover.
    template<class Owner> void handshake(Owner &owner) {
        const State phases[] = {Waiting, Negotiating};
        for (State phase : phases) {
            if (state != phase) continue;
            owner.wait(5000, [&] {
                if (owner.sleeping()) return true;
                service(owner);
                return state != phase;
            });
            if (owner.sleeping()) return;
            if (state == phase) stop(owner, true);
        }
    }

    // qcom_q6v5.c:198-215. A previous ACK cannot satisfy a new request.
    // On a lost ACK we still shut PAS down but do not automatically reboot.
    template<class Owner> void suspend(Owner &owner) {
        if (state != Online && state != Waiting && state != Negotiating) return;
        if (qcom_smp2p_check_in(signals.in, signals.local_pid, signals.remote_pid)) return stop(owner, true);
        int index = signals.in ? qcom_smp2p_find_in(&signals, "slave-kernel") : -1;
        if (index < 0 || (qcom_smp2p_in_value(&signals, index) & (ackBit | 1u))) return stop(owner, true);
        state = Stopping;
        if (!qcom_smp2p_update(&signals, 0, stopBit, stopBit)) return stop(owner, true);
        owner.kick();
        owner.wait(5000, [&] {
            service(owner);
            return ack || crashed;
        });
        if (qcom_smp2p_update(&signals, 0, stopBit, 0)) owner.kick();
        stop(owner, !ack || crashed);
    }

    template<class Owner> void service(Owner &owner) {
        if (state != Waiting && state != Negotiating && state != Online && state != Stopping) return;
        if (!signals.in) signals.in = owner.inbound();
        if (!signals.in && state == Waiting) return;
        uint32_t value, changed;
        if (qcom_smp2p_service(&signals, "slave-kernel", &value, &changed)) owner.kick();
        if (state == Stopping) {
            crashed |= (value & 1) || signals.ssr_acked;
            ack |= (value & changed & ackBit) != 0;
            return;
        }
        // fatal wins over coincident ready/handover. Never reconnect across a restart.
        if ((value & 1) || signals.ssr_acked || (!(value & 2) && state != Waiting)) return stop(owner, true);
        if ((value & 4) && !handed) {
            const bool dropAuxOk = !auxHeld || owner.dropAux();
            auxHeld = false;
            proxy = false;
            if (!dropAuxOk || !owner.drop()) {
                stop(owner, true);
                state = Quarantined;
                return;
            }
            handed = true;
        }
        if (!(value & 2)) return;
        if (state == Waiting) {
            if (!owner.connect(link)) return stop(owner, true);
            link.require_v1 = 1;
            channel = qcom_glink_channel(&link, ERHAI_CDSP_CHANNEL, rxIntentSize, rxIntentCount,
                                         rxStorage, &rxClient, rxContext, 1);
            if (!channel) return stop(owner, true);
            state = Negotiating;
        }
        if (!link.rx.data) owner.receive(link);
        if (*link.tx.tail >= link.tx.length || (*link.tx.tail & 7) ||
            (link.rx.data && (*link.rx.head >= link.rx.length || (*link.rx.head & 7)))) return stop(owner, true);
        if (qcom_glink_poll(&link) < 0 || (state == Online && !channel->up)) return stop(owner, true);
        if (state != Online && handed && link.version_agreed && channel->up) {
            state = Online;
            ++generation;
        }
    }

    int send(const void *data, uint32_t bytes) {
        if (state != Online || !channel || !channel->up || !link.version_agreed) return QcomGlinkNotOpen;
        if (bytes > link.tx.length / 2) return QcomGlinkTooBig;
        return qcom_glink_send(&link, channel, data, bytes);
    }
};
