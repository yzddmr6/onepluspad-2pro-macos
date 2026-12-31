// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 apps SMMU stage-1 bank programming follows Sm8750Wifi/WifiSmmuWindow.h.
// Stream identity comes from the audio IOMMU groups in the board device tree.
#include "Hardware.h"
#include "ErhaiAudioBoard.h"
#include "../../common/smmu/Sm8750Dsp/Sm8750DspDomain.h"
#include <Sm8750SmmuLock.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
namespace erhai {
using namespace sm8750wifi::iova;
namespace {
Mmio mmu;
IOBufferMemoryDescriptor *pcm, *tables;
constexpr unsigned page = 4096;
bool windowPrepared;
bool speakerPinsPrepared;
IOBufferMemoryDescriptor *allocate(unsigned bytes) {
    auto *b = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), bytes, 0x0000000ffffff000ULL);
    if (b && b->prepare() != kIOReturnSuccess) { b->release(); return nullptr; }
    return b;
}
void drop(IOBufferMemoryDescriptor *&buffer) {
    if (buffer) { buffer->complete(); buffer->release(); buffer = nullptr; }
}
}
template<bool invalidate>
static void syncCache(void *p, unsigned bytes) {
    uint64_t ctr; asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uintptr_t line = 4ULL << ((ctr >> 16) & 15);
    for (uintptr_t at=uintptr_t(p)&~(line-1); at<uintptr_t(p)+bytes; at+=line) {
        if (invalidate) asm volatile("dc ivac, %0" :: "r"(at) : "memory");
        else asm volatile("dc cvac, %0" :: "r"(at) : "memory");
    }
    asm volatile("dsb sy" ::: "memory");
}
void dmaClean(void *p, unsigned bytes) { syncCache<false>(p,bytes); }
void dmaInvalidate(void *p, unsigned bytes) { syncCache<true>(p,bytes); }
void *pcmAt(unsigned offset) { return static_cast<uint8_t *>(pcm->getBytesNoCopy())+offset; }
bool preparePcmWindow() {
    if (windowPrepared) return true;
    if (pcm || tables || mmu.map) return false;
    sm8750dsp::Domain<Mmio, sizeof(erhai_audio_sids)/sizeof(*erhai_audio_sids)> domain{
        mmu, erhai_audio_sids, ERHAI_AUDIO_SMMU_SIZE, nowMs};
    bool ok = mmu.open(ERHAI_AUDIO_SMMU, ERHAI_AUDIO_SMMU_SIZE);
    if (ok) {
        tables=allocate(3*page); pcm=allocate(pcmBytes);
        ok = tables && pcm;
    }
    bool rolledBack = true;
    uint64_t data = 0;
    if (ok) {
        IOByteCount ptBytes=0, span=0;
        uint64_t pa=tables->getPhysicalSegment(0,&ptBytes,kIOMemoryMapperNone);
        data=pcm->getPhysicalSegment(0,&span,kIOMemoryMapperNone);
        auto *t=static_cast<uint64_t *>(tables->getBytesNoCopy());
        ok = t && pcm->getBytesNoCopy() && pa && data && !(pa%page) && !(data%page) &&
             ptBytes>=3*page && span>=pcmBytes && (pa+3*page)<=1ULL<<36 && (data+pcmBytes)<=1ULL<<36;
        if (ok) {
            bzero(t,3*page); bzero(pcmAt(0),pcmBytes);
            t[pcmIova>>30]=(pa+page)|kDescTable;
            t[512+((pcmIova>>21)&511)]=(pa+2*page)|kDescTable;
            for (unsigned i=0; i<pcmBytes/page; ++i) t[1024+i]=(data+i*page)|kLeafRw|3;
            dmaClean(t,3*page); dmaClean(pcmAt(0),pcmBytes);
            {
                Sm8750AppsSmmuGuard smmuGuard(0x41554430u);
                ok = smmuGuard.held && domain.bind(pa);
                if (!ok) rolledBack = domain.rollbackSmmu();
            }
            IOLog("ErhaiAudio: PCM SMMU bank %u matches %u IOVA %#x PA %#llx bytes %u ok %d\n",domain.bank,domain.nMatches,pcmIova,data,pcmBytes,ok);
        }
    }
    if (!ok) {
        if (!rolledBack) {
            IOLog("ErhaiAudio: SMMU restore failed, keeping PCM and tables pinned\n");
        } else {
            mmu.close(); drop(tables); drop(pcm);
        }
        return false;
    }
    windowPrepared = true;
    return true;
}
bool preparePlaybackHardware() {
    if (!preparePcmWindow()) return false;
    if (!speakerPinsPrepared) speakerPinsPrepared = linkPins(true);
    if (!speakerPinsPrepared) IOLog("ErhaiAudio: amplifier link pin setup failed\n");
    return speakerPinsPrepared;
}
void releasePlaybackHardware() {
    if (speakerPinsPrepared) {
        linkPins(false);
        speakerPinsPrepared = false;
    }
}
}
