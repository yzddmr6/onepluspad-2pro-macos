// SPDX-License-Identifier: BSD-2-Clause-Patent
// NativeGopDisplay: macOS 27's display on piano's panel without a display controller driver. An IOMobileFramebufferLegacy
// (IOMobileGraphicsFamily) whose scanout is the linear BGRA framebuffer the firmware left running: ABL's splash region, which
// UEFI's SimpleFbDxe exposes as the GOP and DarwinBoot hands to XNU as the boot console (boot_args Video, PE_state.video). The DPU
// pipeline ABL started keeps scanning that memory at the panel's refresh; this driver only writes it. No display register is touched.
//
// The CPU copy of each swap's main IOSurface into the boot framebuffer, with the family hooks AppleParavirtDisplay (vma2) overrides
// (provenance: UPSTREAM). There is no virtio-gpu scanout and no wait for a virtual GPU's 3D work; the defaults are the panel's.
//
// The copy is a composition (GopCompose.h, host-tested; docs/drivers/native-gop-display.md §5a): layer 0 (the frame) with layer 1
// (WindowServer's cursor, 'BGRA' premultiplied) blended over it at the layer's origin, and a cursor-only swap redraws only the cursor's
// old and new rectangles. A swap completes only once its own job is done: the family hands the surface it replaces back to WindowServer
// at the completion, and WindowServer draws into it at once. In flip mode Sm8750Dpu shows both layers itself, and what it refuses is
// copied.
//
// Discovery: IOMobileFramebuffer.framework (iomfb_populate_all_display_infos) counts the DisplayPortCount of the AppleParavirtGPU
// services when an /arm-io node is compatible "paravirtualizedgraphics,gpu", and waits for that many framebuffers. The native ADT has
// such a node (boot/adt/make-erhai-adt.py) and this kext provides the nub, AppleParavirtGPU (end of
// this file), so no other display kext is linked natively. probe() takes the nub only on a node marked native-gop-display (that
// opt-in ADT's own node), not with boot-arg native-gop-display=0, and not when an /arm-io/virtio-gpu exists (a virtual machine's
// ADT, where another display driver owns the nub); the refusal strings below still name the VM-era display kext of that case.
//
// A second instance is the display on the USB-C port (fOutput; boot-arg sm8750-dp, a board with [display.external]): plugged while
// Sm8750Dp has one, its frames always the DPU's own, for it has no framebuffer to compose into.
//
// Every step logs "NativeGopDisplay: ..." (IOLog), so the pstore console mailbox of a headless boot tells how far it got.
#include "IOMobileFramebufferABI.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <LogLine.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/device_tree.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include "../Sm8750Dpu/Sm8750DpuFlipClient.h"   // the zero-copy flip's request (native-gop-display-flip=1)
#include "../Sm8750Dpu/DpuHw.h"
#include "SurfacePixels.h"
#include "GopCompose.h"                        // the composition and the swap pipeline (portable, tests/gop_host.cpp)
#include "GopScale.h"
#include "GopExternal.h"                       // the display on the USB-C port
#include "GopDensity.h"
#include "GopPanelPower.h"
#include "ErhaiBacklightClient.h"
#include "Sm8750PowerContract.h"
#include "GopFrameInfo.h"                      // FrameInfo key enumeration (tests/gop_host.cpp)
#include "GopRefresh.h"                        // the fixed refresh contract (tests/gop_host.cpp)
#include "SwapChainTimeline.h"                 // swap_wait retirement & VBlank timeline
#include "GopColorLog.h"                       // the colour entry points (tests/gop_host.cpp)
#include "GopShot.h"
#include "CopyRows.h"
#include "FrameTrace.h"                       // the frame timeline ring (machdep.erhai_trace_display_on, off by default)
#include "GpuFrame.h"
#include "Sm8750GpuScale.h"

using gopcompose::Job;
using gopcompose::Rect;

extern "C" task_t kernel_task;

SYSCTL_DECL(_machdep);
static constexpr unsigned kCopyThreads = 6;   // the bands a composition's rows are divided into

static bool gFrameTimed;     // a frame is under way whose deadline the GPU's clock follows: one at a time, also as the other display takes over

// The panel's frame timeline (FrameTrace.h): swap submitted, programmed with its GPU fence, fence seen by the copy thread, flip call
// and its latch, content counted as shown.
static ErhaiTraceRing gDisplayTrace = {0, 16384, 0, nullptr}, gDisplayTraceIdle = {0, 1, 0, nullptr};
static struct sysctl_oid gDisplayTraceOids[2];
static bool gDisplayTraceRegistered = false;
static int displayTraceControl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    return erhaiTraceControl(&gDisplayTrace, oid, req);
}
static int displayTraceRead(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
    return erhaiTraceRead(&gDisplayTrace, req);
}

// A line longer than the console's 254 characters goes out in pieces (drivers/common/log/LogLine.h).
#define GOPLOG(fmt, ...) erhai_log::logf("NativeGopDisplay: ", fmt, ##__VA_ARGS__)

// The offsets of macOS 27.3's mac17j collection (UPSTREAM): each is the one the family's own functions use.
// IOMobileFramebufferLegacy (instance 0x23a0)
static constexpr size_t kCurrentSwap = 8192;       // the swap being programmed
static constexpr size_t kSwapQueueFirst = 8200;    // TAILQ head of the pending swaps
static constexpr size_t kSwapQueueLast = 8208;     // its tqh_last
static constexpr size_t kFenceQueueFirst = kSwapQueueFirst + 16;   // TAILQ head of fence-pending swaps
static constexpr size_t kDisplayWidth = 8624;      // display_width() / display_height()
static constexpr size_t kDisplayHeight = 8628;
static constexpr size_t kLastCompletedSwap = 8636;  // u32: the swap swap_complete_gated finished last
static constexpr size_t kSystemPowerState = 8652;   // u32: setPowerState's state
static constexpr size_t kAPIPowerState = 8656;      // u32: setAPIPowerState's state
static constexpr size_t kHardwarePowered = 8660;    // u32: the display is powered (swap_wait fails kIOReturnOffline while it is 0)
static constexpr size_t kVsyncClients = 0x2078;
// IOMobileFramebuffer (instance 144): set before power management in AppleParavirtDisplay's start_hardware block
static constexpr size_t kHardwareStarted = 140;
// IOMFBSwapIORequest
static constexpr size_t kSwapLayers = 1144;        // bit 0: main surface, bit 1: cursor surface
static constexpr size_t kSwapID = 1140;            // u32: the swap's ID
static constexpr size_t kSwapDropReasons = 1164;   // programmed when nothing but bit 3 is set, else dropped
static constexpr size_t kSwapInfoA = 1072;         // swap info words 3 and 4
static constexpr size_t kSwapAcceptedTime = 1080;
static constexpr size_t kSwapInfoB = 1136;
static constexpr size_t kSwapMainSurface = 3336;   // layer i's surface at + 8 * i
static constexpr unsigned kSwapLayerCount = gopcompose::kLayers;
// The swap's dirty region: IOMobileFramebufferLegacy::swap_submit(IOMFBSwapRec *, ...) copies 16 bytes of the client's record to +417 and
// one bit to +552; getCurrentDirtyRegion_gated() returns the current swap + 417 when +552 bit 0 is set. The 16 bytes are an IOMFBRect
// (x, y, width, height; GopCompose.h dirtyRegion). The layers' source and destination rectangles beside it: +17 + 16 i and +81 + 16 i.
static constexpr size_t kSwapDirtyRegion = 417;
static constexpr size_t kSwapDirtyValid = 552;
static constexpr size_t kSwapLayerSourceRect = 17;
static constexpr size_t kSwapLayerDestRect = 81;
static constexpr size_t kSwapNext = 4040;          // TAILQ entry of the queue
static constexpr size_t kSwapPrev = 4048;
// 2026-11-21 (BRIGHTNESS-SLIDER.md): the swap's brightness in the client's record (27.3 IOMobileFramebuffer kern_SwapSetBrightness
// 0x1b5ed92d8 stores 1 at ctx+0x3cc and the nits, a double, at ctx+0x3d6; the record starts at ctx+0x18, as SwapDirtyRegion's
// ctx+0x2f0/+0x344 are the family's rec+0x2d8/+0x32c): flag byte rec+0x3b4, packed double rec+0x3be (s_swap_submit reads rec+0x452).
static constexpr size_t kRecBrightnessSet = 0x3b4;
static constexpr size_t kRecBrightnessNits = 0x3be;
static constexpr size_t kRecSwapID = 0xd8;
static constexpr size_t kRecSwapLayers = 0x18c;   // the family's swap_submit copies it to kSwapLayers
// IOMFBNotifyRequest
static constexpr size_t kNotifyAsyncReference = 24;   // OSAsyncReference64 of the user client
static constexpr size_t kNotifyMask = 120;            // which swap info words the client wants; bit 31: as 32-bit halves
static constexpr size_t kNotifyLastTime = 128;        // the time of the previous notification (word 1 is the delta)
// IOAVElement: the element ID and its score
static constexpr size_t kElementID = 16;
static constexpr size_t kElementScore = 24;

template <typename T> static T &at(void *base, size_t offset) {return *reinterpret_cast<T *>(static_cast<uint8_t *>(base) + offset);}

// Kernel interfaces of the collection's kexts with no header here.
void iomfbUpdateSwapInfoState(IOMobileFramebufferLegacy *, IOMFBSwapIORequest *, uint32_t)
    __asm("__ZN25IOMobileFramebufferLegacy28update_swap_info_state_gatedEP18IOMFBSwapIORequest24IOMFBSwapCompletionState");
// 27.3 IOMobileFramebufferLegacy::setDisplayRefreshProperties() (0xfffffe000ac329d0, exported, called by no family code): it calls
// the virtual get_timing_attributes_gated and publishes the six words as the dictionary IOMFBDisplayRefresh (displayMinRefreshInterval,
// ...MachTime, displayMaxRefreshInterval, ...MachTime, displayRefreshStep, ...MachTime); true when published.
bool iomfbSetDisplayRefreshProperties(IOMobileFramebufferLegacy *) __asm("__ZN25IOMobileFramebufferLegacy27setDisplayRefreshPropertiesEv");
void iomfbSwapInfoDispatch(IOMobileFramebufferLegacy *, void *)
    __asm("__ZN25IOMobileFramebufferLegacy31swap_info_notify_dispatch_gatedEPNS_12SwapInfoBlobE");
IOReturn iomfbRelbufInfoDispatch(IOMobileFramebufferLegacy *, uint32_t, uint64_t, uint64_t)
    __asm("__ZN25IOMobileFramebufferLegacy26relbufinfo_notify_dispatchEjyy");
void iomfbSwapNotifyDispatch(IOMobileFramebufferLegacy *, uint64_t, uint64_t, uint64_t)
    __asm("__ZN25IOMobileFramebufferLegacy26swap_notify_dispatch_gatedEyyy");
IOReturn userClientSendAsyncResult(io_user_reference_t *reference, IOReturn, io_user_reference_t *args, UInt32 count, IOOptionBits)
    __asm("__ZN12IOUserClient28sendAsyncResult64WithOptionsEPyiS0_jj");   // protected in IOUserClient.h
uint64_t ioSurfaceWidth(const IOSurface *) __asm("__ZNK9IOSurface8getWidthEv");
uint64_t ioSurfaceHeight(const IOSurface *) __asm("__ZNK9IOSurface9getHeightEv");
uint64_t ioSurfaceBytesPerRow(const IOSurface *) __asm("__ZNK9IOSurface14getBytesPerRowEv");
uint64_t ioSurfaceBaseOffset(const IOSurface *) __asm("__ZNK9IOSurface13getBaseOffsetEv");
uint32_t ioSurfacePixelFormat(const IOSurface *) __asm("__ZNK9IOSurface14getPixelFormatEv");
IOMemoryDescriptor *ioSurfaceMemory(const IOSurface *) __asm("__ZNK9IOSurface19getMemoryDescriptorEv");
uint32_t ioSurfacePlaneCount(const IOSurface *) __asm("__ZNK9IOSurface13getPlaneCountEv");
uint64_t ioSurfacePlaneOffset(const IOSurface *, uint32_t) __asm("__ZNK9IOSurface14getPlaneOffsetEj");
uint64_t ioSurfacePlaneBytesPerRow(const IOSurface *, uint32_t) __asm("__ZNK9IOSurface19getPlaneBytesPerRowEj");
uint64_t ioSurfacePlaneBytesPerElement(const IOSurface *, uint32_t) __asm("__ZNK9IOSurface23getPlaneBytesPerElementEj");
uint64_t ioSurfacePlaneWidth(const IOSurface *, uint32_t) __asm("__ZNK9IOSurface13getPlaneWidthEj");
uint64_t ioSurfacePlaneHeight(const IOSurface *, uint32_t) __asm("__ZNK9IOSurface14getPlaneHeightEj");
uint32_t ioSurfacePlaneElementWidth(const IOSurface *, uint32_t) __asm("__ZNK9IOSurface20getPlaneElementWidthEj");
uint32_t ioSurfacePlaneElementHeight(const IOSurface *, uint32_t) __asm("__ZNK9IOSurface21getPlaneElementHeightEj");
uint32_t ioSurfaceCompressionTypeOfPlane(const IOSurface *, uint32_t) __asm("__ZNK9IOSurface25getCompressionTypeOfPlaneEj");
bool ioSurfaceProhibitsUseCount(const IOSurface *) __asm("__ZNK9IOSurface17prohibitsUseCountEv");
void ioSurfaceIncrementUseCount(IOSurface *) __asm("__ZN9IOSurface19increment_use_countEv");
void ioSurfaceDecrementUseCount(IOSurface *) __asm("__ZN9IOSurface19decrement_use_countEv");
uint64_t ioSurfaceAllocSize(const IOSurface *) __asm("__ZNK9IOSurface12getAllocSizeEv");
SurfacePixels planePixels(const IOSurface *surface, uint32_t plane)
{
    return surfacePixels({ioSurfacePlaneOffset(surface, plane), ioSurfacePlaneWidth(surface, plane), ioSurfacePlaneHeight(surface, plane),
                          ioSurfacePlaneBytesPerRow(surface, plane), static_cast<uint32_t>(ioSurfacePlaneBytesPerElement(surface, plane)),
                          ioSurfacePlaneElementWidth(surface, plane) * ioSurfacePlaneElementHeight(surface, plane),
                          ioSurfaceCompressionTypeOfPlane(surface, plane), ioSurfacePlaneCount(surface), ioSurfaceAllocSize(surface)});
}
// One of Apple's compressed formats in one plane: laid out as SurfacePixels.h says.
bool ownLayout(const IOSurface *surface)
{
    const uint32_t format = ioSurfacePixelFormat(surface);
    return gopcompose::plainFormat(format) != format && ioSurfacePlaneCount(surface) == 1;
}
SurfacePixels framePixels(const IOSurface *surface)
{
    return ownLayout(surface) ? planePixels(surface, 0) : SurfacePixels{ioSurfaceBaseOffset(surface), ioSurfaceBytesPerRow(surface),
                                                                           gopcompose::bytesPerPixel(ioSurfacePixelFormat(surface)), 0, 0};
}
// Only the GPU and the DPU read such a frame: compose() cannot.
bool compressed(const IOSurface *surface) { return ownLayout(surface) && planePixels(surface, 0).flagsBytesPerRow; }
// A cursor surface's glyph rectangle (x, y, width, height) and hot spot (x, y) as six words, returned through x8: AppleParavirtDisplay
// zeroes 24 bytes and reads them so (program_hardware_cursor_gated +0xb8..+0x110). GopCompose.h's glyphRect checks them.
struct IOSurfaceOriginAndExtents {
    uint32_t words[6];
};
IOSurfaceOriginAndExtents ioSurfaceOriginAndExtents(IOSurface *) __asm("__ZN9IOSurface24getImageOriginAndExtentsEv");
// IOAVVideoTimingData: per axis (horizontal, vertical) 32 bytes of which total +4, active +8, sync width +12, back porch +16,
// front porch +20, sync rate +24, sync polarity +28, then the pixel clock at +68.
OSObject *ioavTimingWithData(const void *data, uint32_t standardType, uint32_t timingStandard)
    __asm("__ZN22IOAVVideoTimingElement8withDataEPK19IOAVVideoTimingData16IOAVStandardType23IOAVVideoTimingStandard");
void ioavTimingSetColorElements(OSObject *, OSArray *) __asm("__ZN22IOAVVideoTimingElement16setColorElementsEP7OSArray");
OSObject *ioavColorWithCapabilities(uint32_t standardType, uint32_t depth, uint32_t encoding, uint32_t range, uint32_t eotf,
                                    uint32_t colorimetry, bool, const OSDictionary *, const OSDictionary *, const OSDictionary *,
                                    const OSSet *)
    __asm("__ZN21IOAVVideoColorElement16withCapabilitiesE16IOAVStandardTypej22IOAVVideoPixelEncoding26IOAVVideoColorDynamicRange"
          "18IOAVVideoColorEOTF20IOAVVideoColorimetrybPK12OSDictionaryS7_S7_PK5OSSet");

class NativeGopDisplay : public IOMobileFramebufferLegacy {
    OSDeclareDefaultStructors(NativeGopDisplay)
public:
    IOService *probe(IOService *, SInt32 *) override;
    bool start(IOService *) override;
    void stop(IOService *) override;
    bool start_hardware() override;
    IOReturn stop_hardware_gated() override;
    IOReturn swap_begin_gated() override;
    IOReturn swap_wait(IOMobileFramebufferUserClient *, unsigned int, unsigned int, unsigned int) override;
    IOReturn swap_start(unsigned int *, IOUserClient *) override;
    IOReturn swap_submit(IOMFBSwapRec *, IOUserClient *, unsigned int *) override;
    IOReturn verify_swap(IOMFBSwapIORequest *) override;
    IOReturn swap_layer_map(IOMFBSwapIORequest *, unsigned int) override;
    IOReturn surface_layer_map(IOMFB::AP::DisplayedData *, unsigned int, IOSurface *) override;
    IOReturn surface_layer_unmap(IOMFB::AP::DisplayedData *, unsigned int) override;
    IOReturn set_display_device(unsigned int) override;
    IOReturn set_digital_out_mode(unsigned int, unsigned int) override;
    IOReturn get_block(task *, unsigned int, unsigned int, unsigned long long const *, unsigned int, unsigned char *,
                       unsigned long) const override;
    IOReturn get_block_size(task *, unsigned int, unsigned int *) override;
    IOReturn get_dot_pitch(unsigned int *) override;
    IOReturn get_gamma_table(IOMFBGammaTable *) override;
    IOReturn set_gamma_table(IOMFBGammaTable *) override;
    IOReturn set_color_remap_mode(DisplayColorRemapMode) override;
    IOReturn get_color_remap_mode(DisplayColorRemapMode *) const override;
    IOReturn swap_set_color_matrix(IOMFBColorFixedMatrix *, IOMFBColorMatrixFunction, unsigned int) override;
    IOReturn set_matrix(unsigned int, unsigned long long const (*)[3][3]) override;   // slot 309: Night Shift (GopColorLog.h)
    IOReturn setBrightnessCorrection(unsigned int) override;                            // slot 314: its brightness correction
    IOReturn set_notify_tag_mask_gated(IOMFB_NotificationType, IOMFBNotifyRequest *, unsigned int) override;
    IOReturn supported_frame_info(unsigned int, unsigned int *, char (*)[64], unsigned int *) override;
    bool finfo_support_io_shared_queue() override;
    IOReturn factory_portal(void *, task *) override;
    IOReturn executeFactoryConfigurations_gated() override;
    IOReturn set_frame_info_notification_state_gated(IOMFBNotifyRequest *, bool) override;
    IOReturn do_swap_info_notify_gated(IOMFBNotifyRequest *, const SwapInfoBlob *) override;
    IOReturn notify_swap_done_gated(unsigned int, ::SwapInfoBlob *, unsigned int *, unsigned int) override;
    IOReturn notify_crc_ready_gated(unsigned int) override;
    IOReturn abort_swap_gated(IOMFBSwapIORequest *, IOMFBSwapIORequestHeadName *, IOMFBSwapCompletionState) override;
    bool are_timings_enabled() const override;
    IOReturn do_power_state_change_gated() override;
    IOReturn get_timing_attributes_gated(IOMFB::RefreshTimingAttributes *, bool) const override;

private:
    Sm8750DpuOutputId fOutput;   // the panel, or the display on the USB-C port
    bool isExternal() const { return fOutput == kSm8750DpuExternal; }
    static inline NativeGopDisplay *sDisplays[2];   // by output
    uint32_t litHz() const { return fDisplayOn && (!isExternal() || fPlugged) ? fRefreshHz : 0; }
    // The external display, the work loop's.
    Sm8750DpDisplay fExternal;
    bool fPlugged;
    IOService *fDisplayPort;     // retained once found
    IONotifier *fDisplayPortFound;
    bool startPanel(IOService *provider);
    bool startExternal();
    static bool displayPortFound(void *, void *, IOService *, IONotifier *);
    static void plugged(void *, const Sm8750DpDisplay *);
    static void unplugged(void *);
    static void scans(void *, bool on);
    bool fScans = false;         // the output takes frames; the copy thread reads it
    void plug_gated(const Sm8750DpDisplay &);
    void unplug_gated();
    void setExternalMode_gated();
    void setRefresh_gated(uint32_t hz);
    IOReturn selectExternal(unsigned int timingID);
    unsigned int panelTiming();
    IOReturn selectMode_gated(unsigned int timingID);
    IOReturn publishMode(unsigned int timingID);
    IOReturn askDisplayPort(Sm8750DpDisplayOp, bool on = false, const Sm8750DpuTiming *timing = nullptr);
    void flipExternal(const Job &, bool finished, bool covered, bool *settled);
    void countShown(const Job &, bool latched, uint64_t latchAbs);
    void releaseLayers();
    // The rate the display scans out at, told through every interface WindowServer reads (GopRefresh.h): the timing element,
    // get_timing_attributes_gated, IOMFBDisplayRefresh and the VBL tick's grid.
    uint32_t fRefreshHz;
    mutable uint32_t fTimingAttributeCalls = 0;
    // The panel's physical size (ADT panel-width-mm / panel-height-mm; default piano's 239x163 mm, about 340 dpi at
    // 3200x2136). macOS offers its HiDPI ("looks like" half the pixels) modes by the density these give.
    uint32_t fWidthMM, fHeightMM;
    static constexpr uint32_t kColorID = 100, kTimingID = 1000;  // AppleParavirtDisplay's IDs of its first color and timing element
    uint32_t fTimingID = kTimingID;   // of the mode it runs in
    // The panel's modes, the board's in order. A command-mode panel runs the first.
    static constexpr uint32_t kPanelModes = sm8750dpu::kPanelCommand ? 1 : sizeof sm8750dpu::kModes / sizeof sm8750dpu::kModes[0];

    bool readFramebuffer();
    bool clean_queue_gated();
    void program_hardware_gated();
    bool completeInFlight();
    void copyLoop();
    static void copyThreadMain(void *, wait_result_t);
    struct BandJob;
    struct Band;
    static void copyBandThreadMain(void *, wait_result_t);
    void composeBand(Band *);
    const uint8_t *surfaceBytes(IOSurface *, IOMemoryDescriptor *);
    void releaseSurfaceMaps();
    void stopCopies();
    // The composition (GopCompose.h): the jobs the swaps and the refresh ticks hand the copy thread, what it draws.
    bool openSource(IOSurface *, gopcompose::RowSource *, bool base);
    bool ensureBuffers();
    uint64_t fHardwareScaleRefusals = 0, fHardwareScaledFrames = 0;
    void runJob(const Job &, bool finished, bool covered, uint32_t fence, bool *flipped);
    struct Pointer {                             // layer 1 as one job shows it
        gopcompose::Overlay overlay;
        Rect onPanel;
        IOSurface *surface = nullptr;
        IOBufferMemoryDescriptor *scaled = nullptr;   // drawn from here instead, plain rows of kPointerMax pixels
    };
    static constexpr uint32_t kPointerMax = 512;      // the DPU's largest cursor
    static constexpr unsigned kPointerBuffers = 3;    // one on the panel, one a late flip may still put there, one to write
    IOBufferMemoryDescriptor *fPointers[kPointerBuffers] = {};   // copy thread
    unsigned fPointerNext = 0;
    Pointer pointerOf(const Job &);
    void scalePointer(Pointer &, const gopcompose::BaseGeometry &);
    bool compose(const gopcompose::Plan &, const Job &, IOSurface *base, const Pointer &, bool *copied);
    void auditDamage(const gopcompose::Plan &, const gopcompose::RowSource &base, const Rect &cursorNow);
    void queueRefresh(const Job &);
    static void retainJob(const Job &);
    static void releaseJob(const Job &);
    void noteLayers(const gopcompose::SwapLayers &, uint32_t swapID);
    static void jobDoneAction(OSObject *, IOInterruptEventSource *, int);
    bool createDisplayAttributes();
    static void vblFired(OSObject *, IOTimerEventSource *);

    struct SwapInfo {   // IOMobileFramebufferLegacy::SwapInfoBlob as AppleParavirtDisplay fills it (48 bytes)
        uint32_t swapID;
        uint64_t words[5];
    };
    static_assert(sizeof(SwapInfo) == 48, "IOMobileFramebufferLegacy::SwapInfoBlob");

