// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../../../soc/wifi/Sm8750Wifi/WifiSmmuWindow.h"
#include "ErhaiCdspBoard.h"

namespace cdsp {
struct Stream {unsigned context, sid, ambiguous;};
constexpr Stream streams[] = ERHAI_CDSP_STREAMS;
constexpr bool selectable(unsigned context) {
    bool found = false;
    for (auto s : streams) if (s.context == context) {
        if (s.ambiguous) return false;
        found = true;
    }
    return found;
}

// OPD2413 QHEE-trapped Apps SMMU free SMR slots hold illegal S2CR baselines
// (e.g. 0x0300006e: type=0, bank=110 >= banks, or type=3 reserved). Writing
// an unrestorable S2CR back through trapped MMIO triggers an SError.
constexpr bool s2crRestorable(uint32_t s2cr, uint32_t banks) {
    const uint32_t type = (s2cr >> 16) & 3u;
    return type == 1u || type == 2u || (type == 0u && (s2cr & 0xffu) < banks);
}

// Software table owner, no MMIO. The caller serializes this object and
// owns the contiguous, zero-use table pool until hardware is detached.
// Verify must check the complete SID set and exclusive ownership of pool
// and CB. pin must reject reserved, unowned and already pinned pages.
// sync publishes stores and waits for the actual context's TLB completion.
// See NativeAdrenoSmmuContext.cpp:88-92 and PcmDma.cpp's L1/L2/L3 layout.
template<class Backend, unsigned Capacity>
class Stage1 {
    static_assert(Capacity > 0, "need mapping records");
    static constexpr uint64_t page = 4096, limit = 1ull<<32, dramBase = 0x80000000ull;
    static constexpr uint64_t wordMask = sm8750wifi::iova::kOutMask;
    struct Region {uint64_t first, end, generation;};
    Region active[Capacity]{};
    Backend &io;
    uint64_t *tables = nullptr;
    uint64_t base = 0, end = 0, cursor = 0, pool = 0, poolEnd = 0, serial = 0;
    unsigned context = 0, l2Count = 0;
    bool isolated = false, needWrapSync = false;

    static bool alignUp(uint64_t v, uint64_t align, uint64_t &out) {
        const uint64_t mask = align - 1u;
        if (v > UINT64_MAX - mask) return false;
        out = (v + mask) & ~mask;
        return true;
    }
    bool findFreeRange(uint64_t start, uint64_t limitEnd, uint64_t bytes, uint64_t align,
                       uint64_t &outAt) const {
        uint64_t at = 0;
        if (!alignUp(start, align, at)) return false;
        for (;;) {
            if (at < start || at > limitEnd || bytes > limitEnd - at) return false;
            uint64_t next = at;
            for (const auto &r : active) {
                if (r.generation && at < r.end && at + bytes > r.first && r.end > next) next = r.end;
            }
            if (next == at) {
                outAt = at;
                return true;
            }
            if (!alignUp(next, align, at)) return false;
        }
    }
    uint64_t &leaf(uint64_t addr) {
        return tables[(1+l2Count)*512 + (addr>>12) - ((base>>21)<<9)];
    }
    void release(Region &r) {
        for (uint64_t at=r.first; at<r.end; at+=page) {
            io.unpin(leaf(at) & wordMask);
            leaf(at) = 0;
        }
        r = {};
    }
    bool sync(const Region &r) {
        if (io.sync(context, r.first, r.end-r.first)) return true;
        isolated = true;
        return false;
    }
public:
    struct Mapping {const Stage1 *owner; uint32_t iova; uint64_t bytes, generation;};
    explicit Stage1(Backend &backend) : io(backend) {}
    Stage1(const Stage1 &) = delete;
    Stage1 &operator=(const Stage1 &) = delete;

