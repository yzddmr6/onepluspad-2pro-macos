// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host verification of the shared read-only retired-fence page ABI and Turnip lockless poll contract.
// Runs standalone without $BUILD; when compiled with -DGPU_TEST_WITH_A830FENCE against PianoA830,
// also exercises A830Fence::setFencePage(), signal(), forceComplete(), markLost() and clearLost().
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <atomic>
#include <thread>

#ifdef GPU_TEST_WITH_A830FENCE
#include "A830Fence.h"
#include "A830Irq.h"
#include "Adreno830Status.h"
#else
#ifndef NATIVE_ADRENO_FENCE_PAGE_ABI
#define NATIVE_ADRENO_FENCE_PAGE_ABI 1
enum {
    NativeAdrenoFencePageType = 0x464Eu,
    NativeAdrenoFencePageMagic = (uint32_t)('F') << 24 | (uint32_t)('N') << 16 |
                                 (uint32_t)('C') << 8 | (uint32_t)('1'),
    NativeAdrenoFencePageVersion = 1u,
    NativeAdrenoFenceFlagLost = 1u << 0,
    NativeAdrenoFenceFlagPolling = 1u << 1,
};
struct NativeAdrenoAbiFencePage {
    uint32_t magic;
    uint32_t version;
    uint32_t retired;
    uint32_t flags;
};
#endif
#endif

static_assert(sizeof(NativeAdrenoAbiFencePage) == 16, "NativeAdrenoAbiFencePage must be 16 bytes");
static_assert(offsetof(NativeAdrenoAbiFencePage, magic) == 0, "magic offset");
static_assert(offsetof(NativeAdrenoAbiFencePage, version) == 4, "version offset");
static_assert(offsetof(NativeAdrenoAbiFencePage, retired) == 8, "retired offset");
static_assert(offsetof(NativeAdrenoAbiFencePage, flags) == 12, "flags offset");
static_assert(NativeAdrenoFencePageType == 0x464Eu, "fence page selector constant");
static_assert(NativeAdrenoFencePageMagic == 0x464E4331u, "FNC1 magic");

