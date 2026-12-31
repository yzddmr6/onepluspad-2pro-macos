// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#if defined(KERNEL) || defined(KERNEL_PRIVATE)
#include <sys/errno.h>
#else
#include <errno.h>
#endif
#include <stdint.h>
#include "../smmu/Sm8750Dsp/CdspStage1.h"
#include "FastRpcAbi.h"
#include "FastRpcDspQueue.h"
#include "FastRpcSession.h"

namespace fastrpc {

// Host-testable core for Sm8750FastRpcUserClient.
// Composes FastRpcSession (wire framing, ctx generation, INIT_RELEASE draining)
// with cdsp::Stage1 (32-bit IOVA, page pinning, TLB sync quarantine).
//
// Invariants:
// - No mapping is unmapped while referenced by an in-flight invoke or active unsigned PD.
// - clientDied() blocks all new operations, dispatches INIT_RELEASE on a dedicated
//   control lease, and retains all pinned Stage-1 pages until either full drain
//   succeeds or remoteStopped() confirms PAS shutdown.
template<class Transport, class SmmuBackend, unsigned MaxMappings, unsigned MaxPending>
class UserClientCore {
    static_assert(MaxMappings > 0 && MaxMappings <= 256, "invalid mapping capacity");
    static_assert(MaxPending > 0 && MaxPending < 255, "invalid pending capacity");

    using Domain = cdsp::Stage1<SmmuBackend, MaxMappings>;

    enum State : uint8_t { Closed = 0, Open = 1, Attached = 2, Dying = 3, Quarantined = 4 };

    struct MapRecord {
        bool inUse = false;
        uint32_t mapId = 0;
        uint64_t userVa = 0;
        uint64_t alignedBytes = 0;
        uint32_t flags = 0;
        uint32_t activeRefs = 0;
        uint8_t *page = nullptr;
        typename Domain::Mapping mapping{};
    };

    struct InflightRecord {
        bool inUse = false;
        uint32_t ctrlSlot = 0;
        uint32_t refCount = 0;
        uint32_t refSlots[SM8750_FASTRPC_MAX_ARGS]{};
        FastRpcLease lease{};
    };

    State state = Closed;
    bool entitled = false;
    bool cdspOnline = false;
    bool unsignedPd = false;
    uint32_t computeCb = 0;
    uint32_t clientId = 0;
    uint32_t shellSlot = UINT32_MAX;
    uint32_t nextMapId = 1;
    uint32_t vtcmReserved = 0;
    uint64_t mappedBytes = 0;
    uint64_t generation = 0;
    uint64_t maxMapBytes = 256ull * 1024ull * 1024ull;

    Domain &stage1;
    FastRpcSession<MaxPending> session{};
    DspQueue<MaxPending, MaxPending * 2> dspQueue{};
    MapRecord maps[MaxMappings]{};
    InflightRecord inflight[MaxPending]{};
    FastRpcLease releaseLease{};

    int findMapSlot(uint32_t mapId) const {
        if (!mapId) return -1;
        for (unsigned i = 0; i < MaxMappings; ++i) {
            if (maps[i].inUse && maps[i].mapId == mapId) return int(i);
        }
        return -1;
    }

    int allocMapSlot() const {
        for (unsigned i = 0; i < MaxMappings; ++i) {
            if (!maps[i].inUse) return int(i);
        }
        return -1;
    }

    int allocInflightSlot() const {
        for (unsigned i = 0; i < MaxPending; ++i) {
            if (!inflight[i].inUse) return int(i);
        }
        return -1;
    }

    uint32_t countActiveMappings() const {
        uint32_t n = 0;
        for (const auto &m : maps) if (m.inUse) ++n;
        return n;
    }

    uint32_t countActiveInvokes() const {
        uint32_t n = 0;
        for (const auto &r : inflight) if (r.inUse) ++n;
        return n;
    }

