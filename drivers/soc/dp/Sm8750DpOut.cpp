// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 DPU 12.0 external-display scanout pipeline (CTL1 / LM4 / DMA0 / INTF0).
//
// Facts: drivers/soc/display/Sm8750Dpu/DpuHw.h (SM8750 DPU 12.0 offsets/bits),
// DpuCursor.h (DMA/PipeDefaults/BGRA format/unpack/opmode/LM blend values),
// and mainline msm dpu_hw_intf.c / dpu_encoder_phys_vid.c / dpu_hw_ctl.c for the
// DP INTF timing conventions. Flow adapted from work/opd/Opd2515DpuProbe.cpp
// dpoStartPipeLocked/dpoFlipHalfLocked (OPD is DPU 13.0 with a different block
// layout: no REC0 offset, CTL at +0x20000, no CTL_START; those are not copied).
//
// Layout:
//   DPU base          0x0ae01000 (map 0x93000)
//   CTL1              0x0ae16000  (DPU CMD/VIDEO control path 1; CTL0 is the panel's)
//   LM4               0x0ae48000  (layer mixer 4 -> PINGPONG 4 -> INTF0 mux)
//   DMA0              0x0ae25000  (SSPP DMA pipe 0; single rect, no scaling)
//   INTF0             0x0ae34000  (DP controller 0 stream interface)
//   framebuffer       0xFD6E0000  (fix6: A front, B back at 0xFE4F0000, both in
//                                  the splash reservation; the permanent layout
//                                  uses the extfb hole 0xE4000000/0xE4E10000;
//                                  identity-mapped by the DPU stream 0x800
//                                  apps-SMMU bank, below 4 GiB for SRC0)
#include "Sm8750DpOut.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