    volatile uint64_t fSize = 0;   // the mode's width << 32 | height in one word: the copy thread reads it while an external mode changes
    void setSize(uint32_t width, uint32_t height) {__atomic_store_n(&fSize, uint64_t(width) << 32 | height, __ATOMIC_RELEASE);}
    gopexternal::Size modeSize() const
    {
        const uint64_t size = __atomic_load_n(&fSize, __ATOMIC_ACQUIRE);
        return {uint32_t(size >> 32), uint32_t(size)};
    }
    PE_Video fVideo;   // the panel's
    uint64_t fVideoPhys;
    IOMemoryMap *fScanoutMap;
    uint8_t *fScanout;
    bool fShotEnabled, fShotRegistered;
    uint64_t fShotEpoch;   // odd during a copy-thread presentation, even when idle
    struct sysctl_oid fShotOid;
    void registerShot();
    void holdFrame(bool hold);
    static int shotSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *);
    static int shotRead(void *, const OSObject *, IOMemoryMap *, uint64_t, uint32_t, uint32_t, uint32_t, uint64_t);
    gopcompose::Tables *fTables;   // of the conversions, made with the row buffers
    uint8_t *fRow;            // one source row (at most 8 bytes a pixel)
    uint32_t *fLine;          // one composed row, written to the scanout at once (it is write-combined)
    uint64_t fRowBytes;
    IOTimerEventSource *fVBL;
    DisplayColorRemapMode fColorRemapMode;
    uint32_t fSurfaceFormat;
    bool fDisplayOn;
    uint64_t fFrames;
    // Each new combination of layers, and each new kind of layer (its index, size and format, or off), logged once.
    struct LayerKind {
        uint32_t layer, width, height, format;
        bool off;
    };
    static constexpr unsigned kLayerKinds = 32;
    LayerKind fKinds[kLayerKinds];
    unsigned fKindCount;
    uint32_t fMasksSeen;
    uint64_t fWaitFailures, fSubmitted;
    ErhaiTraceRing *fTrace = &gDisplayTraceIdle;   // gDisplayTrace for the panel
    uint64_t fVBLDue;
    // The kernel mappings of the last surfaces copied (WindowServer swaps a few framebuffers in turn). A surface's memory is prepared
    // once, when it is mapped, and completed when its map is dropped: around every job that was ~300 us, most of a small damage copy's cost.
    struct SurfaceMap {
        IOSurface *surface;   // retained while mapped
        IOMemoryMap *map;
        uint64_t used;
    };
    static void dropSurfaceMap(SurfaceMap &);
    static constexpr unsigned kSurfaceMaps = 8;   // the frames and the cursor's images
    SurfaceMap fSurfaceMaps[kSurfaceMaps];
    uint64_t fSurfaceMapClock;
    // The copies run on a thread of their own, so the command gate WindowServer swaps through is never held for a copy. The thread
    // draws the newest state asked for (GopCompose.h's slot: the jobs it had no time for are merged into the next). A swap that must
    // wait for its job leaves the family's current slot for fInFlight, so the swaps behind it are programmed into the same next commit;
    // it completes from the work loop (fJobDone) once that job is done.
    IOLock *fCopyLock;
    gopcompose::Slot fSlot;           // fCopyLock: the waiting job (its base and overlay retained)
    gopcompose::Busy fBusy;           // fCopyLock: the job the thread draws
    uint64_t fDoneSerial;             // fCopyLock: the last job done
    uint64_t fCursorSerial = 0;       // fCopyLock: the newest swap whose cursor is on the panel before its frame
    uint64_t fWaitSerial;             // fCopyLock: the job the oldest swap in flight needs done (0: none waits)
    bool fCopyStop, fCopyThreadDone;
    gopcompose::Pipeline fPipe;       // the work loop's: the layers (their surfaces retained), the refresh countdown
    gopcompose::PanelState fPanel;    // the copy thread's: what the panel shows
    IOInterruptEventSource *fJobDone; // the copy thread -> the work loop: the job a swap waits for is done
    gopcompose::InFlight<IOMFBSwapIORequest, 16> fInFlight;   // the work loop's; its readers are fCopyLock's
    uint32_t fInFlightCount;          // fInFlight's count, read off the work loop
    volatile bool fLastFlipped;       // the job the swap waited for was flipped (flip mode)
    bool fFrameCovered;               // copy thread: the last frame's copy waited for its fence and saw it retired
    volatile bool fUnfinished;        // copy thread -> work loop: a swap's job was left undrawn (the GPU had not finished it): retry
    volatile uint64_t fAbortSerial;   // work loop -> copy thread: the refresh with this serial stops at its next row
    uint32_t fCursorLogs;
    uint32_t fGlyphW, fGlyphH;        // copy thread: the cursor surface's size last logged
    Rect fGlyphLogged;
    // WindowServer swaps a frame when its command buffer is scheduled, not when the GPU finished it, and the family's IOSurface fences do
    // not see the GPU's work. So the copy thread first waits, in Sm8750Gpu (GpuFrame.h), for the GPU's writes of the surfaces it is
    // about to read. That service is found by class and called with callPlatformFunction, so neither kext links against the other;
    // without it nothing waits. The GPU's own hang detection, not the display, ends a wait for work that never finishes.
    IOService *fGpu;                  // retained once found (written once, by the swap path)
    const OSSymbol *fGpuFrameSymbol;
    const OSSymbol *fGpuScaleSymbol = nullptr;
    // The copy thread's: what the GPU draws the external display's frames into while they have another size than the mode, and whether it
    // drew the job's.
    gopexternal::Pictures<IOBufferMemoryDescriptor> fPictures;
    gopexternal::Picture fPicture = gopexternal::Picture::NotNeeded;
    bool scaleRequest(const Job &job, GpuScale *request) const;
    IOReturn scaleFrame(GpuScale &request);
    void releasePictures();
    uint64_t fGpuLookupNext;          // mach time of the next lookup while none was found
    uint64_t fUnfinishedTotal = 0;
    // The display power for other drivers (docs/policy.md 5.6): every power change call publishes "sm8750-display-power" (boolean),
    // and a change of it is messaged to the interested clients (kIOMessageServicePropertyChange, the property's name), always.
    // The backlight callout (boot-arg erhai-backlight=2 only; without it nothing more runs): each call is then also handed to
    // the board's backlight service (ErhaiBacklightClient.h), found by name.
    bool fBacklightCallout;
    IOService *fBacklight;            // retained once found
    bool fPowerPublished, fPowerPublishedOn;   // what "sm8750-display-power" was last messaged as
    gopcompose::PanelPower fPanelPower;        // under fCopyLock
    uint32_t fPanelSystem, fPanelAPI;          // under fCopyLock: raw states for the backlight
    bool fPanelNeedsWake, fPanelBacklightOnly;
    // The VBL tick stops once nothing is queued, waiting, refreshed or retried, with the display off (fVblStopped) or on (fVblIdle): a
    // submitted swap, a deferred completion and the display's power-on call swap_begin_gated anyway (GopRefresh.h chooseVblSource).
    bool fVblStopped, fVblIdle;
    uint32_t fVblStops;
    uint64_t fPresented = 0, fPresentedContent = 0, fPresentedFlips = 0, fPresentedCopies = 0;
    // Damage copies (docs/drivers/native-gop-display.md §5c): a new frame whose swap carries a dirty region (kSwapDirtyRegion) and whose
    // GPU work was fence-covered recomposes only that region and the cursor's rectangles, not 27 MB. After each such frame kAuditPoints
    // panel pixels outside the region are compared with the new frame; one that differs turns damage off for the boot and composes the
    // whole panel at once. The whole panel is composed again at least every kWholeSeconds while frames come.
    static constexpr uint32_t kWholeSeconds = 10;
    bool fDamageAuditOff;
    uint32_t fAuditState, fDirtyLogs;
    uint64_t fLastFullCompose;
    uint64_t fDirtyFrames;                    // new frames whose swap named a region
    bool fAuditFailedNow;                     // copy thread: the job's audit found a pixel the region did not name
    gopcompose::SwapSequence fSequence;       // the swaps programmed, by number: a gap makes the next frame whole
    uint64_t fSwapGaps, fShapeChanges;
    uint64_t fLastShape;                      // the last frame's surface: width, height, format, row bytes (another one: whole)
    int32_t fAuditX, fAuditY;
    uint32_t fAuditShown, fAuditWanted, fAuditBad, fAuditCount;
    void publishDisplayPower(bool on);
    void backlightCallout(bool on);
    bool setPanelPower(bool on, uintptr_t system, uintptr_t api);
    void swapBrightness(const uint8_t *rec);   // 2026-11-21: the swap's nits to ErhaiBacklight
    int32_t fSwapNitsLast = -1;
    uint32_t fSwapNitsSent = 0;
    // Zero-copy flips (boot-arg native-gop-display-flip, with Sm8750Dpu's sm8750-dpu=2 sm8750-dpu-flip=4; docs/drivers/dpu.md §4.1;
    // without them nothing of this runs): the copy thread hands a swap's surface and cursor, after the GPU fence wait, to Sm8750Dpu's
    // "Sm8750DpuFlip" (package/Sm8750Dpu/Sm8750DpuFlipClient.h), found by class like the GPU; refused, it copies them and asks for the
    // boot framebuffer back. A flipped swap needs no refresh copies: the DPU reads the surface every frame.
    bool fFlipMode;
    // native-gop-display-builtin=1 (default 0): the panel published as a built-in display ("external" false, as a Mac's internal
    // panel), so System Settings and CGDisplayIsBuiltin call it built-in. Off by default: WindowServer treats a built-in display
    // differently (CoreBrightness's backlight service, docs/drivers/backlight.md section 5), not yet tried on the tablet.
    bool fBuiltin;
    IOService *fDpu;                  // retained once found
    const OSSymbol *fDpuFlipSymbol;
    uint64_t fLayout;                 // the last flipped format logged, how many were, and how many refusals
    unsigned fLayouts, fRefusals;
    uint64_t fDpuLookupNext;          // mach time of the next lookup while none was found
    IOSurface *fFlippedSurface = nullptr;         // copy thread: last flipped base surface (retained while DPU scans it)
    gopcompose::BaseGeometry fFlippedGeometry{};  // copy thread: geometry used when fFlippedSurface was flipped
    void setFlippedSurface(IOSurface *surface, const gopcompose::BaseGeometry &geometry);
    bool dpuFlip(IOSurface *surface, Sm8750DpuFlipRequest *request, bool producerComplete = false,
                 const gopcompose::BaseGeometry *geometry = nullptr, bool keepBase = false, const Pointer *pointer = nullptr);
    // sm8750-dpu-panel=1: each display power change handed to Sm8750Dpu (Sm8750DpuPanel: the internal panel off and on).
    // The service is found by class like the backlight's (no link dependency), retained once found, in fields of their own.
    bool fDpuPanel;
    IOService *fDpuSlices;            // retained once found (the flip's fDpu is the copy thread's)
    uint64_t fDpuSlicesLookupNext;
    bool fDpuNightShift;
    uint32_t fMatrixCalls, fMatrixChanges, fMatrixHash, fCorrectionCalls, fCorrectionChanges, fCorrectionLast;
    IOService *dpuService(bool now);
    IOReturn nightShiftCall(const char *name, void *value = nullptr);
    uint64_t fReadOnlyPrepares = 0;   // surface maps prepared read-only because their own direction was refused
    void findGpu();
    IOReturn waitGpu(Job &job, uint32_t *fence);
    void showCursor(Job &job);
    void presented(uint64_t content, bool latched, uint32_t what, uint64_t latchAbs);
    const OSSymbol *fDpuVsyncSymbol = nullptr;
    IOInterruptEventSource *fVsyncEvent = nullptr;
    bool fDpuVsyncRegistered = false;
    bool fHwVsyncLive = false;
    // We dispatch VBL ourselves, bypassing IOMobileFramebufferLegacy::note_vbl_ISR. Like that ISR,
    // sample get_current_absolute_time at the edge for FrameInfo, independently of VSync subscribers.
    uint64_t fFrameVblCont = 0;
    volatile uint64_t fVsyncAbs = 0;
    volatile uint64_t fVsyncSeq = 0;
    volatile uint64_t fLastLatchAbs = 0;
    goprefresh::VblankPeriodTracker fPeriodTracker{};
    uint64_t fCalibratedPeriodAbs = 0;
    uint64_t fLastVsyncNotifyAbs = 0;
    uint64_t fPendingRelbufAbs = 0;
    uint64_t fPanelVsyncAfter = 0;   // on the work loop: physical wake or the last IRQ consumed since then
    IOReturn scheduleVbl_gated(bool drew, bool timedHeld);
    bool vsyncClientsWanted() const;
    uint64_t effectivePeriodAbs() const;
    void dispatchVsyncNotify(uint64_t edgeAbs, uint64_t periodAbs);
    bool swapNotDue(IOMFBSwapIORequest *swap) const;
    IOService *lookupDpuForVsync(bool allowThrottle);
    void ensureDpuVsync();
    void dpuVsyncActivity();
    void dpuVsyncDisable();
    static void vsyncIrqCallback(void *context, uint64_t tsAbs, uint64_t seq);
    static void vsyncAction(OSObject *, IOInterruptEventSource *, int);
    IOLock *fSwapWaitLock = nullptr;
    gopswap::SwapChainTimeline fSwapTimeline{};
    bool fSwapWaitStopping = false;
    uint32_t fSwapWaitActive = 0;
    uint32_t fSubmittingSwaps = 0;
    bool anySwapQueueActive() const;
    void finishSwap(uint32_t swapID, bool shown);
    const void *fShownFrame = nullptr;   // work loop: layer 0 of the last swap shown, only compared
    void reconcileIdle_gated();
    void recordVblankEdge(uint64_t edgeAbs, uint64_t hwSeq);
    void wakeSwapWaiters();
    void stopSwapWaiters();
    SwapInfo fSwapInfo;
    // The frame on screen (fPipe's layer 0) is composed again on a few ticks after its swap (1, 2, 4, 8, 16, 30): a renderer that
    // swapped before its work was done (a GPU) is shown complete once it finishes. Only while the family keeps it on screen (it does
    // not hand a surface on a layer back to WindowServer); a frame whose fence wait saw the GPU done needs only the last.
};

OSDefineMetaClassAndStructors(NativeGopDisplay, IOMobileFramebufferLegacy)

SYSCTL_DECL(_machdep);

static IOPMPowerState gPowerStates[2] = {   // AppleParavirtDisplay's gPowerState
    {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
};

// The ADT node under the nub (the AppleParavirtGPU nub is the provider, its provider the /arm-io node).
static IORegistryEntry *adtNode(IOService *provider)
{
    return provider ? provider->getProvider() : nullptr;
}

static bool adtNumber(IORegistryEntry *node, const char *key, uint64_t *value)
{
    OSData *data = node ? OSDynamicCast(OSData, node->getProperty(key)) : nullptr;
    if (!data || (data->getLength() != 4 && data->getLength() != 8))
        return false;
    *value = data->getLength() == 4 ? *static_cast<const uint32_t *>(data->getBytesNoCopy())
                                    : *static_cast<const uint64_t *>(data->getBytesNoCopy());
    return true;
}

// The board can drive a display on its USB-C port, and is asked to.
static bool externalWanted()
{
    return SM8750_DPU_EXTERNAL && sm8750DpMode() != kSm8750DpOff;
}

// Whether this display takes the nub: the ADT node's native-gop-display marker (boot/adt/make-erhai-adt.py) says yes, boot-arg native-gop-display overrides it (0: leave the nub to another display driver,
// 1: take it), and never when an /arm-io/virtio-gpu exists.
IOService *NativeGopDisplay::probe(IOService *provider, SInt32 *score)
{
    fOutput = getProperty("NativeGopDisplayRole") ? kSm8750DpuExternal : kSm8750DpuPanel;
    if (isExternal() && !externalWanted())
        return nullptr;
    IORegistryEntry *node = adtNode(provider);
    uint64_t marker = 0;
    unsigned enabled = adtNumber(node, "native-gop-display", &marker) && marker;
    PE_parse_boot_argn("native-gop-display", &enabled, sizeof(enabled));
    IORegistryEntry *virtio = IORegistryEntry::fromPath("/arm-io/virtio-gpu", gIODTPlane);
    const char *refusal = virtio ? "a virtio-gpu is present (the VM): DroidVMDisplay's display takes the nub"
                        : !enabled ? (marker ? "off (boot-arg native-gop-display=0): DroidVMDisplay's display takes the nub"
                                             : "the nub's ADT node is not marked native-gop-display: DroidVMDisplay's display takes the nub")
                        : nullptr;
    OSSafeReleaseNULL(virtio);
    GOPLOG("probe on %s (ADT %s): %s\n", provider ? provider->getName() : "?", node ? node->getName() : "?",
          refusal ? refusal : "taking it");
    if (refusal)
        return nullptr;
    return IOMobileFramebufferLegacy::probe(provider, score);
}

// The boot framebuffer: PE_state.video (DarwinBoot's boot_args Video, the GOP). The ADT node may describe it too (framebuffer-*):
// a mismatch is logged, and the ADT's description stands in only when the platform has no console info at all.
bool NativeGopDisplay::readFramebuffer()
{
    IORegistryEntry *node = adtNode(getProvider());
    uint64_t base = 0, width = 0, height = 0, stride = 0, size = 0;
    const bool described = adtNumber(node, "framebuffer-base", &base) && adtNumber(node, "framebuffer-width", &width) &&
                           adtNumber(node, "framebuffer-height", &height) && adtNumber(node, "framebuffer-stride", &stride);
    adtNumber(node, "framebuffer-size", &size);
    memset(&fVideo, 0, sizeof(fVideo));
    if (getPlatform()->getConsoleInfo(&fVideo) == kIOReturnSuccess && fVideo.v_baseAddr) {
        fVideoPhys = fVideo.v_baseAddr & ~3UL;
        GOPLOG("boot framebuffer %#llx %lux%lu row %lu depth %lu\n", fVideoPhys, fVideo.v_width, fVideo.v_height,
              fVideo.v_rowBytes, fVideo.v_depth);
        if (described && (base != fVideoPhys || width != fVideo.v_width || height != fVideo.v_height || stride != fVideo.v_rowBytes))
            GOPLOG("the ADT describes %#llx %llux%llu row %llu instead; the boot framebuffer stands\n", base, width,
                  height, stride);
    } else if (described) {
        GOPLOG("no console info; the ADT's framebuffer %#llx %llux%llu row %llu\n", base, width, height, stride);
        fVideoPhys = base;
        fVideo.v_baseAddr = base;
        fVideo.v_width = width;
        fVideo.v_height = height;
        fVideo.v_rowBytes = stride;
        fVideo.v_depth = 32;
    } else {
        GOPLOG("no boot framebuffer (no console info, no ADT framebuffer-* description)\n");
        return false;
    }
    if (fVideo.v_depth != 32 || !fVideo.v_width || !fVideo.v_height || fVideo.v_width > 16384 || fVideo.v_height > 16384 ||
        fVideo.v_rowBytes < fVideo.v_width * 4) {
        GOPLOG("unusable framebuffer: depth %lu, %lux%lu row %lu (needs 32-bit linear)\n", fVideo.v_depth,
              fVideo.v_width, fVideo.v_height, fVideo.v_rowBytes);
        return false;
    }
    if (size && fVideo.v_rowBytes * fVideo.v_height > size)
        GOPLOG("the framebuffer (%lu bytes) is larger than the ADT's region (%llu bytes)\n",
              fVideo.v_rowBytes * fVideo.v_height, size);
    setSize(uint32_t(fVideo.v_width), uint32_t(fVideo.v_height));
    return true;
}

bool NativeGopDisplay::startPanel(IOService *provider)
{
    IORegistryEntry *node = adtNode(provider);
    GOPLOG("start on %s (ADT %s)\n", provider->getName(), node ? node->getName() : "?");
    uint64_t number = 0;
    // Linux lists the panel's modes preferred first (panel-novatek-nt36536.c novatek_get_modes); the boot chain scans that one out.
    fRefreshHz = sm8750dpu::kModes[0].hz;
    uint32_t builtin = 0;
    PE_parse_boot_argn("native-gop-display-builtin", &builtin, sizeof(builtin));
    fBuiltin = builtin == 1;
    fWidthMM = adtNumber(node, "panel-width-mm", &number) ? static_cast<uint32_t>(number) : 239;
    fHeightMM = adtNumber(node, "panel-height-mm", &number) ? static_cast<uint32_t>(number) : 163;
    if (fWidthMM < 50 || fWidthMM > 2000 || fHeightMM < 50 || fHeightMM > 2000) {
        fWidthMM = 239;
        fHeightMM = 163;
    }
    fGpuFrameSymbol = OSSymbol::withCStringNoCopy(kGpuFrameFunction);
    fDpuVsyncSymbol = OSSymbol::withCStringNoCopy(kSm8750DpuVsyncFunction);
    fTrace = &gDisplayTrace;
    if (!gDisplayTraceRegistered) {
        erhaiTraceRegister(gDisplayTraceOids, "erhai_trace_display_on", "erhai_trace_display", displayTraceControl, displayTraceRead);
        gDisplayTraceRegistered = true;
    }
    // The display power's capability for its readers (docs/policy.md 5.6), before the service registers: each change of
    // sm8750-display-power is messaged, so Sm8750Policy (and any other reader) needs no polling.
    setProperty("sm8750-display-power-messages", true);
    fAuditState = 0x9e3779b9u;
    unsigned backlight = 0;
    PE_parse_boot_argn("erhai-backlight", &backlight, sizeof(backlight));
    fBacklightCallout = backlight >= 2;
    unsigned nightShift = 0;
    PE_parse_boot_argn("native-gop-display-night-shift", &nightShift, sizeof(nightShift));
    fDpuNightShift = gopcolor::nightShiftEnabled(nightShift);
    if (fDpuNightShift)
        GOPLOG("night shift: set_matrix (slot 309, location 9) and setBrightnessCorrection (slot 314) routed to Sm8750Dpu\n");
    unsigned dpuPanel = 0;
    PE_parse_boot_argn("sm8750-dpu-panel", &dpuPanel, sizeof(dpuPanel));
    fDpuPanel = dpuPanel == 1;
    if (fDpuPanel)
        GOPLOG("display power handed to Sm8750Dpu (sm8750-dpu-panel)\n");
    // Flip mode is on by default where Sm8750Dpu serves flips (sm8750-dpu=2 with sm8750-dpu-flip=4 or more): the ladder's
    // last step needs no argument of this driver; native-gop-display-flip=0 keeps the copy, =1 asks Sm8750Dpu whatever its level.
    unsigned dpuLevel = 0, dpuFlip = 1;
    PE_parse_boot_argn("sm8750-dpu", &dpuLevel, sizeof(dpuLevel));
    PE_parse_boot_argn("sm8750-dpu-flip", &dpuFlip, sizeof(dpuFlip));
    unsigned flip = dpuLevel >= 2 && dpuFlip >= 4 ? 1 : 0;
    PE_parse_boot_argn("native-gop-display-flip", &flip, sizeof(flip));
    fFlipMode = flip != 0;
    if (fFlipMode) {
        fDpuFlipSymbol = OSSymbol::withCString(kSm8750DpuFlipFunction);
        fFlipMode = fDpuFlipSymbol != nullptr;
        GOPLOG("flip mode (native-gop-display-flip): each swap's surface and cursor to Sm8750Dpu's flip (sm8750-dpu=2 "
              "sm8750-dpu-flip=4); copied when refused\n");
    }
    GOPLOG("composition: layer 0 the frame, layer 1 the cursor blended over it; a swap completes once its frame or cursor is on the "
           "panel; a frame is copied only once the GPU retired its fence, in %u bands, a fence-covered one only where its dirty region "
           "says it changed: %u panel pixels outside that are checked after each, one that differs turns damage off for the boot; the "
           "whole panel again every %u s while frames come\n", kCopyThreads, gopcompose::kAuditPoints, kWholeSeconds);
    if (!readFramebuffer())
        return false;
    IOMemoryDescriptor *memory = IOMemoryDescriptor::withPhysicalAddress(fVideoPhys, fVideo.v_rowBytes * fVideo.v_height,
                                                                         kIODirectionInOut);
    if (memory) {
        fScanoutMap = memory->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
        memory->release();
    }
    if (!fScanoutMap) {
        GOPLOG("cannot map the framebuffer at %#llx\n", fVideoPhys);
        return false;
    }
    fScanout = reinterpret_cast<uint8_t *>(fScanoutMap->getVirtualAddress());
    GOPLOG("framebuffer mapped write-combined at %p (%lu bytes)\n", fScanout, fVideo.v_rowBytes * fVideo.v_height);
    // Until WindowServer's first frame XNU alone draws on it, its text or its progress meter: a fill here would cut into either.
    unsigned shot = 0;
    fShotEnabled = PE_parse_boot_argn("native-gop-display-shot", &shot, sizeof shot) && shot == 1;
    fShotRegistered = false;
    fShotEpoch = 0;
    return true;
}

// Frames go to the DPU alone, each swap completes once its own is on the display, and nothing of the panel's (its framebuffer, copies,
// backlight, touch, colour correction and followers) is this instance's.
bool NativeGopDisplay::startExternal()
{
    fExternal = gopexternal::nothing(kTimingID);
    setExternalMode_gated();
    fGpuFrameSymbol = OSSymbol::withCStringNoCopy(kGpuFrameFunction);
    fGpuScaleSymbol = OSSymbol::withCStringNoCopy(kGpuScaleFunction);
    fDpuVsyncSymbol = OSSymbol::withCStringNoCopy(kSm8750DpuVsyncFunction);
    fDpuFlipSymbol = OSSymbol::withCStringNoCopy(kSm8750DpuFlipFunction);
    fFlipMode = true;
    return fGpuFrameSymbol && fGpuScaleSymbol && fDpuVsyncSymbol && fDpuFlipSymbol;
}

bool NativeGopDisplay::start(IOService *provider)
{
    fPresented = fPresentedContent = fPresentedFlips = fPresentedCopies = 0;
    setProperty("frames-shown", uint64_t(0), 64);
    setProperty("swap-finishes-unseen", uint64_t(0), 64);    // swaps that finished with no completion, drop or abort seen
    setProperty("swap-finishes-evicted", uint64_t(0), 64);
    setProperty("frames-shown-definition", "distinct content: DPU target latched or completed framebuffer copy; not full panel scan");
    if (isExternal() ? !startExternal() : !startPanel(provider))
        return false;
    __atomic_store_n(&sDisplays[fOutput], this, __ATOMIC_RELEASE);
    fCopyLock = IOLockAlloc();
    fSwapWaitLock = IOLockAlloc();
    fSwapTimeline.reset();
    fSwapWaitStopping = false;
    fSwapWaitActive = 0;
    fSubmittingSwaps = 0;
    thread_t copier = nullptr;
    if (!fCopyLock || !fSwapWaitLock || kernel_thread_start(copyThreadMain, this, &copier) != KERN_SUCCESS) {
        GOPLOG("no copy thread\n");
        if (fCopyLock)
            IOLockFree(fCopyLock);
        fCopyLock = nullptr;
        if (fSwapWaitLock)
            IOLockFree(fSwapWaitLock);
        fSwapWaitLock = nullptr;
        OSSafeReleaseNULL(fScanoutMap);
        fScanout = nullptr;
        return false;
    }
    thread_deallocate(copier);
    GOPLOG("copy thread started\n");
    // IOMobileFramebufferLegacy::start waits for IOSurfaceRoot, calls start_hardware, creates the default surface and registers.
    if (!IOMobileFramebufferLegacy::start(provider)) {
        GOPLOG("IOMobileFramebufferLegacy::start failed\n");
        stopCopies();
        stopSwapWaiters();
        OSSafeReleaseNULL(fScanoutMap);
        fScanout = nullptr;
        return false;
    }
    if (fShotEnabled)
        registerShot();
    if (isExternal()) {
        OSDictionary *match = IOService::serviceMatching(kSm8750DpClass);
        fDisplayPortFound = match ? IOService::addMatchingNotification(gIOPublishNotification, match, displayPortFound, this) : nullptr;
        OSSafeReleaseNULL(match);
        GOPLOG("external display: %s\n", fDisplayPortFound ? "waiting for " kSm8750DpClass : "no notification for " kSm8750DpClass);
        return true;
    }
    GOPLOG("started, display %ux%u at %u Hz, %ux%u mm\n", display_width(), display_height(), fRefreshHz, fWidthMM, fHeightMM);
    return true;
}

void NativeGopDisplay::stop(IOService *provider)
{
    GOPLOG("stop\n");
    __atomic_store_n(&sDisplays[fOutput], nullptr, __ATOMIC_RELEASE);
    if (fDisplayPortFound)
        fDisplayPortFound->remove();
    fDisplayPortFound = nullptr;
    if (fShotRegistered) {
        sysctl_unregister_oid(&fShotOid);   // drains active handlers before the boot mapping is released
        fShotRegistered = false;
    }
    if (fTrace == &gDisplayTrace && gDisplayTraceRegistered) {
        __atomic_fetch_and(&gDisplayTrace.on, ~1u, __ATOMIC_RELEASE);   // writers in flight keep their count
        sysctl_unregister_oid(&gDisplayTraceOids[1]);
        sysctl_unregister_oid(&gDisplayTraceOids[0]);
        gDisplayTraceRegistered = false;
    }
    IOMobileFramebufferLegacy::stop(provider);
    stopCopies();
    stopSwapWaiters();
    releaseSurfaceMaps();
    if (fTables)
        IOFree(fTables, sizeof(gopcompose::Tables));
    if (fRow)
        IOFree(fRow, fRowBytes);
    if (fLine)
        IOFree(fLine, fVideo.v_width * 4);
    for (IOBufferMemoryDescriptor *&buffer : fPointers)
        OSSafeReleaseNULL(buffer);
    fTables = nullptr;
    fRow = nullptr;
    fLine = nullptr;
    releaseLayers();
    OSSafeReleaseNULL(fScanoutMap);
    fScanout = nullptr;
    OSSafeReleaseNULL(fDisplayPort);
    OSSafeReleaseNULL(fGpu);
    OSSafeReleaseNULL(fGpuFrameSymbol);
    OSSafeReleaseNULL(fGpuScaleSymbol);
    OSSafeReleaseNULL(fDpu);
    OSSafeReleaseNULL(fDpuFlipSymbol);
    OSSafeReleaseNULL(fDpuVsyncSymbol);
    OSSafeReleaseNULL(fVsyncEvent);
    OSSafeReleaseNULL(fJobDone);
    OSSafeReleaseNULL(fDpuSlices);
}

void NativeGopDisplay::releaseLayers()
{
    for (const void *&surface : fPipe.layers.surface) {
        if (surface)
            reinterpret_cast<const OSObject *>(surface)->release();
        surface = nullptr;
    }
}

bool NativeGopDisplay::displayPortFound(void *target, void *, IOService *service, IONotifier *)
{
    auto *display = static_cast<NativeGopDisplay *>(target);
    if (!display->fDisplayPort) {
        service->retain();
        display->fDisplayPort = service;
        display->askDisplayPort(kSm8750DpAttach);
    }
    return true;
}

IOReturn NativeGopDisplay::askDisplayPort(Sm8750DpDisplayOp op, bool on, const Sm8750DpuTiming *timing)
{
    static constexpr Sm8750DpClient client = {plugged, scans, unplugged};
    if (!fDisplayPort || (op != kSm8750DpAttach && !fPlugged))
        return kIOReturnNotAttached;
    Sm8750DpDisplayRequest request = {};
    request.size = sizeof(request);
    request.version = kSm8750DpDisplayVersion;
    request.op = op;
    request.on = on;
    if (timing)
        request.timing = *timing;
    request.client = &client;
    request.context = this;
    const IOReturn result = fDisplayPort->callPlatformFunction(kSm8750DpDisplayFunction, false, &request, nullptr, nullptr, nullptr);
    if (result != kIOReturnSuccess)
        GOPLOG("external display: " kSm8750DpClass " refused request %u (%#x)\n", op, result);
    return result;
}

// Sm8750Dp's thread.
void NativeGopDisplay::plugged(void *context, const Sm8750DpDisplay *display)
{
    auto *self = static_cast<NativeGopDisplay *>(context);
    self->getWorkLoop()->runAction([](OSObject *owner, void *found, void *, void *, void *) -> IOReturn {
        static_cast<NativeGopDisplay *>(owner)->plug_gated(*static_cast<const Sm8750DpDisplay *>(found));
        return kIOReturnSuccess;
    }, self, const_cast<Sm8750DpDisplay *>(display));
}

void NativeGopDisplay::unplugged(void *context)
{
    auto *self = static_cast<NativeGopDisplay *>(context);
    self->getWorkLoop()->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
        static_cast<NativeGopDisplay *>(owner)->unplug_gated();
        return kIOReturnSuccess;
    }, self);
}