    void releaseInflightRefs(InflightRecord &rec) {
        if (rec.ctrlSlot < MaxMappings && maps[rec.ctrlSlot].activeRefs) {
            --maps[rec.ctrlSlot].activeRefs;
        }
        for (uint32_t i = 0; i < rec.refCount; ++i) {
            const uint32_t idx = rec.refSlots[i];
            if (idx < MaxMappings && maps[idx].activeRefs) {
                --maps[idx].activeRefs;
            }
        }
        rec = {};
    }

    void reclaimDrainedMappings() {
        if (shellSlot < MaxMappings && maps[shellSlot].activeRefs) {
            --maps[shellSlot].activeRefs;
        }
        shellSlot = UINT32_MAX;
        unsignedPd = false;
        for (auto &m : maps) {
            if (!m.inUse) continue;
            if (!stage1.unmap(m.mapping)) {
                state = Quarantined;
                return;
            }
            mappedBytes -= m.alignedBytes;
            m = {};
        }
        state = Closed;
    }

public:
    explicit UserClientCore(Domain &smmuDomain) : stage1(smmuDomain) {}
    UserClientCore(const UserClientCore &) = delete;
    UserClientCore &operator=(const UserClientCore &) = delete;

    void setCdspOnline(bool online) { cdspOnline = online; }

    int open(bool isEntitled, uint32_t cb, uint64_t endpointGen) {
        if (state != Closed) return EBUSY;
        if (!isEntitled) return EPERM;
        if (!cdsp::selectable(cb) || !endpointGen) return EINVAL;
        if (!dspQueue.reset(endpointGen)) return EINVAL;
        entitled = true;
        computeCb = cb;
        generation = endpointGen;
        state = Open;
        return 0;
    }

    int getDspInfo(Sm8750FastRpcDspInfo &out) const {
        if (state == Closed) return ENXIO;
        out = {};
        out.abiVersion = SM8750_FASTRPC_ABI_VERSION;
        out.cdspOnline = cdspOnline ? 1u : 0u;
        out.computeCb = computeCb;
        out.dspArch = SM8750_FASTRPC_DSP_ARCH_V79;
        out.hvxUnits = 4u;
        out.hmxAvailable = 1u;
        out.vtcmBytes = 8u * 1024u * 1024u;
        out.maxMappings = MaxMappings;
        out.maxPending = MaxPending;
        out.activeMappings = countActiveMappings();
        out.activeInvokes = countActiveInvokes();
        out.quarantined = (state == Quarantined || stage1.quarantined()) ? 1u : 0u;
        out.mappedBytes = mappedBytes;
        return 0;
    }

    int initAttach(const Sm8750FastRpcInitAttachIn &in, uint32_t assignedClientId,
                   bool fullEcho, Sm8750FastRpcInitAttachOut &out) {
        if (!entitled) return EPERM;
        if (state != Open) return (state == Attached) ? EALREADY : ENXIO;
        if (!cdspOnline) return ENODEV;
        if (in.domain > 15u || in.reserved != 0u || in.flags != 0u) return EINVAL;
        if (in.computeCb != 0u && in.computeCb != computeCb) return EINVAL;
        if (!session.attached(generation, assignedClientId, in.domain, computeCb, fullEcho))
            return EIO;
        clientId = assignedClientId;
        unsignedPd = false;
        state = Attached;
        out = {clientId, computeCb, 0, 0};
        return 0;
    }

