// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include "FastRpcAbi.h"

namespace fastrpc {

// Linux drivers/misc/fastrpc.c: FASTRPC_INITLEN_MIN (3 MiB),
// FASTRPC_UNSIGNED_EXTRA_LEN (2 MiB), 1 MiB alignment.
constexpr uint32_t kInitMemAlignBytes        = 1u * 1024u * 1024u;
constexpr uint32_t kInitMemMinBytes          = 3u * 1024u * 1024u;
constexpr uint32_t kInitMemUnsignedExtra     = 2u * 1024u * 1024u;
constexpr uint32_t kInitMemMaxBytes          = 12u * 1024u * 1024u;
constexpr uint64_t kInitMemDramFloor         = 0x80000000ull;
constexpr uint64_t kInitMemDramLimit         = 1ull << 36;

constexpr uint32_t calcInitMemBytes(uint32_t shellBytes, uint32_t requestedBytes, uint32_t attrs) {
    uint64_t want = kInitMemMinBytes;
    const uint64_t scaled = static_cast<uint64_t>(shellBytes) * 4ull;
    if (scaled > want) want = scaled;
    if (requestedBytes > want) want = requestedBytes;
    want = (want + (kInitMemAlignBytes - 1ull)) & ~static_cast<uint64_t>(kInitMemAlignBytes - 1ull);
    if ((attrs & SM8750_FASTRPC_ATTR_UNSIGNED_MODULE) != 0u) {
        want += kInitMemUnsignedExtra;
    }
    if (want > kInitMemMaxBytes) want = kInitMemMaxBytes;
    return static_cast<uint32_t>(want);
}

constexpr bool isContiguousInitMemValid(uint64_t pa, uint64_t segLen, uint32_t bytes) {
    if (!pa || bytes < kInitMemMinBytes || bytes > kInitMemMaxBytes) return false;
    if ((pa & (kInitMemAlignBytes - 1ull)) != 0ull) return false;
    if ((bytes & (kInitMemAlignBytes - 1u)) != 0u) return false;
    if (pa < kInitMemDramFloor || pa > kInitMemDramLimit - bytes) return false;
    return segLen >= bytes;
}

enum class InitMemState : uint8_t {
    Empty = 0,
    OwnedByHlos = 1,
    AssignedToCdsp = 2,
    Quarantined = 3,
};

// Host-testable ownership & quarantine state machine for physically contiguous
// UserPD init_mem transferred between HLOS (VMID 0x3) and CDSP (VMID 0x1e).
// Guarantee: if returning memory to HLOS via MP_ASSIGN fails, freeBuffer() is
// NEVER called so XNU VM cannot reclaim a CDSP-owned page and fault with SError.
template<class Ops>
class InitMemGuard {
    Ops &ops;
    InitMemState state = InitMemState::Empty;
    uint64_t pa = 0;
    uint32_t bytes = 0;

public:
    explicit InitMemGuard(Ops &o) : ops(o) {}
    InitMemState currentState() const { return state; }
    uint64_t physAddr() const { return pa; }
    uint32_t sizeBytes() const { return bytes; }
    bool active() const { return state == InitMemState::AssignedToCdsp; }

    bool acquire(uint32_t allocBytes) {
        if (state != InitMemState::Empty) return false;
        uint64_t gotPa = 0, segLen = 0;
        if (!ops.allocContiguous(allocBytes, gotPa, segLen)) return false;
        if (!isContiguousInitMemValid(gotPa, segLen, allocBytes)) {
            ops.freeBuffer();
            return false;
        }
        if (!ops.mapSmmu(gotPa, allocBytes)) {
            ops.freeBuffer();
            return false;
        }
        ops.zeroAndFlush();
        state = InitMemState::OwnedByHlos;
        pa = gotPa;
        bytes = allocBytes;
        if (!ops.assignToCdsp(pa, bytes)) {
            (void)ops.unmapSmmu();
            ops.freeBuffer();
            state = InitMemState::Empty;
            pa = 0;
            bytes = 0;
            return false;
        }
        state = InitMemState::AssignedToCdsp;
        return true;
    }

    // Returns true if cleanly returned to HLOS and freed (or already empty).
    // Returns false and enters Quarantined (leaking the descriptor) if MP_ASSIGN
    // back to HLOS fails, protecting XNU from reclaiming CDSP-owned pages.
    bool release(bool smmuDetached) {
        if (state == InitMemState::Empty) return true;
        if (state == InitMemState::Quarantined) return false;
        if (!smmuDetached) (void)ops.unmapSmmu();
        if (state == InitMemState::AssignedToCdsp) {
            if (!ops.assignToHlos(pa, bytes)) {
                state = InitMemState::Quarantined;
                return false;
            }
            state = InitMemState::OwnedByHlos;
        }
        ops.freeBuffer();
        state = InitMemState::Empty;
        pa = 0;
        bytes = 0;
        return true;
    }
};

// Per-invoke 4 KiB metadata page pool for concurrent INVOKEs (e.g. main thread
// remotectl_open + background adsp_default_listener next2). Slot 0 is reserved
// for serialized INIT_ATTACH / INIT_CREATE_UNSIGNED / INIT_RELEASE; slots 1..15
// are leased to concurrent INVOKE calls.
constexpr uint32_t kCtrlMetaPages = 16u;

class MetaSlotPool {
    uint16_t busyMask = 0u;

public:
    uint32_t acquire() {
        for (uint32_t s = 1u; s < kCtrlMetaPages; ++s) {
            const uint16_t bit = static_cast<uint16_t>(1u << s);
            if ((busyMask & bit) == 0u) {
                busyMask |= bit;
                return s;
            }
        }
        return 0u;
    }

    void release(uint32_t slot) {
        if (slot >= 1u && slot < kCtrlMetaPages) {
            busyMask &= static_cast<uint16_t>(~(1u << slot));
        }
    }

    uint32_t activeCount() const {
        uint32_t c = 0u;
        for (uint32_t s = 1u; s < kCtrlMetaPages; ++s) {
            if (busyMask & (1u << s)) ++c;
        }
        return c;
    }

    void reset() { busyMask = 0u; }
};

// Derive a distinct non-zero FastRPC thread ID per concurrent invoke slot so
// CDSP does not serialize or deadlock concurrent listener + main-thread RPCs.
constexpr uint32_t deriveInvokeTid(uint32_t clientId, uint32_t slot) {
    const uint32_t tid = clientId ^ (slot << 16);
    return tid ? tid : (slot << 16) | 1u;
}

} // namespace fastrpc