namespace sm8750dpout {
namespace {

// --------------------------------------------------------------------------------------------- facts
constexpr uint64_t kMdp = 0x0ae01000ULL;      // DT display-controller@ae01000 "mdp", DPU 12.0
constexpr uint32_t kMdpBytes = 0x93000u;      // DT len
// fix6: the front buffer of the external double buffer (DpExt.h kFramebufferPhys). The back buffer (0xFE4F0000) is staged by
// flipTo(); the DPU scans whichever one is latched, so the copy thread never writes the buffer being scanned. Both are in the
// splash reservation for the fast layout (DpExt.h: permanent layout uses the extfb hole 0xE4000000/0xE4E10000 instead).
constexpr uint64_t kFbBase = 0xfd6e0000ULL;
constexpr uint32_t kFbStride = 10240u;        // 2560 * 4
constexpr uint32_t kActiveW = 2560u, kActiveH = 1440u;
constexpr uint32_t kSize = (kActiveH << 16) | kActiveW;   // 0x05A00A00
constexpr uint32_t kFbAddr32 = uint32_t(kFbBase);

// Block bases relative to kMdp (DpuHw.h).
constexpr uint32_t kCtlBase = 0x15000u, kCtlStride = 0x1000u;
constexpr uint32_t kLmBase = 0x44000u, kLmStride = 0x1000u;
constexpr uint32_t kIntfBase = 0x34000u, kIntfStride = 0x1000u;
constexpr uint32_t kDma0Base = 0x24000u;

constexpr unsigned kCtlIdx = 1u;    // external: CTL1
constexpr unsigned kLmIdx = 4u;     // external: LM4
constexpr unsigned kIntfIdx = 0u;   // external: INTF0 (DP)
constexpr uint32_t kCtl1 = kCtlBase + kCtlStride * kCtlIdx;    // 0x16000
constexpr uint32_t kLm4 = kLmBase + kLmStride * kLmIdx;        // 0x48000
constexpr uint32_t kIntf0 = kIntfBase + kIntfStride * kIntfIdx; // 0x34000
constexpr uint32_t kDma0 = kDma0Base;

// DPU TOP interrupts (DpuHw.h / DpuSlices.h): INTF0 underrun is TOP0 bit 24; INTR_STATUS +0x14, clear +0x18.
constexpr uint32_t kTopIntrStatus = 0x014u, kTopIntrClear = 0x018u;
constexpr uint32_t kIntrIntf0Underrun = 1u << 24;

// CTL (DpuHw.h: kCtl*).
constexpr uint32_t kCtlTop = 0x014u, kCtlFlush = 0x018u, kCtlIntfActive = 0x0f4u, kCtlFetchActive = 0x0fcu,
                   kCtlIntfFlush = 0x110u, kCtlPipeActive = 0x12cu, kCtlLayerActive = 0x130u, kCtlIntfMaster = 0x134u;
// Flush mask: DMA0 bit 11, LM4 bit 10 (kLmFlushBit[4]), CTL bit 17, INTF bit 31 (INTF0 via CTL_INTF_FLUSH bit 0).
constexpr uint32_t kDma0FlushBit = 1u << 11, kLm4FlushBit = 1u << 10, kCtlFlushCtl = 1u << 17, kIntfFlushBit = 1u << 31;
constexpr uint32_t kFlushMask = kDma0FlushBit | kLm4FlushBit | kCtlFlushCtl | kIntfFlushBit;   // 0x80020c00
constexpr uint32_t kCtlTopVideo = 0xf0000000u;   // VM group 0xf, bit 17 (command mode) clear = video mode
constexpr uint32_t kDma0ActiveBit = 1u << 0;     // kPipes[DMA0].activeBit
constexpr uint32_t kLm4ActiveBit = 1u << kLmIdx; // CTL_LAYER_ACTIVE bit 4
constexpr uint32_t kIntf0ActiveBit = 1u << kIntfIdx;

// DMA0 SSPP (DpuHw.h kSrc*/kOut*/...; values from DpuCursor.h PipeDefaults and cursor constants).
constexpr uint32_t kSrcSize = 0x00u, kSrcXy = 0x08u, kOutSize = 0x0cu, kOutXy = 0x10u, kSrc0Addr = 0x14u,
                   kSrc1Addr = 0x18u, kSrc2Addr = 0x1cu, kSrc3Addr = 0x20u, kYStride0 = 0x24u, kYStride1 = 0x28u,
                   kSrcFormat = 0x30u, kUnpack = 0x34u, kOpMode = 0x38u, kConstColor = 0x3cu, kUbwcStatic = 0x44u,
                   kFetchConfig = 0x48u, kDangerLut = 0x60u, kSafeLut = 0x64u, kQosCtrl = 0x6cu, kCreqLut0 = 0x74u,
                   kCreqLut1 = 0x78u, kCdpCntl = 0x134u, kUbwcError = 0x138u, kMultirect = 0x170u;
constexpr uint32_t kPixExt[3] = {0x100u, 0x110u, 0x120u};   // SSPP_SW_PIX_EXT C0, C1/C2, C3 (DpuCursor.h)
constexpr uint32_t kFormatBgra = 0x000236ffu;   // linear XRGB8888 (alpha ignored): the base layer is opaque, as OPD's DMA0
constexpr uint32_t kUnpackBgra = 0x03020001u;   // B, G, R, A byte order
constexpr uint32_t kOpModePeOverride = 1u << 31;
constexpr uint32_t kFetchConfigDefault = 0x00000087u;
constexpr uint32_t kQosCtrlDefault = 0x00000001u;
constexpr uint32_t kDangerLutLinear = 0x0003ffffu;
constexpr uint32_t kSafeLutLinear = 0x0000fe00u;
constexpr uint32_t kCreqLut0Linear = 0x22335777u;
constexpr uint32_t kCreqLut1Linear = 0x00112222u;
constexpr uint32_t kCdpCntlDefault = 0x00000009u;

// LM4 (DpuHw.h kLm*; blend values from DpuCursor.h for a BGRA plane with per-pixel alpha).
constexpr uint32_t kLmOpMode = 0x00u, kLmOutSize = 0x04u, kLmBgSrcSel = 0x14u, kLmBorder0 = 0x1cu, kLmBorder1 = 0x20u;
constexpr unsigned kLmStages = 11u;
constexpr uint32_t lmStage(unsigned s) { return 0x40u + 0x30u * s; }
constexpr uint32_t kLmBlendOp = 0x0u, kLmFgSrcSel = 0x4u, kLmConstAlpha = 0x8u;
constexpr uint32_t kNoSource = 0xc0c0u;
constexpr uint32_t kStage0Source = 0xc000u | 0u;            // DMA type 0, rect 0, pipe id 0 (DMA0)
constexpr uint32_t kBlendOpaque = 0x100u;                    // FG_ALPHA_FG_CONST | BG_ALPHA_BG_CONST: opaque base layer (OPD)
constexpr uint32_t kConstAlpha = 0x03ff0000u;               // v12 10-bit combined alpha: fg=0x3ff (1.0), bg=0

// INTF (DpuHw.h kIntf*).
constexpr uint32_t kIntfEn = 0x000u, kIntfConfig = 0x004u, kIntfHsyncCtl = 0x008u, kIntfVsyncPeriod = 0x00cu,
                   kIntfVsyncWidth = 0x014u, kIntfDispVStart = 0x01cu, kIntfDispVEnd = 0x024u, kIntfActVStart = 0x02cu,
                   kIntfActVEnd = 0x034u, kIntfDispHctl = 0x03cu, kIntfActHctl = 0x040u, kIntfBorder = 0x044u,
                   kIntfUnderflowColor = 0x048u, kIntfHsyncSkew = 0x04cu, kIntfPolarity = 0x050u, kIntfConfig2 = 0x060u,
                   kIntfDataHctl = 0x064u, kIntfActiveDataHctl = 0x068u, kIntfPanelFormat = 0x090u, kIntfCountEn = 0x0a8u,
                   kIntfFrameCount = 0x0acu, kIntfLineCount = 0x0b0u, kIntfMux = 0x25cu, kIntfStatus = 0x26cu;
constexpr uint32_t kIntfCfgActiveH = 1u << 29, kIntfCfgActiveV = 1u << 30, kIntfCfgProgFetch = 1u << 31;
constexpr uint32_t kIntfCfg2DataHctl = 1u << 4;
constexpr uint32_t kPanelFormatRgb888 = 0x213fu;   // msm: bpc_g=3 | bpc_b<<2=3 | bpc_r<<4=3 | 0x21<<8 (DpuColdLink reads 0x213f)
constexpr uint32_t kCountersOn = 3u;               // frame + line counters

// --------------------------------------------------------------------------------- runtime stream timing
// The raster is fixed (2560x1440); the vertical total / back porch (and the DP pixel clock, owned by the DP
// side) select 120 / 100 / 60 Hz. Everything below is derived from the DpExternalTiming the bridge chose, so
// the DPU INTF0 timing and the DP controller's MSA/TU are built from the same numbers (fix7):
//   120 Hz: htotal 2720, vtotal 1525 (vfp 3, vsync 5, vbp 77), pclk 497.75 MHz, H+ / V-
//   100 Hz: htotal 2720, vtotal 1510 (vfp 3, vsync 5, vbp 62), pclk 410.5 MHz, H+ / V-
//    60 Hz: htotal 2720, vtotal 1481 (vfp 3, vsync 5, vbp 33), pclk 241.5 MHz, H+ / V-
// hsync 32 / hfp 48 / hbp 80 are the same in all three EDID DTDs.
struct IntfTiming {
    uint32_t hTotal, hSync, hbp, hfp;
    uint32_t vTotal, vSync, vbp, vfp;
    uint32_t polarity;   // INTF_POLARITY_CTL: bit0 = HSYNC negative, bit1 = VSYNC negative
    uint32_t pixelHz;
    uint32_t refreshHz;
};

bool makeTiming(const sm8750dp::DpExternalTiming &timing, IntfTiming &out)
{
    const sm8750dp::DpExternalAxis &h = timing.horizontal, &v = timing.vertical;
    if (h.active != kActiveW || v.active != kActiveH || !h.total || !v.total || !h.syncWidth || !v.syncWidth)
        return false;
    if (uint32_t(h.total) != h.active + h.syncWidth + h.backPorch + h.frontPorch)
        return false;
    if (uint32_t(v.total) != v.active + v.syncWidth + v.backPorch + v.frontPorch)
        return false;
    out.hTotal = h.total;
    out.hSync = h.syncWidth;
    out.hbp = h.backPorch;
    out.hfp = h.frontPorch;
    out.vTotal = v.total;
    out.vSync = v.syncWidth;
    out.vbp = v.backPorch;
    out.vfp = v.frontPorch;
    out.polarity = (v.positiveSync ? 0u : 2u) | (h.positiveSync ? 0u : 1u);
    out.pixelHz = timing.pixelHz;
    const uint64_t pixels = uint64_t(h.total) * v.total;
    out.refreshHz = pixels ? uint32_t((uint64_t(timing.pixelHz) + pixels / 2u) / pixels) : 0u;
    return out.hTotal && out.vTotal && out.refreshHz;
}

// DP INTF layout. msm dpu_encoder_phys_vid.c folds the front porches into the back porches only when
// wide_bus_en is set (2 px/clk); this pipeline is 1 px/clk, so it keeps the non-folded porches, then
// dpu_hw_intf.c shifts DISPLAY_V_START by hsync+hbp, subtracts hfp from DISPLAY_V_END, puts both HCTLs on
// the active window, and sets ACTIVE_H/V_EN (INTF_CONFIG bits 29/30). The non-folded (OPD-tested) layout:
//   hbp' = hbp, hfp' = 0, vbp' = vbp, vfp' = 0, hsync_skew = 0
//   HCTL = DATA_HCTL = ((htotal - hfp - 1) << 16) | (hsync + hbp)
//   DISPLAY_V_START = (vsync + vbp) * htotal + hStart
//   DISPLAY_V_END = (vtotal - vfp) * htotal - 1 - hfp
//   ACTIVE_V_START = DISPLAY_V_START ; ACTIVE_V_END = VSTART + height * htotal - 1
// (120 Hz: HCTL 0x0A6F0070, VSTART 223152, VEND 4139791, AVEND 4139951; 60 Hz: VSTART 103472, VEND 4020111,
//  AVEND 4020271 - the numbers work/fix3-1440p.md derived for the 60 Hz build.)
// The folded layout below is kept for a future wide-bus (2 px/clk) experiment; kDpLegacyOtdLayout selects.
constexpr bool kDpLegacyOtdLayout = true;   // non-widebus 1 px/clk: no hfp/vfp fold; matches OPD's tested DPU 13 layout
constexpr uint32_t kDpConfig2 = kIntfCfg2DataHctl;   // DATA_HCTL_EN only: no wide bus, no DSC

// ------------------------------------------------------------------------------------------- state
IOLock *gLock = nullptr;
IOMemoryMap *gMap = nullptr;
volatile uint8_t *gMdp = nullptr;
bool gStarted = false;   // INTF0 enabled and latched
bool gTouched = false;   // we may have programmed CTL1/INTF0 (stop must disarm)
IntfTiming gTiming{};    // the timing INTF0 is running at while gStarted (fix7)
uint32_t gFrontPhys = kFbAddr32;   // front buffer DMA0 scans: A, or the back flipTo() last latched (fix6/fix7)

bool sameTiming(const IntfTiming &a, const IntfTiming &b)
{
    return a.hTotal == b.hTotal && a.hSync == b.hSync && a.hbp == b.hbp && a.hfp == b.hfp &&
           a.vTotal == b.vTotal && a.vSync == b.vSync && a.vbp == b.vbp && a.vfp == b.vfp &&
           a.polarity == b.polarity;
}

__attribute__((noinline)) uint32_t mmioRd(uint32_t off)
{
    uint32_t value = 0;
    const uintptr_t address = reinterpret_cast<uintptr_t>(gMdp) + off;
    __asm__ volatile("ldr %w0, [%1]\n\tdsb ld" : "=r"(value) : "r"(address) : "memory");
    return value;
}

__attribute__((noinline)) void mmioWr(uint32_t off, uint32_t value)
{
    const uintptr_t address = reinterpret_cast<uintptr_t>(gMdp) + off;
    __asm__ volatile("dsb st\n\tstr %w0, [%1]\n\tdsb sy" : : "r"(value), "r"(address) : "memory");
}

void note(const char *fmt, ...)
{
    char buffer[224];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof buffer, fmt, args);
    va_end(args);
    IOLog("Sm8750DpOut: %s\n", buffer);
}

bool ensureMappedLocked()
{
    if (gMap && gMdp) return true;
    IODeviceMemory *memory = IODeviceMemory::withRange(kMdp, kMdpBytes);
    if (!memory) {
        note("MMIO window 0x%llx unavailable", (unsigned long long)kMdp);
        return false;
    }
    IOMemoryMap *map = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    if (!map) {
        note("MMIO map 0x%llx (0x%x) failed", (unsigned long long)kMdp, kMdpBytes);
        return false;
    }
    volatile uint8_t *va = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    if (!va) {
        map->release();
        note("MMIO map 0x%llx has no virtual address", (unsigned long long)kMdp);
        return false;
    }
    gMap = map;
    gMdp = va;
    note("mapped DPU 0x%llx + 0x%x at %p", (unsigned long long)kMdp, kMdpBytes, (void *)va);
    return true;
}

// ------------------------------------------------------------------------------------------- blocks
// DMA0: single rect, full-frame BGRA, no scaling, no UBWC. Values follow DpuCursor::program start path.
void programDma0()
{
    mmioWr(kDma0 + kSrc1Addr, 0);
    mmioWr(kDma0 + kSrc2Addr, 0);
    mmioWr(kDma0 + kSrc3Addr, 0);
    mmioWr(kDma0 + kYStride1, 0);
    mmioWr(kDma0 + kMultirect, 0);
    mmioWr(kDma0 + kConstColor, 0);
    mmioWr(kDma0 + kUbwcStatic, 0);
    mmioWr(kDma0 + kFetchConfig, kFetchConfigDefault);
    mmioWr(kDma0 + kDangerLut, kDangerLutLinear);
    mmioWr(kDma0 + kSafeLut, kSafeLutLinear);
    mmioWr(kDma0 + kCreqLut0, kCreqLut0Linear);
    mmioWr(kDma0 + kCreqLut1, kCreqLut1Linear);
    mmioWr(kDma0 + kCdpCntl, kCdpCntlDefault);
    mmioWr(kDma0 + kQosCtrl, kQosCtrlDefault);
    mmioWr(kDma0 + kSrcFormat, kFormatBgra);
    mmioWr(kDma0 + kUnpack, kUnpackBgra);
    mmioWr(kDma0 + kOpMode, kOpModePeOverride);
    mmioWr(kDma0 + kUbwcError, 1u << 31);   // write-1-to-clear stale error
    for (uint32_t ext : kPixExt) {
        mmioWr(kDma0 + ext, 0);
        mmioWr(kDma0 + ext + 4, 0);
        mmioWr(kDma0 + ext + 8, kSize);
    }
    mmioWr(kDma0 + kSrc0Addr, gFrontPhys);
    mmioWr(kDma0 + kYStride0, kFbStride);
    mmioWr(kDma0 + kSrcSize, kSize);
    mmioWr(kDma0 + kSrcXy, 0);
    mmioWr(kDma0 + kOutSize, kSize);
    mmioWr(kDma0 + kOutXy, 0);
}

// LM4: one stage (0) with DMA0 only; all other stages no source. Opaque XRGB base layer.
void programLm4()
{
    mmioWr(kLm4 + kLmOpMode, mmioRd(kLm4 + kLmOpMode) & ~(1u << 31));   // not a split-pair right mixer
    mmioWr(kLm4 + kLmOutSize, kSize);
    mmioWr(kLm4 + kLmBgSrcSel, kNoSource);
    mmioWr(kLm4 + kLmBorder0, 0);
    mmioWr(kLm4 + kLmBorder1, 0);

    const uint32_t s0 = kLm4 + lmStage(0);
    mmioWr(s0 + kLmConstAlpha, kConstAlpha);
    mmioWr(s0 + kLmBlendOp, kBlendOpaque);
    mmioWr(s0 + kLmFgSrcSel, kStage0Source);
    for (unsigned s = 1; s < kLmStages; ++s) {
        const uint32_t st = kLm4 + lmStage(s);
        mmioWr(st + kLmFgSrcSel, kNoSource);
        mmioWr(st + kLmBlendOp, 0);
        mmioWr(st + kLmConstAlpha, 0);
    }
}

// INTF0 timing engine, still disabled, at the given stream timing (see kDpLegacyOtdLayout).
void programIntf0(const IntfTiming &t)
{
    const uint32_t hbp = kDpLegacyOtdLayout ? t.hbp : t.hbp + t.hfp;
    const uint32_t hfp = kDpLegacyOtdLayout ? t.hfp : 0u;
    const uint32_t vbp = kDpLegacyOtdLayout ? t.vbp : t.vbp + t.vfp;
    const uint32_t vfp = kDpLegacyOtdLayout ? t.vfp : 0u;
    const uint32_t hsyncCtl = (t.hTotal << 16) | t.hSync;
    const uint32_t vsyncPeriod = t.vTotal * t.hTotal;
    const uint32_t vsyncPulse = t.vSync * t.hTotal;
    const uint32_t hStart = t.hSync + hbp;
    const uint32_t hEnd = t.hTotal - hfp - 1u;
    const uint32_t hctl = (hEnd << 16) | hStart;
    const uint32_t dataHctl = ((hStart + kActiveW - 1u) << 16) | hStart;   // data window = active width
    const uint32_t dispVStart = (t.vSync + vbp) * t.hTotal + hStart;   // hsync_skew = 0
    const uint32_t dispVEnd = (t.vTotal - vfp) * t.hTotal - 1u - hfp;
    const uint32_t actVEnd = dispVStart + kActiveH * t.hTotal - 1u;
    const uint32_t cfg = (mmioRd(kIntf0 + kIntfConfig) & ~kIntfCfgProgFetch) | kIntfCfgActiveH | kIntfCfgActiveV;
    mmioWr(kIntf0 + kIntfHsyncCtl, hsyncCtl);
    mmioWr(kIntf0 + kIntfVsyncPeriod, vsyncPeriod);
    mmioWr(kIntf0 + kIntfVsyncWidth, vsyncPulse);
    mmioWr(kIntf0 + kIntfDispHctl, hctl);
    mmioWr(kIntf0 + kIntfDispVStart, dispVStart);
    mmioWr(kIntf0 + kIntfDispVEnd, dispVEnd);
    mmioWr(kIntf0 + kIntfActHctl, hctl);
    mmioWr(kIntf0 + kIntfActVStart, dispVStart);
    mmioWr(kIntf0 + kIntfActVEnd, actVEnd);
    mmioWr(kIntf0 + kIntfBorder, 0);
    mmioWr(kIntf0 + kIntfUnderflowColor, 0xff);
    mmioWr(kIntf0 + kIntfHsyncSkew, 0);
    mmioWr(kIntf0 + kIntfPolarity, t.polarity);
    mmioWr(kIntf0 + kIntfCountEn, kCountersOn);
    mmioWr(kIntf0 + kIntfConfig, cfg);
    mmioWr(kIntf0 + kIntfPanelFormat, kPanelFormatRgb888);
    mmioWr(kIntf0 + kIntfConfig2, kDpConfig2);
    mmioWr(kIntf0 + kIntfDataHctl, dataHctl);
    mmioWr(kIntf0 + kIntfActiveDataHctl, 0);   // msm leaves active_data_hctl 0 for the full-width window
    mmioWr(kIntf0 + kIntfMux, (mmioRd(kIntf0 + kIntfMux) & ~0xfu) | kLmIdx);   // LM4 -> PP4 -> INTF0
}

// CTL1: video mode, DMA0 -> LM4 -> INTF0. No CTL_START: video mode latches on CTL_FLUSH + INTF enable
// (docs/drivers/dpu.md: "video mode needs no START"; OPD 13.0 likewise; only the panel wake path uses START).
void programCtl1()
{
    mmioWr(kCtl1 + kCtlTop, kCtlTopVideo);
    mmioWr(kCtl1 + kCtlIntfActive, kIntf0ActiveBit);
    mmioWr(kCtl1 + kCtlFetchActive, kDma0ActiveBit);
    mmioWr(kCtl1 + kCtlPipeActive, kDma0ActiveBit);
    mmioWr(kCtl1 + kCtlLayerActive, kLm4ActiveBit);
    mmioWr(kCtl1 + kCtlIntfMaster, 0);   // single INTF, not a bonded master
}

// Stop only what this driver owns: INTF0 off, CTL1 active bits cleared, LM4 stage 0 source removed.
void disarmLocked()
{
    mmioWr(kIntf0 + kIntfEn, 0);
    uint32_t st = 0;
    for (unsigned i = 0; i < 600; ++i) {   // up to 60 ms for the engine to stop at a frame boundary
        st = mmioRd(kIntf0 + kIntfStatus);
        if ((st & 1u) == 0) break;
        IODelay(100);
    }
    mmioWr(kCtl1 + kCtlIntfActive, 0);
    mmioWr(kCtl1 + kCtlFetchActive, 0);
    mmioWr(kCtl1 + kCtlPipeActive, 0);
    mmioWr(kCtl1 + kCtlLayerActive, 0);
    mmioWr(kCtl1 + kCtlIntfMaster, 0);
    const uint32_t s0 = kLm4 + lmStage(0);
    mmioWr(s0 + kLmFgSrcSel, kNoSource);
    mmioWr(s0 + kLmBlendOp, 0);
    mmioWr(s0 + kLmConstAlpha, 0);
    mmioWr(kCtl1 + kCtlIntfFlush, kIntf0ActiveBit);
    mmioWr(kCtl1 + kCtlFlush, kFlushMask);
    for (unsigned i = 0; i < 200; ++i) {   // best effort: the latch may not complete with INTF stopped
        if ((mmioRd(kCtl1 + kCtlFlush) & kFlushMask) == 0) break;
        IODelay(100);
    }
    if (st & 1u) note("INTF0 still reports running after disable (status=0x%08x)", st);
}

bool startLocked(const IntfTiming &t)
{
    if (!ensureMappedLocked()) return false;

    if (gStarted) {
        if ((mmioRd(kIntf0 + kIntfEn) & 1u) && (mmioRd(kIntf0 + kIntfStatus) & 1u)) {
            if (sameTiming(gTiming, t)) return true;
            note("start: running at another timing (vtotal %u -> %u); re-arming", gTiming.vTotal, t.vTotal);
        } else {
            note("start: state says running but INTF0 is off; re-arming");
        }
        disarmLocked();
        gStarted = false;
        gTouched = false;
    }

    // Refuse a CTL1/INTF0 that someone else (or a previous boot stage) is driving.
    const uint32_t ctlIntf = mmioRd(kCtl1 + kCtlIntfActive);
    const uint32_t ctlLayer = mmioRd(kCtl1 + kCtlLayerActive);
    const uint32_t ctlPipe = mmioRd(kCtl1 + kCtlPipeActive);
    const uint32_t ctlFetch = mmioRd(kCtl1 + kCtlFetchActive);
    const uint32_t intfEn = mmioRd(kIntf0 + kIntfEn);
    const uint32_t intfStatus = mmioRd(kIntf0 + kIntfStatus);
    if ((ctlIntf | ctlLayer | ctlPipe | ctlFetch) != 0u || (intfEn & 1u) || (intfStatus & 1u)) {
        note("REFUSED: CTL1/INTF0 not idle (ctl1 intf=0x%x layer=0x%x pipe=0x%x fetch=0x%x; intf0 en=0x%x status=0x%x)",
             ctlIntf, ctlLayer, ctlPipe, ctlFetch, intfEn, intfStatus);
        return false;
    }

    gTouched = true;

    programDma0();
    programLm4();
    programIntf0(t);
    programCtl1();

    const uint32_t hbp = kDpLegacyOtdLayout ? t.hbp : t.hbp + t.hfp;
    const uint32_t hfp = kDpLegacyOtdLayout ? t.hfp : 0u;
    const uint32_t vbp = kDpLegacyOtdLayout ? t.vbp : t.vbp + t.vfp;
    const uint32_t vfp = kDpLegacyOtdLayout ? t.vfp : 0u;
    const uint32_t hStart = t.hSync + hbp;
    const uint32_t hEnd = t.hTotal - hfp - 1u;
    note("programmed: fb=0x%08x %ux%u@%u (%u.%02u MHz) BGRA stride=%u; hsync_ctl=0x%08x vperiod=%u vpulse=%u "
         "vstart=%u vend=%u avstart=%u avend=%u hctl=0x%08x data_hctl=0x%08x cfg2=0x%x pol=0x%x layout=%s",
         gFrontPhys, kActiveW, kActiveH, t.refreshHz, t.pixelHz / 1000000u, (t.pixelHz / 10000u) % 100u, kFbStride,
         (t.hTotal << 16) | t.hSync, t.vTotal * t.hTotal, t.vSync * t.hTotal,
         (t.vSync + vbp) * t.hTotal + hStart, (t.vTotal - vfp) * t.hTotal - 1u - hfp,
         (t.vSync + vbp) * t.hTotal + hStart, (t.vSync + vbp) * t.hTotal + hStart + kActiveH * t.hTotal - 1u,
         (hEnd << 16) | hStart, ((hStart + kActiveW - 1u) << 16) | hStart, kDpConfig2, t.polarity,
         kDpLegacyOtdLayout ? "opd-legacy" : "dp-bottom-right");
    note("TOP: intf_sel=0x%08x split=0x%08x dce=0x%08x dp_phy=0x%08x",
         mmioRd(0x004u), mmioRd(0x2f4u), mmioRd(0x450u), mmioRd(0x460u));

    const uint32_t frames0 = mmioRd(kIntf0 + kIntfFrameCount);
    mmioWr(kCtl1 + kCtlIntfFlush, kIntf0ActiveBit);   // msm trigger_flush_v1: INTF sub-flush before CTL_FLUSH
    mmioWr(kCtl1 + kCtlFlush, kFlushMask);
    mmioWr(kIntf0 + kIntfEn, 1);                      // timing engine last

    bool flushed = false;
    for (unsigned i = 0; i < 1000; ++i) {             // up to 100 ms for the CTL latch
        if ((mmioRd(kCtl1 + kCtlFlush) & kFlushMask) == 0u) { flushed = true; break; }
        IODelay(100);
    }

    bool running = false;
    uint32_t status = 0, frames1 = frames0;
    for (unsigned i = 0; i < 1000; ++i) {             // up to 100 ms for engine on + a frame advance
        status = mmioRd(kIntf0 + kIntfStatus);
        frames1 = mmioRd(kIntf0 + kIntfFrameCount);
        if ((status & 1u) && frames1 != frames0) { running = true; break; }
        IODelay(100);
    }

    const uint32_t ctlFlush = mmioRd(kCtl1 + kCtlFlush);
    const uint32_t topStatus = mmioRd(kTopIntrStatus);
    const bool underrun = (topStatus & kIntrIntf0Underrun) != 0u;
    if (underrun) mmioWr(kTopIntrClear, kIntrIntf0Underrun);

    if (!flushed || !running) {
        note("FAILED: flushed=%u running=%u (intf0 en=0x%x status=0x%x frames %u->%u, ctl1 flush=0x%08x, top=0x%08x)",
             flushed ? 1u : 0u, running ? 1u : 0u, mmioRd(kIntf0 + kIntfEn), status, frames0, frames1, ctlFlush, topStatus);
        disarmLocked();
        gTouched = false;
        gStarted = false;
        return false;
    }

    gStarted = true;
    gTiming = t;
    note("started: %ux%u@%u (%u.%02u MHz, vtotal %u) INTF0 running, frames %u->%u, ctl1 flush=0x%08x, intf0 status=0x%x, underrun=%s",
         kActiveW, kActiveH, t.refreshHz, t.pixelHz / 1000000u, (t.pixelHz / 10000u) % 100u, t.vTotal,
         frames0, frames1, ctlFlush, status, underrun ? "yes (cleared)" : "no");
    return true;
}

}  // namespace