    int initCreateUnsigned(const Sm8750FastRpcInitCreateUnsignedIn &in, uint32_t assignedClientId,
                           bool fullEcho, Sm8750FastRpcInitCreateUnsignedOut &out) {
        if (!entitled) return EPERM;
        if (state != Open) return (state == Attached) ? EALREADY : ENXIO;
        if (!cdspOnline) return ENODEV;
        if (in.domain > 15u || !(in.attrs & SM8750_FASTRPC_ATTR_UNSIGNED_MODULE)) return EINVAL;
        if (in.computeCb != 0u && in.computeCb != computeCb) return EINVAL;
        if (!in.shellBytes || in.shellBytes > maxMapBytes) return EINVAL;
        const int idx = findMapSlot(in.shellMapId);
        if (idx < 0) return ENOENT;
        MapRecord &shell = maps[idx];
        if (!(shell.flags & (SM8750_FASTRPC_MAP_EXEC_SHELL | SM8750_FASTRPC_MAP_READ)))
            return EACCES;
        if (in.shellBytes > shell.alignedBytes) return EINVAL;
        if (!session.attached(generation, assignedClientId, in.domain, computeCb, fullEcho))
            return EIO;
        ++shell.activeRefs;
        shellSlot = uint32_t(idx);
        clientId = assignedClientId;
        unsignedPd = true;
        state = Attached;
        out = {clientId, computeCb, 0, 0};
        return 0;
    }

    int memMap(const Sm8750FastRpcMemMapIn &in, const uint64_t *physPages, unsigned pageCount,
               uint8_t *ctrlPage, Sm8750FastRpcMemMapOut &out) {
        if (!entitled) return EPERM;
        if (state != Open && state != Attached) return ENXIO;
        if (stage1.quarantined()) { state = Quarantined; return EIO; }
        if (!in.userVa || !in.length || in.reserved != 0u || !physPages || !pageCount) return EINVAL;
        if (in.flags == 0u || (in.flags & ~SM8750_FASTRPC_MAP_VALID_MASK) != 0u) return EINVAL;
        if (in.length > maxMapBytes || in.userVa > UINT64_MAX - in.length) return EINVAL;
        const uint64_t aligned = (in.length + 4095ull) & ~4095ull;
        if (!aligned || aligned / 4096ull != pageCount) return EINVAL;
        const int slot = allocMapSlot();
        if (slot < 0) return ENOMEM;
        typename Domain::Mapping mapping{};
        if (!stage1.map(physPages, pageCount, mapping)) {
            if (stage1.quarantined()) state = Quarantined;
            return EIO;
        }
        MapRecord &m = maps[slot];
        m.inUse = true;
        m.mapId = nextMapId++;
        m.userVa = in.userVa;
        m.alignedBytes = aligned;
        m.flags = in.flags;
        m.activeRefs = 0;
        m.page = ctrlPage;
        m.mapping = mapping;
        mappedBytes += aligned;
        out = {m.mapId, mapping.iova, (uint64_t(computeCb) << 32) | mapping.iova, aligned};
        return 0;
    }

    int memUnmap(const Sm8750FastRpcMemUnmapIn &in) {
        if (!entitled) return EPERM;
        if (state != Open && state != Attached) return ENXIO;
        if (in.reserved != 0u || !in.mapId) return EINVAL;
        const int idx = findMapSlot(in.mapId);
        if (idx < 0) return ENOENT;
        MapRecord &m = maps[idx];
        if (m.activeRefs > 0u) return EBUSY;
        if (!stage1.unmap(m.mapping)) {
            if (stage1.quarantined()) state = Quarantined;
            return EIO;
        }
        mappedBytes -= m.alignedBytes;
        m = {};
        return 0;
    }

