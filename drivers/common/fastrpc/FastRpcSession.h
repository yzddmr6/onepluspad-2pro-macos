// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "FastRpcWire.h"

// Serialized by the transport owner. Each lease describes an exclusive,
// pinned mapping (one arena per outstanding invoke). The owner keeps the
// lease and its backing alive until reclaimable(). No callback may reenter.
struct FastRpcLease {
    uint32_t iova, bytes;
    uint8_t *page;
    bool clientGone = false, busy = false;
    bool reclaimable() const {return clientGone && !busy;}
};

// Linux fastrpc.c:40,706,1226: ID in bits 11:4, PD in bits 3:0.
// The upper bits are a host nonce. Do not bind hardware unless full ctx
// echo is verified. Also require the receive endpoint's immutable generation.
template<unsigned Capacity>
class FastRpcSession {
    static_assert(Capacity && Capacity < 255, "reserve a context for INIT_RELEASE");
    enum State {Detached, Attached, Draining, Isolated};
    struct Pending {uint64_t ctx; FastRpcLease *lease;};
    State state = Detached;
    Pending pending[Capacity+1]{};
    uint64_t serial = 0, epoch = 0, lastCtx = 0;
    uint32_t client = 0, pd = 0, cb = 0;
    bool released = false;

    void retire(Pending &p) {
        p.lease->busy = false;
        p = {};
    }
    void finish() {
        if (state != Draining || !released) return;
        for (const auto &p : pending) if (p.lease) return;
        state = Detached;
    }
    template<class Transport>
    bool issue(Transport &tx, unsigned i, FastRpcLease &buf, uint32_t handle, uint32_t sc) {
        if (serial == (UINT64_MAX >> 12)) return false;
        uint64_t ctx = (++serial << 12) | ((i+1) << 4) | pd;
        FrpcInvoke msg{i == Capacity ? 0u : client, client, ctx, handle, sc,
                       (uint64_t(cb) << 32) | buf.iova, FrpcPage};
        uint8_t wire[FrpcInvokeBytes];
        if (!frpc_encode(wire, sizeof wire, &msg)) return false;
        pending[i] = {ctx, &buf};
        buf.busy = true;
        // send(false) guarantees no publication. An ambiguous submission
        // must instead report success and be drained or isolated.
        if (tx.send(wire, sizeof wire)) {
            lastCtx = ctx;
            return true;
        }
        retire(pending[i]);
        return false;
    }
    bool usable(const FastRpcLease &buf) const {
        if (buf.clientGone || buf.busy || !buf.page || !buf.iova || !buf.bytes ||
            ((buf.iova | buf.bytes) & (FrpcPage-1)) || uint64_t(buf.iova)+buf.bytes > (1ull<<32)) return false;
        const uintptr_t page = uintptr_t(buf.page);
        if (page > UINTPTR_MAX - FrpcPage) return false;
        for (const auto &p : pending) {
            if (p.lease && ((page < uintptr_t(p.lease->page)+FrpcPage &&
                             uintptr_t(p.lease->page) < page+FrpcPage) ||
                (buf.iova < uint64_t(p.lease->iova)+p.lease->bytes &&
                 p.lease->iova < uint64_t(buf.iova)+buf.bytes))) return false;
        }
        return true;
    }
public:
    FastRpcSession() = default;
    FastRpcSession(const FastRpcSession &) = delete;
    FastRpcSession &operator=(const FastRpcSession &) = delete;

    // Called only after successful remote attach and endpoint validation.
    bool attached(uint64_t generation, uint32_t pid, uint32_t domain, uint32_t bank, bool fullEcho) {
        if (state != Detached || !fullEcho || generation <= epoch || !pid || domain > 15 || !bank || bank > 255) return false;
        epoch = generation;
        client = pid;
        pd = domain;
        cb = bank;
        released = false;
        state = Attached;
        return true;
    }
    template<class Transport>
    bool invoke(Transport &tx, FastRpcLease &buf, uint32_t handle, uint32_t sc,
                const FrpcArg *args, uint32_t count) {
        if (state != Attached || handle == 1 || (sc & 255) ||
            count != ((sc >> 16) & 255) + ((sc >> 8) & 255) || !usable(buf)) return false;
        unsigned i = 0;
        while (i < Capacity && pending[i].lease) ++i;
        if (i == Capacity || !frpc_metadata(buf.page, FrpcPage, &tx.writer, cb, buf.iova, buf.bytes, args, count)) return false;
        return issue(tx, i, buf, handle, sc);
    }

    // Linux fastrpc.c:1611-1624. Reserve a separate control page so that
    // release never overwrites a still-live argument list.
    template<class Transport>
    bool clientDied(Transport &tx, FastRpcLease &control) {
        if (state != Attached) return false;
        state = Isolated;
        for (auto &p : pending) if (p.lease) p.lease->clientGone = true;
        const FrpcArg id{FrpcPage-4, 4};
        if (!usable(control) || !frpc_metadata(control.page, id.offset, &tx.writer, cb,
                                              control.iova, control.bytes, &id, 1)) return false;
        tx.writer.put32(control.page+id.offset, client);
        control.clientGone = true;
        if (!issue(tx, Capacity, control, 1, (1u<<24) | (1u<<16))) return false;
        state = Draining;
        return true;
    }

    // True only for a result deliverable to the original live client.
    bool complete(uint64_t generation, const uint8_t *reply, unsigned bytes, int32_t &result) {
        uint64_t ctx;
        int32_t value;
        // Only the compact ctx + retval form has a compute decoder.
        // Do not treat an unknown extended response as a final completion.
        if (bytes != 12 || (state != Attached && state != Draining) || generation != epoch ||
            !frpc_response(reply, bytes, &ctx, &value)) return false;
        unsigned slot = (ctx >> 4) & 255;
        if (!slot || slot > Capacity+1) return false;
        Pending &p = pending[slot-1];
        if (!p.lease || p.ctx != ctx) return false;
        bool deliver = state == Attached && !p.lease->clientGone;
        retire(p);
        if (slot == Capacity+1) {
            released = value == 0;
            if (!released) state = Isolated;
        }
        finish();
        if (deliver) result = value;
        return deliver;
    }
    uint64_t lastIssuedCtx() const {return lastCtx;}
    bool drained() const {return state == Detached;}
    void timeout() {if (!drained()) state = Isolated;}
    // A timeout alone says nothing about DMA completion. Only the owner
    // that confirmed PAS shutdown can release quarantined references.
    void remoteStopped(uint64_t generation) {
        if (generation != epoch) return;
        for (auto &p : pending) if (p.lease) {
            p.lease->clientGone = true;
            retire(p);
        }
        state = Detached;
    }
};