void NativeGopDisplay::scans(void *context, bool on)
{
    auto *self = static_cast<NativeGopDisplay *>(context);
    self->getWorkLoop()->runAction([](OSObject *owner, void *started, void *, void *, void *) -> IOReturn {
        auto *display = static_cast<NativeGopDisplay *>(owner);
        __atomic_store_n(&display->fScans, started != nullptr, __ATOMIC_RELEASE);
        if (!started) {   // wakes the copy thread, which gives up its pictures
            Job black;
            black.kind = Job::kFull;
            black.refresh = true;
            black.serial = ++display->fPipe.serial;
            display->queueRefresh(black);
        }
        return kIOReturnSuccess;
    }, self, reinterpret_cast<void *>(uintptr_t(on)));
}

void NativeGopDisplay::plug_gated(const Sm8750DpDisplay &display)
{
    fExternal = display;
    const Sm8750DpDisplay::Mode &mode = fExternal.modes[fExternal.current];
    setExternalMode_gated();
    if (fPlugged) {
        publishMode(gopexternal::follow(fExternal, mode, fTimingID));
        iomfbSetDisplayRefreshProperties(this);
    } else {
        if (!createDisplayAttributes())
            return;
        __atomic_store_n(&fFrameVblCont, 0ull, __ATOMIC_RELEASE);
        fPlugged = true;
        hotPlug_notify(1);
        GOPLOG("external display: %s %s plugged in, %u modes, %ux%u at %u Hz\n", display.vendor, display.name, display.count,
               mode.timing.width, mode.timing.height, fRefreshHz);
    }
    Job job;
    if (fPipe.currentJob(&job)) {   // it started black
        __atomic_store_n(&fUnfinished, true, __ATOMIC_RELEASE);
        queueRefresh(job);
    }
    swap_begin_gated();
}

void NativeGopDisplay::unplug_gated()
{
    if (!fPlugged)
        return;
    fPlugged = false;
    fHwVsyncLive = false;
    hotPlug_notify(0);
    swap_begin_gated();   // a swap held for its time waited for a vsync that does not come any more
    releaseLayers();   // a job under way holds its own
    GOPLOG("external display: unplugged after %llu frames\n", fPresented);
}

void NativeGopDisplay::setExternalMode_gated()
{
    const Sm8750DpDisplay::Mode &mode = fExternal.modes[fExternal.current];
    setSize(mode.timing.width, mode.timing.height);
    fWidthMM = fExternal.widthMm;
    fHeightMM = fExternal.heightMm;
    setRefresh_gated(gopexternal::hertz(mode));
}

void NativeGopDisplay::setRefresh_gated(uint32_t hz)
{
    fRefreshHz = hz;
    fPeriodTracker.reset();
    __atomic_store_n(&fCalibratedPeriodAbs, 0ull, __ATOMIC_RELEASE);
}

// Called by IOMobileFramebufferLegacy::start before it creates the default surface and registers the service (it tests bit 0).
bool NativeGopDisplay::start_hardware()
{
    if (!createDisplayAttributes())
        return false;
    if (!isExternal())
        GOPLOG("display attributes published (%lux%lu at %u Hz, %u timings, 8-bit SDR, panel primaries)\n", fVideo.v_width, fVideo.v_height,
               fRefreshHz, kPanelModes);
    fVBL = IOTimerEventSource::timerEventSource(this, vblFired);
    if (!fVBL || getWorkLoop()->addEventSource(fVBL) != kIOReturnSuccess) {   // the work loop of the family's command gate
        GOPLOG("Failed to create VBL timer\n");
        OSSafeReleaseNULL(fVBL);
        return false;
    }
    // The completions of the swaps that wait for the copy thread, on the same work loop.
    fJobDone = IOInterruptEventSource::interruptEventSource(this, jobDoneAction);
    if (!fJobDone || getWorkLoop()->addEventSource(fJobDone) != kIOReturnSuccess) {
        GOPLOG("no work-loop source for the deferred completions\n");
        OSSafeReleaseNULL(fJobDone);
        getWorkLoop()->removeEventSource(fVBL);
        OSSafeReleaseNULL(fVBL);
        return false;
    }
    fVsyncEvent = IOInterruptEventSource::interruptEventSource(this, vsyncAction);
    if (!fVsyncEvent || getWorkLoop()->addEventSource(fVsyncEvent) != kIOReturnSuccess) {
        OSSafeReleaseNULL(fVsyncEvent);
        GOPLOG("no work-loop source for hardware vsync ticks: keeping software timer\n");
    }
    fVBL->enable();
    if (IOLock *const waitLock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(waitLock);
        fSwapWaitStopping = false;
        IOLockUnlock(waitLock);
    }
    at<uint8_t>(this, kHardwareStarted) = 1;
    PMinit();
    getPlatform()->PMRegisterDevice(getProvider(), this);   // the provider is no power-managed AppleARMIODevice here
    registerPowerDriver(this, gPowerStates, 2);
    // The panel is always there: report it plugged in (the digital out state IOMobileFramebufferGetDigitalOutState answers). Unplugged
    // (0), WindowServer kept the display disabled and composited a virtual one as the main display.
    const unsigned present = isExternal() ? 0 : 1;
    setProperty("SupportRelbufInfoCb", 1ULL, 32);
    hotPlug_notify(present);
    GOPLOG("hardware started (VBL %u Hz, SupportRelbufInfoCb=1, power states registered, hot plug %u)\n", fRefreshHz, present);
    return true;
}

IOReturn NativeGopDisplay::stop_hardware_gated()
{
    if (fVBL) {
        fVBL->cancelTimeout();
        getWorkLoop()->removeEventSource(fVBL);
        OSSafeReleaseNULL(fVBL);
    }
    if (fJobDone)   // released in stop(), once the copy thread (which fires it) has ended
        getWorkLoop()->removeEventSource(fJobDone);
    if (fVsyncEvent) {
        dpuVsyncDisable();
        fPeriodTracker.reset();
        __atomic_store_n(&fCalibratedPeriodAbs, 0ull, __ATOMIC_RELEASE);
        fLastVsyncNotifyAbs = 0;
        if (fDpuVsyncRegistered) {
            if (IOService *dpu = lookupDpuForVsync(false)) {
                Sm8750DpuVsyncRequest req{};
                req.size = sizeof(req);
                req.version = kSm8750DpuVsyncVersion;
                req.output = fOutput;
                req.op = kSm8750DpuVsyncRegister;
                dpu->callPlatformFunction(fDpuVsyncSymbol, false, &req, nullptr, nullptr, nullptr);
            }
            fDpuVsyncRegistered = false;
        }
        getWorkLoop()->removeEventSource(fVsyncEvent);
    }
    if (IOLock *const waitLock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(waitLock);
        fSwapWaitStopping = true;
        thread_wakeup(reinterpret_cast<event_t>(&fSwapTimeline));
        IOLockUnlock(waitLock);
    }
    return kIOReturnSuccess;
}

void NativeGopDisplay::vblFired(OSObject *owner, IOTimerEventSource *)
{
    auto *display = static_cast<NativeGopDisplay *>(owner);
    const uint64_t now = mach_absolute_time();
    if (!display->fHwVsyncLive) {
        __atomic_store_n(&display->fFrameVblCont, display->get_current_absolute_time(), __ATOMIC_RELEASE);
        display->dispatchVsyncNotify(now, display->effectivePeriodAbs());
        display->recordVblankEdge(now, 0);
    }
    display->swap_begin_gated();
}

// AppleParavirtDisplay::clean_queue_gated: whether a queued swap is ready to be programmed. The family's passes for obsolete, no-op and
// dummy swaps are left out: they compare with the last completed swap, and up to 16 are ahead of it.
bool NativeGopDisplay::clean_queue_gated()
{
    if (at<IOMFBSwapIORequest *>(this, kCurrentSwap) || !at<IOMFBSwapIORequest *>(this, kSwapQueueFirst))
        return false;
    dropAbortedSwaps_gated(false);
    return at<IOMFBSwapIORequest *>(this, kSwapQueueFirst) != nullptr;
}

// AppleParavirtDisplay::swap_begin_gated: the family calls it when a swap is submitted, the VBL timer every refresh.
IOReturn NativeGopDisplay::swap_begin_gated()
{
    if (!fVBL)
        return kIOReturnNotReady;
    fVBL->cancelTimeout();
    if (fDpuPanel && fPowerPublished && !fPowerPublishedOn) {
        fVblStopped = true;
        fVBLDue = 0;
        return kIOReturnSuccess;
    }
    uint64_t frames = fFrames;
    bool timedHeld = false;
    while (!fInFlight.full() && clean_queue_gated()) {
        IOMFBSwapIORequest *swap = at<IOMFBSwapIORequest *>(this, kSwapQueueFirst);
        if (swapNotDue(swap)) {
            timedHeld = true;
            break;
        }
        at<IOMFBSwapIORequest *>(this, kCurrentSwap) = swap;
        iomfbUpdateSwapInfoState(this, swap, 2);
        IOMFBSwapIORequest *next = at<IOMFBSwapIORequest *>(swap, kSwapNext);
        IOMFBSwapIORequest **prev = at<IOMFBSwapIORequest **>(swap, kSwapPrev);
        if (next)
            at<IOMFBSwapIORequest **>(next, kSwapPrev) = prev;
        else
            at<IOMFBSwapIORequest **>(this, kSwapQueueLast) = prev;
        *prev = next;
        if ((at<uint32_t>(swap, kSwapDropReasons) & ~8u) == 0) {
            program_hardware_gated();
        } else {
            dropSwap_gated(swap, false);
        }
    }
    reconcileIdle_gated();
    // The refresh countdown of the frame on screen (none while a swap waits for the copy thread; the copy thread skips the ones a
    // fence-covered frame does not need, GopCompose.h verdict).
    Job refresh;
    if (fFrames == frames && fPipe.refreshJob(&refresh))
        queueRefresh(refresh);
    // A swap's job left undrawn (its GPU fence had not passed): the whole panel again from the current state, once the GPU is done.
    if (__atomic_load_n(&fUnfinished, __ATOMIC_ACQUIRE) && fPipe.retryJob(true, &refresh)) {
        findGpu();
        queueRefresh(refresh);
    }
    return scheduleVbl_gated(fFrames != frames, timedHeld);
}

// A synchronous waiter needs the same frame source as a subscription, without consuming a queue or refresh tick.
IOReturn NativeGopDisplay::scheduleVbl_gated(bool drew, bool timedHeld)
{
    const bool vsyncClients = vsyncClientsWanted() || fSwapTimeline.needsVblank();
    const bool hasActivity = drew ||
                             at<IOMFBSwapIORequest *>(this, kSwapQueueFirst) != nullptr ||
                             !fInFlight.empty() || fPipe.refreshLeft != 0 ||
                             __atomic_load_n(&fUnfinished, __ATOMIC_ACQUIRE) ||
                             vsyncClients || timedHeld;
    if (fVsyncEvent) {
        ensureDpuVsync();
        if (hasActivity)
            dpuVsyncActivity();
    }
    const goprefresh::VblDecision vbl = goprefresh::chooseVblSource(
        fHwVsyncLive && fVsyncEvent != nullptr, fPowerPublished && !fPowerPublishedOn,
        fPipe.refreshLeft, __atomic_load_n(&fUnfinished, __ATOMIC_ACQUIRE), !fInFlight.empty(),
        at<IOMFBSwapIORequest *>(this, kSwapQueueFirst) != nullptr, hasActivity, vsyncClients, timedHeld);
    fVblIdle = vbl.idleStopped;
    if (vbl.darkStopped && !fVblStopped && (++fVblStops <= 4 || fVblStops % 64 == 0))
        GOPLOG("display off: the VBL tick stopped, nothing queued or to refresh (stop %u)\n", fVblStops);
    fVblStopped = vbl.darkStopped;
    if (!vbl.armSoftTimer) {
        fVBLDue = 0;
        return kIOReturnSuccess;
    }
    IOReturn result;
    if (timedHeld) {
        const uint64_t effPeriod = effectivePeriodAbs();
        uint64_t periodNs = 0;
        absolutetime_to_nanoseconds(effPeriod, &periodNs);
        uint64_t waitUs = periodNs ? periodNs / 2000ull : (500000ull / (fRefreshHz ? fRefreshHz : 60u));
        if (waitUs < 500ull)
            waitUs = 500ull;
        if (waitUs > 16000ull)
            waitUs = 16000ull;
        fVBLDue = mach_absolute_time() + effPeriod / 2;
        result = fVBL->setTimeoutUS(static_cast<UInt32>(waitUs));
    } else {
        uint64_t period;
        nanoseconds_to_absolutetime(1000000000ULL / fRefreshHz, &period);
        fVBLDue = goprefresh::nextDeadline(fVBLDue, mach_absolute_time(), period);   // a submission mid-period keeps the phase
        result = fVBL->wakeAtTime(fVBLDue);
    }
    if (result != kIOReturnSuccess)
        fVBLDue = 0;
    return result;
}

bool NativeGopDisplay::vsyncClientsWanted() const
{
    void *head = nullptr;
    memcpy(&head, reinterpret_cast<const uint8_t *>(this) + kVsyncClients, sizeof(head));
    return head != nullptr;
}

uint64_t NativeGopDisplay::effectivePeriodAbs() const
{
    const uint64_t calibrated = __atomic_load_n(&fCalibratedPeriodAbs, __ATOMIC_ACQUIRE);
    if (calibrated)
        return calibrated;
    uint64_t nominal = 0;
    nanoseconds_to_absolutetime(1000000000ULL / (fRefreshHz ? fRefreshHz : 60u), &nominal);
    return nominal;
}

void NativeGopDisplay::dispatchVsyncNotify(uint64_t edgeAbs, uint64_t periodAbs)
{
    if (!edgeAbs || !periodAbs)
        return;
    if (fPowerPublished && !fPowerPublishedOn)
        return;
    if (!vsyncClientsWanted())
        return;
    if (fLastVsyncNotifyAbs && (edgeAbs <= fLastVsyncNotifyAbs || edgeAbs - fLastVsyncNotifyAbs < (periodAbs * 3) / 4))
        return;
    const uint64_t nowAbs = mach_absolute_time();
    const uint64_t nowCont = get_current_absolute_time();
    const uint64_t sleepDelta = nowCont >= nowAbs ? nowCont - nowAbs : 0;
    const uint64_t edgeCont = edgeAbs + sleepDelta;
    if (!edgeCont)
        return;
    fLastVsyncNotifyAbs = edgeAbs;
    iomfbSwapNotifyDispatch(this, edgeAbs, edgeCont, periodAbs);
}

bool NativeGopDisplay::swapNotDue(IOMFBSwapIORequest *swap) const
{
    if (!swap || !fHwVsyncLive)
        return false;
    uint64_t requestedCont = 0, acceptedCont = 0;
    memcpy(&requestedCont, reinterpret_cast<const uint8_t *>(swap) + kSwapInfoA, sizeof(requestedCont));
    if (!requestedCont)
        return false;
    memcpy(&acceptedCont, reinterpret_cast<const uint8_t *>(swap) + kSwapAcceptedTime, sizeof(acceptedCont));
    const uint64_t calibrated = __atomic_load_n(&fCalibratedPeriodAbs, __ATOMIC_ACQUIRE);
    const uint64_t periodAbs = effectivePeriodAbs();
    if (!periodAbs)
        return false;
    uint64_t horizonAbs = 0;
    nanoseconds_to_absolutetime(1000000000ULL, &horizonAbs);
    const goprefresh::PresentQuery query{
        mach_absolute_time(),
        get_current_absolute_time(),
        __atomic_load_n(&fVsyncAbs, __ATOMIC_ACQUIRE),
        periodAbs,
        horizonAbs,
        acceptedCont,
        calibrated != 0,
    };
    return !goprefresh::presentReady(goprefresh::evaluatePresent(requestedCont, query));
}

IOService *NativeGopDisplay::lookupDpuForVsync(bool allowThrottle)
{
    IOService *dpu = dpuService(!allowThrottle);
    return dpu ? dpu : __atomic_load_n(&fDpu, __ATOMIC_ACQUIRE);
}

void NativeGopDisplay::ensureDpuVsync()
{
    if (!fDpuVsyncSymbol || !fVsyncEvent)
        return;
    IOService *dpu = lookupDpuForVsync(!fDpuVsyncRegistered);
    if (!dpu)
        return;
    Sm8750DpuVsyncRequest req{};
    req.size = sizeof(req);
    req.version = kSm8750DpuVsyncVersion;
    req.output = fOutput;
    req.op = fDpuVsyncRegistered ? kSm8750DpuVsyncQuery : kSm8750DpuVsyncRegister;
    req.callback = fDpuVsyncRegistered ? nullptr : &NativeGopDisplay::vsyncIrqCallback;
    req.context = fDpuVsyncRegistered ? nullptr : this;
    if (dpu->callPlatformFunction(fDpuVsyncSymbol, false, &req, nullptr, nullptr, nullptr) == kIOReturnSuccess) {
        if (!fDpuVsyncRegistered) {
            fDpuVsyncRegistered = true;
            GOPLOG("hardware vsync subscribed via Sm8750Dpu (irqLive %u)\n", req.irqLive);
        }
        fHwVsyncLive = req.irqLive && (!isExternal() || fPlugged);   // unplugged, the interrupt is about to end
        if (req.timestampAbs && !__atomic_load_n(&fVsyncAbs, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&fVsyncAbs, req.timestampAbs, __ATOMIC_RELEASE);
            __atomic_store_n(&fVsyncSeq, req.seq, __ATOMIC_RELEASE);
        }
    }
}

void NativeGopDisplay::dpuVsyncActivity()
{
    // Without the IRQ event source only the software timer can deliver the edge.
    if (!fDpuVsyncSymbol || !fVsyncEvent)
        return;
    IOService *dpu = lookupDpuForVsync(true);
    if (!dpu)
        return;
    Sm8750DpuVsyncRequest req{};
    req.size = sizeof(req);
    req.version = kSm8750DpuVsyncVersion;
    req.output = fOutput;
    req.op = kSm8750DpuVsyncActivity;
    req.idleFrames = 0;   // Sm8750Dpu's off delay
    if (dpu->callPlatformFunction(fDpuVsyncSymbol, false, &req, nullptr, nullptr, nullptr) == kIOReturnSuccess)
        fHwVsyncLive = req.irqLive && (!isExternal() || fPlugged);   // unplugged, the interrupt is about to end
}

void NativeGopDisplay::dpuVsyncDisable()
{
    if (!fDpuVsyncSymbol)
        return;
    IOService *dpu = lookupDpuForVsync(false);
    if (!dpu)
        return;
    Sm8750DpuVsyncRequest req{};
    req.size = sizeof(req);
    req.version = kSm8750DpuVsyncVersion;
    req.output = fOutput;
    req.op = kSm8750DpuVsyncDisable;
    dpu->callPlatformFunction(fDpuVsyncSymbol, false, &req, nullptr, nullptr, nullptr);
}

void NativeGopDisplay::vsyncIrqCallback(void *context, uint64_t tsAbs, uint64_t seq)
{
    auto *self = static_cast<NativeGopDisplay *>(context);
    __atomic_store_n(&self->fFrameVblCont, self->get_current_absolute_time(), __ATOMIC_RELEASE);
    const uint64_t prev = __atomic_load_n(&self->fVsyncAbs, __ATOMIC_RELAXED);
    uint32_t deltaUs = 0;
    if (prev && tsAbs > prev) {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(tsAbs - prev, &ns);
        deltaUs = ns / 1000ull > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(ns / 1000ull);
    }
    __atomic_store_n(&self->fVsyncAbs, tsAbs, __ATOMIC_RELEASE);
    __atomic_store_n(&self->fVsyncSeq, seq, __ATOMIC_RELEASE);
    ERHAI_TRACE(self->fTrace, kErhaiTraceVsync, static_cast<uint32_t>(seq), deltaUs, 3u);
    if (self->fVsyncEvent)
        self->fVsyncEvent->interruptOccurred(nullptr, nullptr, 0);
}

void NativeGopDisplay::vsyncAction(OSObject *owner, IOInterruptEventSource *, int)
{
    auto *display = static_cast<NativeGopDisplay *>(owner);
    const uint64_t edgeAbs = __atomic_load_n(&display->fVsyncAbs, __ATOMIC_ACQUIRE);
    const uint64_t edgeSeq = __atomic_load_n(&display->fVsyncSeq, __ATOMIC_ACQUIRE);
    if (display->fDpuPanel) {
        // An IRQ queued before blanking can run after wake, even with a newer IRQ already in the shared slot.
        if ((display->fPowerPublished && !display->fPowerPublishedOn) || edgeAbs <= display->fPanelVsyncAfter)
            return;
        display->fPanelVsyncAfter = edgeAbs;
    }
    uint64_t nominalAbs = 0;
    nanoseconds_to_absolutetime(1000000000ULL / (display->fRefreshHz ? display->fRefreshHz : 60u), &nominalAbs);
    if (edgeAbs && display->fPeriodTracker.record(edgeAbs, nominalAbs))
        __atomic_store_n(&display->fCalibratedPeriodAbs, display->fPeriodTracker.periodAbs, __ATOMIC_RELEASE);
    display->dispatchVsyncNotify(edgeAbs, display->effectivePeriodAbs());
    display->recordVblankEdge(edgeAbs, edgeSeq);
    display->swap_begin_gated();
}