bool start(const sm8750dp::DpExternalTiming &timing)
{
    IntfTiming t;
    if (!makeTiming(timing, t)) {
        IOLog("Sm8750DpOut: refusing stream timing (%ux%u, htotal %u, vtotal %u, pclk %u): not a 2560x1440 DTD\n",
              timing.horizontal.active, timing.vertical.active, timing.horizontal.total, timing.vertical.total,
              timing.pixelHz);
        return false;
    }
    if (!gLock) {
        IOLock *lock = IOLockAlloc();
        if (!lock) {
            IOLog("Sm8750DpOut: IOLockAlloc failed\n");
            return false;
        }
        gLock = lock;
    }
    IOLockLock(gLock);
    const bool ok = startLocked(t);
    IOLockUnlock(gLock);
    return ok;
}

void stop()
{
    if (!gLock) return;
    IOLockLock(gLock);
    if (gMdp && gTouched) {
        note("stopping external pipeline (INTF0 off, CTL1 active cleared)");
        disarmLocked();
        gTouched = false;
        gStarted = false;
    } else {
        gStarted = false;
    }
    IOLockUnlock(gLock);
}

// fix6/fix7: back to A for the next start; called on teardown (stopStream) and the TPG mode change, never by a retime.
void resetFront()
{
    if (!gLock) return;
    IOLockLock(gLock);
    if (gFrontPhys != kFbAddr32) {
        note("front reset: 0x%08x -> 0x%08x (A)", gFrontPhys, kFbAddr32);
        gFrontPhys = kFbAddr32;
    }
    IOLockUnlock(gLock);
}

