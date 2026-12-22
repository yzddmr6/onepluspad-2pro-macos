// SPDX-License-Identifier: BSD-2-Clause-Patent
// Erhai DP external: the fixed configuration of the second NativeGopDisplay instance on the same AppleParavirtGPU nub. It is enabled
// only by boot-arg sm8750-dp-ext=1; without it the personality is refused in probe() and nothing of this runs. The instance is a fixed
// 2560x1440@120 external display (600x340 mm, the EDID 120 Hz DTD) backed by a physical framebuffer in the splash region, not by the
// boot console's Video; it touches no panel hardware and runs none of the panel's callouts.
#pragma once
#include <stdint.h>

namespace erhaidpext {

// Identity of the second personality (drivers/soc/display/gop/NativeGopDisplay.json: NativeGopDisplayExternal).
constexpr const char *kRole = "erhai-dp-ext";
constexpr const char *kMatchCategory = "NativeGopDisplayExternal";
constexpr const char *kUuid = "4E474F50-4449-5350-0001-0000000000E1";
constexpr const char *kProductName = "Erhai DP external";
constexpr uint32_t kProductId = 0x0e01;

// The raster: 2560x1440, 600x340 mm, and the three EDID DTDs the monitor exposes for it (all H+ / V-, HTotal 2720,
// hfp 48 / hsync 32 / hbp 80, vfp 3 / vsync 5): 120 Hz (497.75 MHz, VTotal 1525, vbp 77), 100 Hz (410.5 MHz,
// VTotal 1510, vbp 62) and 60 Hz (241.5 MHz, VTotal 1481, vbp 33). Each entry is published as one IOMFB timing
// element; the same IDs are the ones the DP side (Sm8750Dp / DpExternalModes.h) selects by. ID 1000 is the
// default (the 120 Hz mode fix5/fix6 ran) and kTimingID below is the first timing element's ID; the DP side maps
// 1000 -> 120 Hz, 1001 -> 100 Hz, 1002 -> 60 Hz (keep the two tables in sync: they are in separate kexts).
constexpr uint32_t kWidth = 2560;
constexpr uint32_t kHeight = 1440;
constexpr uint32_t kWidthMM = 600;
constexpr uint32_t kHeightMM = 340;

struct Timing {
    uint32_t id;        // IOMFB timing element ID (and the DPTimingModeId request value)
    uint32_t width, height;
    uint32_t refreshHz; // PreciseSyncRate published as refreshHz << 16
    uint32_t pixelHz;   // real EDID pixel clock, IOAVVideoTimingData +68
    uint32_t hfp, hsync, hbp;
    uint32_t vfp, vsync, vbp;
};

constexpr Timing kTimings[] = {
    {1000, kWidth, kHeight, 120, 497750000, 48, 32, 80, 3, 5, 77},
    {1001, kWidth, kHeight, 100, 410500000, 48, 32, 80, 3, 5, 62},
    {1002, kWidth, kHeight, 60, 241500000, 48, 32, 80, 3, 5, 33},
};
constexpr uint32_t kTimingCount = sizeof kTimings / sizeof kTimings[0];
constexpr uint32_t kDefaultTimingId = 1000;
constexpr uint32_t kMaxRefreshHz = 120;   // fastest rate: IOMFBDisplayRefresh minimum interval
constexpr uint32_t kMinRefreshHz = 60;    // slowest rate: IOMFBDisplayRefresh maximum interval

// Kept for the existing DpExt callers/log lines: the default (120 Hz) timing.
constexpr uint32_t kRefreshHz = 120;
constexpr uint32_t kHfp = 48;
constexpr uint32_t kHsync = 32;
constexpr uint32_t kHbp = 80;
constexpr uint32_t kVfp = 3;
constexpr uint32_t kVsync = 5;
constexpr uint32_t kVbp = 77;

constexpr const Timing *timingForId(uint32_t id)
{
    for (uint32_t i = 0; i < kTimingCount; ++i)
        if (kTimings[i].id == id)
            return &kTimings[i];
    return nullptr;
}

constexpr uint32_t kRowBytes = 10240;
// The frame stores (fix6): 2560 * 4 = 10240 bytes a row, 14.0625 MiB a frame (0xE10000). The external display is double buffered
// for the DPU frame-boundary flip: A (front, what Sm8750DpOut starts DMA0 on) and B (back, A + kFramebufferBytes).
//
// FAST / DEFAULT LAYOUT (what this fix6 patch boots): both frames inside ABL's existing 43 MiB splash reservation
// (0xFC800000..0xFF300000, reserved-memory/splash@fc800000 in ABL's live FDT; the boot chain already keeps XNU out of it, so no
// boot-chain rebuild is needed). The last 16.17 MiB of the boot console (0xFD6E0000..0xFE70C000 = rows ~1150..2399 of 3392x2400)
// are overlapped: A takes 0xFD6E0000..0xFE4F0000 (16.17 MiB of console + 2.21 MiB free tail, 0xFE4F0000..0xFE70C000) and B takes
// 0xFE4F0000..0xFF300000 (the fix5 buffer, 2.21 MiB of console tail). The internal panel runs DPU flips after boot, so the console
// is only its fallback ("boot-back") image: if an internal flip is refused or its GPU fence does not retire, the bottom ~52% of the
// panel shows external frame content instead of the boot splash. No clear at setup: the first external frame overwrites A.
//
// PERMANENT LAYOUT (recommended for a release, no console overlap): carve extfb@e4000000 { reg = <0 0xE4000000 0 0x1C20000>; }
// in boards/erhai/erhai.dts (tools/erhai-memory.py turns it into kErhaiBoardReserved -> UEFI MemoryMapLib + DarwinLoader, so XNU's
// low "outside" map never contains it) and set kFramebufferPhys=0xE4000000, kFramebufferBPhys=0xE4E10000; that needs the boot
// chain (erhai-esp.fd / boot-esp-persistent.img) rebuilt, not just the kexts. 0xE4000000..0xE5C20000 lies in the ABL-granted low
// run 0xE3720000..0xF3800000 (verified with tools/erhai-memory.py on tests/linux_uefi/fixtures/android-live-sanitized.dtb).
// Both layouts are inside the DPU's apps-SMMU identity window (0x80000000..0xFFFFFFFF) and below 4 GiB for DMA0's 32-bit SRC0.
// Splash cannot be grown to 60 MiB: llcc-lpi@ff800000 sits at 0xFF800000..0x100000000, so 0xFC800000..0xFF800000 (48 MiB) is the
// largest safe splash, and 31.05 MiB console + 2x14.06 MiB frames do not fit in it.
constexpr uint64_t kFramebufferPhys = 0xFD6E0000ULL;    // A (front)
constexpr uint64_t kFramebufferBPhys = 0xFE4F0000ULL;   // B (back)
constexpr uint64_t kFramebufferBytes = uint64_t(kRowBytes) * kHeight;   // 0xE10000
constexpr uint64_t kFramebufferRegion = 2 * kFramebufferBytes;          // 0x1C20000 = 28.125 MiB

// sourceLimits: MaxSrcRectTotal = 0 and no per-pipe limits, as the v0.8.2 external display published.
constexpr uint32_t kMaxSrcRectTotal = 0;

}  // namespace erhaidpext