bool NativeGopDisplay::anySwapQueueActive() const
{
    auto *self = const_cast<NativeGopDisplay *>(this);
    return __atomic_load_n(&fInFlightCount, __ATOMIC_ACQUIRE) != 0 ||
           __atomic_load_n(&at<IOMFBSwapIORequest *>(self, kCurrentSwap), __ATOMIC_ACQUIRE) != nullptr ||
           __atomic_load_n(&at<IOMFBSwapIORequest *>(self, kSwapQueueFirst), __ATOMIC_ACQUIRE) != nullptr ||
           __atomic_load_n(&at<IOMFBSwapIORequest *>(self, kFenceQueueFirst), __ATOMIC_ACQUIRE) != nullptr;
}

void NativeGopDisplay::wakeSwapWaiters()
{
    IOLock *const lock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE);
    if (!lock)
        return;
    IOLockLock(lock);
    thread_wakeup(reinterpret_cast<event_t>(&fSwapTimeline));
    IOLockUnlock(lock);
}

void NativeGopDisplay::stopSwapWaiters()
{
    IOLock *const lock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE);
    if (!lock)
        return;
    IOLockLock(lock);
    fSwapWaitStopping = true;
    thread_wakeup(reinterpret_cast<event_t>(&fSwapTimeline));
    while (fSwapWaitActive != 0)
        IOLockSleep(lock, &fSwapWaitActive, THREAD_UNINT);
    __atomic_store_n(&fSwapWaitLock, static_cast<IOLock *>(nullptr), __ATOMIC_RELEASE);
    IOLockUnlock(lock);
    IOLockFree(lock);
}

// On the work loop, where the family's queues and its current slot hold still: with nothing queued, current or in flight and no
// submit between its timeline note and the family's queue, whatever the timeline still has outstanding finished unseen.
void NativeGopDisplay::reconcileIdle_gated()
{
    IOLock *const lock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE);
    if (!lock || !fInFlight.empty() || at<IOMFBSwapIORequest *>(this, kCurrentSwap) || at<IOMFBSwapIORequest *>(this, kSwapQueueFirst) ||
        at<IOMFBSwapIORequest *>(this, kFenceQueueFirst))
        return;
    uint64_t unseen = 0;
    IOLockLock(lock);
    if (fSubmittingSwaps == 0 && fSwapTimeline.outstandingCount) {
        fSwapTimeline.reconcileIdleQueue();
        unseen = fSwapTimeline.reconciled;
        thread_wakeup(reinterpret_cast<event_t>(&fSwapTimeline));
    }
    IOLockUnlock(lock);
    if (unseen)
        setProperty("swap-finishes-unseen", unseen, 64);
}

// The family completed swapID (notify_swap_done_gated; shown: its frame is the one on screen) or aborted it (abort_swap_gated).
void NativeGopDisplay::finishSwap(uint32_t swapID, bool shown)
{
    IOLock *const lock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE);
    if (!lock)
        return;
    uint64_t latchAbs = __atomic_load_n(&fLastLatchAbs, __ATOMIC_ACQUIRE);
    if (!latchAbs)
        latchAbs = __atomic_load_n(&fVsyncAbs, __ATOMIC_ACQUIRE);
    uint64_t latchNs = 0;
    if (latchAbs)
        absolutetime_to_nanoseconds(latchAbs, &latchNs);
    IOLockLock(lock);
    if (shown)
        fSwapTimeline.noteShown(swapID);
    fSwapTimeline.noteFinished(swapID, latchNs);
    thread_wakeup(reinterpret_cast<event_t>(&fSwapTimeline));
    IOLockUnlock(lock);
}

void NativeGopDisplay::recordVblankEdge(uint64_t edgeAbs, uint64_t hwSeq)
{
    IOLock *const lock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE);
    if (!lock)
        return;
    uint64_t tsNs = 0;
    if (edgeAbs)
        absolutetime_to_nanoseconds(edgeAbs, &tsNs);
    IOLockLock(lock);
    fSwapTimeline.noteVblank(hwSeq, tsNs);
    thread_wakeup(reinterpret_cast<event_t>(&fSwapTimeline));
    IOLockUnlock(lock);
}

IOReturn NativeGopDisplay::abort_swap_gated(IOMFBSwapIORequest *swap, IOMFBSwapIORequestHeadName *head,
                                            IOMFBSwapCompletionState state)
{
    const uint32_t abortedID = swap ? at<uint32_t>(swap, kSwapID) : 0;
    const IOReturn ret = IOMobileFramebufferLegacy::abort_swap_gated(swap, head, state);
    finishSwap(abortedID, false);
    reconcileIdle_gated();
    return ret;
}

// The swap_wait contract is SwapChainTimeline.h's; the wait ends at a latch, a VBlank or a completion, or with kIOReturnTimeout at
// the caller's deadline.
IOReturn NativeGopDisplay::swap_wait(IOMobileFramebufferUserClient *client, unsigned int swapID, unsigned int options, unsigned int timeout)
{
    IOLock *const waitLock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE);
    const bool offline = (__atomic_load_n(&at<uint8_t>(this, kHardwareStarted), __ATOMIC_ACQUIRE) & 1u) != 0 &&
                         __atomic_load_n(&at<uint32_t>(this, kHardwarePowered), __ATOMIC_ACQUIRE) == 0;
    if (waitLock) {
        IOLockLock(waitLock);
        fSwapTimeline.noteWaitForAll(swapID, options);
        IOLockUnlock(waitLock);
    }
    if (!waitLock || offline || gopswap::isPowerWaitOption(options)) {
        const IOReturn familyResult = IOMobileFramebufferLegacy::swap_wait(client, swapID, options, timeout);
        ERHAI_TRACE(fTrace, kErhaiTraceSwapWait, swapID, goprefresh::packSwapWaitB(familyResult, familyResult),
                    goprefresh::packSwapWaitC(__atomic_load_n(&at<uint32_t>(this, kLastCompletedSwap), __ATOMIC_ACQUIRE), options));
        return familyResult;
    }

    IOReturn result = kIOReturnSuccess;
    bool unexpectedFailure = false;
    bool delegateOffline = false;
    uint64_t deadlineAbs = 0;   // timeout 0: none, as the family
    if (timeout)
        clock_interval_to_deadline(timeout, kMillisecondScale, &deadlineAbs);
    uint64_t entryVblanks = 0;
    const bool blocking = !(options & gopswap::kSwapWaitNonBlocking);
    const bool panelVblank = fDpuPanel && blocking && gopswap::isVblankMode(swapID, options);
    if (panelVblank) {
        // Enter the gate before counting a waiter: stop can hold the gate while draining active waits.
        // With the panel still dark, jobDoneAction will see this demand when it publishes the wake.
        const IOReturn registered = getWorkLoop()->runAction([](OSObject *owner, void *lock, void *entry, void *arm, void *) -> IOReturn {
            auto *display = static_cast<NativeGopDisplay *>(owner);
            IOLock *const current = __atomic_load_n(&display->fSwapWaitLock, __ATOMIC_ACQUIRE);
            if (!display->fVBL || current != lock)
                return kIOReturnOffline;
            IOLockLock(current);
            if (display->fSwapWaitStopping) {
                IOLockUnlock(current);
                return kIOReturnOffline;
            }
            ++display->fSwapWaitActive;
            *static_cast<uint64_t *>(entry) = display->fSwapTimeline.vblankCount;
            const bool first = display->fSwapTimeline.requestVblank();
            IOLockUnlock(current);
            if (first && !display->fVBLDue && (!display->fPowerPublished || display->fPowerPublishedOn))
                *static_cast<IOReturn *>(arm) = display->scheduleVbl_gated(false, false);
            return kIOReturnSuccess;
        }, this, waitLock, &entryVblanks, &result);
        if (registered != kIOReturnSuccess)
            return registered;
        IOLockLock(waitLock);
    } else {
        if (blocking)
            dpuVsyncActivity();
        IOLockLock(waitLock);
        if (fSwapWaitStopping) {
            IOLockUnlock(waitLock);
            return kIOReturnOffline;
        }
        ++fSwapWaitActive;
        entryVblanks = fSwapTimeline.vblankCount;
    }
    while (result == kIOReturnSuccess) {
        if (fSwapWaitStopping) {
            result = kIOReturnOffline;
            break;
        }
        if ((__atomic_load_n(&at<uint8_t>(this, kHardwareStarted), __ATOMIC_ACQUIRE) & 1u) != 0 &&
            __atomic_load_n(&at<uint32_t>(this, kHardwarePowered), __ATOMIC_ACQUIRE) == 0) {
            delegateOffline = true;
            break;
        }
        const bool queueActive = anySwapQueueActive() || fSubmittingSwaps != 0;
        const bool deadlinePassed = deadlineAbs && mach_absolute_time() >= deadlineAbs;
        const gopswap::WaitDecision decision =
            fSwapTimeline.evaluate(swapID, options, timeout, entryVblanks, queueActive, deadlinePassed);
        if (decision.verdict == gopswap::WaitVerdict::CompleteNow) {
            result = kIOReturnSuccess;
            break;
        }
        if (decision.verdict == gopswap::WaitVerdict::NonBlockingBusy) {
            result = kIOReturnBusy;
            break;
        }
        if (decision.verdict == gopswap::WaitVerdict::TimedOut) {
            result = kIOReturnTimeout;
            break;
        }
        // Armed under fSwapWaitLock, woken by a flip latch, a hardware VBlank or a completion. Without a deadline the state is looked
        // at again every 5 s, the family's own sleep slice (swap_wait_gated: clock_interval_to_deadline(5000, kMillisecondScale)).
        uint64_t sliceAbs = 0;
        clock_interval_to_deadline(5000, kMillisecondScale, &sliceAbs);
        const wait_result_t wr = assert_wait_deadline(reinterpret_cast<event_t>(&fSwapTimeline), THREAD_ABORTSAFE,
                                                      deadlineAbs && deadlineAbs < sliceAbs ? deadlineAbs : sliceAbs);
        IOLockUnlock(waitLock);
        wait_result_t blockRes = wr;
        if (wr == THREAD_WAITING)
            blockRes = thread_block(THREAD_CONTINUE_NULL);
        IOLockLock(waitLock);
        if (fSwapWaitStopping) {
            result = kIOReturnOffline;
            break;
        }
        if (blockRes == THREAD_INTERRUPTED) {
            result = kIOReturnAborted;
            unexpectedFailure = true;
            break;
        }
    }
    if (panelVblank)
        fSwapTimeline.endVblankWait(entryVblanks);
    --fSwapWaitActive;
    if (fSwapWaitStopping && fSwapWaitActive == 0)
        IOLockWakeup(waitLock, &fSwapWaitActive, true);
    IOLockUnlock(waitLock);

    if (delegateOffline)
        return IOMobileFramebufferLegacy::swap_wait(client, swapID, options, timeout);

    const uint32_t lastDone = __atomic_load_n(&at<uint32_t>(this, kLastCompletedSwap), __ATOMIC_ACQUIRE);
    ERHAI_TRACE(fTrace, kErhaiTraceSwapWait, swapID, goprefresh::packSwapWaitB(result, result),
                goprefresh::packSwapWaitC(lastDone, options));
    if (unexpectedFailure && (++fWaitFailures <= 20 || fWaitFailures % 1000 == 0))
        GOPLOG("swap_wait(%u, 0x%x, %u) = 0x%x (%llu failures): last %u power %u/%u powered %u started 0x%x current %p queue %p\n",
              swapID, options, timeout, result, fWaitFailures, lastDone, at<uint32_t>(this, kSystemPowerState),
              at<uint32_t>(this, kAPIPowerState), __atomic_load_n(&at<uint32_t>(this, kHardwarePowered), __ATOMIC_ACQUIRE),
              at<uint8_t>(this, kHardwareStarted),
              at<IOMFBSwapIORequest *>(this, kCurrentSwap), at<IOMFBSwapIORequest *>(this, kSwapQueueFirst));
    return result;
}

IOReturn NativeGopDisplay::swap_start(unsigned int *swapID, IOUserClient *client)
{
    const IOReturn result = IOMobileFramebufferLegacy::swap_start(swapID, client);
    ERHAI_TRACE(fTrace, kErhaiTraceSwapStart, swapID ? *swapID : 0u, static_cast<uint32_t>(result),
                at<uint32_t>(this, kLastCompletedSwap));
    return result;
}

IOReturn NativeGopDisplay::swap_submit(IOMFBSwapRec *rec, IOUserClient *client, unsigned int *out)
{
    uint32_t recSwapID = 0;
    bool holds = false;
    if (rec) {
        memcpy(&recSwapID, reinterpret_cast<const uint8_t *>(rec) + kRecSwapID, sizeof(recSwapID));
        erhaiTrace(fTrace, kErhaiTraceSwapSubmit, recSwapID);
    }
    uint32_t prevSubmitted = 0;
    bool prevHadSubmitted = false;
    IOLock *const waitLock = __atomic_load_n(&fSwapWaitLock, __ATOMIC_ACQUIRE);
    if (waitLock) {
        IOLockLock(waitLock);
        ++fSubmittingSwaps;
        prevSubmitted = fSwapTimeline.submittedSwapID;
        prevHadSubmitted = fSwapTimeline.hasSubmitted;
        const uint64_t before = fSwapTimeline.evicted;
        if (recSwapID)
            fSwapTimeline.noteSubmit(recSwapID);
        const uint64_t evicted = fSwapTimeline.evicted;
        IOLockUnlock(waitLock);
        if (evicted != before)
            setProperty("swap-finishes-evicted", evicted, 64);
    }
    dpuVsyncActivity();
    if (rec && fBacklightCallout)
        swapBrightness(reinterpret_cast<const uint8_t *>(rec));
    const IOReturn ret = IOMobileFramebufferLegacy::swap_submit(rec, client, out);
    if (waitLock) {
        IOLockLock(waitLock);
        --fSubmittingSwaps;
        if (ret != kIOReturnSuccess && recSwapID)
            fSwapTimeline.rollbackSubmit(recSwapID, prevSubmitted, prevHadSubmitted);
        else
            holds = fSwapTimeline.holds(recSwapID, recSwapID && (reinterpret_cast<const uint8_t *>(rec)[kRecSwapLayers] & 1));
        thread_wakeup(reinterpret_cast<event_t>(&fSwapTimeline));
        IOLockUnlock(waitLock);
    }
    if (holds)
        swap_wait(nullptr, recSwapID, gopswap::kSwapWaitCompleted, 0);
    return ret;
}

// AppleParavirtDisplay::do_power_state_change_gated: the display is on while both the system and WindowServer (setAPIPowerState)
// want it on; each change goes to WindowServer as a power state notification. The copy worker orders the opt-in physical
// transition around the jobs it presents, outside this gate.
IOReturn NativeGopDisplay::do_power_state_change_gated()
{
    bool on = at<uint32_t>(this, kSystemPowerState) && at<uint32_t>(this, kAPIPowerState);
    if (isExternal()) {
        fPowerPublished = true;
        fPowerPublishedOn = on;
        if (on != fDisplayOn)
            askDisplayPort(kSm8750DpPower, on);
    } else if (fDpuPanel) {
        // An on request can be superseded before the copy worker publishes the physical wake.
        if (on != fDisplayOn) {
            setProperty("sm8750-display-power-request", on);
            messageClients(kIOMessageServicePropertyChange, const_cast<char *>("sm8750-display-power-request"));
        }
        if (!on) {
            publishDisplayPower(false);
            if (fBacklightCallout)
                backlightCallout(false);
        }
        IOLockLock(fCopyLock);
        fPanelSystem = at<uint32_t>(this, kSystemPowerState);
        fPanelAPI = at<uint32_t>(this, kAPIPowerState);
        if (fPanelPower.request(on))
            IOLockWakeup(fCopyLock, &fSlot, true);
        const bool publishOn = on && fPanelPower.canPresent();
        IOLockUnlock(fCopyLock);
        if (publishOn) {
            publishDisplayPower(true);
            if (fBacklightCallout)
                backlightCallout(true);
        }
    } else {
        publishDisplayPower(on);
        if (fBacklightCallout)
            backlightCallout(on);
    }
    if (on == fDisplayOn)
        return kIOReturnSuccess;
    __atomic_store_n(&fFrameVblCont, 0ull, __ATOMIC_RELEASE);
    fDisplayOn = on;
    __atomic_store_n(&at<uint32_t>(this, kHardwarePowered), uint32_t(on), __ATOMIC_RELEASE);
    GOPLOG("%sdisplay %s\n", isExternal() ? "external " : "", on ? "on" : "off");
    if (!on)
        wakeSwapWaiters();
    if (!on) {
        dpuVsyncDisable();
        fPeriodTracker.reset();
        __atomic_store_n(&fCalibratedPeriodAbs, 0ull, __ATOMIC_RELEASE);
        fLastVsyncNotifyAbs = 0;
    }
    if (on && !isExternal() && panelTiming() != fTimingID)   // before WindowServer asks for the mode, which it does as the display wakes
        selectMode_gated(panelTiming());
    // With sm8750-dpu-panel=1 the copy worker hands transitions to Sm8750Dpu synchronously (setPanelPower); without it,
    // Sm8750Dpu tracks display power and replays Night Shift from publishDisplayPower() via Sm8750DisplayFollow.
    powerstate_notify(true, on);
    if (on && !fDpuPanel && (fVblStopped || fVblIdle))
        swap_begin_gated();
    return kIOReturnSuccess;
}