bool active()
{
    if (!gLock) return false;
    IOLockLock(gLock);
    bool on = false;
    if (gStarted && gMdp) {
        on = (mmioRd(kIntf0 + kIntfEn) & 1u) && (mmioRd(kIntf0 + kIntfStatus) & 1u);
    }
    IOLockUnlock(gLock);
    return on;
}

// fix6 double buffer: stage DMA0 SRC0 (0x0ae25014) and write CTL1_FLUSH's DMA0 bit (bit 11); the DPU latches the new
// address at the next frame boundary and clears the flush bit then. Only the pipe's own flush bit is written, as
// Sm8750Dpu's Flipper does for a pipe address change (DpuFlip.h flipFlushMask); INTF_EN and the timing are untouched.
// Polling is the same mechanism startLocked() already uses for the first CTL1 flush, so no IRQ is needed (INTF0's vsync is
// TOP0 bit 25, which Sm8750Dpu's SPI 83 handler owns; flipping through it would couple the two drivers).
bool flipTo(uint32_t fbPhys, uint32_t *latchUs)
{
    if (!gLock) return false;
    IOLockLock(gLock);
    bool ok = false;
    uint32_t us = 0;
    if (gStarted && gMdp && gTouched && (fbPhys & 3u) == 0u &&
        (mmioRd(kIntf0 + kIntfEn) & 1u) && (mmioRd(kIntf0 + kIntfStatus) & 1u)) {
        __asm__ volatile("dsb sy" ::: "memory");   // the copy thread's WC stores before the DPU may fetch the buffer
        const uint64_t t0 = mach_absolute_time();
        mmioWr(kDma0 + kSrc0Addr, fbPhys);
        mmioWr(kCtl1 + kCtlFlush, kDma0FlushBit);
        for (unsigned i = 0; i < 1250; ++i) {   // up to 25 ms; a frame is 8.33 ms and the flush clears when it latches
            if ((mmioRd(kCtl1 + kCtlFlush) & kDma0FlushBit) == 0u) {
                ok = true;
                break;
            }
            IODelay(20);
        }
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
        us = static_cast<uint32_t>(ns / 1000ull);
        if (ok) gFrontPhys = fbPhys;   // the next start()/retime re-arms this front, not A
        if (!ok) note("flipTo 0x%08x: CTL1_FLUSH bit 11 did not clear in %u us (flush=0x%08x, intf0 status=0x%x)",
                      fbPhys, us, mmioRd(kCtl1 + kCtlFlush), mmioRd(kIntf0 + kIntfStatus));
    }
    IOLockUnlock(gLock);
    if (latchUs) *latchUs = us;
    return ok;
}