    // Geometry from Apps SMMU IDR2 (OPD2413: 0x5111). Host tests use a
    // synthetic backend. A device adapter must independently verify MAIR,
    // coherency and all register readbacks before exposing this table.
    bool prepare(unsigned cb, uint32_t idr2, uint64_t first, uint64_t bytes,
                 uint64_t *memory, uint64_t pa, unsigned pages) {
        using namespace sm8750wifi::iova;
        if (tables || !selectable(cb) || !memory || !first || first >= limit || !bytes ||
            bytes > limit-first || ((pa|first|bytes|uintptr_t(memory)) & (page-1)) ||
            !(idr2 & kIdr2Ptfs4k) || idr2Oas(idr2) != 1 || pa < dramBase) return false;
        uint64_t last = first+bytes-1;
        unsigned mids = (last>>30)-(first>>30)+1;
        unsigned needed = 1+mids+((last>>21)-(first>>21)+1);
        if (pages < needed || pa > (1ull<<36)-needed*page ||
            !io.verify(cb, streams, pa, needed)) return false;
        tables = memory;
        base = first;
        end = last+1;
        cursor = base;
        needWrapSync = false;
        pool = pa;
        poolEnd = pa+needed*page;
        context = cb;
        l2Count = mids;
        for (unsigned i=0; i<needed*512; ++i) tables[i] = 0;
        for (unsigned i=0; i<mids; ++i) tables[(first>>30)+i] = (pa+(1+i)*page) | kDescTable;
        for (unsigned i=0; i<needed-1-mids; ++i)
            tables[512+((first>>21)&511)+i] = (pa+(1+mids+i)*page) | kDescTable;
        return sync({base,end,0});
    }
    bool map(const uint64_t *pages, unsigned count, Mapping &out, uint64_t align = page,
             bool executable = false) {
        using namespace sm8750wifi::iova;
        if (!tables || isolated || !pages || !count || count > (end-base)/page || serial == UINT64_MAX ||
            align < page || (align & (align-1)) != 0 || align > (end-base)) return false;
        unsigned slot = 0;
        while (slot < Capacity && active[slot].generation) ++slot;
        if (slot == Capacity) return false;
        const uint64_t bytes = count*page;
        uint64_t at = 0;
        bool wrapped = false;
        // Rotating IOVA cursor: prefer advancing past recently freed addresses to avoid
        // Hexagon v79 L2 dirty-line aliasing on identical IOVAs; wrap around only when
        // the tail of the window cannot satisfy the request, forcing a full-window sync.
        if (!findFreeRange(cursor, end, bytes, align, at)) {
            if (cursor <= base || !findFreeRange(base, end, bytes, align, at)) return false;
            wrapped = true;
        }
        for (unsigned i=0; i<count; ++i) {
            uint64_t pa = pages[i];
            if ((pa & (page-1)) || pa < dramBase || pa >= (1ull<<36) ||
                (pa >= pool && pa < poolEnd) || !io.pin(pa)) {
                while (i) io.unpin(pages[--i]);
                return false;
            }
        }
        Region &r = active[slot];
        r = {at, at+bytes, ++serial};
        const uint64_t leafAttrs = executable ? (kLeafRwCoherent & ~(kXn | kPxn)) : kLeafRwCoherent;
        for (unsigned i=0; i<count; ++i) leaf(at+i*page) = pages[i] | leafAttrs | 3;
        const bool fullSync = wrapped || needWrapSync;
        if (!sync(fullSync ? Region{base, end, 0} : r)) return false;
        if (at + bytes < end) {
            cursor = at + bytes;
            needWrapSync = false;
        } else {
            cursor = base;
            needWrapSync = true;
        }
        out = {this, uint32_t(at), bytes, serial};
        return true;
    }
    // Caller has drained every RPC using this mapping. Keep the PA in the
    // invalid descriptor until it is safe to drop the last pin.
    bool unmap(Mapping m) {
        if (isolated || m.owner != this || !m.generation) return false;
        for (auto &r : active) if (r.generation == m.generation && r.first == m.iova && r.end-r.first == m.bytes) {
            for (uint64_t at=r.first; at<r.end; at+=page) leaf(at) &= wordMask;
            if (!sync(r)) return false;
            release(r);
            return true;
        }
        return false;
    }
    bool quarantined() const {return isolated;}
    bool detach() {
        if (!tables || !io.detached(context)) return false;
        for (auto &r : active) if (r.generation) release(r);
        tables = nullptr;
        cursor = 0;
        isolated = false;
        needWrapSync = false;
        return true;
    }
};
} // namespace cdsp