// The Sm8750Dpu slice service, looked up at once (now) or at most once a second (the swap
// path), retained once found.
IOService *NativeGopDisplay::dpuService(bool now)
{
    IOService *found = __atomic_load_n(&fDpuSlices, __ATOMIC_ACQUIRE);
    if (found)
        return found;
    if (!now) {
        const uint64_t t = mach_absolute_time();
        if (t < fDpuSlicesLookupNext)
            return nullptr;
        uint64_t second = 0;
        nanoseconds_to_absolutetime(1000000000ull, &second);
        fDpuSlicesLookupNext = t + second;
    }
    OSDictionary *match = IOService::serviceMatching("Sm8750Dpu");
    IOService *dpu = match ? IOService::copyMatchingService(match) : nullptr;
    OSSafeReleaseNULL(match);
    if (!dpu)
        return nullptr;
    if (!__atomic_compare_exchange_n(&fDpuSlices, &found, dpu, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {   // another caller was first
        dpu->release();
        return found;
    }
    GOPLOG("Sm8750Dpu service found: %s\n", dpu->getName());
    return dpu;
}

// Every call: "sm8750-display-power" (Sm8750Policy, ErhaiBacklight, ErhaiKeyboard read it), and on a change of it a property-change
// message to the interested clients. Their handlers run here, inside the framebuffer's gated power change: they only record it.
void NativeGopDisplay::publishDisplayPower(bool on)
{
    setProperty("sm8750-display-power", on);
    if (fPowerPublished && on == fPowerPublishedOn)
        return;
    fPowerPublished = true;
    fPowerPublishedOn = on;
    if (fDpuPanel) {
        if (on) {
            fPanelVsyncAfter = mach_absolute_time();
        } else if (fVBL) {
            fVBL->cancelTimeout();
            fVBLDue = 0;
        }
    }
    messageClients(kIOMessageServicePropertyChange, const_cast<char *>("sm8750-display-power"));
}

// The double as signed 16.16 with integer operations only (kernel code; the same as ErhaiBacklight's nitsFixedFromDouble, whose
// host test covers it): 0 for a negative, zero, NaN or infinite value, saturated at INT32_MAX.
static inline int32_t swapNitsFixed(uint64_t bits)
{
    const uint32_t exponent = uint32_t(bits >> 52) & 0x7ffu;
    if ((bits >> 63) || exponent == 0 || exponent == 0x7ffu)
        return 0;
    const uint64_t mantissa = (bits & ((uint64_t(1) << 52) - 1)) | (uint64_t(1) << 52);
    const int shift = int(exponent) - 1075 + 16;
    if (shift >= 0)
        return shift > 10 ? INT32_MAX : (mantissa << shift) > uint64_t(INT32_MAX) ? INT32_MAX : int32_t(mantissa << shift);
    return shift <= -64 ? 0 : (mantissa >> -shift) > uint64_t(INT32_MAX) ? INT32_MAX : int32_t(mantissa >> -shift);
}

// 2026-11-21: a swap that carries WindowServer's brightness (CoreBrightness's slider, keys and ramps) hands the nits, as 16.16,
// to ErhaiBacklight, which clamps, tells the user's moves from the ramps and applies them (BRIGHTNESS-SLIDER.md).
void NativeGopDisplay::swapBrightness(const uint8_t *rec)
{
    if (!(rec[kRecBrightnessSet] & 1))
        return;
    uint64_t bits = 0;
    memcpy(&bits, rec + kRecBrightnessNits, sizeof bits);
    const bool zero = (bits << 1) == 0;
    if (!zero && ((bits >> 63) || ((bits >> 52) & 0x7ffu) == 0x7ffu))
        return;
    const int32_t decoded = swapNitsFixed(bits);
    const int32_t fixed = !zero && !decoded ? 1 : decoded;
    if (fixed == fSwapNitsLast)
        return;
    if (!fBacklight) {
        OSDictionary *match = IOService::nameMatching(SM8750_BACKLIGHT_SERVICE);
        IOService *backlight = match ? IOService::copyMatchingService(match) : nullptr;
        if (match)
            match->release();
        if (!backlight)
            return;
        fBacklight = backlight;
    }
    const IOReturn r = fBacklight->callPlatformFunction("ErhaiBacklightNits", false, reinterpret_cast<void *>(uintptr_t(uint32_t(fixed))),
                                                        nullptr, nullptr, nullptr);
    if (r == kIOReturnSuccess) {
        fSwapNitsLast = fixed;
        setProperty("erhai-swap-brightness-nits-16.16", uint64_t(uint32_t(fixed)), 32);
        setProperty("erhai-swap-brightness-count", uint64_t(++fSwapNitsSent), 32);
    }
    if (r == kIOReturnSuccess && (fSwapNitsSent <= 8 || fSwapNitsSent % 64 == 0))
        GOPLOG("Sm8750SwapBrightnessV1 swap brightness 16.16 %d to ErhaiBacklight: %#x (%u sent)\n", fixed, r, fSwapNitsSent);
}

// erhai-backlight=2: every call, with both power states as they are (ErhaiBacklight logs their raw values, so an intermediate state
// WindowServer might use for dimming shows up), only records a request there: nothing waits for the backlight's I2C.
void NativeGopDisplay::backlightCallout(bool on)
{
    if (!fBacklight) {
        OSDictionary *match = IOService::nameMatching(SM8750_BACKLIGHT_SERVICE);
        IOService *backlight = match ? IOService::copyMatchingService(match) : nullptr;
        if (match)
            match->release();
        if (!backlight) {
            GOPLOG("display %s: no ErhaiBacklight service yet (it reads sm8750-display-power when it starts)\n",
                  on ? "on" : "off");
            return;
        }
        fBacklight = backlight;
    }
    const uintptr_t system = at<uint32_t>(this, kSystemPowerState), api = at<uint32_t>(this, kAPIPowerState);
    fBacklight->callPlatformFunction("ErhaiBacklightDisplay", false, reinterpret_cast<void *>(uintptr_t(on)),
                                     reinterpret_cast<void *>(system), reinterpret_cast<void *>(api), nullptr);
}

// The copy worker drains the in-flight job before it gets here. On wake the
// work loop publishes display power and allows the backlight to light again.
bool NativeGopDisplay::setPanelPower(bool on, uintptr_t system, uintptr_t api)
{
    void *const enable = reinterpret_cast<void *>(uintptr_t(on));
    if (on) {
        if (fPanelNeedsWake) {
            IOService *dpu = dpuService(true);
            const IOReturn result = dpu ? dpu->callPlatformFunction("Sm8750DpuPanel", false, enable, nullptr, nullptr, nullptr)
                                        : kIOReturnNotReady;
            if (result != kIOReturnSuccess) {
                fPanelBacklightOnly = true;
                if (!sm8750dpu::kPanelCommand) {
                    GOPLOG("panel wake unconfirmed (%#x), keeping display dark\n", result);
                    return false;
                }
                GOPLOG("panel wake failed (%#x), using backlight-only power for this boot\n", result);
            }
            fPanelNeedsWake = false;
        } else if (!sm8750dpu::kPanelCommand && sm8750power::panelFault(dpuService(true))) {
            GOPLOG("panel fault after platform resume, keeping display dark\n");
            return false;
        } else if (fDpuNightShift) {
            // Backlight-only wake still needs the PCC replay.
            nightShiftCall("Sm8750DpuNightShiftModeSet");
        }
        return true;
    }

    if (fPanelBacklightOnly)
        return true;   // the display gate has already queued the backlight blank
    IOService *dpu = dpuService(true);
    IOService *backlight = erhaibacklight::service();
    if (!dpu || !backlight || !fBacklightCallout || backlight->callPlatformFunction(
            erhaibacklight::kFunctionDisplay, false, nullptr, reinterpret_cast<void *>(system), reinterpret_cast<void *>(api),
            this) != kIOReturnSuccess) {
        GOPLOG("panel sleep refused: DPU service or confirmed backlight blank unavailable\n");
        return true;
    }
    const IOReturn result = dpu->callPlatformFunction("Sm8750DpuPanel", false, nullptr, nullptr, nullptr, nullptr);
    if (result == kIOReturnTimeout)
        fPanelBacklightOnly = true;
    // A refusal after DCS started still needs the wake call to check whether the panel recovered.
    fPanelNeedsWake |= result == kIOReturnSuccess || result == kIOReturnIOError ||
                       (!sm8750dpu::kPanelCommand && result == kIOReturnTimeout);
    if (result != kIOReturnSuccess && result != kIOReturnNotReady)
        GOPLOG("panel sleep refused by Sm8750Dpu (%#x)\n", result);
    return true;
}

// AppleParavirtDisplay::program_hardware_gated (its slot 473): show the swap, then complete it. Every layer the swap hands over goes into
// the composition (GopCompose.h): layer 0 the frame at (0, 0), layer 1 WindowServer's cursor at its origin (it swaps the
// cursor as a layer of its own, also alone: 'swap layers 0x2: 1: 128x128'), layers 2 and 3 only logged (no position is known for
// them; none was seen with a surface). A swap waits in fInFlight until its own job is done and the ones programmed before it completed:
// jobDoneAction completes it. One that asks for nothing new completes at once.
static gopcompose::BaseGeometry layerGeometry(IOMFBSwapIORequest *swap, unsigned layer)
{
    gopcompose::BaseGeometry g;   // unaligned words
    static_assert(sizeof(g.source) == 16);
    memcpy(&g.source, reinterpret_cast<const uint8_t *>(swap) + kSwapLayerSourceRect + 16 * layer, sizeof(g.source));
    memcpy(&g.destination, reinterpret_cast<const uint8_t *>(swap) + kSwapLayerDestRect + 16 * layer, sizeof(g.destination));
    return g;
}

void NativeGopDisplay::program_hardware_gated()
{
    IOMFBSwapIORequest *swap = at<IOMFBSwapIORequest *>(this, kCurrentSwap);
    const uint32_t swapID = at<uint32_t>(swap, kSwapID);
    gopcompose::SwapLayers layers;
    layers.mask = at<uint8_t>(swap, kSwapLayers) & ((1u << kSwapLayerCount) - 1);
    for (unsigned layer = 0; layer < kSwapLayerCount; layer++)
        layers.surface[layer] = (layers.mask >> layer & 1) ? at<IOSurface *>(swap, kSwapMainSurface + 8 * layer) : nullptr;
    const auto geometry = [this, swap](unsigned layer) {
        const gopcompose::BaseGeometry g = layerGeometry(swap, layer);
        return fTimingID & gopexternal::kDoubled ? gopscale::halved(g) : g;
    };
    if (layers.mask & 2)
        layers.cursor = geometry(1);
    if ((layers.mask & 1) && layers.surface[0])
        layers.geometry = geometry(0);
    fSequence.next(swapID);
    if ((layers.mask & 1) && layers.surface[0]) {   // a new frame: what of it changed, if the swap says (unaligned words)
        uint32_t dirty[4];
        memcpy(dirty, reinterpret_cast<const uint8_t *>(swap) + kSwapDirtyRegion, sizeof(dirty));
        const bool valid = at<uint8_t>(swap, kSwapDirtyValid) & 1;
        const gopexternal::Size mode = modeSize();
        layers.dirty = gopcompose::dirtyRegion(valid, dirty, mode.width, mode.height);
        fDirtyFrames += layers.dirty.known;
        // Another size, format or row length than the frame before (a display mode change): its region is about another picture.
        IOSurface *frame = static_cast<IOSurface *>(const_cast<void *>(layers.surface[0]));
        const uint64_t shape = (ioSurfaceWidth(frame) & 0xffff) << 48 | (ioSurfaceHeight(frame) & 0xffff) << 32 |
                               uint64_t(ioSurfacePixelFormat(frame) ^ uint32_t(ioSurfaceBytesPerRow(frame)));
        if (shape != fLastShape && fFrames && layers.dirty.known) {
            layers.dirty.known = false;
            if (++fShapeChanges <= 4)
                GOPLOG("damage: swap %u's frame is a %llux%llu surface of another shape than the last one: composed whole\n", swapID,
                       ioSurfaceWidth(frame), ioSurfaceHeight(frame));
        }
        fLastShape = shape;
        // A swap that never reached this driver since the last frame (dropped, aborted, cancelled) took its change along: whole.
        if (fSequence.takeGap() && layers.dirty.known && fFrames) {
            layers.dirty.known = false;
            if (++fSwapGaps <= 4 || fSwapGaps % 100 == 0)
                GOPLOG("damage: swap %u does not follow the last one programmed (%llu such gaps): its frame is composed whole\n", swapID,
                       fSwapGaps);
        }
        // The first regions, with the layer's own rectangles beside them (what WindowServer means by them is read from these lines).
        if (!isExternal() && (valid || fDirtyLogs < 2) && fDirtyLogs < 12) {
            fDirtyLogs++;
            const Rect &source = layers.geometry.source, &dest = layers.geometry.destination;
            GOPLOG("dirty region of swap %u: valid %u words %u %u %u %u -> %s %d,%d %dx%d; layer 0 source %d,%d %dx%d dest %d,%d %dx%d\n",
                   swapID, valid ? 1u : 0u, dirty[0], dirty[1], dirty[2], dirty[3],
                   layers.dirty.known ? (layers.dirty.rect.empty() ? "nothing changed:" : "rect") : "none (the frame is composed whole):",
                   layers.dirty.rect.x, layers.dirty.rect.y, layers.dirty.rect.w, layers.dirty.rect.h, source.x, source.y, source.w,
                   source.h, dest.x, dest.y, dest.w, dest.h);
        }
        if (!isExternal() && fFrames == 99 && !fDirtyFrames)
            GOPLOG("damage: none of WindowServer's first 100 frames named a dirty region: every frame is composed whole\n");
    }
    noteLayers(layers, swapID);
    findGpu();
    gopcompose::LayerChange change;
    Job job = fPipe.swapJob(layers, fFlipMode, &change);
    if (isExternal())
        fPipe.refreshLeft = 0;   // nothing of it is copied
    erhaiTrace(fTrace, kErhaiTraceSwapProgram, swapID, 0, uint32_t(job.content));
    for (const void *surface : change.taken)   // the layers' own references
        if (surface)
            reinterpret_cast<const OSObject *>(surface)->retain();
    if (change.base) {
        if (!fFrames++ && !isExternal()) {   // WindowServer's first frame: the verbose boot console stops drawing over the framebuffer
            PE_initialize_console(nullptr, kPEDisableScreen);
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
            GOPLOG("first frame (swap %u); boot console released from the screen (at %llu ms)\n", swapID, ns / 1000000ull);
        }
        setProperty("frames-selected", fFrames, 64); // Selection only; presentation is counted by runJob.
    }
    // The job and the completion rule in one step under the lock: the copy thread cannot take a job that reads a surface this swap
    // releases between the check and the offer (the offer merges such a job into this one, which reads only what stays on screen).
    retainJob(job);
    IOLockLock(fCopyLock);
    const gopcompose::Admission admission = gopcompose::admitSwap(fSlot, fBusy, job, change);
    const uint64_t waitSerial = admission.waitSerial > fInFlight.lastSerial() ? admission.waitSerial : fInFlight.lastSerial();
    const bool wait = fInFlight.mustWait(waitSerial, fDoneSerial);
    if (wait && fInFlight.empty())
        fWaitSerial = waitSerial;
    if (wait && admission.abortBusy)   // the refresh in the way stops at its next row
        __atomic_store_n(&fAbortSerial, fBusy.serial, __ATOMIC_RELEASE);
    if (admission.hadJob)
        IOLockWakeup(fCopyLock, &fSlot, true);
    IOLockUnlock(fCopyLock);
    if (admission.hadJob && admission.offer == gopcompose::Offer::Merged)
        releaseJob(admission.displaced);
    for (const void *released : change.released)   // still held by any job that reads them
        if (released)
            reinterpret_cast<const OSObject *>(released)->release();
    if (wait) {
        fInFlight.push({swap, swapID, waitSerial, job.kind == Job::kCursor && !job.ordered});
        __atomic_store_n(&fInFlightCount, fInFlight.count, __ATOMIC_RELEASE);
        fPipe.pending = true;
        at<IOMFBSwapIORequest *>(this, kCurrentSwap) = nullptr;
        return;
    }
    swap_complete_gated();
}

void NativeGopDisplay::setFlippedSurface(IOSurface *surface, const gopcompose::BaseGeometry &geometry)
{
    if (surface)
        reinterpret_cast<OSObject *>(surface)->retain();
    if (fFlippedSurface)
        reinterpret_cast<OSObject *>(fFlippedSurface)->release();
    fFlippedSurface = surface;
    fFlippedGeometry = surface ? geometry : gopcompose::BaseGeometry{};
}

// Sm8750Dpu's "Sm8750DpuFlip" (the copy thread only): surface on the panel, or with nullptr the boot framebuffer back. True once the
// hardware latched it. Sm8750Dpu's service is looked up once a second until found (it registers only with sm8750-dpu=2).
bool NativeGopDisplay::dpuFlip(IOSurface *surface, Sm8750DpuFlipRequest *request, bool producerComplete,
                               const gopcompose::BaseGeometry *geometry, bool keepBase, const Pointer *pointer)
{
    if (!fDpu) {
        const uint64_t now = mach_absolute_time();
        if (now < fDpuLookupNext)
            return false;
        uint64_t second = 0;
        nanoseconds_to_absolutetime(1000000000ull, &second);
        fDpuLookupNext = now + second;
        OSDictionary *match = IOService::serviceMatching(kSm8750DpuServiceClass);
        IOService *dpu = match ? IOService::copyMatchingService(match) : nullptr;
        OSSafeReleaseNULL(match);
        if (!dpu)
            return false;
        fDpu = dpu;
        GOPLOG("flips through %s: it shows the frames of 'BGRA', 'l10r' and 'w30r' itself, the others are drawn again\n", dpu->getName());
    }
    *request = {};
    request->size = sizeof(*request);
    request->version = kSm8750DpuFlipVersion;
    request->output = fOutput;
    request->keepBase = keepBase ? 1u : 0u;
    const auto lies = [request](const SurfacePixels &pixels) {
        request->offset = pixels.offset - pixels.flagsBytes;
        request->rowBytes = pixels.bytesPerRow;
        request->flagsBytes = pixels.flagsBytes;
        request->flagsRowBytes = pixels.flagsBytesPerRow;
    };
    if (!keepBase && fPicture == gopexternal::Picture::Drawn) {
        const gopexternal::Size size = fPictures.size;
        request->surface = request->memory = fPictures.buffer[fPictures.next];
        lies(gpuScalePixels(size.width, size.height));
        request->width = size.width;
        request->height = size.height;
        request->format = gopexternal::pictureFormat(gopcompose::plainFormat(ioSurfacePixelFormat(surface)));
        request->planes = 1;
    } else if (!keepBase && surface) {
        const uint32_t format = ioSurfacePixelFormat(surface), planes = ioSurfacePlaneCount(surface);
        const bool own = ownLayout(surface);
        const SurfacePixels pixels = framePixels(surface);
        if (const uint64_t now = uint64_t(format) << 32 | pixels.flagsBytesPerRow; now != fLayout && fLayouts++ < 8) {
            fLayout = now;
            GOPLOG("%s frames: %llux%llu format %#x, compression type %u, %llu bytes: %s\n", isExternal() ? "external display" : "panel",
                   ioSurfaceWidth(surface), ioSurfaceHeight(surface), format, own ? ioSurfaceCompressionTypeOfPlane(surface, 0) : 0, ioSurfaceAllocSize(surface),
                   pixels.flagsBytesPerRow ? "compressed" : "plain rows");
        }
        request->surface = surface;
        request->memory = ioSurfaceMemory(surface);
        lies(pixels);
        request->width = ioSurfaceWidth(surface);
        request->height = ioSurfaceHeight(surface);
        if (geometry) {
            request->sourceX = geometry->source.x;
            request->sourceY = geometry->source.y;
            request->sourceWidth = geometry->source.w;
            request->sourceHeight = geometry->source.h;
            request->panelX = geometry->destination.x;
            request->panelY = geometry->destination.y;
            request->panelWidth = geometry->destination.w;
            request->panelHeight = geometry->destination.h;
        }
        request->format = gopcompose::plainFormat(format);
        request->planes = planes;
    }
    if (!keepBase && !surface) {
        request->cursor.op = kSm8750DpuCursorHide;
    } else if (pointer && !pointer->onPanel.empty()) {
        auto &c = request->cursor;
        const gopcompose::Overlay &o = pointer->overlay;
        c.op = kSm8750DpuCursorShow;
        if (pointer->scaled) {
            c.surface = c.memory = pointer->scaled;
            c.rowBytes = kPointerMax * 4;
            c.width = uint32_t(o.glyph.w);
            c.height = uint32_t(o.glyph.h);
        } else {
            c.surface = pointer->surface;
            c.memory = ioSurfaceMemory(pointer->surface);
            c.offset = ioSurfaceBaseOffset(pointer->surface);
            c.rowBytes = ioSurfaceBytesPerRow(pointer->surface);
            c.width = ioSurfaceWidth(pointer->surface);
            c.height = ioSurfaceHeight(pointer->surface);
        }
        c.format = gopcompose::kFormatBGRA;
        c.panelX = o.x;
        c.panelY = o.y;
        c.glyphX = o.glyph.x;
        c.glyphY = o.glyph.y;
        c.glyphW = o.glyph.w;
        c.glyphH = o.glyph.h;
    } else {
        request->cursor.op = kSm8750DpuCursorHide;
    }
    void *handoff = producerComplete ? reinterpret_cast<void *>(kSm8750DpuFlipProducerComplete) : nullptr;
    if (fDpu->callPlatformFunction(fDpuFlipSymbol, false, request, handoff, nullptr, nullptr) != kIOReturnSuccess)
        return false;
    const bool idle = isExternal() && request->result == kSm8750DpuFlipPaused;
    const bool copies = !isExternal() && !request->flagsRowBytes;
    if ((surface || keepBase) && request->result != kSm8750DpuFlipShown && !idle && fRefusals++ < 8)
        GOPLOG("flip refused (%s): %llux%llu row %llu format %#x%s; %s\n", sm8750DpuFlipResultName(request->result),
              request->width, request->height, request->rowBytes, request->format, keepBase ? " (cursor-only)" : "",
              copies ? "copied" : sm8750DpuFlipPasses(request->output, request->result) ? "tried again at the next tick" : "left out");
    return request->result == kSm8750DpuFlipShown;
}

// On the work loop: a job swaps wait for is done (their read of the surfaces they take off the screen is over; in flip mode their state
// is on the panel), or the panel woke. The swaps it covers complete (InFlight has the order), then the queue is taken again.
void NativeGopDisplay::jobDoneAction(OSObject *owner, IOInterruptEventSource *, int)
{
    auto *display = static_cast<NativeGopDisplay *>(owner);
    IOLockLock(display->fCopyLock);
    const bool completed = display->fPanelPower.wakeComplete;
    const bool wake = completed && display->fPanelPower.canPresent();
    display->fPanelPower.wakeComplete = false;
    IOLockUnlock(display->fCopyLock);
    if (wake) {
        display->publishDisplayPower(true);
        if (display->fBacklightCallout)
            display->backlightCallout(true);
    } else if (completed) {
        // No VBlank can be promised. Let swap_wait see the hardware off even though the API still wants it on.
        __atomic_store_n(&at<uint32_t>(display, kHardwarePowered), 0u, __ATOMIC_RELEASE);
        display->wakeSwapWaiters();
    }
    if (display->completeInFlight() || wake)
        display->swap_begin_gated();
}

bool NativeGopDisplay::completeInFlight()
{
    bool completed = false;
    for (;;) {
        decltype(fInFlight)::Entry e;
        IOLockLock(fCopyLock);
        const bool popped = fInFlight.popDone(fDoneSerial, fCursorSerial, &e);
        IOLockUnlock(fCopyLock);
        if (!popped)
            break;
        completed = true;
        fPendingRelbufAbs = __atomic_load_n(&fLastLatchAbs, __ATOMIC_ACQUIRE);
        at<IOMFBSwapIORequest *>(this, kCurrentSwap) = e.swap;
        swap_complete_gated();
        fPendingRelbufAbs = 0;
        IOLockLock(fCopyLock);
        fWaitSerial = fInFlight.empty() ? 0 : fInFlight.front().serial;
        IOLockUnlock(fCopyLock);
    }
    __atomic_store_n(&fInFlightCount, fInFlight.count, __ATOMIC_RELEASE);
    if (completed && fInFlight.empty())
        fPipe.swapDone(__atomic_load_n(&fLastFlipped, __ATOMIC_ACQUIRE));
    return completed;
}

void NativeGopDisplay::retainJob(const Job &job)
{
    if (job.base)
        reinterpret_cast<const OSObject *>(job.base)->retain();
    if (job.overlay)
        reinterpret_cast<const OSObject *>(job.overlay)->retain();
}

void NativeGopDisplay::releaseJob(const Job &job)
{
    if (job.base)
        reinterpret_cast<const OSObject *>(job.base)->release();
    if (job.overlay)
        reinterpret_cast<const OSObject *>(job.overlay)->release();
}

// A refresh job (the work loop): dropped when a swap's job waits (that one draws a newer state anyway).
void NativeGopDisplay::queueRefresh(const Job &job)
{
    retainJob(job);
    Job displaced;
    IOLockLock(fCopyLock);
    const gopcompose::Offer result = gopcompose::offer(fSlot, job, &displaced);
    if (result != gopcompose::Offer::Dropped)
        IOLockWakeup(fCopyLock, &fSlot, true);
    IOLockUnlock(fCopyLock);
    if (result == gopcompose::Offer::Dropped)
        releaseJob(job);
    else if (result == gopcompose::Offer::Merged)
        releaseJob(displaced);
}

static void fourcc(uint32_t format, char code[5])
{
    for (unsigned i = 0; i < 4; i++) {
        const char c = static_cast<char>(format >> (24 - 8 * i));
        code[i] = c >= 32 && c < 127 ? c : '?';
    }
    code[4] = 0;
}

// Each new combination of layers and each new kind of layer (its index, size and format, or off), once a boot (the first kLayerKinds).
void NativeGopDisplay::noteLayers(const gopcompose::SwapLayers &swap, uint32_t swapID)
{
    if (!(fMasksSeen >> swap.mask & 1)) {
        fMasksSeen |= 1u << swap.mask;
        GOPLOG("swap layers %#x first seen (swap %u)\n", swap.mask, swapID);
    }
    for (unsigned layer = 0; layer < kSwapLayerCount; layer++) {
        if (!(swap.mask >> layer & 1))
            continue;
        IOSurface *surface = static_cast<IOSurface *>(const_cast<void *>(swap.surface[layer]));
        LayerKind kind = {layer, 0, 0, 0, !surface};
        if (surface) {
            kind.width = static_cast<uint32_t>(ioSurfaceWidth(surface));
            kind.height = static_cast<uint32_t>(ioSurfaceHeight(surface));
            kind.format = ioSurfacePixelFormat(surface);
        }
        bool seen = false;
        for (unsigned i = 0; i < fKindCount && i < kLayerKinds && !seen; i++)
            seen = fKinds[i].layer == kind.layer && fKinds[i].off == kind.off && fKinds[i].width == kind.width &&
                   fKinds[i].height == kind.height && fKinds[i].format == kind.format;
        if (seen)
            continue;
        if (fKindCount >= kLayerKinds) {
            if (fKindCount++ == kLayerKinds)
                GOPLOG("more than %u kinds of layers: the others are not logged\n", kLayerKinds);
            continue;
        }
        fKinds[fKindCount++] = kind;
        char code[5];
        fourcc(kind.format, code);
        if (kind.off)
            GOPLOG("layer %u off (swap %u)%s\n", layer, swapID,
                   layer == 0 ? ": no frame, the panel shows black (the cursor still drawn)" : layer == 1 ? ": the cursor hidden" : "");
        else if (layer == 0)
            GOPLOG("layer 0: %ux%u '%s' (swap %u): the frame, composed at (0, 0)\n", kind.width, kind.height, code, swapID);
        else if (layer == 1)
            GOPLOG("layer 1: %ux%u '%s' at (%d, %d) (swap %u): the cursor, %s\n", kind.width, kind.height, code, swap.cursor.destination.x,
                   swap.cursor.destination.y, swapID,
                   kind.format != gopcompose::kFormatBGRA ? "not drawn (only 'BGRA' is blended)"
                                                          : "blended over the frame at that origin (premultiplied alpha)");
        else
            GOPLOG("layer %u: %ux%u '%s' (swap %u): not composed (no position is known for layers 2 and 3)\n", layer, kind.width,
                   kind.height, code, swapID);
    }
}

// Layer 1 for a job (the copy thread): its glyph rectangle (IOSurface's origin and extents; the whole surface when the words
// are not consistent) where WindowServer puts it, at the size it gives it. Nothing on the panel: no cursor, not 'BGRA'.
NativeGopDisplay::Pointer NativeGopDisplay::pointerOf(const Job &job)
{
    Pointer p;
    IOSurface *surface = static_cast<IOSurface *>(const_cast<void *>(job.overlay));
    if (!surface)
        return p;
    const uint64_t width = ioSurfaceWidth(surface), height = ioSurfaceHeight(surface);
    if (ioSurfacePixelFormat(surface) != gopcompose::kFormatBGRA || !width || !height || width > 16384 || height > 16384)
        return p;
    const IOSurfaceOriginAndExtents extents = ioSurfaceOriginAndExtents(surface);
    const auto geometry = gopscale::cursorGeometry(job.cursor, uint32_t(width), uint32_t(height));
    gopcompose::Overlay &o = p.overlay;
    p.surface = surface;
    o.visible = true;
    o.x = geometry.destination.x - geometry.source.x;
    o.y = geometry.destination.y - geometry.source.y;
    o.glyph = gopcompose::glyphRect(uint32_t(width), uint32_t(height), extents.words);
    gopcompose::hotSpot(extents.words, &o.hotX, &o.hotY);
    const Rect glyph = o.glyph;
    if (!gopscale::sameSize(geometry))
        scalePointer(p, geometry);
    const gopexternal::Size mode = modeSize();
    p.onPanel = gopcompose::overlayOnPanel(o, mode.width, mode.height);
    if ((width != fGlyphW || height != fGlyphH || !(glyph == fGlyphLogged)) && fCursorLogs < 8) {   // the first few shapes
        fCursorLogs++;
        fGlyphW = uint32_t(width);
        fGlyphH = uint32_t(height);
        fGlyphLogged = glyph;
        GOPLOG("cursor: surface %llux%llu, glyph %d,%d %dx%d, hot spot (%d, %d) (origin-and-extents words %u %u %u %u %u %u); its "
               "%d,%d %dx%d at %d,%d %dx%d on the panel\n", width, height, glyph.x, glyph.y, glyph.w, glyph.h, o.hotX, o.hotY,
               extents.words[0], extents.words[1], extents.words[2], extents.words[3], extents.words[4], extents.words[5],
               geometry.source.x, geometry.source.y, geometry.source.w, geometry.source.h, geometry.destination.x,
               geometry.destination.y, geometry.destination.w, geometry.destination.h);
    }
    return p;
}

// The DPU's cursor pipes have no scaler, so WindowServer's glyph is drawn at its size on the panel into a buffer of this driver.
void NativeGopDisplay::scalePointer(Pointer &p, const gopcompose::BaseGeometry &geometry)
{
    const Rect part = gopscale::scaledGlyph(p.overlay.glyph, geometry);
    gopcompose::RowSource rows;
    if (part.empty() || uint32_t(part.w) > kPointerMax || uint32_t(part.h) > kPointerMax || !openSource(p.surface, &rows, false))
        return;
    IOBufferMemoryDescriptor *&buffer = fPointers[fPointerNext];
    if (!buffer)
        buffer = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, kPointerMax * kPointerMax * 4, PAGE_SIZE);
    const uint64_t scratchBytes = uint64_t(rows.width) * 8;
    auto *scratch = buffer ? static_cast<uint32_t *>(IOMalloc(scratchBytes)) : nullptr;
    if (!scratch)
        return;
    gopscale::scaleGlyph(static_cast<uint32_t *>(buffer->getBytesNoCopy()), kPointerMax, part, p.overlay.glyph, rows, geometry, scratch);
    IOFree(scratch, scratchBytes);
    fPointerNext = (fPointerNext + 1) % kPointerBuffers;
    p.scaled = buffer;
    p.overlay.x = geometry.destination.x + part.x;
    p.overlay.y = geometry.destination.y + part.y;
    p.overlay.glyph = {0, 0, part.w, part.h};
}

// One job on the copy thread, after its wait for the GPU: whether it is drawn at all (GopCompose.h verdict: never a frame the GPU has not
// finished), the plan of what the panel shows (planJob), then a flip, a composition, or both (a refused flip is composed and the boot
// framebuffer put back).
void NativeGopDisplay::runJob(const Job &job, bool finished, bool covered, uint32_t fence, bool *flipped)
{
    *flipped = false;
    if (isExternal())
        return flipExternal(job, finished, covered, flipped);
    if (job.kind == Job::kFull && !job.refresh)
        fFrameCovered = covered;
    switch (gopcompose::verdict(job, finished, fFrameCovered)) {
    case gopcompose::Verdict::NotNeeded:
        return;
    case gopcompose::Verdict::Unfinished: { // the previous composition stays on the panel; the ticks retry (swap_begin_gated)
        ++fUnfinishedTotal;
        setProperty("frames-unfinished", fUnfinishedTotal, 64);
        bool bootBack = false, preserved = false;
        if (!job.refresh) {
            fPanel.current = false;   // the next job composes the whole panel
            const Rect whole = gopcompose::panelRect(uint32_t(fVideo.v_width), uint32_t(fVideo.v_height));
            const gopcompose::UnfinishedBootBack fallback =
                gopcompose::unfinishedBootBack(fPanel, job.refresh, fFlippedSurface, fFlippedGeometry, whole);
            bootBack = fallback.bootBack;
            if (fallback.bootBack) {  // flip mode: the swap completes, so the surface the DPU scans must not stay on the panel
                if (fallback.preserve)
                    compose(fallback.plan, fallback.job, fFlippedSurface, Pointer{}, &preserved);
                Sm8750DpuFlipRequest request;
                dpuFlip(nullptr, &request);
                setFlippedSurface(nullptr, {});
                fPanel.flipped = false;
                fPanel.cursor = Rect();
                GOPLOG("flip mode: the boot framebuffer (%s) is back until the GPU finishes the frame\n",
                       preserved ? "last flipped frame copied" : "an older frame");
            }
            static unsigned undrawn;
            if (++undrawn <= 8 || undrawn % 100 == 0)
                GOPLOG("the GPU did not finish %s (fence %u): not copied, the previous frame stays; retried at the next ticks "
                       "(%u so far)\n", job.kind == Job::kFull ? "a frame" : "the frame under a cursor move", fence, undrawn);
        }
        erhaiTrace(fTrace, kErhaiTraceUnfinished, uint32_t(job.content), fence,
                   (job.refresh ? 1u : 0u) | (bootBack ? 2u : 0u) | (preserved ? 4u : 0u) |
                   (uint32_t(fUnfinishedTotal) << 8));
        __atomic_store_n(&fUnfinished, true, __ATOMIC_RELEASE);
        return;
    }
    case gopcompose::Verdict::Draw:
        break;
    }
    IOSurface *base = static_cast<IOSurface *>(const_cast<void *>(job.base));
    const Pointer pointer = pointerOf(job);
    const Rect &onPanel = pointer.onPanel;
    const uint32_t width = static_cast<uint32_t>(fVideo.v_width), height = static_cast<uint32_t>(fVideo.v_height);
    const Rect whole = gopcompose::panelRect(width, height);
    const auto geometry = base ? gopscale::resolve(job.geometry, uint32_t(ioSurfaceWidth(base)), uint32_t(ioSurfaceHeight(base)), width, height)
                               : gopcompose::BaseGeometry{};
    const bool scaled = base && !gopscale::identity(geometry, uint32_t(ioSurfaceWidth(base)), uint32_t(ioSurfaceHeight(base)), width, height);
    // Damage (§5c): only for a frame the GPU's fence covered (a refresh: the frame on screen was), never once an audit failed, and not
    // when the periodic whole composition is due.
    const uint64_t jobStart = mach_absolute_time();
    bool fullDue = false;
    if (fLastFullCompose) {
        uint64_t period = 0;
        nanoseconds_to_absolutetime(kWholeSeconds * 1000000000ull, &period);
        fullDue = jobStart - fLastFullCompose >= period;
    }
    const bool frameCovered = job.refresh ? fFrameCovered : covered;
    gopcompose::Plan plan = gopscale::plan(fPanel, job, geometry, onPanel, whole, scaled, fFlipMode,
                                           __atomic_load_n(&fUnfinished, __ATOMIC_ACQUIRE),
                                           gopcompose::damageAllowed(!fDamageAuditOff, frameCovered, fullDue));
    Sm8750DpuFlipRequest request{};
    request.result = kSm8750DpuFlipPaused;   // until it is offered
    bool copied = false, latched = false;
    if (plan.tryFlip) {
        erhaiTrace(fTrace, kErhaiTraceFlipRequest, uint32_t(job.content));
        const bool flipOk = dpuFlip(plan.cursorOnlyFlip ? nullptr : base, &request, frameCovered,
                                    (!plan.cursorOnlyFlip && scaled) ? &geometry : nullptr,
                                    plan.cursorOnlyFlip, &pointer);
        erhaiTrace(fTrace, kErhaiTraceFlipDone, uint32_t(job.content), request.result | (request.latched ? 1u << 16 : 0u),
                   request.latchUs);
        if (flipOk) {
            *flipped = true;
            latched = request.latched != 0;
            if (!plan.cursorOnlyFlip) {
                setFlippedSurface(base, geometry);
                if (scaled)
                    setProperty("frames-dpu-scaled", ++fHardwareScaledFrames, 64);
            }
        } else if (scaled && !plan.cursorOnlyFlip) {
            setProperty("hardware-scale-refusals", ++fHardwareScaleRefusals, 64);
        }
    }
    if (!*flipped && plan.count && base && compressed(base)) {   // not to be copied: the frame before stays
        fPanel.current = false;
        __atomic_store_n(&fUnfinished, sm8750DpuFlipPasses(kSm8750DpuPanel, request.result), __ATOMIC_RELEASE);
        return;
    }
    if (!*flipped && plan.count && compose(plan, job, base, pointer, &copied)) {   // a refresh a swap cut short
        gopcompose::abortedJob(fPanel, plan, onPanel);
        return;
    }
    if (fAuditFailedNow) {   // the region left out a pixel that changed: damage off, the whole panel now
        fAuditFailedNow = false;
        fDamageAuditOff = true;
        GOPLOG("damage: a frame's dirty region %d,%d %dx%d left out a change: panel (%d, %d) showed #%08x, the frame has #%08x (%u of "
               "%u points differ); damage copies off for this boot, the whole panel composed now (the cursor %d,%d %dx%d)\n",
               plan.frameRect.x, plan.frameRect.y, plan.frameRect.w, plan.frameRect.h, fAuditX, fAuditY, fAuditShown, fAuditWanted,
               fAuditBad, fAuditCount, onPanel.x, onPanel.y, onPanel.w, onPanel.h);
        plan = gopcompose::planJob(fPanel, job, onPanel, whole, false);
        if (compose(plan, job, base, pointer, &copied)) return;
    }
    if (!*flipped && plan.full && plan.count)
        fLastFullCompose = jobStart;
    if (!*flipped && plan.count) {
        if (plan.bootBack && (fDpu || fPanel.flipped)) { // Count the copy only after the boot target is back on the panel.
            if (!dpuFlip(nullptr, &request)) return;
            setFlippedSurface(nullptr, {});
        }
    }
    if (*flipped || (plan.count && plan.full))   // the panel shows the whole current state again
        __atomic_store_n(&fUnfinished, false, __ATOMIC_RELEASE);
    gopcompose::commitJob(fPanel, plan, *flipped, onPanel);
    if (latched || copied)
        countShown(job, latched, (*flipped && latched) || (copied && plan.bootBack) ? request.latchTimeAbs : 0);
}

// One count per content generation, including a previously unfinished frame's successful retry.
// Refresh copies, a reshow without a latch, dropped jobs and failed/partial copies do not count.
void NativeGopDisplay::countShown(const Job &job, bool latched, uint64_t latchAbs)
{
    if (!job.content || job.content == fPresentedContent)
        return;
    fPresentedContent = job.newestContent();
    presented(job.content, latched, (job.kind == Job::kFull ? 2u : 0u) | (job.overlayChanged ? 4u : 0u), latchAbs);
}

// what: kErhaiTraceShown's bits 1 and 2.
void NativeGopDisplay::presented(uint64_t content, bool latched, uint32_t what, uint64_t latchAbs)
{
    ++fPresented;
    if (!latchAbs) {
        const uint64_t hwVsyncAbs = __atomic_load_n(&fVsyncAbs, __ATOMIC_ACQUIRE);
        latchAbs = hwVsyncAbs ? hwVsyncAbs : mach_absolute_time();
    }
    __atomic_store_n(&fLastLatchAbs, latchAbs, __ATOMIC_RELEASE);
    erhaiTrace(fTrace, kErhaiTraceShown, uint32_t(content), (latched ? 1u : 0u) | what,
               static_cast<uint32_t>(__atomic_load_n(&fCalibratedPeriodAbs, __ATOMIC_RELAXED)));
    if (latched) ++fPresentedFlips; else ++fPresentedCopies;
    setProperty("frames-shown", fPresented, 64);
    setProperty("frames-flipped", fPresentedFlips, 64);
    setProperty("frames-copied", fPresentedCopies, 64);
}

// One job of the external display: on it, or the frame before stays. Black is not offered twice: no surface is left that a retry could hold.
void NativeGopDisplay::flipExternal(const Job &job, bool finished, bool covered, bool *settled)
{
    IOSurface *base = static_cast<IOSurface *>(const_cast<void *>(job.base));
    Sm8750DpuFlipRequest request{};
    request.result = kSm8750DpuFlipPaused;
    const bool scans = __atomic_load_n(&fScans, __ATOMIC_ACQUIRE), scaled = fPicture == gopexternal::Picture::Drawn;
    const gopexternal::Fate fate = gopexternal::fate(scans, finished, fPicture);
    *settled = fate.settled;
    if (fate.flips) {
        const gopexternal::Size mode = modeSize();
        const Pointer pointer = pointerOf(job);
        const auto geometry = base ? gopscale::resolve(job.geometry, uint32_t(ioSurfaceWidth(base)), uint32_t(ioSurfaceHeight(base)),
                                                       mode.width, mode.height)
                                   : gopcompose::BaseGeometry{};
        if (dpuFlip(base, &request, covered, &geometry, job.kind == Job::kCursor, &pointer)) {
            if (request.latched)
                countShown(job, true, request.latchTimeAbs);
        }
        *settled = !base || !sm8750DpuFlipPasses(kSm8750DpuExternal, request.result);
        if (scaled)
            fPictures.offered(request.result);
    }
    // No picture is on the display any more: it is off, or shows a frame as it is, or black.
    if (!scans || (fate.flips && request.result == kSm8750DpuFlipShown && !scaled && job.kind != Job::kCursor))
        releasePictures();
    if (gopexternal::tells(scans && job.kind == Job::kCursor, *settled))
        __atomic_store_n(&fUnfinished, !*settled, __ATOMIC_RELEASE);
}

// Whether the GPU has to draw the job's frame for the external pipes, and how.
bool NativeGopDisplay::scaleRequest(const Job &job, GpuScale *request) const
{
    if (!isExternal() || !job.base || job.kind == Job::kCursor)
        return false;
    const auto *base = static_cast<const IOSurface *>(job.base);
    const uint32_t width = uint32_t(ioSurfaceWidth(base)), height = uint32_t(ioSurfaceHeight(base));
    const gopexternal::Size mode = modeSize();
    const auto g = gopscale::wholePixels(gopscale::resolve(job.geometry, width, height, mode.width, mode.height));
    const uint32_t format = gopcompose::plainFormat(ioSurfacePixelFormat(base));
    if (!gopexternal::needsPicture(gopscale::identity(g, width, height, mode.width, mode.height), format))
        return false;
    *request = {base, framePixels(base), width, height, {g.source.x, g.source.y, g.source.w, g.source.h}, nullptr, mode.width, mode.height,
                {g.destination.x, g.destination.y, g.destination.w, g.destination.h}, 0, 0, format};
    return true;
}

// The copy thread: the frame at the size of the mode.
IOReturn NativeGopDisplay::scaleFrame(GpuScale &request)
{
    request.target = fPictures.take({request.targetWidth, request.targetHeight}, [&request](gopexternal::Size size) {
        GOPLOG("external display: the GPU draws the frames of %ux%u at %ux%u\n", request.width, request.height, size.width, size.height);
        // Write-combined, as WindowServer's frames are: the CPU has nothing of it in its caches.
        return IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, IOOptionBits(kIODirectionInOut) | kIOMapWriteCombineCache,
                                                           gpuScaleBytes(gpuScalePixels(size.width, size.height), size.height), PAGE_SIZE);
    });
    const IOReturn status = request.target ? fGpu->callPlatformFunction(fGpuScaleSymbol, false, &request, nullptr, nullptr, nullptr) : kIOReturnNoMemory;
    fPicture = status == kIOReturnSuccess       ? gopexternal::Picture::Drawn
               : status == kIOReturnBadArgument ? gopexternal::Picture::Never
                                                : gopexternal::Picture::Later;
    if (status != kIOReturnSuccess && fRefusals++ < 8)
        GOPLOG("external display: a frame of %ux%u, format %#x, was not drawn (%#x)\n", request.width, request.height, request.format, status);
    return status;
}

