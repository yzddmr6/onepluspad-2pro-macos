/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_RING_H
#define NATIVE_ADRENO_RING_H
#include <IOKit/IOTypes.h>
#include <stddef.h>
#include <stdint.h>

/* One Gen8 (A830) command processor ring and its timestamp fence, not a scheduler (ARCHITECTURE 4.9, 4.10, 4.13); A830Rings has the two.
 * Register indices are GPU-space dword offsets; the platform adds the MMIO base and multiplies by four. The ring object only
 * owns the ring memory, the memptrs page and the write pointer: A830Cp::startRing programs CP_RB_BASE/CNTL/RPTR_ADDR(_BV)
 * (KGSL gen8_rb_start order) and A830Cp::startCp starts the SQE. attach() binds and clears the memory and never touches a
 * register; the hardware RPTR/WPTR found at start are only recorded by A830Cp (ARCHITECTURE 10 #1).
 * Ring and memptrs CPU addresses must be write-combined (or otherwise non-cacheable) views of the same IOVAs mapped in the GPU
 * context (ARCHITECTURE 4.14.1): publication is a barrier before the WPTR write, never a cache clean of the ring. The memptrs
 * page is struct msm_rbmemptrs: +0 BR RPTR shadow, +4 completed fence, +8 BV RPTR shadow, +12 BV fence (ARCHITECTURE 4.13.1).
 * The CP runs one ring at a time, so a submission only moves the software's write pointer and tells A830Rings (more).
 * Every WPTR write is the KGSL fenced write (gen8_fenced_write, ARCHITECTURE 4.13.2): write, barrier, read the GMU AHB fence
 * status, and while WRITEDROPPED0 is set wait 10 us and write again, at most 200 times; the 200th failure is an error that
 * leaves the ring poisoned for the recovery (never a silent success).
 * The callers serialize every method. Nothing on the submit path logs, cleans caches or reads registers other than through the fenced
 * WPTR write. */
