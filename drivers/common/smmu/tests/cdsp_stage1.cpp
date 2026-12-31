// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <set>
#include "../Sm8750Dsp/CdspStage1.h"

constexpr uint64_t pool = 0x8c0000000ull;
alignas(4096) static uint64_t tables[5*512];
struct Backend {
    bool trusted = false, responds = true, stopped = false;
    std::set<uint64_t> pins;
    bool verify(unsigned cb, const cdsp::Stream *streams, uint64_t base, unsigned n) {
        return trusted && cb == 1 && streams == cdsp::streams && base == pool && n <= 5;
    }
    bool pin(uint64_t pa) {return pa != 0x9d200000ull && pa != 0x9fff00000ull && pins.insert(pa).second;}
    void unpin(uint64_t pa) {assert(pins.erase(pa)==1);}
    bool sync(unsigned cb, uint64_t start, uint64_t length) {
        assert(cb==1 && start && length && start+length <= (1ull<<32));
        return responds;
    }
    bool detached(unsigned cb) {return stopped && cb == 1;}
};

// Walk descriptors using the architectural indices, independent of the allocator.
static uint64_t walk(uint32_t iova) {
    const uint64_t *t = tables;
    for (auto shift : {30,21,12}) {
        uint64_t e = t[(iova>>shift)&511];
        if ((e&3)!=3) return 0;
        uint64_t pa = e & sm8750wifi::iova::kOutMask;
        if (shift == 12) {
            assert((e & ~sm8750wifi::iova::kOutMask) == (sm8750wifi::iova::kLeafRwCoherent | 3));
            return pa + (iova&4095);
        }
        assert(pa>=pool && pa<pool+sizeof tables);
        t = tables + (pa-pool)/8;
    }
    return 0;
}