// The display's window keeps the one it still reads.
void NativeGopDisplay::releasePictures()
{
    if (fPictures.size == gopexternal::Size{})
        return;
    fPictures.release();
    if (fGpu)
        fGpu->callPlatformFunction(fGpuScaleSymbol, false, nullptr, nullptr, nullptr, nullptr);
}

// The swap path only: looks Sm8750Gpu's service up, once a second until found.
void NativeGopDisplay::findGpu()
{
    const uint64_t now = mach_absolute_time();
    if (fGpu || now < fGpuLookupNext)
        return;
    uint64_t second = 0;
    nanoseconds_to_absolutetime(1000000000ull, &second);
    fGpuLookupNext = now + second;
    OSDictionary *match = IOService::serviceMatching("Sm8750Gpu");
    IOService *gpu = match ? IOService::copyMatchingService(match) : nullptr;
    if (match)
        match->release();
    if (!gpu)
        return;
    __atomic_store_n(&fGpu, gpu, __ATOMIC_RELEASE);
    GOPLOG("a frame's copy waits for %s to finish its surfaces\n", gpu->getName());
}

// The copy thread: until the GPU wrote what the job reads, the pointer moving on meanwhile (showCursor). A refresh does not wait: the
// frame it repeats was finished, or its retry comes at the next tick. fence: the frame's last job, 0 when unknown.
// A frame that is scaled needs no wait of its own: the GPU does so behind what it writes there.
IOReturn NativeGopDisplay::waitGpu(Job &job, uint32_t *fence)
{
    GpuScale scale;
    const bool scales = scaleRequest(job, &scale);
    fPicture = scales ? gopexternal::Picture::Later : gopexternal::Picture::NotNeeded;
    IOService *service = __atomic_load_n(&fGpu, __ATOMIC_ACQUIRE);
    if (!service)
        return kIOReturnNotReady;
    const uint64_t start = mach_absolute_time();
    uint64_t marginAbs = 0, flushAbs = 0;
    nanoseconds_to_absolutetime(500000ULL, &marginAbs);
    nanoseconds_to_absolutetime(1000000ULL, &flushAbs);   // a pending update is flushed 1 ms before the vblank: linux-sm8750 msm_atomic.c:270
    const uint64_t period = effectivePeriodAbs();
    uint32_t lit[2] = {};
    for (unsigned i = 0; i < 2; ++i)
        if (const NativeGopDisplay *display = __atomic_load_n(&sDisplays[i], __ATOMIC_ACQUIRE))
            lit[i] = display->litHz();
    const bool timed = goprefresh::setsGpuClock(lit, fOutput) && !__atomic_exchange_n(&gFrameTimed, true, __ATOMIC_ACQUIRE);
    const uint64_t wanted = timed ? goprefresh::fenceDeadlineAbs(start, __atomic_load_n(&fVsyncAbs, __ATOMIC_ACQUIRE), period, marginAbs) : 0;
    GpuFrame frame = {{scales && !job.refresh ? nullptr : job.base, job.overlay}, job.refresh ? start : UINT64_MAX, scales ? 0 : wanted, period, 0, 0};
    const bool moveCursor = !job.refresh && !job.ordered && !isExternal() && fPanel.flipped;
    IOReturn status;
    for (;;) {
        // A mode change can finish during the wait. Only the cursor follows the new rate, the GPU still sees the original target.
        if (moveCursor)
            frame.deadline = goprefresh::fenceDeadlineAbs(mach_absolute_time() + flushAbs, __atomic_load_n(&fVsyncAbs, __ATOMIC_ACQUIRE),
                                                          effectivePeriodAbs(), flushAbs);
        status = service->callPlatformFunction(fGpuFrameSymbol, false, &frame, nullptr, nullptr, nullptr);
        if (!moveCursor || status != kIOReturnTimeout)
            break;
        // Skip if preempted past the target vblank so dpuFlip doesn't block copyLoop for a whole extra period.
        if (mach_absolute_time() < frame.deadline + flushAbs)
            showCursor(job);
        frame.surfaces[1] = job.overlay;
    }
    if (scales && status != kIOReturnTimeout && __atomic_load_n(&fScans, __ATOMIC_ACQUIRE)) {
        scale.wanted = job.refresh ? 0 : wanted;   // the GPU drew that frame long ago
        scale.period = period;
        status = scaleFrame(scale);
    }
    if (timed)
        __atomic_store_n(&gFrameTimed, false, __ATOMIC_RELEASE);
    *fence = frame.fence;
    return status;
}

// The copy thread, shortly before a refresh while the GPU draws the job's frame: the newest cursor over the frame on the panel, and its
// swaps complete. After a refusal, or a flip that did not latch in time, the job still has the cursor. While the panel shows the boot
// framebuffer there is no frame to put it over: the pointer waits.
void NativeGopDisplay::showCursor(Job &job)
{
    gopcompose::CursorTaken taken;
    IOLockLock(fCopyLock);
    if (fPanelPower.canPresent())
        taken = gopcompose::takeCursor(fSlot, fBusy, job);
    if (taken.shared && job.overlay)
        reinterpret_cast<const OSObject *>(job.overlay)->retain();
    IOLockUnlock(fCopyLock);
    releaseJob(taken.dropped);
    if (!taken.show)
        return;
    GpuFrame drawn = {{job.overlay, nullptr}, mach_absolute_time(), 0, 0, 0, 0};
    if (fGpu->callPlatformFunction(fGpuFrameSymbol, false, &drawn, nullptr, nullptr, nullptr) == kIOReturnTimeout)
        return;
    const Pointer pointer = pointerOf(job);
    Sm8750DpuFlipRequest request{};
    if (!dpuFlip(nullptr, &request, true, nullptr, true, &pointer))
        return;
    fPanel.cursor = pointer.onPanel;
    job.overlayChanged = false;
    if (request.latched)
        presented(job.newestContent(), true, 4u, request.latchTimeAbs);
    IOLockLock(fCopyLock);
    fCursorSerial = fBusy.cursor;
    IOLockUnlock(fCopyLock);
    if (fJobDone)
        fJobDone->interruptOccurred(nullptr, nullptr, 0);
}

void NativeGopDisplay::copyThreadMain(void *owner, wait_result_t)
{
    static_cast<NativeGopDisplay *>(owner)->copyLoop();
    thread_terminate(current_thread());
}

// The copy thread: takes the waiting job (busy with it under the lock, so a swap that takes its surfaces off the screen waits), waits
// for the GPU, draws it, and when a swap waits for it tells the work loop.
void NativeGopDisplay::copyLoop()
{
    IOLockLock(fCopyLock);
    while (!fCopyStop) {
        bool on;
        if (fPanelPower.begin(on)) {
            const uint32_t system = fPanelSystem, api = fPanelAPI;
            IOLockUnlock(fCopyLock);
            const bool ok = setPanelPower(on, system, api);
            IOLockLock(fCopyLock);
            fPanelPower.finish(on, ok);
            if (fPanelPower.wakeComplete) {
                IOLockUnlock(fCopyLock);
                fJobDone->interruptOccurred(nullptr, nullptr, 0);
                IOLockLock(fCopyLock);
            }
            continue;
        }
        Job job;
        if (!fPanelPower.canPresent() || !gopcompose::takeJob(fSlot, fBusy, &job)) {
            IOLockSleep(fCopyLock, &fSlot, THREAD_UNINT);
            continue;
        }
        IOLockUnlock(fCopyLock);
        uint32_t fence = 0;
        const IOReturn gpu = waitGpu(job, &fence);
        const bool finished = gpu != kIOReturnTimeout, covered = gpu == kIOReturnSuccess;
        erhaiTrace(fTrace, kErhaiTraceFenceDone, uint32_t(job.content), fence,
                   (finished ? 1u : 0u) | (covered ? 2u : 0u) | (fence ? 4u : 0u) | (job.refresh ? 8u : 0u));
        bool flipped = false;
        if (fShotEnabled)
            __atomic_add_fetch(&fShotEpoch, 1, __ATOMIC_ACQ_REL);
        runJob(job, finished, covered, fence, &flipped);
        if (fShotEnabled)
            __atomic_add_fetch(&fShotEpoch, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&fLastFlipped, flipped, __ATOMIC_RELEASE);
        IOLockLock(fCopyLock);
        uint64_t done = 0;
        const bool signal = gopcompose::finishJob(fBusy, &done, fWaitSerial);
        fDoneSerial = done;
        IOLockUnlock(fCopyLock);
        releaseJob(job);
        if (signal && fJobDone)
            fJobDone->interruptOccurred(nullptr, nullptr, 0);
        IOLockLock(fCopyLock);
    }
    IOLockUnlock(fCopyLock);
    if (fPanelNeedsWake)
        setPanelPower(true, 0, 0);
    IOLockLock(fCopyLock);
    fCopyThreadDone = true;
    IOLockWakeup(fCopyLock, &fCopyThreadDone, false);
    IOLockUnlock(fCopyLock);
}

// The kernel address of a surface's memory, mapped once for the next jobs.
const uint8_t *NativeGopDisplay::surfaceBytes(IOSurface *surface, IOMemoryDescriptor *memory)
{
    SurfaceMap *slot = &fSurfaceMaps[0];
    for (SurfaceMap &entry : fSurfaceMaps) {
        if (entry.surface == surface && entry.map->getMemoryDescriptor() == memory) {
            entry.used = ++fSurfaceMapClock;
            return reinterpret_cast<const uint8_t *>(entry.map->getVirtualAddress());
        }
        if (entry.used < slot->used)
            slot = &entry;
    }
    if (slot->surface)
        dropSurfaceMap(*slot);
    // The memory's own direction, read-only only when that is refused (Sm8750DpuFlipClient.h, sm8750PrepareSurface): another holder
    // that prepared it read-only first makes XNU refuse a prepare that may write.
    const Sm8750Prepared how = sm8750PrepareSurface(
        [memory](bool readOnly) { return memory->prepare(readOnly ? kIODirectionOut : kIODirectionNone) == kIOReturnSuccess; });
    if (how == sm8750PrepareNone)
        return nullptr;
    if (how == sm8750PrepareReadOnly && fReadOnlyPrepares++ < 4)
        GOPLOG("a %llux%llu surface's memory is prepared read-only by another holder: read through a read-only prepare (%llu so far)\n",
              ioSurfaceWidth(surface), ioSurfaceHeight(surface), fReadOnlyPrepares);
    IOMemoryMap *map = memory->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly);
    if (!map) {
        memory->complete();
        return nullptr;
    }
    reinterpret_cast<OSObject *>(surface)->retain();
    *slot = {surface, map, ++fSurfaceMapClock};
    return reinterpret_cast<const uint8_t *>(map->getVirtualAddress());
}

// Before a cacheable read of memory others write (the GPU through the SMMU, not snooping the CPU's caches), every cache line of the
// range is cleaned and invalidated to the point of coherency by VA (DC CIVAC: a read-permission operation, so a read-only mapping takes
// it; this kernel is not built IO-coherent, so IOKit's incoherent-IO flush would be a set/way flush of the whole cache above its bulk
// size). Lines this alias never dirtied are only dropped; the next loads fetch what memory holds.
static void invalidateForRead(const uint8_t *start, uint64_t length)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uint64_t line = 4ull << ((ctr >> 16) & 15);   // DminLine: the smallest data cache line
    const uintptr_t end = reinterpret_cast<uintptr_t>(start) + length;
    for (uintptr_t p = reinterpret_cast<uintptr_t>(start) & ~(line - 1); p < end; p += line)
        __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

struct GopShotRead {
    NativeGopDisplay *display;
    struct sysctl_req *req;
    GopShotHeader header;
};

// The frame may be an application's own drawable: CAMetalLayer draws into one again once its use count is 0.
struct SurfaceInUse {
    IOSurface *const surface;
    explicit SurfaceInUse(IOSurface *s) : surface(s && !ioSurfaceProhibitsUseCount(s) ? s : nullptr)
    {
        if (surface)
            ioSurfaceIncrementUseCount(surface);
    }
    ~SurfaceInUse()
    {
        if (surface)
            ioSurfaceDecrementUseCount(surface);
    }
    SurfaceInUse(const SurfaceInUse &) = delete;
};

int NativeGopDisplay::shotRead(void *context, const OSObject *surface, IOMemoryMap *map, uint64_t offset, uint32_t stride,
                               uint32_t width, uint32_t height, uint64_t flagsBytes)
{
    auto *read = static_cast<GopShotRead *>(context);
    const SurfaceInUse inUse(reinterpret_cast<IOSurface *>(const_cast<OSObject *>(surface)));
    uint32_t format = GOP_SHOT_BGRA8;
    if (surface) {
        format = gopcompose::plainFormat(ioSurfacePixelFormat(reinterpret_cast<const IOSurface *>(surface)));
        if (format != GOP_SHOT_BGRA8 && format != GOP_SHOT_ARGB2101010 && format != GOP_SHOT_BGR10_XR)
            return ENOTSUP;
        if (flagsBytes) {   // as it lies in memory: for gop-shot one row of all of it
            format = format == GOP_SHOT_BGR10_XR ? GOP_SHOT_UBWC_XR : GOP_SHOT_UBWC;
            width = static_cast<uint32_t>(ioSurfaceWidth(reinterpret_cast<const IOSurface *>(surface)));
            height = static_cast<uint32_t>(ioSurfaceHeight(reinterpret_cast<const IOSurface *>(surface)));
        }
    } else {
        const auto *display = read->display;
        if (display->fVideo.v_width != GOP_SHOT_WIDTH || display->fVideo.v_height != GOP_SHOT_HEIGHT ||
            display->fVideo.v_rowBytes > UINT16_MAX)
            return ENXIO;
        map = display->fScanoutMap;   // stop() drains the OID before releasing this mapping
        stride = static_cast<uint32_t>(display->fVideo.v_rowBytes);
        width = GOP_SHOT_WIDTH;
        height = GOP_SHOT_HEIGHT;
    }
    const uint64_t address = map ? map->getVirtualAddress() : 0;
    const uint64_t raw = flagsBytes ? flagsBytes + (uint64_t(height) + 15) / 16 * 16 * stride : 0;
    const int bounds = raw ? (address && offset <= map->getLength() && raw <= map->getLength() - offset ? 0 : EINVAL)
                           : gop_shot_bounds_sized(address != 0, map ? map->getLength() : 0, offset, stride, width, height);
    if (bounds)
        return bounds;
    size_t totalBytes = sizeof(GopShotHeader) + raw;
    if (!raw && gop_shot_frame_bytes(width, height, &totalBytes))
        return EINVAL;
    if (!read->req->oldptr)
        return SYSCTL_OUT(read->req, nullptr, totalBytes);
    if (read->req->oldlen < read->req->oldidx || read->req->oldlen - read->req->oldidx < totalBytes)
        return ENOMEM;
    const auto *bytes = reinterpret_cast<const uint8_t *>(address) + offset;
    const bool cached = surface && (map->getMapOptions() & kIOMapCacheMask) == kIOMapCopybackCache;
    read->header = GopShotHeader{GOP_SHOT_VERSION, width, height, format,
                                 surface ? GOP_SHOT_FLIP : GOP_SHOT_BOOT, 0};
    int error = SYSCTL_OUT(read->req, &read->header, sizeof read->header);
    size_t position = 0, count = 0;
    while (!error) {
        uint64_t at = 0;
        if (raw) {
            at = position;
            count = raw - position < GOP_SHOT_CHUNK_BYTES ? size_t(raw - position) : size_t(GOP_SHOT_CHUNK_BYTES);
        } else
            count = gop_shot_chunk_sized(position, stride, width, height, &at);
        if (!count)
            break;
        if (cached)
            invalidateForRead(bytes + at, count);
        error = SYSCTL_OUT(read->req, bytes + at, count);
        position += count;
    }
    return error;
}

// While held no swap completes, so WindowServer does not draw again into the frame being read (GopCompose.h, InFlight::readers).
void NativeGopDisplay::holdFrame(bool hold)
{
    IOLockLock(fCopyLock);
    fInFlight.readers += hold ? 1 : -1;
    IOLockUnlock(fCopyLock);
    if (!hold)
        fJobDone->interruptOccurred(nullptr, nullptr, 0);
}