struct NativeAdrenoRingIo {
    void *cookie;
    /* Return zero only on a completed access. */
    int (*write32)(void *,uint32_t reg,uint32_t value);
    int (*read32)(void *,uint32_t reg,uint32_t *value);
    int (*barrier)(void *);   /* dsb sy */
    /* Optional: the GMU AHB fence status (GMUAO_AHB_FENCE_STATUS, bit 0 WRITEDROPPED0: a write to a fenced GPU register was
     * dropped while the GX domain was not ready); clear != 0 also clears it. Without it, WPTR writes are not checked. */
    void *fence_cookie;
    int (*fence_status)(void *,int clear,uint32_t *status);
    /* Optional: busy-wait between fenced WPTR retries (IODelay); without it the retries follow each other directly. */
    void (*delay_us)(void *,uint32_t us);
    /* There is more in the ring: the CP hears of it now, or when it comes to this ring. An error: nothing reaches the CP any more. */
    IOReturn (*more)(void *);
    void *more_cookie;
};
/* What lets the CP leave the ring for another and come back; GPU addresses. */
struct NativeAdrenoRingSwitch {
    uint64_t record,postamble;                           /* where it keeps the ring's state; what it runs when it leaves */
    uint32_t postamble_words;
    bool anywhere;                                       /* in the middle of a submission too, not only after one */
    uint32_t first;                                      /* the submissions are numbered from here */
};
/* The registers the ring emits into packets or reads, as GPU-space dword offsets (Gen8 values in NativeAdrenoRingGen8Regs). */
struct NativeAdrenoRingRegs {
    uint32_t base,cntl,rptr_addr,bv_rptr_addr;           /* CP_RB_BASE 0x800, CP_RB_CNTL 0x802, CP_RB_RPTR_ADDR 0x804,
                                                            CP_RB_RPTR_ADDR_BV 0x808 (A830Cp::startRing; never SQE_CNTL) */
    uint32_t wptr;                                       /* CP_RB_WPTR 0x807 */
    uint32_t scratch;                                    /* CP_SCRATCH_GLOBAL[2] 0x82C: each fence's number (A7XX 0x885) */
    uint32_t sram_init,slice_sram_init,sram_init_status; /* 0x449, 0x5E8 (0: none), 0x19F (A7XX 0x50E, -, 0x50F) */
};
extern const NativeAdrenoRingRegs NativeAdrenoRingGen8Regs;
struct NativeAdrenoRingWptrStats {
    uint32_t writes;     /* fenced WPTR writes */
    uint32_t dropped;    /* writes the fence dropped at least once */
    uint32_t retries;    /* repeated writes in total */
    uint32_t slow;       /* writes that needed more than NativeAdrenoRingWptrSlowAfter retries (recorded, ARCHITECTURE 4.13.2) */
    uint32_t failures;   /* writes still dropped after the last retry: the ring is poisoned, the device goes to recovery */
};
enum : uint32_t {
    NativeAdrenoRingSwitchWords = 17,        /* CP_SET_PSEUDO_REG and CP_SET_AMBLE (a6xx_emit_set_pseudo_reg) */
    NativeAdrenoRingYieldWords = 5,          /* CP_CONTEXT_SWITCH_YIELD (a6xx_flush_yield) */
    NativeAdrenoRingMarkerWords = 2,         /* before and after the user words the CP may leave in the middle */
    NativeAdrenoRingBetweenWords = 8,        /* two markers and two CP_THREAD_CONTROL */
    NativeAdrenoRingPrologueWords = 11+NativeAdrenoRingSwitchWords,   /* framed prologue without the context entry */
    NativeAdrenoRingResetWords = 28,         /* a6xx_set_pagetable()'s A8XX context entry (two SRAM init writes) */
    NativeAdrenoRingFenceWords = 7,          /* kernel submissions: CP_SCRATCH_GLOBAL[2] + CACHE_CLEAN|IRQ timestamp */
    NativeAdrenoRingFramedFenceWords = 31+NativeAdrenoRingYieldWords,   /* user submissions: scratch, BV timestamp, BR wait, ring timestamp */
    NativeAdrenoRingGapWords = 8,            /* never filled: a full ring is never mistaken for an empty one */
    NativeAdrenoRingWptrRetries = 200,       /* KGSL GMU_CORE_LONG_WAKEUP_RETRY_LIMIT */
    NativeAdrenoRingWptrSlowAfter = 100,     /* KGSL GMU_CORE_SHORT_WAKEUP_RETRY_LIMIT: recorded */
    NativeAdrenoRingWptrDelayUs = 10,        /* KGSL GMU_CORE_WAKEUP_DELAY_US */
    NativeAdrenoRingFenceBvOffset = 12       /* msm_rbmemptrs.bv_fence */
};
class NativeAdrenoRing final {
    NativeAdrenoRingIo io_{};
    NativeAdrenoRingRegs regs_{};
    NativeAdrenoRingWptrStats wptr_{};
    volatile uint32_t *ring_=nullptr,*fence_=nullptr;
    size_t ring_bytes_=0,fence_bytes_=0;
    uint64_t ring_iova_=0,fence_iova_=0;
    NativeAdrenoRingSwitch switch_{};
    uint32_t next_=0,given_=0,issued_=0;                 /* given_: the write pointer the CP has */
    bool attached_=false,poisoned_=false,reset_pending_=false;
    uint32_t context_=0;
    IOReturn poison();
    size_t switchWords(uint32_t *words,size_t at) const;
    /* wait: the fence a context entry waits for. */
    IOReturn emitPrologue(uint32_t at,bool reset,uint32_t wait,uint32_t *end);
    IOReturn emitFence(uint32_t at,uint32_t seqno,uint32_t *end);
    IOReturn emitFramedFence(uint32_t at,uint32_t seqno,uint32_t *end);
    IOReturn submitWords(const uint32_t *words,size_t word_count,uint32_t *fence,int kind,bool notify=true);
public:
    NativeAdrenoRing()=default;
    NativeAdrenoRing(const NativeAdrenoRing &)=delete;
    NativeAdrenoRing &operator=(const NativeAdrenoRing &)=delete;
    /* ring_bytes is a power of two in [8KiB,1MiB]; ring_iova must be aligned to ring_bytes. fence_bytes >=64 and fence_iova
     * 8-aligned. All inputs are validated before the ring words and the memptrs page are cleared; no register is written
     * (A830Cp::startRing programs the ring). Software pointers start at 0 and the first framed submission carries the context entry
     * (Linux emits it for the first context after hw_init). */
    IOReturn attach(const NativeAdrenoRingIo *,void *ring,size_t ring_bytes,uint64_t ring_iova,
        void *fence,size_t fence_bytes,uint64_t fence_iova,const NativeAdrenoRingSwitch &);
    /* Kernel command stream followed by the 7-word timestamp fence (CP_SCRATCH_GLOBAL[2], CP_EVENT_WRITE7 CACHE_CLEAN with
     * IRQ to memptrs+4), committed with one fenced WPTR update. The words are copied. kIOReturnBusy: the ring is full now;
     * kIOReturnNoResources: the stream can never fit this ring. */
    IOReturn submit(const uint32_t *words,size_t word_count,uint32_t *fence);
    /* User command buffers: Linux a7xx_submit() framing (BR/BV threads, CCU invalidates, BV timestamp, BR wait) and, on a
     * context change, the A8XX context entry of a6xx_set_pagetable() with both SRAM init writes and the 0x19F wait. */
    IOReturn submitFramed(const uint32_t *words,size_t word_count,uint32_t *fence,bool notify=true);
    /* For the user words, in front of an IB that begins a command buffer and is not the first; returns how many words it wrote. */
    size_t between(uint32_t *words) const;
    /* Packets without a timestamp fence (CP_ME_INIT, CP_SET_SECURE_MODE: KGSL/Linux spin on RPTR == WPTR instead). wptr
     * receives the new write index, which the CP has consumed everything at when CP_RB_RPTR equals it (A830Cp::waitIdle). */
    IOReturn submitRaw(const uint32_t *words,size_t word_count,uint32_t *wptr);
    /* Linux a8xx_preempt_start(), once per start of the CP and before any job: the ring's record, and a chance to leave. */
    IOReturn begin();
    /* After packets without a fence, once jobs may come: an idle CP leaves its ring only if a yield was the last thing both its threads read. */
    IOReturn rest();
    /* A write to registers behind the GMU's AHB fence; dropped: the fence status bit that says it did not arrive. */
    enum class Pass {Normal,First,Resume};
    IOReturn writeFenced(uint32_t reg,uint64_t value,unsigned words,uint32_t dropped,Pass pass=Pass::Normal);
    /* While the CP runs this ring: its write pointer, unless it has that. */
    IOReturn catchUp(Pass pass=Pass::Normal);
    /* The CP is about to take the write pointer from the ring's record. */
    uint32_t give() {return given_=writeIndex();}
    /* The client whose submission comes next; a change of client is a context switch (a6xx_set_pagetable()). */
    void useContext(uint32_t context) {if(context!=context_) {context_=context;reset_pending_=true;}}
    /* After the recovery re-initialized the GPU (ARCHITECTURE 4.13.4): ring words and pointers back to 0, memptrs RPTR shadows 0, the
     * memptrs fences set to the last fence issued, the poison lifted, and the next framed submission carries the context entry. The
     * fence numbering continues. Call before A830Cp::startRing/startCp. */
    IOReturn recover();
    bool attached() const {return attached_;}
    bool poisoned() const {return __atomic_load_n(&poisoned_,__ATOMIC_ACQUIRE);}
    uint32_t lastSubmitted() const {return __atomic_load_n(&issued_,__ATOMIC_ACQUIRE);}
    uint32_t completed() const {return __atomic_load_n(&fence_[1],__ATOMIC_ACQUIRE);}
    uint32_t writeIndex() const {return __atomic_load_n(&next_,__ATOMIC_ACQUIRE);}
    size_t ringBytes() const {return ring_bytes_;}
    uint64_t ringIova() const {return ring_iova_;}
    uint64_t memptrsIova() const {return fence_iova_;}
    /* The memptrs page. Null before attach. */
    const volatile uint32_t *memptrs() const {return fence_;}
    const NativeAdrenoRingWptrStats &wptrStats() const {return wptr_;}
    const NativeAdrenoRingRegs &regs() const {return regs_;}
};
#endif