int main() {
    for (unsigned cb=0; cb<16; ++cb)
        assert(cdsp::selectable(cb) == ((cb>=1 && cb<=8) || cb==12));
    std::set<unsigned> ids;
    unsigned conflicts = 0;
    for (auto s : cdsp::streams) {
        if (!ids.insert(s.sid).second) {assert(s.sid==0xc2e); ++conflicts;}
    }
    assert(ids.size()==53 && conflicts==1);

    Backend io;
    using Domain = cdsp::Stage1<Backend,3>;
    Domain d(io), other(io);
    Domain::Mapping m{}, n{}, stale{};
    constexpr uint64_t pa[] = {pool+0x10000,pool+0x20000};
    auto init = [&](uint64_t first, unsigned pages=5, unsigned caps=0x5111) {
        return d.prepare(1,caps,first,8192,tables,pool,pages);
    };
    assert(!init(4096) && !d.map(pa,1,m));
    io.trusted = true;
    assert(!init(0) && !init(1) && !init(0xfffff000) && !init(4096,2) && !init(4096,5,0x511));
    assert(init(0x3ffff000)); // cross both the L2 and L1 boundaries
    const uint64_t bad[] = {0,0x15000000,0x7ffff000,0x9d200000,0x9fff00000ull,pool,pa[0]+1,1ull<<36};
    for (auto p : bad) assert(!d.map(&p,1,m));
    uint64_t dup[] = {pa[0],pa[0]};
    assert(!d.map(dup,2,m) && io.pins.empty());
    assert(!d.map(pa,0,m) && !d.map(pa,UINT32_MAX,m));
    assert(d.map(pa,1,m) && !d.map(pa,1,n) && d.map(pa+1,1,n));
    assert(!other.unmap(m) && d.unmap(m) && d.unmap(n));
    for (unsigned i=0; i<10000; ++i) {
        assert(d.map(pa,2,m) && m.iova==0x3ffff000 && io.pins.size()==2);
        assert(walk(m.iova+7)==pa[0]+7 && walk(m.iova+4096)==pa[1]);
        assert(!walk(m.iova-1) && !walk(m.iova+8192));
        assert(!d.map(pa,1,n) && !d.unmap(stale));
        assert(d.unmap(m) && !walk(m.iova) && io.pins.empty() && !d.unmap(m));
        stale = m;
    }
    assert(d.map(pa,2,m));
    io.responds = false;
    assert(!d.unmap(m) && d.quarantined() && !d.detach());
    assert(!d.map(pa,2,n) && io.pins.size()==2);
    io.stopped = true;
    assert(d.detach() && io.pins.empty());
    io.responds = true;
    assert(init(0xffffe000) && d.map(pa,2,m) && walk(UINT32_MAX)==pa[1]+4095 && d.unmap(m));
    io.responds = false;
    assert(!d.map(pa,1,m) && d.quarantined() && io.pins.size()==1);
    assert(d.detach() && io.pins.empty());

    // Live UserClient geometry: 256 MiB window at 0x20000000 uses 1 L1 + 1 L2 + 128 L3 = 130 pages,
    // supports large single-chunk mappings (> 32 MiB, up to 128 MiB), rotating IOVA cursor without
    // immediate reuse after unmap, and full-window TLB sync on cursor wrap-around.
    struct RefBackend {
        uint64_t totalPins = 0;
        uint64_t fullWindowSyncs = 0;
        bool verify(unsigned cb, const cdsp::Stream *s, uint64_t base, unsigned n) {
            return cb == 2 && s == cdsp::streams && base == pool && n == 130;
        }
        bool pin(uint64_t p) {
            if (p < 0x80000000ull || p >= (1ull<<36) || p == 0x9d200000ull) return false;
            ++totalPins;
            return true;
        }
        void unpin(uint64_t) { assert(totalPins > 0); --totalPins; }
        bool sync(unsigned cb, uint64_t start, uint64_t len) {
            if (cb != 2 || start < 0x20000000u || !len) return false;
            if (start == 0x20000000u && len == (256u << 20)) ++fullWindowSyncs;
            return true;
        }
        bool detached(unsigned cb) { return cb == 2; }
    } refIo;
    alignas(4096) static uint64_t bigTables[130 * 512];
    auto walkBig = [&](uint32_t iova) -> uint64_t {
        const uint64_t *t = bigTables;
        for (auto shift : {30, 21, 12}) {
            uint64_t e = t[(iova >> shift) & 511];
            if ((e & 3) != 3) return 0;
            uint64_t pa = e & sm8750wifi::iova::kOutMask;
            if (shift == 12) return pa + (iova & 4095);
            assert(pa >= pool && pa < pool + sizeof bigTables);
            t = bigTables + (pa - pool) / 8;
        }
        return 0;
    };
    cdsp::Stage1<RefBackend, 64> live(refIo);
    assert(!live.prepare(2, 0x5111, 0x20000000u, 256u << 20, bigTables, pool, 129));
    assert(live.prepare(2, 0x5111, 0x20000000u, 256u << 20, bigTables, pool, 130));
    assert(refIo.fullWindowSyncs == 1u);
    const uint64_t livePa[] = {pool + 0x100000};
    cdsp::Stage1<RefBackend, 64>::Mapping m1{}, m2{}, mShell{}, mInit{};
    assert(live.map(livePa, 1, m1) && live.map(livePa, 1, m2) && m1.iova != m2.iova && refIo.totalPins == 2);
    // 1.33 MiB (1334884 B -> 326 4 KiB pages) shell buffer mixing low-DRAM (<4 GiB
    // darwinboot-memory-outside) and high-DRAM (>=34 GiB) pages, plus 1 MiB-aligned init_mem.
    constexpr unsigned kShellPages = (1334884u + 4095u) / 4096u;
    uint64_t shellPages[kShellPages];
    for (unsigned i = 0; i < kShellPages; ++i) {
        shellPages[i] = (i & 1u) ? (0x82800000ull + i * 4096ull) : (pool + 0x100000ull + i * 4096ull);
    }
    assert(live.map(shellPages, kShellPages, mShell) && mShell.bytes == kShellPages * 4096ull);
    assert(refIo.totalPins == 2u + kShellPages);
    assert(live.map(shellPages, 512u > kShellPages ? kShellPages : 512u, mInit, 1u << 20, /*executable=*/true));
    assert((mInit.iova & ((1u << 20) - 1u)) == 0u);
    const uint64_t initLeaf = bigTables[2 * 512 + ((mInit.iova - 0x20000000u) >> 12)];
    assert((initLeaf & (sm8750wifi::iova::kXn | sm8750wifi::iova::kPxn)) == 0ull);
    const uint64_t dataLeaf = bigTables[2 * 512 + ((m1.iova - 0x20000000u) >> 12)];
    assert((dataLeaf & (sm8750wifi::iova::kXn | sm8750wifi::iova::kPxn)) ==
           (sm8750wifi::iova::kXn | sm8750wifi::iova::kPxn));
    assert(!live.map(livePa, 1, m2, 2048u) && !live.map(livePa, 1, m2, 12288u));
    assert(live.unmap(mInit) && live.unmap(mShell) && refIo.totalPins == 2);
    assert(live.unmap(m1) && refIo.totalPins == 1 && live.unmap(m2) && refIo.totalPins == 0);

    // Large single-chunk mapping (> 32 MiB: 48 MiB and 128 MiB) + rotating cursor wrap-around.
    constexpr unsigned k48M = (48u << 20) / 4096u;
    constexpr unsigned k128M = (128u << 20) / 4096u;
    static uint64_t largePages[k128M];
    for (unsigned i = 0; i < k128M; ++i) largePages[i] = pool + 0x200000ull + uint64_t(i) * 4096ull;
    cdsp::Stage1<RefBackend, 64>::Mapping bigA{}, bigB{}, bigC{};
    assert(live.map(largePages, k48M, bigA) && bigA.bytes == (48u << 20));
    assert(walkBig(bigA.iova) == largePages[0]);
    assert(walkBig(bigA.iova + (48u << 20) - 4096u) == largePages[k48M - 1u]);
    assert(live.unmap(bigA) && !walkBig(bigA.iova) && refIo.totalPins == 0);
    // Immediate remap after unmap must advance IOVA (not reuse bigA.iova).
    assert(live.map(largePages, k48M, bigB) && bigB.iova != bigA.iova && bigB.iova == bigA.iova + (48u << 20));
    assert(live.unmap(bigB) && refIo.totalPins == 0);
    // 128 MiB mapping fits in the remaining tail or triggers clean wrap-around + full-window sync.
    const uint64_t syncsBeforeWrap = refIo.fullWindowSyncs;
    assert(live.map(largePages, k128M, bigC) && bigC.bytes == (128u << 20));
    assert(walkBig(bigC.iova) == largePages[0]);
    assert(walkBig(bigC.iova + (128u << 20) - 4096u) == largePages[k128M - 1u]);
    assert(live.unmap(bigC) && refIo.totalPins == 0);
    // Force another 128 MiB mapping to guarantee cursor wrap-around and full-window TLB sync.
    assert(live.map(largePages, k128M, bigA) && refIo.fullWindowSyncs > syncsBeforeWrap);
    assert(live.unmap(bigA) && refIo.totalPins == 0);

    // 10,000-iteration rotating IOVA stress test over 256 MiB window (16 pages = 64 KiB each):
    // verifies zero immediate reuse, wrap-around across 256 MiB boundary, and zero pin leaks.
    uint32_t prevIova = 0;
    uint32_t wrapCount = 0;
    const uint64_t syncsBeforeLoop = refIo.fullWindowSyncs;
    for (unsigned i = 0; i < 10000u; ++i) {
        cdsp::Stage1<RefBackend, 64>::Mapping cur{};
        assert(live.map(largePages, 16u, cur) && cur.bytes == 65536u && refIo.totalPins == 16u);
        assert(cur.iova >= 0x20000000u && cur.iova + cur.bytes <= 0x30000000u);
        if (i > 0u) {
            assert(cur.iova != prevIova);
            if (cur.iova < prevIova) ++wrapCount;
        }
        assert(walkBig(cur.iova) == largePages[0] && walkBig(cur.iova + 15u * 4096u) == largePages[15]);
        assert(live.unmap(cur) && !walkBig(cur.iova) && refIo.totalPins == 0);
        prevIova = cur.iova;
    }
    assert(wrapCount >= 2u && refIo.fullWindowSyncs >= syncsBeforeLoop + wrapCount);
    assert(live.detach() && refIo.totalPins == 0);

    // QHEE-trapped Apps SMMU S2CR rollback guard: reject observed free-slot baseline
    // 0x0300006e (type=0, bank=110 >= 83) and reserved type=3, allow bypass/fault/valid bank.
    assert(!cdsp::s2crRestorable(0x0300006eu, 83u));
    assert(!cdsp::s2crRestorable(0x00030000u, 83u));
    assert(!cdsp::s2crRestorable(83u, 83u));
    assert(cdsp::s2crRestorable(0x00010000u, 83u));
    assert(cdsp::s2crRestorable(0x00020000u, 83u));
    assert(cdsp::s2crRestorable(77u, 83u));
}