    int invoke(Transport &tx, const Sm8750FastRpcInvokeIn &in) {
        if (!entitled) return EPERM;
        if (state != Attached) return (state == Open) ? ENOTCONN : ENXIO;
        if (!cdspOnline) return ENODEV;
        if (stage1.quarantined()) { state = Quarantined; return EIO; }
        if (in.handle == 1u || (in.sc & 0xffu) != 0u || in.flags != 0u) return EINVAL;
        const uint32_t inBufs = (in.sc >> 16) & 0xffu;
        const uint32_t outBufs = (in.sc >> 8) & 0xffu;
        if (in.argCount > SM8750_FASTRPC_MAX_ARGS || in.argCount != inBufs + outBufs) return EINVAL;

        const int ctrlIdx = findMapSlot(in.ctrlMapId);
        if (ctrlIdx < 0) return ENOENT;
        MapRecord &ctrl = maps[ctrlIdx];
        if (!(ctrl.flags & SM8750_FASTRPC_MAP_WRITE) || !ctrl.page || ctrl.alignedBytes < FrpcPage)
            return EACCES;

        const int infIdx = allocInflightSlot();
        if (infIdx < 0) return EAGAIN;

        FrpcArg wireArgs[SM8750_FASTRPC_MAX_ARGS]{};
        uint32_t refSlots[SM8750_FASTRPC_MAX_ARGS]{};
        for (uint32_t i = 0; i < in.argCount; ++i) {
            const auto &a = in.args[i];
            if (a.flags != 0u) return EINVAL;
            const int midx = findMapSlot(a.mapId);
            if (midx < 0) return ENOENT;
            const MapRecord &m = maps[midx];
            if (i >= inBufs && !(m.flags & SM8750_FASTRPC_MAP_WRITE)) return EACCES;
            if (a.offset > m.alignedBytes || a.length > m.alignedBytes - a.offset) return EINVAL;
            // Buffer-only metadata encodes offsets relative to ctrl arena when sharing the arena,
            // or zero-length markers for empty arguments.
            if (a.mapId != in.ctrlMapId && a.length != 0u) return EINVAL;
            wireArgs[i] = {a.offset, a.length};
            refSlots[i] = uint32_t(midx);
        }

        InflightRecord &rec = inflight[infIdx];
        rec.lease = {ctrl.mapping.iova, uint32_t(ctrl.alignedBytes), ctrl.page, false, false};
        if (!session.invoke(tx, rec.lease, in.handle, in.sc,
                            in.argCount ? wireArgs : nullptr, in.argCount)) {
            rec = {};
            return EIO;
        }
        rec.inUse = true;
        rec.ctrlSlot = uint32_t(ctrlIdx);
        rec.refCount = in.argCount;
        ++ctrl.activeRefs;
        for (uint32_t i = 0; i < in.argCount; ++i) {
            rec.refSlots[i] = refSlots[i];
            ++maps[refSlots[i]].activeRefs;
        }
        return 0;
    }

    int asyncSubmit(Transport &tx, const Sm8750FastRpcAsyncSubmitIn &in, uint64_t nowUs,
                    Sm8750FastRpcAsyncSubmitOut &out) {
        if (!entitled) return EPERM;
        if (state != Attached) return (state == Open) ? ENOTCONN : ENXIO;
        if (!cdspOnline) return ENODEV;
        if (!in.jobId) return EINVAL;
        if (!dspQueue.hasRoom()) return dspQueue.isDisconnected() ? ENOTCONN : EAGAIN;
        const int rc = invoke(tx, in.invoke);
        if (rc != 0) return rc;
        uint64_t ticket = 0;
        const int qrc = dspQueue.submit(in.jobId, session.lastIssuedCtx(), nowUs, in.invoke.timeoutMs, ticket);
        if (qrc != 0) return qrc;
        out = {ticket, dspQueue.pendingCount(), 0u};
        return 0;
    }

    int asyncPoll(const Sm8750FastRpcAsyncPollIn &in, Sm8750FastRpcAsyncPollOut &out) {
        if (state == Closed && dspQueue.readyCount() == 0u) return ENXIO;
        out = {};
        const uint32_t want = in.maxEvents ? in.maxEvents : SM8750_FASTRPC_ASYNC_MAX_BATCH;
        dspQueue.poll(out.events, want, out.count, out.pendingRemaining);
        return 0;
    }

    int asyncCancel(const Sm8750FastRpcAsyncCancelIn &in, uint64_t nowUs,
                    Sm8750FastRpcAsyncCancelOut &out) {
        if (!entitled) return EPERM;
        if (!in.ticket) return EINVAL;
        out = {dspQueue.cancel(in.ticket, nowUs) ? 1u : 0u, 0u};
        return 0;
    }