// fix6 single-buffer mitigation: wait until the next frame boundary is leadUs away. LINE_COUNT counts the lines of the
// current frame (0..vtotal-1); when it does not read such a value nothing is waited for. The caller starts a top-down copy
// then: each band is written before the scanout reaches it while the copy keeps ahead of the scanline (no second buffer).
bool waitFrameLead(uint32_t leadUs, uint32_t *waitedUs)
{
    if (!gLock) return false;
    IOLockLock(gLock);
    bool ok = false;
    uint32_t waited = 0;
    if (gStarted && gMdp && gTouched && (mmioRd(kIntf0 + kIntfEn) & 1u)) {
        if (leadUs > 2000u) leadUs = 2000u;
        const uint64_t leadNs = uint64_t(leadUs) * 1000ull;
        // fix7: the frame length depends on the running timing (vtotal and pixel clock), not on 120 Hz constants.
        const uint32_t vTotal = gTiming.vTotal ? gTiming.vTotal : 1525u;
        const uint32_t lineNs = gTiming.pixelHz
            ? uint32_t((uint64_t(gTiming.hTotal) * 1000000000ull + gTiming.pixelHz / 2u) / gTiming.pixelHz)
            : 5465u;
        const uint64_t t0 = mach_absolute_time();
        for (unsigned i = 0; i < 1000; ++i) {   // at most ~20 ms (a frame is 8.33 / 10 / 16.67 ms)
            const uint32_t line = mmioRd(kIntf0 + kIntfLineCount) & 0xffffu;
            if (line > vTotal) break;            // not an in-frame line count: do not guess
            const uint64_t remainNs = uint64_t(vTotal - line) * lineNs;
            if (remainNs <= leadNs) {
                ok = true;
                break;
            }
            IODelay(20);
        }
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
        waited = static_cast<uint32_t>(ns / 1000ull);
    }
    IOLockUnlock(gLock);
    if (waitedUs) *waitedUs = waited;
    return ok;
}

uint32_t frameCount()
{
    if (!gLock) return 0;
    IOLockLock(gLock);
    const uint32_t frames = (gMdp && gStarted) ? mmioRd(kIntf0 + kIntfFrameCount) : 0u;
    IOLockUnlock(gLock);
    return frames;
}

}  // namespace sm8750dpout