int NativeGopDisplay::shotSysctl(struct sysctl_oid *, void *arg, int, struct sysctl_req *req)
{
    auto *display = static_cast<NativeGopDisplay *>(arg);
    const int access = gop_shot_access(display->fShotEnabled, kauth_cred_issuser(kauth_cred_get()), req->newptr != 0);
    if (access)
        return access;
    const size_t headerIdx = req->oldidx;
    const uint64_t epoch = __atomic_load_n(&display->fShotEpoch, __ATOMIC_ACQUIRE);
    GopShotRead read{display, req, {}};
    Sm8750DpuScanoutRequest request{shotRead, &read, 0, kSm8750DpuPanel};
    OSDictionary *match = IOService::serviceMatching(kSm8750DpuServiceClass);
    IOService *dpu = match ? IOService::copyMatchingService(match) : nullptr;
    OSSafeReleaseNULL(match);
    display->holdFrame(true);
    const IOReturn result = dpu ? dpu->callPlatformFunction(kSm8750DpuScanoutFunction, false, &request, nullptr, nullptr, nullptr)
                                : kIOReturnNotFound;
    display->holdFrame(false);
    OSSafeReleaseNULL(dpu);
    if (result == kIOReturnNotFound)
        request.error = shotRead(&read, nullptr, nullptr, 0, 0, 0, 0, 0);
    else if (result != kIOReturnSuccess)
        return ENXIO;
    if (request.error)
        return request.error;
    if (!req->oldptr || read.header.source != GOP_SHOT_BOOT)
        return 0;
    // Nothing keeps the copy thread from composing into the boot framebuffer meanwhile.
    __atomic_thread_fence(__ATOMIC_ACQ_REL);
    if (!(epoch & 1) && epoch == __atomic_load_n(&display->fShotEpoch, __ATOMIC_ACQUIRE))
        return 0;
    read.header.flags |= GOP_SHOT_FLAG_FLIPPED;
    const size_t endIdx = req->oldidx;
    req->oldidx = headerIdx;
    const int headerError = SYSCTL_OUT(req, &read.header, sizeof read.header);
    req->oldidx = endIdx;
    return headerError;
}

void NativeGopDisplay::registerShot()
{
    bzero(&fShotOid, sizeof fShotOid);
    fShotOid.oid_parent = &sysctl__machdep_children;
    fShotOid.oid_number = OID_AUTO;
    fShotOid.oid_kind = int(CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2);
    fShotOid.oid_arg1 = this;
    fShotOid.oid_name = "native_gop_display_shot";
    fShotOid.oid_handler = shotSysctl;
    fShotOid.oid_fmt = "S,GopShotHeader";
    fShotOid.oid_descr = "Root-only native panel scanout debugging";
    fShotOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&fShotOid);
    fShotRegistered = true;
}

void NativeGopDisplay::stopCopies()
{
    if (!fCopyLock)
        return;
    IOLockLock(fCopyLock);
    fCopyStop = true;
    IOLockWakeup(fCopyLock, &fSlot, true);
    while (!fCopyThreadDone)
        IOLockSleep(fCopyLock, &fCopyThreadDone, THREAD_UNINT);
    const bool left = fSlot.busy;
    const Job job = fSlot.job;
    fSlot = gopcompose::Slot();
    IOLockUnlock(fCopyLock);
    if (left)
        releaseJob(job);
    setFlippedSurface(nullptr, {});
    releasePictures();
    IOLockFree(fCopyLock);
    fCopyLock = nullptr;
}

// A kept map let go: its memory's prepare() completed (the map's descriptor is the one prepared), the map and the surface released.
void NativeGopDisplay::dropSurfaceMap(SurfaceMap &entry)
{
    if (IOMemoryDescriptor *memory = entry.map->getMemoryDescriptor())
        memory->complete();
    entry.map->release();
    reinterpret_cast<OSObject *>(entry.surface)->release();
    entry = {};
}

void NativeGopDisplay::releaseSurfaceMaps()
{
    for (SurfaceMap &entry : fSurfaceMaps)
        if (entry.surface)
            dropSurfaceMap(entry);
}

// The row buffers (the panel's width) and the conversion tables, once.
bool NativeGopDisplay::ensureBuffers()
{
    if (fLine)
        return true;
    fRowBytes = fVideo.v_width * 8;
    fRow = static_cast<uint8_t *>(IOMalloc(fRowBytes));
    fTables = static_cast<gopcompose::Tables *>(IOMalloc(sizeof(gopcompose::Tables)));
    uint32_t *line = static_cast<uint32_t *>(IOMalloc(fVideo.v_width * 4));
    if (!fRow || !fTables || !line) {
        if (fRow)
            IOFree(fRow, fRowBytes);
        if (fTables)
            IOFree(fTables, sizeof(gopcompose::Tables));
        if (line)
            IOFree(line, fVideo.v_width * 4);
        fRow = nullptr;
        fTables = nullptr;
        GOPLOG("no memory for the row buffers\n");
        return false;
    }
    fTables->init();
    fLine = line;
    return true;
}

// A surface opened for one job: mapped (kept for the next jobs), prepared, its rows checked against its memory. base: layer 0 ('BGRA',
// 'RGhA', or 'b3a8''s colour plane), else layer 1 ('BGRA').
bool NativeGopDisplay::openSource(IOSurface *surface, gopcompose::RowSource *source, bool base)
{
    const uint64_t width = ioSurfaceWidth(surface), height = ioSurfaceHeight(surface);
    uint64_t rowBytes = ioSurfaceBytesPerRow(surface), offset = ioSurfaceBaseOffset(surface);
    const uint32_t format = ioSurfacePixelFormat(surface);
    IOMemoryDescriptor *memory = ioSurfaceMemory(surface);
    if (base && format != fSurfaceFormat) {
        GOPLOG("surface %llux%llu row %llu offset %llu format %#x memory %p\n", width, height, rowBytes, offset, format, memory);
        for (uint32_t plane = 0, planes = ioSurfacePlaneCount(surface); plane < planes; plane++)
            GOPLOG(" plane %u: %llux%llu offset %llu row %llu element %llu\n", plane, ioSurfacePlaneWidth(surface, plane),
                  ioSurfacePlaneHeight(surface, plane), ioSurfacePlaneOffset(surface, plane), ioSurfacePlaneBytesPerRow(surface, plane),
                  ioSurfacePlaneBytesPerElement(surface, plane));
        fSurfaceFormat = format;
    }
    const uint32_t readFormat = gopcompose::plainFormat(format);
    const uint64_t pixelBytes = gopcompose::bytesPerPixel(readFormat);
    bool usable = base ? gopcompose::baseFormat(readFormat) : readFormat == gopcompose::kFormatBGRA;
    if (usable && (format == gopcompose::kFormatB3A8 || format != readFormat)) {   // the colour plane ('b3a8': alpha is not shown)
        const SurfacePixels pixels = ioSurfacePlaneCount(surface) ? planePixels(surface, 0) : SurfacePixels{};
        usable = pixels.bytesPerPixel == pixelBytes && !pixels.flagsBytesPerRow;   // only the GPU and the DPU read a compressed one
        offset = pixels.offset;
        rowBytes = pixels.bytesPerRow;
    }
    if (!memory || !usable || !width || !height || width > 16384 || height > 16384 ||
        !gopcompose::surfaceRowsFit(memory->getLength(), offset, rowBytes, width * pixelBytes, height)) {
        static unsigned refused;
        if (refused++ < 8)
            GOPLOG("%s surface %llux%llu format %#x row %llu offset %llu (memory %llu bytes) is not read\n", base ? "a frame" : "a cursor",
                  width, height, format, rowBytes, offset, memory ? static_cast<uint64_t>(memory->getLength()) : 0ull);
        return false;
    }
    const uint8_t *bytes = surfaceBytes(surface, memory);   // mapped and prepared once, kept for the next jobs
    if (!bytes) {
        GOPLOG("cannot map a %llux%llu surface\n", width, height);
        return false;
    }
    *source = {bytes + offset, rowBytes, static_cast<uint32_t>(width), static_cast<uint32_t>(height), readFormat};
    return true;
}

struct NativeGopDisplay::BandJob {   // what the bands of one job share: compose()'s, which outlives them
    NativeGopDisplay *owner;
    const gopcompose::RowSource *base, *cursor;
    bool haveBase, haveCursor;
    const gopcompose::Overlay *overlay;
    const Rect *onPanel;
    const Job *job;
    IOLock *doneLock;
    uint32_t pending;
};
struct NativeGopDisplay::Band {
    BandJob *shared;
    Rect rect;
    bool aborted;
};

// Compose one row band. Each worker has private scratch buffers and writes only
// its own destination rows; the source mappings, conversion tables and cursor
// description are immutable for the duration of the job.
void NativeGopDisplay::composeBand(Band *band)
{
    const BandJob &shared = *band->shared;
    const gopcompose::RowSource &base = *shared.base, &cursor = *shared.cursor;
    const bool haveBase = shared.haveBase, haveCursor = shared.haveCursor;
    const gopcompose::Overlay &o = *shared.overlay;
    const Rect &onPanel = *shared.onPanel, &r = band->rect;
    const Job &job = *shared.job;
    const uint64_t lineBytes = uint64_t(fVideo.v_width) * 4;
    const auto geometry = gopscale::resolve(job.geometry, base.width, base.height, uint32_t(fVideo.v_width), uint32_t(fVideo.v_height));
    const bool scaled = haveBase && !gopscale::identity(geometry, base.width, base.height, uint32_t(fVideo.v_width), uint32_t(fVideo.v_height));
    const uint64_t scratchBytes = scaled ? gopcompose::max64(fVideo.v_width, base.width) * 8 : uint64_t(fVideo.v_width) * 8;
    const uint64_t scaleBytes = scaled ? uint64_t(base.width) * 8 : 0;
    const uint64_t mapBytes = scaled ? uint64_t(fVideo.v_width) * sizeof(gopscale::Axis) : 0;
    auto *scaleRows = scaled ? static_cast<uint32_t *>(IOMalloc(scaleBytes)) : nullptr;
    auto *xmap = scaled ? static_cast<gopscale::Axis *>(IOMalloc(mapBytes)) : nullptr;
    gopscale::Rows scaleCache;
    if (scaleRows) {
        scaleCache.a = scaleRows;
        scaleCache.b = scaleRows + base.width;
    }
    if (xmap) {
        for (int32_t x = r.x; x < r.right(); ++x)
            if (x >= geometry.destination.x && x < geometry.destination.right())
                xmap[x] = gopscale::axis(x, geometry.destination.x, geometry.destination.w, geometry.source.x, geometry.source.w);
    }
    uint32_t *line = static_cast<uint32_t *>(IOMalloc(lineBytes));
    uint8_t *scratch = static_cast<uint8_t *>(IOMalloc(scratchBytes));
    uint32_t *overlayScratch = static_cast<uint32_t *>(IOMalloc(uint64_t(fVideo.v_width) * 4));
    if (!line || !scratch || !overlayScratch || (scaled && (!scaleRows || !xmap))) {
        if (scaleRows) IOFree(scaleRows, scaleBytes);
        if (xmap) IOFree(xmap, mapBytes);
        if (line) IOFree(line, lineBytes);
        if (scratch) IOFree(scratch, scratchBytes);
        if (overlayScratch) IOFree(overlayScratch, uint64_t(fVideo.v_width) * 4);
        band->aborted = true;
        return;
    }
    for (int32_t y = r.y; y < r.bottom(); y++) {
        if (r.empty()) break;
        if (job.refresh && __atomic_load_n(&fAbortSerial, __ATOMIC_ACQUIRE) == job.serial) {
            band->aborted = true;
            break;
        }
        uint32_t count = 0;
        if (scaled)
            gopscale::row(line, scratch, y, r.x, static_cast<int32_t>(r.right()), base, geometry, xmap, scaleCache, *fTables);
        else
            count = gopcompose::readBaseSpan(line, scratch, y, r.x, static_cast<int32_t>(r.right()), haveBase ? &base : nullptr);
        if (!scaled)
            gopcompose::convertBaseSpan(line, scratch, r.x, static_cast<int32_t>(r.right()), count, haveBase ? &base : nullptr, *fTables);
        if (haveCursor)
            gopcompose::blendOverlayRow(line, overlayScratch, y, r.x, static_cast<int32_t>(r.right()), &cursor, o, onPanel);
        memcpy(fScanout + uint64_t(y) * fVideo.v_rowBytes + uint64_t(r.x) * 4, line + r.x, static_cast<size_t>(r.w) * 4);
    }
    // Each worker drains its own WC stores before announcing completion to the copy thread.
    __asm__ volatile("dsb sy" ::: "memory");
    if (scaleRows) IOFree(scaleRows, scaleBytes);
    if (xmap) IOFree(xmap, mapBytes);
    IOFree(line, lineBytes);
    IOFree(scratch, scratchBytes);
    IOFree(overlayScratch, uint64_t(fVideo.v_width) * 4);
}

void NativeGopDisplay::copyBandThreadMain(void *arg, wait_result_t)
{
    Band *band = static_cast<Band *>(arg);
    BandJob &shared = *band->shared;
    shared.owner->composeBand(band);
    IOLockLock(shared.doneLock);
    if (shared.pending)
        --shared.pending;
    IOLockWakeup(shared.doneLock, &shared.pending, true);
    IOLockUnlock(shared.doneLock);
    thread_terminate(current_thread());
}

// A plan's rectangles into the boot framebuffer (the copy thread): per row, layer 0's part read in one run and converted (black where
// it has no pixel), layer 1's glyph blended over it, the row written at once (the framebuffer is write-combined). A refresh stops at the
// next row when a swap asks (fAbortSerial): true then.
bool NativeGopDisplay::compose(const gopcompose::Plan &plan, const Job &job, IOSurface *base, const Pointer &pointer, bool *copied)
{
    const gopcompose::Overlay &o = pointer.overlay;
    const Rect &onPanel = pointer.onPanel;
    *copied = false;
    if (!fScanout || !plan.count || !ensureBuffers())
        return true;
    const uint64_t began = mach_absolute_time();
    const bool first = plan.full && !job.refresh && base && fSurfaceFormat == 0;
    gopcompose::RowSource baseRows, cursorRows;
    const bool haveBase = base && openSource(base, &baseRows, true);
    bool haveCursor = !onPanel.empty();
    if (haveCursor && pointer.scaled)
        cursorRows = {static_cast<const uint8_t *>(pointer.scaled->getBytesNoCopy()), kPointerMax * 4, uint32_t(o.glyph.w),
                      uint32_t(o.glyph.h), gopcompose::kFormatBGRA};
    else if (haveCursor && !openSource(pointer.surface, &cursorRows, false))
        return true;
    if (base && !haveBase) return true;
    bool aborted = false;
    BandJob shared = {this, &baseRows, &cursorRows, haveBase, haveCursor, &o, &onPanel, &job, nullptr, 0};
    Band bands[16] = {};
    unsigned bandCount = 0;
    for (unsigned i = 0; i < plan.count && bandCount < 16; i++) {
        const Rect &r = plan.rect[i];
        const unsigned count = gopcopy::sliceCount(r.y, static_cast<int32_t>(r.bottom()), kCopyThreads);
        for (unsigned j = 0; j < count && bandCount < 16; j++) {
            const gopcopy::RowSlice slice = gopcopy::sliceAt(r.y, static_cast<int32_t>(r.bottom()), kCopyThreads, j);
            bands[bandCount].shared = &shared;
            bands[bandCount].rect = {r.x, slice.y0, r.w, slice.y1 - slice.y0};
            ++bandCount;
        }
    }
    IOLock *bandLock = shared.doneLock = bandCount > 1 ? IOLockAlloc() : nullptr;
    for (unsigned i = 1; i < bandCount; i++) {
        thread_t thread = nullptr;
        bool started = false;
        if (bandLock) {
            IOLockLock(bandLock);
            ++shared.pending;
            started = kernel_thread_start(copyBandThreadMain, &bands[i], &thread) == KERN_SUCCESS;
            if (!started)
                --shared.pending;
            IOLockUnlock(bandLock);
        }
        if (started) {
            thread_deallocate(thread);
        } else {
            composeBand(&bands[i]);
        }
    }
    if (bandCount)
        composeBand(&bands[0]);
    if (bandLock) {
        IOLockLock(bandLock);
        while (shared.pending)
            IOLockSleep(bandLock, &shared.pending, THREAD_UNINT);
        IOLockUnlock(bandLock);
        IOLockFree(bandLock);
    }
    for (unsigned i = 0; i < bandCount; i++)
        aborted |= bands[i].aborted;
    if (aborted)
        return true;
    if (plan.damage && !job.refresh && haveBase)   // a frame from its region: what it left out must still be on the panel
        auditDamage(plan, baseRows, onPanel);
    *copied = bandCount != 0;
    if (first && haveBase) {
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        GOPLOG("first copy %lux%lu format %#x into the framebuffer in %llu us\n", fVideo.v_width, fVideo.v_height, baseRows.format, ns / 1000);
    }
    return false;
}

// After a frame composed from its damage (the copy thread, its surface still prepared): kAuditPoints panel pixels outside the plan's
// rectangles and the cursor's old and new ones (GopCompose.h auditPoints) must show what the new frame has there, since its dirty
// region said nothing changed there. Each point's base pixel is read and converted as compose() does and compared with the boot
// framebuffer (one uncached load each way: some 20 us for the lot). A difference sets fAuditFailedNow (runJob turns damage off).
void NativeGopDisplay::auditDamage(const gopcompose::Plan &plan, const gopcompose::RowSource &base, const Rect &cursorNow)
{
    Rect exclude[5];
    unsigned excluded = 0;
    for (unsigned i = 0; i < plan.count && i < 3; i++)
        exclude[excluded++] = plan.rect[i];
    exclude[excluded++] = fPanel.cursor;   // not committed yet: where the cursor was drawn before this job
    exclude[excluded++] = cursorNow;
    const gopcompose::AuditPoints points = gopcompose::auditPoints(fAuditState, uint32_t(fVideo.v_width), uint32_t(fVideo.v_height),
                                                                  exclude, excluded);
    unsigned bad = 0;
    for (unsigned i = 0; i < points.count; i++) {
        const int32_t x = points.x[i], y = points.y[i];
        const uint32_t count = gopcompose::readBaseSpan(fLine, fRow, y, x, x + 1, &base);
        gopcompose::convertBaseSpan(fLine, fRow, x, x + 1, count, &base, *fTables);
        const uint32_t wanted = fLine[x];
        const uint32_t shown = reinterpret_cast<const volatile uint32_t *>(fScanout + uint64_t(y) * fVideo.v_rowBytes)[x];
        if (shown != wanted && !bad++) {
            fAuditX = x;
            fAuditY = y;
            fAuditShown = shown;
            fAuditWanted = wanted;
        }
    }
    if (bad) {
        fAuditFailedNow = true;
        fAuditBad = bad;
        fAuditCount = points.count;
    }
}

static bool appendNumber(OSDictionary *dictionary, const char *key, uint64_t value, unsigned bits = 32)
{
    OSNumber *number = OSNumber::withNumber(value, bits);
    bool done = number && dictionary->setObject(key, number);
    OSSafeReleaseNULL(number);
    return done;
}

static bool appendString(OSDictionary *dictionary, const char *key, const char *value)
{
    OSString *string = OSString::withCString(value);
    bool done = string && dictionary->setObject(key, string);
    OSSafeReleaseNULL(string);
    return done;
}

static bool appendDictionary(OSDictionary *dictionary, const char *key, OSDictionary *value)
{
    bool done = value && dictionary->setObject(key, value);
    OSSafeReleaseNULL(value);
    return done;
}

static OSDictionary *point(uint32_t x, uint32_t y)
{
    OSDictionary *dictionary = OSDictionary::withCapacity(3);
    if (dictionary && !(appendNumber(dictionary, "X", x) && appendNumber(dictionary, "Y", y)))
        OSSafeReleaseNULL(dictionary);
    return dictionary;
}

// IOAVTiming describes the full uncompressed raster.
static bool appendTiming(OSArray *timings, OSArray *colors, uint32_t id, uint32_t score, const Sm8750DpuTiming &t, uint32_t refresh,
                         uint32_t pixelHz)
{
    uint8_t data[80] = {};
    at<uint32_t>(data, 4) = t.htotal();
    at<uint32_t>(data, 8) = t.width;
    at<uint32_t>(data, 12) = t.hsync;
    at<uint32_t>(data, 16) = t.hbp;
    at<uint32_t>(data, 20) = t.hfp;
    at<uint32_t>(data, 28) = 1;
    at<uint32_t>(data, 36) = t.vtotal();
    at<uint32_t>(data, 40) = t.height;
    at<uint32_t>(data, 44) = t.vsync;
    at<uint32_t>(data, 48) = t.vbp;
    at<uint32_t>(data, 52) = t.vfp;
    at<uint32_t>(data, 56) = refresh;   // 16.16
    at<uint32_t>(data, 68) = pixelHz;
    OSObject *timing = ioavTimingWithData(data, 2, 4);
    if (!timing)
        return false;
    at<uint64_t>(timing, kElementID) = id;
    at<uint32_t>(timing, kElementScore) = score;
    ioavTimingSetColorElements(timing, colors);
    const bool ok = timings->setObject(timing);
    timing->release();
    return ok;
}

struct Primaries {   // 16.16
    uint32_t redX, redY, greenX, greenY, blueX, blueY, whiteX, whiteY;
};
static constexpr Primaries kPanelPrimaries = {sm8750dpu::kPanelRedX, sm8750dpu::kPanelRedY, sm8750dpu::kPanelGreenX, sm8750dpu::kPanelGreenY,
                                              sm8750dpu::kPanelBlueX, sm8750dpu::kPanelBlueY, sm8750dpu::kPanelWhiteX, sm8750dpu::kPanelWhiteY};
static constexpr Primaries kSrgb = {41943, 21627, 19661, 39322, 9830, 3932, 20493, 21561};   // what a display without colour data takes