    uint32_t asyncTick(uint64_t nowUs) {
        return dspQueue.tickTimeouts(nowUs);
    }

    bool complete(uint64_t endpointGen, const uint8_t *reply, unsigned bytes, int32_t &dspRet,
                  uint64_t nowUs = 0u) {
        uint64_t wireCtx = 0;
        int32_t wireVal = 0;
        const bool decoded = (bytes == 12u) && frpc_response(reply, bytes, &wireCtx, &wireVal);
        const bool delivered = session.complete(endpointGen, reply, bytes, dspRet);
        if (delivered && decoded) {
            dspQueue.completeWire(endpointGen, wireCtx, dspRet, nowUs);
        }
        for (auto &rec : inflight) {
            if (rec.inUse && !rec.lease.busy) {
                releaseInflightRefs(rec);
            }
        }
        if (state == Dying && session.drained()) {
            reclaimDrainedMappings();
        }
        return delivered;
    }

    int clientDied(Transport &tx, uint32_t releaseCtrlIova, uint32_t releaseCtrlBytes, uint8_t *releaseCtrlPage,
                   uint64_t nowUs = 0u) {
        if (state == Closed || state == Quarantined) return 0;
        if (state == Dying) return EALREADY;
        vtcmReserved = 0;
        dspQueue.disconnect(nowUs, Sm8750FastRpcAsyncDisconnected);
        if (state == Open) {
            state = Dying;
            reclaimDrainedMappings();
            return (state == Closed) ? 0 : EIO;
        }
        state = Dying;
        releaseLease = {releaseCtrlIova, releaseCtrlBytes, releaseCtrlPage, false, false};
        if (!session.clientDied(tx, releaseLease)) {
            state = Quarantined;
            return EIO;
        }
        return 0;
    }

    void timeout(uint64_t nowUs = 0u) {
        if (state == Closed) return;
        dspQueue.disconnect(nowUs, Sm8750FastRpcAsyncTimeout);
        session.timeout();
        if (!session.drained()) state = Quarantined;
    }

    bool remoteStopped(uint64_t endpointGen, uint64_t nowUs = 0u) {
        if (endpointGen != generation) return false;
        vtcmReserved = 0;
        dspQueue.disconnect(nowUs, Sm8750FastRpcAsyncSsrAborted);
        session.remoteStopped(endpointGen);
        for (auto &rec : inflight) if (rec.inUse) releaseInflightRefs(rec);
        if (shellSlot < MaxMappings && maps[shellSlot].activeRefs) {
            --maps[shellSlot].activeRefs;
        }
        shellSlot = UINT32_MAX;
        unsignedPd = false;
        if (!stage1.detach()) return false;
        for (auto &m : maps) m = {};
        mappedBytes = 0;
        state = Closed;
        return true;
    }

    int onSsrFault(uint64_t endpointGen, uint64_t nowUs = 0u) {
        if (endpointGen != generation) return EINVAL;
        cdspOnline = false;
        vtcmReserved = 0;
        dspQueue.disconnect(nowUs, Sm8750FastRpcAsyncSsrAborted);
        if (state == Open || state == Attached) {
            state = Dying;
        }
        return 0;
    }

    void setVtcmReserved(uint32_t bytes) { vtcmReserved = bytes; }
    uint32_t vtcmReservedBytes() const { return vtcmReserved; }

    uint64_t endpointGeneration() const { return generation; }
    uint32_t asyncPendingCount() const { return dspQueue.pendingCount(); }
    uint32_t asyncReadyCount() const { return dspQueue.readyCount(); }
    bool isQuarantined() const { return state == Quarantined || stage1.quarantined(); }
    bool isFullyReclaimed() const { return state == Closed && countActiveMappings() == 0u && countActiveInvokes() == 0u; }
};

} // namespace fastrpc