namespace {

// Exact mirror of Turnip's validate + dw_fence_poll_memstore() contract in 0046-turnip-darwin-retired-fence-memstore.patch.
const NativeAdrenoAbiFencePage *validateMappedPage(const void *addr, size_t len)
{
    if (!addr || len < sizeof(NativeAdrenoAbiFencePage))
        return nullptr;
    const auto *fp = static_cast<const NativeAdrenoAbiFencePage *>(addr);
    if (__atomic_load_n(&fp->magic, __ATOMIC_ACQUIRE) != NativeAdrenoFencePageMagic)
        return nullptr;
    if (__atomic_load_n(&fp->version, __ATOMIC_ACQUIRE) != NativeAdrenoFencePageVersion)
        return nullptr;
    return fp;
}

int pollMemstore(const NativeAdrenoAbiFencePage *fp, uint32_t fence)
{
    if (!fp || !fence)
        return -1;
    if (__atomic_load_n(&fp->flags, __ATOMIC_ACQUIRE) != 0)
        return -1;
    const uint32_t retired = __atomic_load_n(&fp->retired, __ATOMIC_ACQUIRE);
    return static_cast<int32_t>(retired - fence) >= 0 ? 1 : 0;
}

// Monotonic kernel-side publication matching A830Fence::publishFencePage().
void publishMonotonic(volatile NativeAdrenoAbiFencePage *page, uint32_t seq, uint32_t flags, bool force = false)
{
    if (force) {
        __atomic_store_n(&page->retired, seq, __ATOMIC_RELEASE);
    } else {
        uint32_t cur = __atomic_load_n(&page->retired, __ATOMIC_RELAXED);
        while (static_cast<int32_t>(seq - cur) > 0 &&
               !__atomic_compare_exchange_n(&page->retired, &cur, seq, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    }
    __atomic_store_n(&page->flags, flags, __ATOMIC_RELEASE);
}

void testValidationAndFallback()
{
    NativeAdrenoAbiFencePage page{};
    assert(validateMappedPage(nullptr, 4096) == nullptr);
    assert(validateMappedPage(&page, sizeof(page) - 1) == nullptr);
    assert(validateMappedPage(&page, sizeof(page)) == nullptr); // zero magic

    page.magic = NativeAdrenoFencePageMagic;
    page.version = 2; // incompatible future version
    assert(validateMappedPage(&page, 4096) == nullptr);

    page.version = NativeAdrenoFencePageVersion;
    const NativeAdrenoAbiFencePage *fp = validateMappedPage(&page, 4096);
    assert(fp == &page);

    // Null page or fence 0 always falls back to WaitFence (-1).
    assert(pollMemstore(nullptr, 1) == -1);
    assert(pollMemstore(fp, 0) == -1);

    // Device lost and IRQ polling flags force fallback (-1); clearing restores lockless fast path.
    page.retired = 10;
    page.flags = NativeAdrenoFenceFlagLost;
    assert(pollMemstore(fp, 10) == -1);
    assert(pollMemstore(fp, 11) == -1);

    page.flags = NativeAdrenoFenceFlagPolling;
    assert(pollMemstore(fp, 10) == -1);
    assert(pollMemstore(fp, 11) == -1);

    page.flags = 0;
    assert(pollMemstore(fp, 9) == 1);
    assert(pollMemstore(fp, 10) == 1);
    assert(pollMemstore(fp, 11) == 0);
}

void testSeqnoWraparoundAndMonotonicity()
{
    NativeAdrenoAbiFencePage page{NativeAdrenoFencePageMagic, NativeAdrenoFencePageVersion, 0xFFFFFFFDu, 0u};

    // Pending ahead of wrap boundary.
    assert(pollMemstore(&page, 0xFFFFFFFCu) == 1);
    assert(pollMemstore(&page, 0xFFFFFFFDu) == 1);
    assert(pollMemstore(&page, 0xFFFFFFFEu) == 0);
    assert(pollMemstore(&page, 0xFFFFFFFFu) == 0);
    assert(pollMemstore(&page, 0x00000001u) == 0);
    assert(pollMemstore(&page, 0x00000002u) == 0);

    // Stale publication cannot move retired backwards across or before wrap.
    publishMonotonic(&page, 0xFFFFFFF0u, 0u);
    assert(page.retired == 0xFFFFFFFDu);

    // Cross UINT32_MAX -> 0 -> 2.
    publishMonotonic(&page, 0xFFFFFFFFu, 0u);
    assert(pollMemstore(&page, 0xFFFFFFFEu) == 1);
    assert(pollMemstore(&page, 0xFFFFFFFFu) == 1);
    assert(pollMemstore(&page, 0x00000001u) == 0);

    publishMonotonic(&page, 0x00000002u, 0u);
    assert(pollMemstore(&page, 0xFFFFFFFEu) == 1);
    assert(pollMemstore(&page, 0xFFFFFFFFu) == 1);
    assert(pollMemstore(&page, 0x00000001u) == 1);
    assert(pollMemstore(&page, 0x00000002u) == 1);
    assert(pollMemstore(&page, 0x00000003u) == 0);

    // Stale pre-wrap seqno after crossing 0 must not regress retired.
    publishMonotonic(&page, 0xFFFFFFFFu, 0u);
    assert(page.retired == 0x00000002u);

    // Signed 32-bit half-space boundary: retired - fence == 0x7FFFFFFF (retired) vs 0x80000000 (pending).
    publishMonotonic(&page, 0x80000005u, 0u, true);
    assert(pollMemstore(&page, 0x00000006u) == 1);
    assert(pollMemstore(&page, 0x00000005u) == 0);
}

void testReadOnlySharedPageAndConcurrency()
{
    const size_t pageSize = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    assert(pageSize >= 4096);

    // Create a single shared file-backed page mapped RW (kernel) and RO (userspace) to mirror kIOMapReadOnly.
    FILE *tmp = tmpfile();
    assert(tmp != nullptr);
    const int fd = fileno(tmp);
    assert(ftruncate(fd, static_cast<off_t>(pageSize)) == 0);

    void *rwMap = mmap(nullptr, pageSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    void *roMap = mmap(nullptr, pageSize, PROT_READ, MAP_SHARED, fd, 0);
    assert(rwMap != MAP_FAILED && roMap != MAP_FAILED);

    auto *kPage = static_cast<volatile NativeAdrenoAbiFencePage *>(rwMap);
    memset(rwMap, 0, pageSize);
    __atomic_store_n(&kPage->version, NativeAdrenoFencePageVersion, __ATOMIC_RELAXED);
    __atomic_store_n(&kPage->retired, 0xFFFFF000u, __ATOMIC_RELAXED);
    __atomic_store_n(&kPage->flags, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&kPage->magic, NativeAdrenoFencePageMagic, __ATOMIC_RELEASE);

    const NativeAdrenoAbiFencePage *uPage = validateMappedPage(roMap, pageSize);
    assert(uPage != nullptr);
    assert(pollMemstore(uPage, 0xFFFFF000u) == 1);
    assert(pollMemstore(uPage, 0xFFFFF001u) == 0);

    // Concurrent monotonic producer (crossing UINT32_MAX) and lockless RO reader.
    constexpr uint32_t kSteps = 100000;
    const uint32_t startSeq = 0xFFFFF000u;
    std::atomic<bool> done{false};
    std::thread reader([&] {
        uint32_t lastSeen = startSeq;
        while (!done.load(std::memory_order_acquire)) {
            const uint32_t r = __atomic_load_n(&uPage->retired, __ATOMIC_ACQUIRE);
            assert(static_cast<int32_t>(r - lastSeen) >= 0);
            if (r != 0)
                assert(pollMemstore(uPage, r) == 1);
            lastSeen = r;
        }
    });

    for (uint32_t i = 1; i <= kSteps; ++i) {
        const uint32_t seq = startSeq + i;
        publishMonotonic(kPage, seq, 0u);
    }
    done.store(true, std::memory_order_release);
    reader.join();

    const uint32_t finalSeq = startSeq + kSteps;
    assert(pollMemstore(uPage, finalSeq) == 1);
    assert(pollMemstore(uPage, finalSeq + 1u) == 0);

    // Verify lost transition immediately propagates to RO mapping.
    __atomic_or_fetch(&kPage->flags, NativeAdrenoFenceFlagLost, __ATOMIC_RELEASE);
    assert(pollMemstore(uPage, finalSeq) == -1);

    assert(munmap(roMap, pageSize) == 0);
    assert(munmap(rwMap, pageSize) == 0);
    fclose(tmp);
}

#ifdef GPU_TEST_WITH_A830FENCE
void testRealA830FencePublication()
{
    uint32_t memptrs[1024]{};
    memptrs[1] = 0xFFFFFFFEu;

    A830Fence fence;
    A830FenceConfig cfg{};
    cfg.memptrs = memptrs;
    cfg.irq = nullptr; // no IRQ -> polling() is true
    assert(fence.start(cfg) == kIOReturnSuccess);

    NativeAdrenoAbiFencePage page{};
    fence.setFencePage(&page);
    assert(validateMappedPage(&page, sizeof(page)) == &page);
    assert(page.retired == 0xFFFFFFFEu);
    assert((page.flags & NativeAdrenoFenceFlagPolling) != 0);
    assert(pollMemstore(&page, 0xFFFFFFFEu) == -1); // polling falls back

    // Advance memptrs across wraparound and signal.
    __atomic_store_n(&memptrs[1], 0x00000003u, __ATOMIC_RELEASE);
    fence.signal();
    assert(__atomic_load_n(&page.retired, __ATOMIC_ACQUIRE) == 0x00000003u);

    // Lost flag set/clear roundtrip.
    fence.markLost();
    assert((__atomic_load_n(&page.flags, __ATOMIC_ACQUIRE) & NativeAdrenoFenceFlagLost) != 0);
    fence.clearLost();
    assert((__atomic_load_n(&page.flags, __ATOMIC_ACQUIRE) & NativeAdrenoFenceFlagLost) == 0);

    // Force complete during recovery publishes directly.
    fence.forceComplete(0x00000042u);
    assert(__atomic_load_n(&page.retired, __ATOMIC_ACQUIRE) == 0x00000042u);

    fence.setFencePage(nullptr);
    fence.stopWatchdog();
}
#endif

} // namespace

int main()
{
    testValidationAndFallback();
    testSeqnoWraparoundAndMonotonicity();
    testReadOnlySharedPageAndConcurrency();
#ifdef GPU_TEST_WITH_A830FENCE
    testRealA830FencePublication();
#endif
    printf("PASS: gpu-retired-fence-memstore (ABI, wraparound, RO shared page, concurrency%s)\n",
#ifdef GPU_TEST_WITH_A830FENCE
           ", A830Fence"
#else
           ""
#endif
    );
    return 0;
}