// The panel's colour is IOAV Default RGB (16), the display's own primaries. An external display says ITU-R BT.709 (1): with 16 macOS 27.3
// draws a display that is not the main one into two-plane 'b3a8' surfaces, which the DPU does not flip. ColorSync builds the display profile from DisplayAttributes.
bool NativeGopDisplay::createDisplayAttributes()
{
    // IOMFBDisplayRefresh first: WindowServer reads it (AppleDisplay::update_display_limits) before any timing.
    uint64_t words[goprefresh::kWords] = {};
    get_timing_attributes_gated(reinterpret_cast<IOMFB::RefreshTimingAttributes *>(words), false);
    if (!iomfbSetDisplayRefreshProperties(this)) {
        GOPLOG("IOMFBDisplayRefresh (%u Hz) not published\n", fRefreshHz);
        return false;
    }
    const Sm8750DpuTiming &preferred = fExternal.modes[0].timing;
    const uint32_t width = isExternal() ? preferred.width : modeSize().width;
    const uint32_t height = isExternal() ? preferred.height : modeSize().height;
    const gopexternal::Size source = isExternal() ? gopexternal::sourceLimit(fExternal)
                                                  : gopexternal::Size{sm8750dpu::kRenderMaxWidth, sm8750dpu::kRenderMaxHeight};
    bool done = false;
    OSDictionary *attributes = OSDictionary::withCapacity(16), *product = OSDictionary::withCapacity(8);
    OSDictionary *chromaticity = OSDictionary::withCapacity(3);
    const Primaries &primaries = isExternal() ? kSrgb : kPanelPrimaries;
    OSDictionary *whitePoint = point(primaries.whiteX, primaries.whiteY);
    OSDictionary *transport = OSDictionary::withCapacity(2), *sourceLimits = OSDictionary::withCapacity(5);
    OSDictionary *scalingLimits = OSDictionary::withCapacity(2), *numLayers = OSDictionary::withCapacity(1);
    OSArray *colors = OSArray::withCapacity(1), *timings = OSArray::withCapacity(1), *timingColors = OSArray::withCapacity(1);
    OSObject *color = ioavColorWithCapabilities(2, 8, 0, 0, 0, isExternal() ? 1 : 16, false, nullptr, nullptr, nullptr, nullptr);
    do {
        if (!attributes || !product || !chromaticity || !whitePoint || !transport || !sourceLimits || !scalingLimits || !numLayers || !colors ||
            !timings || !timingColors || !color)
            break;
        at<uint64_t>(color, kElementID) = kColorID;
        at<uint32_t>(color, kElementScore) = kColorID;
        if (!colors->setObject(color) || !timingColors->setObject(color))
            break;
        if (isExternal()) {
            const Sm8750DpDisplay &d = fExternal;
            uint32_t place = 0;
            const auto append = [&](const Sm8750DpDisplay::Mode &m, uint32_t twice) {
                Sm8750DpuTiming t = m.timing;
                const gopexternal::Size size = gopexternal::told(gopexternal::sizeOf(m), twice);
                t.width = size.width;
                t.height = size.height;
                return appendTiming(timings, timingColors, m.id | twice, goprefresh::timingScore(2 * d.count, place++), t, m.refresh,
                                    m.timing.pixelKhz * 1000);   // the link's clock, in either size
            };
            bool all = true;
            for (uint32_t i = 0; i < d.count; ++i)
                all = all && append(d.modes[i], 0);
            for (uint32_t i = 0; i < d.count; ++i)
                all = all && (!gopexternal::doubles(d, d.modes[i]) || append(d.modes[i], gopexternal::kDoubled));
            if (!all)
                break;
        } else {
            uint32_t i = 0;
            for (; i < kPanelModes; ++i) {
                const sm8750dpu::Mode &m = sm8750dpu::kModes[i];
                const Sm8750DpuTiming t = {width, m.hfp, m.hsync, m.hbp, height, m.vfp, m.vsync, m.vbp, 0, false, false};
                if (!appendTiming(timings, timingColors, kTimingID + i, goprefresh::timingScore(kPanelModes, i), t, m.hz << 16,
                                  t.htotal() * t.vtotal() * m.hz))
                    break;
            }
            if (i < kPanelModes)
                break;
        }
        // The serial number is the size: WindowServer keeps the chosen mode per display identity. LegacyManufacturerID is the EDID
        // vendor code of the three letters ("XMI": 24 << 10 | 13 << 5 | 9 = 0x61a9), what a panel's EDID gives IOMFB and what
        // CGDisplayVendorNumber returns (0 without it).
        // macOS 27.3 SkyLight.framework (process_display_connect) sets vendor 0x610 on built-in displays and decodes
        // ProductAttributes.ProductID only when (val & 0xff) == 'A' followed by little-endian ASCII decimal digits;
        // numeric 0x8750 falls back ("Using Gestalt Model ID") to panel ID 0xa049 and skips DisplayProductID-8750.
        // External displays keep their numeric EDID product ID.
        if (isExternal()) {
            const Sm8750DpDisplay &d = fExternal;
            if (!(appendString(product, "ManufacturerID", d.vendor) &&
                  appendNumber(product, "LegacyManufacturerID", gopexternal::vendorNumber(d.vendor)) &&
                  appendNumber(product, "ProductID", d.product) && appendNumber(product, "SerialNumber", d.serial) &&
                  appendString(product, "ProductName", d.name) && appendNumber(product, "WeekOfManufacture", d.week) &&
                  appendNumber(product, "YearOfManufacture", d.year)))
                break;
        } else {
            const uint64_t productID = fBuiltin ? sm8750dpu::kBuiltinProductId : sm8750dpu::kProductId;
            OSSharedPtr<IORegistryEntry> tablet(IORegistryEntry::fromPath("/product", gIODTPlane), OSNoRetain);
            OSSharedPtr<OSObject> named(tablet ? tablet->copyProperty("product-name") : nullptr, OSNoRetain);
            const OSData *name = OSDynamicCast(OSData, named.get());   // a string with its NUL
            if (!(appendString(product, "ManufacturerID", "OPL") && appendNumber(product, "LegacyManufacturerID", 0x3e0c) &&
                  appendNumber(product, "ProductID", productID, fBuiltin ? 64 : 32) &&
                  appendNumber(product, "SerialNumber", width << 16 | height) &&
                  appendString(product, "ProductName", name && name->getLength() ? static_cast<const char *>(name->getBytesNoCopy()) : "") &&
                  appendNumber(product, "WeekOfManufacture", 1) && appendNumber(product, "YearOfManufacture", 2025)))
                break;
        }
        if (!(appendDictionary(chromaticity, "Red", point(primaries.redX, primaries.redY)) &&
              appendDictionary(chromaticity, "Green", point(primaries.greenX, primaries.greenY)) &&
              appendDictionary(chromaticity, "Blue", point(primaries.blueX, primaries.blueY))))
            break;
        if (!appendNumber(whitePoint, "Gamma", 144179))   // 2.2
            break;
        if (!(attributes->setObject("SupportsPQEOTF", kOSBooleanFalse) && attributes->setObject("ProductAttributes", product) &&
              attributes->setObject("Chromaticity", chromaticity) && attributes->setObject("DefaultColorSpaceIsSRGB", isExternal() ? kOSBooleanTrue : kOSBooleanFalse) &&
              attributes->setObject("DefaultWhitePoint", whitePoint) && attributes->setObject("SupportsStandby", kOSBooleanTrue) &&
              appendNumber(attributes, "ContinuousFrequencySupport", 3) &&
              appendNumber(attributes, "MaxHorizontalImageSize", (fWidthMM + 5) / 10) &&
              appendNumber(attributes, "MaxVerticalImageSize", (fHeightMM + 5) / 10) &&
              appendNumber(attributes, "NativeFormatHorizontalPixels", width) && appendNumber(attributes, "NativeFormatVerticalPixels", height) &&
              appendNumber(attributes, "PreciseAspectRatio", (static_cast<uint64_t>(width) << 16) / height)))
            break;
        if (!(appendString(transport, "Upstream", "Other") && appendString(transport, "Downstream", "Other")))
            break;
        const uint64_t maxSrcTotal = uint64_t(source.width) * source.height;
        if (!(appendNumber(sourceLimits, "MaxSrcBufferWidth", 16384) && appendNumber(sourceLimits, "MaxSrcBufferHeight", 16384) &&
              appendNumber(sourceLimits, "MaxSrcRectWidth", 8192) && appendNumber(sourceLimits, "MaxSrcRectTotal", maxSrcTotal) &&
              appendNumber(sourceLimits, "IOMFBMaxCompressedSizeInBytes", 0)))
            break;
        // One flattened desktop canvas is handed to IOMFB and split across the four VIG pipes by Sm8750Dpu.
        OSArray *pipeWidths = OSArray::withCapacity(4), *pipeHeights = OSArray::withCapacity(4);
        if (!pipeWidths || !pipeHeights) {
            OSSafeReleaseNULL(pipeWidths);
            OSSafeReleaseNULL(pipeHeights);
            break;
        }
        for (unsigned i = 0; i < 4; ++i) {
            const uint32_t pw = i == 0 ? source.width : (i == 1 && fFlipMode) ? 512u : 0u;
            const uint32_t ph = i == 0 ? source.height : (i == 1 && fFlipMode) ? 512u : 0u;
            OSNumber *w = OSNumber::withNumber(pw, 32);
            OSNumber *h = OSNumber::withNumber(ph, 32);
            if (w) pipeWidths->setObject(w);
            if (h) pipeHeights->setObject(h);
            OSSafeReleaseNULL(w);
            OSSafeReleaseNULL(h);
        }
        const bool pipeLimits = pipeWidths->getCount() == 4 && pipeHeights->getCount() == 4 &&
                                sourceLimits->setObject("MaxSrcRectWidthForPipe", pipeWidths) &&
                                sourceLimits->setObject("MaxSrcRectHeightForPipe", pipeHeights);
        OSSafeReleaseNULL(pipeWidths);
        OSSafeReleaseNULL(pipeHeights);
        if (!pipeLimits)
            break;
        if (!(appendNumber(scalingLimits, "RGBLayer_MinScaleFraction", isExternal() ? gopexternal::kShrink : 4) &&
              appendNumber(scalingLimits, "RGBLayer_MaxScale", isExternal() ? gopexternal::kEnlarge : 4)))
            break;
        // Expose Layer 1 for the hardware cursor (<= 512x512, matching DpuCursor::kMaxDim) while keeping general RGB/YUV multi-plane off.
        const uint32_t maxLayers = fFlipMode ? 2u : 1u;
        if (!appendNumber(numLayers, "MaxNumLayers", maxLayers, 32) || !setProperty("IOMFBNumLayers", numLayers))
            break;
        setProperty("IOMFBRGBMultiPlaneSupportKey", kOSBooleanFalse);
        setProperty("IOMFBRGBSupportsCursorOnSCLregionKey", fFlipMode ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("IOMFBYUVSupportKey", kOSBooleanFalse);
        setProperty("IOMFBYUV420UnSupported", kOSBooleanTrue);
        setProperty("IOMFBYUVPackedUnSupported", kOSBooleanTrue);
        // QuartzCore (AppleDisplay::update_display_limits) defaults IOMFBSupportsICC to true when absent;
        // neither NativeGopDisplay nor Sm8750Dpu implements IOMFB per-layer ICC LUT/matrix hooks yet.
        setProperty("IOMFBSupportsICC", kOSBooleanFalse);
        char uuid[37];
        static_assert(sizeof(uuid) == sizeof(sm8750dpu::kPanelUuid));
        memcpy(uuid, sm8750dpu::kPanelUuid, sizeof(uuid));
        if (isExternal())
            gopexternal::uuid(fExternal, uuid);
        setProperty("IOMFBUUID", uuid);
        // External, display index 0: the attributes macOS 27's WindowServer accepted on the VM-era display (UPSTREAM).
        // native-gop-display-builtin=1: the panel built-in instead (fBuiltin).
        setProperty("external", !fBuiltin);
        setProperty("primary", 0ULL, 32);
        done = setProperty("DisplayAttributes", attributes) && setProperty("Transport", transport) &&
            setProperty("ColorElements", colors) && setProperty("TimingElements", timings) &&
            setProperty("IOMFBMaxSrcPixels", sourceLimits) && setProperty("IOMFBScalingLimits", scalingLimits) &&
            // Without it WindowServer reads those limits and the refresh once, not at every plug (is_update_display_limits_requested).
            setProperty("IOMFBHotplugKeysChangedKey", isExternal());
    } while (false);
    OSSafeReleaseNULL(attributes);
    OSSafeReleaseNULL(product);
    OSSafeReleaseNULL(chromaticity);
    OSSafeReleaseNULL(whitePoint);
    OSSafeReleaseNULL(transport);
    OSSafeReleaseNULL(sourceLimits);
    OSSafeReleaseNULL(scalingLimits);
    OSSafeReleaseNULL(numLayers);
    OSSafeReleaseNULL(colors);
    OSSafeReleaseNULL(timings);
    OSSafeReleaseNULL(timingColors);
    OSSafeReleaseNULL(color);
    if (!done || publishMode(isExternal() ? fExternal.modes[fExternal.current].id : fTimingID) != kIOReturnSuccess) {
        GOPLOG("createDisplayAttributes failed (%s)\n", done ? "its mode" : "an element or a property");
        return false;
    }
    GOPLOG("layer policy: IOMFBNumLayers MaxNumLayers=%u (32-bit); %s; yuv=0\n",
           fFlipMode ? 2u : 1u, fFlipMode ? "base + hw cursor plane (512x512)" : "single composed plane");
    if (fBuiltin && fFlipMode && !setProperty("hardware-scale-api", uint64_t(kSm8750DpuFlipVersion), 32))
        return false;
    return true;
}

// IOMobileFramebufferLegacy::get_timing_attributes_gated (27.3 slot 423): the family's own fills 1/60 s whatever the mode; this one
// fills fRefreshHz's period as both minimum and maximum (the rate is fixed) and returns 1, which its callers test as true.
IOReturn NativeGopDisplay::get_timing_attributes_gated(IOMFB::RefreshTimingAttributes *attributes, bool fixed) const
{
    uint64_t *words = reinterpret_cast<uint64_t *>(attributes);
    if (!words || !goprefresh::fixedAttributes(fRefreshHz, [](uint64_t ns) {uint64_t abs = 0; nanoseconds_to_absolutetime(ns, &abs); return abs;},
                                               words))
        return 0;
    if (++fTimingAttributeCalls <= 3)
        GOPLOG("get_timing_attributes_gated(fixed %d): %u Hz, min = max %#llx\n", fixed, fRefreshHz,
               static_cast<unsigned long long>(words[goprefresh::kMinFixed]));
    return 1;
}

// The mode of a color and a timing element (the IDs published above); AppleParavirtDisplay's block takes the timing's active size.
IOReturn NativeGopDisplay::set_digital_out_mode(unsigned int colorID, unsigned int timingID)
{
    if (colorID != kColorID)
        return kIOReturnBadArgument;
    if (isExternal())
        return selectExternal(timingID);
    IOReturn result = kIOReturnSuccess;
    if (timingID != fTimingID) {
        const uintptr_t mode = timingID - kTimingID;
        if (mode >= kPanelModes)
            return kIOReturnBadArgument;
        // Outside the work loop's gate: it takes a few frames, and swaps go on meanwhile.
        IOService *dpu = dpuService(true);
        result = dpu ? dpu->callPlatformFunction(kSm8750DpuModeFunction, false, reinterpret_cast<void *>(mode), nullptr, nullptr, nullptr)
                     : kIOReturnNotReady;
        if (result != kIOReturnSuccess)
            GOPLOG("the panel stays at %u Hz, not %u (%#x)\n", fRefreshHz, sm8750dpu::kModes[mode].hz, result);
    }
    const IOReturn told = getWorkLoop()->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
        auto *self = static_cast<NativeGopDisplay *>(owner);
        return self->selectMode_gated(self->panelTiming());
    }, this);
    return result != kIOReturnSuccess ? result : told;
}

// As Sm8750Dpu has it, never as a call asked for it: a later call may have changed it, and a panel that slept may have refused it.
unsigned int NativeGopDisplay::panelTiming()
{
    uint32_t mode = 0;
    IOService *dpu = dpuService(true);
    return dpu && dpu->callPlatformFunction(kSm8750DpuModeNowFunction, false, &mode, nullptr, nullptr, nullptr) == kIOReturnSuccess
               ? kTimingID + mode : fTimingID;
}

// The panel runs in the mode by now, or takes it as it wakes.
IOReturn NativeGopDisplay::selectMode_gated(unsigned int timingID)
{
    if (timingID == fTimingID)
        return publishMode(timingID);
    setRefresh_gated(sm8750dpu::kModes[timingID - kTimingID].hz);
    const IOReturn result = publishMode(timingID);
    return iomfbSetDisplayRefreshProperties(this) ? result : kIOReturnNoResources;
}

// Outside the gate too: Sm8750Dp answers once the display runs in the mode, and plug_gated() took it over before that, or once the one
// before runs on.
IOReturn NativeGopDisplay::selectExternal(unsigned int timingID)
{
    Sm8750DpuTiming timing;
    const auto take = [&] {   // where the display runs in it
        return getWorkLoop()->runAction([](OSObject *owner, void *id, void *wanted, void *, void *) -> IOReturn {
            auto *self = static_cast<NativeGopDisplay *>(owner);
            const uint32_t timingID = uint32_t(reinterpret_cast<uintptr_t>(id));
            const Sm8750DpDisplay &display = self->fExternal;
            const Sm8750DpDisplay::Mode *mode = gopexternal::findMode(display, timingID);
            if (!mode)
                return kIOReturnBadArgument;
            *static_cast<Sm8750DpuTiming *>(wanted) = mode->timing;
            if (mode != &display.modes[display.current])
                return kIOReturnNotReady;
            return timingID == self->fTimingID ? kIOReturnSuccess : self->publishMode(timingID);
        }, this, reinterpret_cast<void *>(uintptr_t(timingID)), &timing);
    };
    IOReturn result = take();
    if (result == kIOReturnNotReady && (result = askDisplayPort(kSm8750DpSelect, false, &timing)) == kIOReturnSuccess)
        result = take();
    return result;
}

IOReturn NativeGopDisplay::publishMode(unsigned int timingID)
{
    const gopexternal::Size mode = gopexternal::told(modeSize(), timingID);
    at<uint32_t>(this, kDisplayWidth) = mode.width;
    at<uint32_t>(this, kDisplayHeight) = mode.height;
    setProperty("DisplayWidth", mode.width, 32);
    setProperty("DisplayHeight", mode.height, 32);
    __atomic_store_n(&fTimingID, timingID, __ATOMIC_RELEASE);
    if (!setProperty("DPTimingModeId", timingID, 32))
        return kIOReturnNoResources;
    if (fDpuNightShift)
        nightShiftCall("Sm8750DpuNightShiftModeSet");
    return kIOReturnSuccess;
}

IOReturn NativeGopDisplay::get_block_size(task *, unsigned int block, unsigned int *bytes)
{
    if (block != goprefresh::kModeBlock)
        return kIOReturnUnsupported;
    *bytes = sizeof(goprefresh::ModeBlock);
    return kIOReturnSuccess;
}

IOReturn NativeGopDisplay::get_block(task *, unsigned int block, unsigned int offset, unsigned long long const *, unsigned int,
                                     unsigned char *out, unsigned long bytes) const
{
    const goprefresh::ModeBlock mode = {0, kColorID, __atomic_load_n(&fTimingID, __ATOMIC_ACQUIRE), {}};
    if (block != goprefresh::kModeBlock)
        return kIOReturnUnsupported;
    if (offset || bytes != sizeof mode)
        return kIOReturnBadArgument;
    memcpy(out, &mode, sizeof mode);
    return kIOReturnSuccess;
}

// AppleParavirtDisplay: dots per inch from the physical width (IOMobileFramebufferLegacy's reads "dot-pitch" of the AppleARMIODevice,
// which this provider is not), in integer arithmetic.
IOReturn NativeGopDisplay::get_dot_pitch(unsigned int *pitch)
{
    *pitch = gopdisplay::dotsPerInch(gopexternal::told(modeSize(), fTimingID).width, fWidthMM);
    return *pitch ? kIOReturnSuccess : kIOReturnUnsupported;   // 0: an external display that names no size
}

// AppleParavirtDisplay's hooks with nothing to do on a CPU-copied scanout: the swap and its layers need no mapping, there is no
// gamma or color hardware (the family's defaults are unsupported, AppleParavirtDisplay accepts them).
IOReturn NativeGopDisplay::verify_swap(IOMFBSwapIORequest *)   // AppleParavirtDisplay returns 1 (IOMobileFramebufferLegacy: 0)
{
    if (!fSubmitted++)
        GOPLOG("first swap submitted\n");
    return 1;
}
IOReturn NativeGopDisplay::swap_layer_map(IOMFBSwapIORequest *, unsigned int) {return kIOReturnSuccess;}
IOReturn NativeGopDisplay::surface_layer_map(IOMFB::AP::DisplayedData *, unsigned int, IOSurface *) {return kIOReturnSuccess;}
IOReturn NativeGopDisplay::surface_layer_unmap(IOMFB::AP::DisplayedData *, unsigned int) {return kIOReturnSuccess;}
IOReturn NativeGopDisplay::set_display_device(unsigned int) {return kIOReturnSuccess;}
IOReturn NativeGopDisplay::get_gamma_table(IOMFBGammaTable *) {return kIOReturnUnsupported;}

IOReturn NativeGopDisplay::set_gamma_table(IOMFBGammaTable *) {return kIOReturnUnsupported;}
IOReturn NativeGopDisplay::set_color_remap_mode(DisplayColorRemapMode mode)
{
    fColorRemapMode = mode;
    return kIOReturnSuccess;
}
IOReturn NativeGopDisplay::get_color_remap_mode(DisplayColorRemapMode *mode) const
{
    *mode = fColorRemapMode;
    return kIOReturnSuccess;
}
// The identity changes nothing and succeeds, so that WindowServer does not retry the default accessibility matrix every frame. Any
// other gets the family's own answer.
IOReturn NativeGopDisplay::swap_set_color_matrix(IOMFBColorFixedMatrix *matrix, IOMFBColorMatrixFunction function, unsigned int arg)
{
    return gopcolor::isIdentitySwapMatrix(matrix, static_cast<uint32_t>(function), arg) ? kIOReturnSuccess : kIOReturnUnsupported;
}

IOReturn NativeGopDisplay::nightShiftCall(const char *name, void *value)
{
    IOService *dpu = dpuService(true);
    return dpu ? dpu->callPlatformFunction(name, false, value, nullptr, nullptr, nullptr) : kIOReturnNotReady;
}

// Every call is forwarded; a matrix seen again is only not logged.
IOReturn NativeGopDisplay::set_matrix(unsigned int location, unsigned long long const (*matrix)[3][3])
{
    if (!fDpuNightShift)
        return kIOReturnUnsupported;
    if (!matrix)
        return kIOReturnBadArgument;
    uint64_t m[9];
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 3; ++c)
            m[3 * r + c] = (*matrix)[r][c];
    const uint32_t hash = gopcolor::matrixHash(location, m);
    IOLockLock(fCopyLock);
    const uint32_t calls = ++fMatrixCalls;
    const bool changed = !fMatrixChanges || hash != fMatrixHash;
    if (changed) {
        fMatrixHash = hash;
        ++fMatrixChanges;
    }
    const uint32_t changes = fMatrixChanges;
    IOLockUnlock(fCopyLock);
    const IOReturn result = location == gopcolor::kNightShiftLocation
        ? nightShiftCall("Sm8750DpuNightShiftMatrix", m) : kIOReturnUnsupported;
    if (changed && gopcolor::logged(changes)) {
        long long k[9];
        for (unsigned i = 0; i < 9; ++i)
            k[i] = static_cast<long long>(gopcolor::s3132ToMilli(m[i]));
        GOPLOG("set_matrix #%u (call %u): location %u, %s [%lld %lld %lld | %lld %lld %lld | %lld %lld %lld] (thousandths, [out][in]); "
               "raw %016llx %016llx %016llx | %016llx %016llx %016llx | %016llx %016llx %016llx; result %#x\n",
               changes, calls, location, gopcolor::shapeName(gopcolor::shape(m)), k[0], k[1], k[2], k[3], k[4], k[5], k[6],
               k[7], k[8], m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], result);
    }
    return result;
}
IOReturn NativeGopDisplay::setBrightnessCorrection(unsigned int value)
{
    if (!fDpuNightShift)
        return kIOReturnUnsupported;
    IOLockLock(fCopyLock);
    const uint32_t calls = ++fCorrectionCalls;
    const bool changed = !fCorrectionChanges || value != fCorrectionLast;
    if (changed) {
        fCorrectionLast = value;
        ++fCorrectionChanges;
    }
    const uint32_t changes = fCorrectionChanges, matrixCalls = fMatrixCalls;
    IOLockUnlock(fCopyLock);
    const IOReturn result = nightShiftCall("Sm8750DpuNightShiftCorrection", reinterpret_cast<void *>(uintptr_t(value)));
    if (changed && gopcolor::logged(changes))
        GOPLOG("setBrightnessCorrection #%u (call %u): %#x (%u thousandths, 16.16), matrix calls %u; result %#x\n", changes,
               calls, value, gopcolor::u1616ToMilli(value), matrixCalls, result);
    return result;
}

// The slots IOMobileFramebufferLegacy leaves pure, as AppleParavirtDisplay implements them.
IOReturn NativeGopDisplay::set_notify_tag_mask_gated(IOMFB_NotificationType type, IOMFBNotifyRequest *request, unsigned int mask)
{
    if (type != 3)
        return kIOReturnBadArgument;
    at<uint32_t>(request, kNotifyMask) = mask;
    return kIOReturnSuccess;
}
IOReturn NativeGopDisplay::supported_frame_info(unsigned int index, unsigned int *count, char (*key)[64], unsigned int *mask)
{
    if (!count || !key || !mask)
        return kIOReturnBadArgument;
    return gopframeinfo::supported(index, count, key, mask) ? kIOReturnSuccess : kIOReturnBadArgument;
}
// The family's add_notification_gated skips setAsyncReference64 when slot 461 returns true; type-3 notifications use the
// classic OSAsyncReference64 at request + kNotifyAsyncReference, as do_swap_info_notify_gated sends them.
bool NativeGopDisplay::finfo_support_io_shared_queue() {return false;}
IOReturn NativeGopDisplay::factory_portal(void *, task *) {return kIOReturnUnsupported;}
IOReturn NativeGopDisplay::executeFactoryConfigurations_gated() {return kIOReturnUnsupported;}
IOReturn NativeGopDisplay::set_frame_info_notification_state_gated(IOMFBNotifyRequest *, bool) {return kIOReturnSuccess;}

// AppleParavirtDisplay::notify_swap_done_gated: the family calls it as the current swap completes; the swap info goes to the
// clients (swap_info_notify_dispatch_gated, which calls do_swap_info_notify_gated per request).
IOReturn NativeGopDisplay::notify_swap_done_gated(unsigned int swapID, ::SwapInfoBlob *, unsigned int *, unsigned int)
{
    IOMFBSwapIORequest *swap = at<IOMFBSwapIORequest *>(this, kCurrentSwap);
    // A swap the family drops shows its frame only if that is on screen already (dropNoOpSwaps_gated).
    const void *frame = at<void *>(swap, kSwapMainSurface);
    const bool shown = (at<uint8_t>(swap, kSwapLayers) & 1) && (!at<uint32_t>(swap, kSwapDropReasons) || frame == fShownFrame);
    if (shown)
        fShownFrame = frame;
    finishSwap(swapID, shown);
    if (at<uint32_t>(swap, kSwapDropReasons)) {
        fPendingRelbufAbs = 0;
        return kIOReturnUnsupported;
    }
    const uint64_t presentation = fDisplayOn && (!isExternal() || fPlugged)
        ? __atomic_load_n(&fFrameVblCont, __ATOMIC_ACQUIRE) : 0;
    if (swapID) {
        const uint64_t shownAbs = fPendingRelbufAbs ? fPendingRelbufAbs : mach_absolute_time();
        (void)iomfbRelbufInfoDispatch(this, swapID, shownAbs, shownAbs);
    }
    fPendingRelbufAbs = 0;
    fSwapInfo = {swapID, {presentation, 0, at<uint64_t>(swap, kSwapInfoA), at<uint32_t>(swap, kSwapInfoB), 0}};
    iomfbSwapInfoDispatch(this, &fSwapInfo);
    return kIOReturnSuccess;
}

// AppleParavirtDisplay::do_swap_info_notify_gated: the request's async result is the mask, the swap ID and the words it asks for.
IOReturn NativeGopDisplay::do_swap_info_notify_gated(IOMFBNotifyRequest *request, const SwapInfoBlob *blob)
{
    const SwapInfo *info = reinterpret_cast<const SwapInfo *>(blob);
    uint32_t mask = at<uint32_t>(request, kNotifyMask);
    io_user_reference_t args[12] = {mask, info->swapID};
    unsigned count = 2;
    for (unsigned word = 0; word < 5; word++) {
        if (!(mask >> word & 1))
            continue;
        const uint64_t last = at<uint64_t>(request, kNotifyLastTime);
        uint64_t value = word == 1 ? (last && info->words[0] >= last ? info->words[0] - last : 0) : info->words[word];
        unsigned need = mask >> 31 ? 2 : 1;
        if (count + need > 12) {
            IOLog("IOMFB Packer put: ran out of space\n");
            continue;
        }
        if (need == 2) {
            args[count++] = static_cast<uint32_t>(value);
            args[count++] = value >> 32;
        } else {
            args[count++] = value;
        }
    }
    at<uint64_t>(request, kNotifyLastTime) = info->words[0];
    return userClientSendAsyncResult(&at<io_user_reference_t>(request, kNotifyAsyncReference), kIOReturnSuccess, args, count,
                                     kIOUserNotifyOptionCanDrop);
}
IOReturn NativeGopDisplay::notify_crc_ready_gated(unsigned int) {return kIOReturnSuccess;}
bool NativeGopDisplay::are_timings_enabled() const {return false;}

// UniXNU-piano (2026-11-11): the display's nub, here so the native collection needs no other display kext. IOMobileFramebuffer.framework
// counts the DisplayPortCount of the AppleParavirtGPU services (it matches the class name) when an /arm-io node is compatible
// "paravirtualizedgraphics,gpu" (the device tree's /arm-io/gop-display) and waits for as many framebuffers, plugged in or not.
class AppleParavirtGPU : public IOService {
    OSDeclareDefaultStructors(AppleParavirtGPU)
public:
    bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(AppleParavirtGPU, IOService)

bool AppleParavirtGPU::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;
    const uint32_t ports = externalWanted() ? 2 : 1;
    setProperty("DisplayPortCount", ports, 32);
    registerService();
    IOLog("NativeGopDisplay: AppleParavirtGPU nub on %s, %u display port%s\n", provider->getName(), ports, ports == 1 ? "" : "s");
    return true;
}
