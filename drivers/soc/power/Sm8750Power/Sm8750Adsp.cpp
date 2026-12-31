// SPDX-License-Identifier: BSD-2-Clause-Patent
// piano's audio DSP (ADSP, LPASS), which runs the charger firmware. UniXNU-sheng's AdspProbe.cpp (SM8550, hardware-verified there;
// UPSTREAM) with SM8750's addresses and two changes: the secure calls go through Sm8750Scm (Adreno830, MIT: the SM8750 wait-queue
// protocol, verified there for the GPU's PAS), and there is a console line at every stage.
//
// The bring-up is sheng's: our SMP2P item, the doorbells, the AOSS load_state "adsp", the lcx/lmx proxy votes, the DTB image (PAS 36)
// and the DSP image (PAS 1), "ready" on SMP2P, then GLINK and the IPC router. A DSP that is running already is left alone.
//
// Devicetree facts (piano's live DT, out/inputs/sm8750-boot.dtb): remoteproc@6800000 (qcom,sm8750-adsp-pas), firmware
// qcom/sm8750/piano/adsp.mdt and adsp_dtb.mdt (from modem_a image/, split into .bNN), carveouts adspslpi 0xb8200000 + 0x5780000 and
// q6-adsp-dtb 0x9ed80000 + 0x80000 (both outside XNU's RAM window at 0x8c0000000); proxy power domains lcx and lmx and the AOSS
// load_state "adsp"; SMEM 0x81d00000 + 0x200000 with TCSR mutex 3 (hwlock@1f40000, stride 0x1000); smp2p-adsp items 443 (in) and 429
// (out), remote pid 2, entries "master-kernel" (bit 0 stop) and "slave-kernel" (fatal 0, ready 1, handover 2, stop ack 3); IPCC
// mailbox@406000: LPASS client 3 with signal 0 GLINK and 2 SMP2P, AOP client 0 signal 0; GLINK items 478 (descriptor), 479 (our FIFO),
// 480 (the DSP's FIFO); AOSS message RAM 0xc300000 + 0x400. PAS ids 1 and
// 36 (0x24) as Linux's SM8750 ADSP resource and sheng.
//
// Design (sheng's): one kernel thread owns every step and all protocol state. The thread waits on an event with a deadline for each
// step (QMP 1 s per phase, RPMh 100 ms, DSP ready 5 s); afterwards it sleeps until a doorbell's interrupt, a client's send or a
// reply's deadline. No lock is held across a wait. Clients (Sm8750Adsp.h) register channels and queue sends from any thread; their
// callbacks run on this thread. SMEM is read only inside the APPS partitions and the global one (other partitions may be closed to
// the HLOS: a whole-SMEM read on the 13T faulted).
//
// Bring-up steps (Sm8750AdspStage 3..18) are announced with "step N (...): begin" before they touch anything and "step N done" after,
// and every secure call has a line before and after it, so a hang names its access.
#include <IOKit/IOLib.h>
#include <LogLine.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <libkern/crc.h>
#include <sys/errno.h>
#include <stdarg.h>
#define SM8750_SCM_LOCK_KERNEL 1
#include <Sm8750ScmLock.h>
#include <Sm8750RpmhVote.h>
extern "C" {
boolean_t pmap_valid_address(uint64_t addr);
void erhai_adsp_charger_transport_lost(void);
void erhai_adsp_publish_irq(bool attached, uint32_t spi);
// Resolve ArmCpu SPI exports as direct kernel imports (same pattern as Sm8750Video and Sm8750Gpu).
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                           uint32_t *readback, uint64_t *router);
IOReturn armcpu_spi_set_enabled(uint32_t intid, bool enabled);
void sm8750_rpmh_adsp_handover(void);
uint32_t sm8750_soccp_dstate(void);
int sm8750_sdam_read8(uint16_t ppid, uint8_t reg, uint8_t *val);
int sm8750_sdam_write8(uint16_t ppid, uint8_t reg, uint8_t val);
kern_return_t sm8750_rpmh_proxy_arc(uint32_t voter, uint32_t addr, uint32_t level);
#include "CmdDbCopy.h"
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "Sm8750Scm.h"
#include "Sm8750DspPas.h"
#include "Sm8750Adsp.h"
#include "AdspHealth.h"
#include "ErhaiAdspBoard.h"
}
#include "Sm8750Cdsp.h"
#include "Sm8750CdspSsr.h"
#include "Sm8750CdspPowerPolicy.h"

namespace {
// IPCC (inter-processor doorbells; Linux drivers/mailbox/qcom-ipcc.c): a doorbell id is client << 16 | signal.
constexpr uint32_t kIpccConfig = 0x08, kIpccClearOnRecvRd = 1u << 0;
constexpr uint32_t kIpccSend = 0x0c, kIpccRecvId = 0x10;
constexpr uint32_t kIpccRecvEnable = 0x14, kIpccRecvDisable = 0x18, kIpccRecvClear = 0x1c;
constexpr uint32_t kIpccNone = 0xffffffffu;
// sm8750.dtsi ipcc: mailbox@406000, interrupts = <GIC_SPI 229 IRQ_TYPE_LEVEL_HIGH> (INTID 261).
constexpr uint32_t kIpccSpi = 229u, kIpccIntid = kIpccSpi + 32u;
constexpr uint32_t kClientAop = 0, kClientLpass = 3, kSignalGlinkQmp = 0, kSignalSmp2p = 2;
constexpr uint32_t ipccId(uint32_t client, uint32_t signal) { return client << 16 | (signal & 0xffff); }

constexpr uint64_t kSmem = ERHAI_ADSP_SMEM, kSmemSize = ERHAI_ADSP_SMEM_SIZE, kMutex = ERHAI_ADSP_MUTEX;
constexpr uint64_t kIpcc = ERHAI_ADSP_IPCC, kAoss = ERHAI_ADSP_AOSS;
constexpr uint64_t kAdspBase = ERHAI_ADSP_IMAGE_BASE, kAdspSize = ERHAI_ADSP_IMAGE_SIZE;
constexpr uint64_t kDtbBase = ERHAI_ADSP_DTB_BASE, kDtbSize = ERHAI_ADSP_DTB_SIZE;
constexpr uint32_t kCdspP2p = ipccId(ERHAI_CDSP_IPCC_CLIENT, ERHAI_CDSP_SMP2P_SIGNAL);
constexpr uint32_t kCdspGlink = ipccId(ERHAI_CDSP_IPCC_CLIENT, ERHAI_CDSP_GLINK_SIGNAL);
constexpr uint32_t kEvCdsp = 8, kEvCdspPower = 32;
enum : uint32_t { ComputeAsleep, ComputeRequested, ComputeActive, ComputeStopping };
uint32_t gComputePower = ComputeAsleep;
bool computeTransition(uint32_t from, uint32_t to) {
    return __atomic_compare_exchange_n(&gComputePower, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
extern "C" void erhai_cdsp_ack(bool safe);
extern "C" void erhai_cdsp_publish_status(uint32_t state, uint64_t generation, bool handed, bool versionAgreed, bool channelUp);
void serviceCompute();
constexpr uint32_t kPasAdsp = 1, kPasDtb = 36, kRemotePid = 2, kItemIn = 443, kItemOut = 429, kItemCrash = 423, kItemGaugeAuth = 418;
constexpr uint32_t kItemGlinkDesc = 478, kItemGlinkTx = 479, kItemGlinkRx = 480, kGlinkFifo = 0x4000;
constexpr uint32_t kFatal = 1u << 0, kReady = 1u << 1, kHandover = 1u << 2;
constexpr uint32_t kEvSmp2p = 1, kEvGlink = 2, kEvAop = 4, kEvSend = 16;
// Six channels: Sm8750Power's IPCRTR and PMIC_RTR_ADSP_APPS, then the clients' (Sm8750AdspContract.h); a queue of 16 messages each.
constexpr unsigned kClients = SM8750_ADSP_CHANNELS, kQueue = 16;
static_assert(kClients <= QCOM_GLINK_MAX_CHANNELS, "a GLINK channel per client slot");
constexpr uint32_t kSlowCallbackMs = 20;
constexpr uint32_t kReplyTrackMs = 2000;

int gCurrent;   // the step begun last

struct Window {IOMemoryMap *map; volatile uint8_t *va;};
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache) {
    if (w.va) return true;
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
void unmap(Window &w) {if (w.map) w.map->release(); w = {};}
uint32_t rd(const Window &w, uint64_t at) {return *reinterpret_cast<volatile uint32_t *>(w.va + at);}
void wr(const Window &w, uint64_t at, uint32_t value) {*reinterpret_cast<volatile uint32_t *>(w.va + at) = value; __asm__ volatile("dsb sy" ::: "memory");}

// ---- status and log ----
volatile int32_t gStage, gSlaveBits = -1;
volatile uint32_t gRestarts;
char gText[96];   // the firmware that failed, the crash reason or the channels nobody serves

void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    erhai_log::vlogf("ErhaiAdsp: ", fmt, ap);
    va_end(ap);
}
void stage(int value) {gStage = value; say("step %d done: %s", value, sm8750_adsp_stage_name(value));}
void fail(int step, int error) {
    gStage = -step;
    say("FAILED at step %d (%s): error %d%s%s", step, sm8750_adsp_stage_name(step), error, gText[0] ? ", " : "", gText);
}
// A step that touches hardware is announced before it starts.
void begin(int step, const char *detail) {
    gCurrent = step;
    say("step %d (%s): begin%s%s", step, sm8750_adsp_stage_name(step), detail[0] ? ": " : "", detail);
}
void note(const char *prefix, const char *text) {
    size_t at = 0;
    for (; prefix[at] && at < sizeof gText - 1; ++at) gText[at] = prefix[at];
    for (size_t i = 0; text[i] && at < sizeof gText - 1; ++i) gText[at++] = text[i];
    gText[at] = 0;
}

Window gSmemW, gMutex, gIpcc, gAoss;
QcomSmem gSmem;
QcomSmemPartition gPart;
bool gHavePart;
QcomSmp2p gP2p;
QcomQmp gQmp;
QcomGlink gGlink;
bool gGlinkStarted;
volatile uint32_t gPending;
bool gDoorbellsOn;
volatile uint64_t gIrqCount, gIrqWakeups, gIrqFallbackTimeouts;

struct Message {uint32_t length; uint8_t data[SM8750_ADSP_MAX_MESSAGE];};
}  // namespace

struct Sm8750AdspChannel {
    char name[QCOM_GLINK_NAME];
    uint32_t intent_size, intent_count;
    int initiator;
    Sm8750AdspClient client;
    void *context;
    uint8_t *storage;
    QcomGlinkChannel *glink;
    Message *queue;  // kQueue slots
    uint32_t head, count;
};

namespace {
Sm8750AdspChannel gClients[kClients];
uint32_t gClientCount;
IOLock *gClientLock;
// Health (sm8750_adsp_health): the crash reason of the last fatal report (under gClientLock), the link generation.
char gCrash[80];
AdspLinkTrack gLinkTrack;
volatile uint32_t gLinkGeneration, gSlowCallbacks;
thread_t gThread;

// The client lock, made once whoever comes first (a client kext may register before Sm8750Power starts the DSP).
IOLock *clientLock() {
    IOLock *lock = __atomic_load_n(&gClientLock, __ATOMIC_ACQUIRE);
    if (lock) return lock;
    IOLock *fresh = IOLockAlloc(), *expected = nullptr;
    if (!fresh) return nullptr;
    if (__atomic_compare_exchange_n(&gClientLock, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return fresh;
    IOLockFree(fresh);
    return expected;
}
// Sm8750Power's own channels: the router (Sm8750Qrtr.c) and the charger (ErhaiPower).
bool ownChannel(const char *name) {return !strcmp(name, "IPCRTR") || !strcmp(name, "PMIC_RTR_ADSP_APPS");}
uint64_t nowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}

// Only the DSP thread touches this bookkeeping. GPR's control commands (type 1) have replies; the continuously queued PCM
// READ/WRITE commands (type 4) must not keep the shared GLINK poll fast. Wire facts: Sm8750Audio/Sm8750Gpr.c and AudioSequence.c.
// These records observe successful publishes and matching receives; they never change a packet or a client's timeout/decision.
struct ReplyWait {Sm8750AdspChannel *channel; uint32_t token, port, opcode, answer; uint64_t sent;};
ReplyWait gReplyWait[kQueue];
uint32_t replyWord(const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
bool replyHeader(const uint8_t *data, uint32_t length, uint32_t &header, uint32_t &size) {
    if (length < 24) return false;
    const uint32_t w = replyWord(data);
    header = ((w >> 4) & 15u) * 4; size = w >> 8;
    return !(w & 15u) && header >= 24 && header <= size && size <= length;
}
bool firstSpfQueued, firstSpfPublished;
unsigned spfTxEvents, spfLastValid, spfLastFit, spfLastAsked;
int spfLastResult;
bool isSpfQuery(const Sm8750AdspChannel *c, const uint8_t *data, uint32_t length) {
    return length >= 24 && !strcmp(c->name, "adsp_apps") && replyWord(data + 20) == 0x01001021;
}
void logReplyExpiredDiag(uint32_t opcode, uint32_t token, uint32_t port);
void replySent(Sm8750AdspChannel *c, const uint8_t *data, uint32_t length) {
    uint32_t header, size;
    if (strcmp(c->name, "adsp_apps") || !replyHeader(data, length, header, size) ||
        (replyWord(data + 4) & 0xffffu) != 0x0302u) return; // APPS -> ADSP
    const uint32_t opcode = replyWord(data + 20), token = replyWord(data + 16), port = replyWord(data + 8);
    if ((opcode >> 24) != 1) return;
    ReplyWait *free = nullptr;
    const uint64_t now = nowMs();
    for (auto &r : gReplyWait) {
        if (r.channel && now - r.sent >= kReplyTrackMs) r.channel = nullptr;
        if (r.channel == c && r.token == token && r.port == port) return; // a retry cannot renew a lost reply's fast budget
        if (!r.channel && !free) free = &r;
    }
    if (!free) return;
    uint32_t answer = 0x02001005u; // BASIC_RESULT includes the original opcode
    switch (opcode) {
    case 0x0100100cu: answer = 0x02001001u; break; // MEM_MAP
    case 0x0100100fu: answer = 0x02001002u; break; // PRM_REQUEST
    case 0x01001010u: answer = 0x02001003u; break; // PRM_RELEASE
    case 0x01001021u: answer = 0x02001007u; break; // GET_SPF_STATE
    }
    *free = {c, token, port, opcode, answer, now};
}
void replyReceived(Sm8750AdspChannel *c, const uint8_t *data, uint32_t length) {
    uint32_t header, size;
    if (strcmp(c->name, "adsp_apps") || !replyHeader(data, length, header, size) ||
        (replyWord(data + 4) & 0xffffu) != 0x0203u) return; // ADSP -> APPS
    const uint32_t opcode = replyWord(data + 20), token = replyWord(data + 16), port = replyWord(data + 12);
    for (auto &r : gReplyWait) {
        if (r.channel != c || r.token != token || r.port != port) continue;
        if (opcode == 0x02001005u) {
            if (size - header < 8 || replyWord(data + header) != r.opcode) continue;
        } else if (opcode != r.answer || size - header < 4) continue;
        r.channel = nullptr;
        return;
    }
}
uint32_t expireAndNextReplyMs(uint64_t now) {
    uint32_t nearest = UINT32_MAX;
    for (auto &r : gReplyWait) {
        if (!r.channel) continue;
        const uint64_t elapsed = now - r.sent;
        if (elapsed >= kReplyTrackMs) {
            const uint32_t op = r.opcode, tok = r.token, pt = r.port;
            r.channel = nullptr;
            logReplyExpiredDiag(op, tok, pt);
            continue;
        }
        const uint32_t left = uint32_t(kReplyTrackMs - elapsed);
        if (left < nearest) nearest = left;
    }
    return nearest;
}
void linkChanged() {__atomic_store_n(&gLinkGeneration, gLinkTrack.generation, __ATOMIC_RELEASE);}

uint32_t gLastRxHead;
uint8_t *allocIntent(uint32_t size) {return static_cast<uint8_t *>(IOMallocData(size));}
void freeIntent(uint8_t *data, uint32_t size) {IOFreeData(data, size);}
void intentEvent(void *, const QcomGlinkChannel *c, uint16_t cmd, uint16_t rcid,
                 uint32_t size, uint32_t granted, const char *reason) {
    static unsigned logged;
    if (logged >= 16) return;
    ++logged;
    say("[glink-intent] ev=%s ms=%llu ch=%s lcid=%u rcid=%u asked=%u intent_size=%u granted=%u reason=%s",
        cmd == QCOM_GLINK_RX_INTENT_REQ ? "intent-req" : "intent-ack", (unsigned long long)nowMs(),
        c ? c->name : "unknown", c ? c->lcid : 0, rcid, size, c ? c->intent_size : 0, granted, reason);
}

void wake(uint32_t bits) {
    __atomic_fetch_or(&gPending, bits, __ATOMIC_RELEASE);
    thread_wakeup_prim((event_t)(uintptr_t)&gPending, FALSE, THREAD_AWAKENED);
}

// Primary interrupt context (ArmCpu.cpp, before EOI): must not allocate, sleep or log.
// Mirrors Linux qcom_ipcc_irq_fn() (drivers/mailbox/qcom-ipcc.c): read RECV_ID, clear via
// RECV_SIGNAL_CLEAR, classify by client/signal and wake the receive thread.
void ipccPrimaryIrq(void *) {
    if (!gIpcc.va) return;
    __atomic_fetch_add(&gIrqCount, 1u, __ATOMIC_RELAXED);
    uint32_t bits = 0;
    for (;;) {
        const uint32_t id = rd(gIpcc, kIpccRecvId);
        if (id == kIpccNone) break;
        if (id == ipccId(kClientLpass, kSignalSmp2p)) bits |= kEvSmp2p;
        else if (id == ipccId(kClientLpass, kSignalGlinkQmp)) bits |= kEvGlink;
        else if (id == ipccId(kClientAop, kSignalGlinkQmp)) bits |= kEvAop;
        else if (ERHAI_CDSP_VERIFIED && (id == kCdspP2p || id == kCdspGlink)) bits |= kEvCdsp;
        else wr(gIpcc, kIpccRecvDisable, id); // mask unexpected firmware-enabled signal
        wr(gIpcc, kIpccRecvClear, id);
    }
    if (bits) wake(bits);
}

bool glinkRxPending() {
    return gGlinkStarted && gGlink.rx.data && !gGlink.broken &&
           *gGlink.rx.head != *gGlink.rx.tail && *gGlink.rx.head != gLastRxHead;
}

// Fallback hardware check used only when a bounded deadline expires without an interrupt.
uint32_t pollHardware() {
    uint32_t bits = 0;
    if (gDoorbellsOn) {
        for (unsigned n = 0; n < 32; ++n) {
            const uint32_t id = rd(gIpcc, kIpccRecvId);
            if (id == kIpccNone) break;
            wr(gIpcc, kIpccRecvClear, id);
            if (id == ipccId(kClientLpass, kSignalSmp2p)) bits |= kEvSmp2p;
            else if (id == ipccId(kClientLpass, kSignalGlinkQmp)) bits |= kEvGlink;
            else if (id == ipccId(kClientAop, kSignalGlinkQmp)) bits |= kEvAop;
            else if (ERHAI_CDSP_VERIFIED && (id == kCdspP2p || id == kCdspGlink)) bits |= kEvCdsp;
        }
        if (glinkRxPending()) bits |= kEvGlink;
    }
    return bits;
}

// Blocks until IPCC SPI 229 or a client send wakes this thread; ms == 0 waits without a timer
// unless a tracked control command has a pending reply deadline.
uint32_t waitEvents(uint32_t ms) {
    const uint32_t replyLeft = expireAndNextReplyMs(nowMs());
    uint32_t waitMs = ms;
    if (replyLeft != UINT32_MAX && (!waitMs || replyLeft < waitMs)) waitMs = replyLeft;

    uint32_t bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (glinkRxPending()) bits |= kEvGlink;
    if (bits) return bits;

    if (waitMs) {
        uint64_t deadline;
        clock_interval_to_deadline(waitMs, kMillisecondScale, &deadline);
        assert_wait_deadline((event_t)(uintptr_t)&gPending, THREAD_UNINT, deadline);
    } else {
        assert_wait((event_t)(uintptr_t)&gPending, THREAD_UNINT);
    }
    bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (glinkRxPending()) bits |= kEvGlink;
    if (bits) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return bits;
    }
    const wait_result_t r = thread_block(THREAD_CONTINUE_NULL);
    bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (glinkRxPending()) bits |= kEvGlink;
    if (r == THREAD_AWAKENED || bits) {
        __atomic_fetch_add(&gIrqWakeups, 1u, __ATOMIC_RELAXED);
        return bits;
    }
    // Bounded deadline expired without an interrupt: count once, inspect IPCC/GLINK once,
    // and remain interrupt-driven.
    const uint64_t n = __atomic_add_fetch(&gIrqFallbackTimeouts, 1u, __ATOMIC_RELAXED);
    bits = pollHardware();
    if ((n & (n - 1)) == 0)
        say("irq: timeout fallback #%llu (bits %#x irqs %llu wakeups %llu)",
            (unsigned long long)n, bits,
            (unsigned long long)__atomic_load_n(&gIrqCount, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&gIrqWakeups, __ATOMIC_RELAXED));
    expireAndNextReplyMs(nowMs());
    return bits ? bits : (kEvAop | kEvSmp2p | kEvGlink);
}

void ring(uint32_t client, uint32_t signal) {wr(gIpcc, kIpccSend, ipccId(client, signal));}
void kickAop(void *) {ring(kClientAop, kSignalGlinkQmp);}
void kickGlink(void *) {ring(kClientLpass, kSignalGlinkQmp);}
void kickSmp2p() {ring(kClientLpass, kSignalSmp2p);}

// ---- SMEM helpers (allocation under the TCSR hardware mutex) ----
bool lockSmem() {
    // The mutex is held only for the few writes of one allocation by whichever processor has it; it is tried a bounded number of times.
    for (unsigned i = 0; i < 1000; ++i) {
        wr(gMutex, 0, 1);
        if (rd(gMutex, 0) == 1) return true;
        IODelay(10);
    }
    return false;
}
void unlockSmem() {wr(gMutex, 0, 0);}
int allocItemIn(const QcomSmemPartition &part, uint16_t item, uint32_t size) {
    if (!lockSmem()) return -16;
    const int rc = qcom_smem_alloc(&gSmem, &part, item, size);
    unlockSmem();
    return rc == QcomSmemExists ? 0 : rc;
}
volatile uint8_t *itemIn(const QcomSmemPartition &part, uint16_t id, uint32_t *size) {
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_find(&gSmem, &part, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return gSmemW.va + at;
}
int allocItem(uint16_t item, uint32_t size) {return allocItemIn(gPart, item, size);}
volatile uint8_t *item(uint16_t id, uint32_t *size) {return gHavePart ? itemIn(gPart, id, size) : nullptr;}

void readCrashReasonItem(uint16_t itemId, char *out, size_t capacity) {
    QcomSmemPartition global;
    uint32_t at = 0, size = 0;
    out[0] = 0;
    if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) ||
        qcom_smem_find(&gSmem, &global, itemId, &at, &size) || !size)
        return;
    size_t n = 0;
    for (; n < capacity - 1 && n < size; ++n) {const char c = (char)gSmemW.va[at + n]; if (!c) break; out[n] = c >= 32 && c < 127 ? c : '.';}
    out[n] = 0;
}
void readCrashReason(char *out, size_t capacity) {
    readCrashReasonItem(kItemCrash, out, capacity);
}
void noteCrash() {
    char text[80];
    readCrashReason(text, sizeof text);
    if (text[0]) {note("crash: ", text); say("crash reason: %s", text);}
    if (IOLock *lock = clientLock()) {   // the health's own copy (gText is shared with the open: notes)
        IOLockLock(lock);
        strlcpy(gCrash, text, sizeof gCrash);
        IOLockUnlock(lock);
    }
}

// 0, or the window that did not map.
int mapAll() {
    if (!mapWindow(gSmemW, kSmem, kSmemSize)) return 1;
    if (!mapWindow(gMutex, kMutex, 0x1000)) return 2;
    if (!mapWindow(gIpcc, kIpcc, 0x1000)) return 3;
    if (!mapWindow(gAoss, kAoss, 0x1000)) return 4;
    gSmem = {gSmemW.va, (uint32_t)kSmemSize};
    return 0;
}

// What the boot stages left, reads only: the partition we share with the DSP, and whether the DSP runs already.
void findDsp() {
    gHavePart = qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &gPart) == 0;
    volatile uint8_t *in = item(kItemIn, nullptr);
    if (!in) return;
    QcomSmp2p view = {};
    view.in = reinterpret_cast<volatile uint32_t *>(in);
    view.local_pid = 0; view.remote_pid = kRemotePid;
    const int index = qcom_smp2p_check_in(view.in, 0, kRemotePid) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
    if (index >= 0) gSlaveBits = (int32_t)qcom_smp2p_in_value(&view, index);
}

void service(uint32_t bits);
void watchSoccp();

// ---- RPMh proxy votes ----
// Two rails, false when cmd-db lacks either.
bool rails(const char *first, Sm8750CmdDbArc &a, const char *second, Sm8750CmdDbArc &b) {
    uint8_t *db = sm8750CmdDbCopy();
    const bool found = !sm8750_cmd_db_arc(db, first, &a) && !sm8750_cmd_db_arc(db, second, &b);
    sm8750CmdDbFree(db);
    return found;
}
Sm8750CmdDbArc gLcx, gLmx;
bool gVoted;

// Apps RSC DRV-2 writes go through XNU's unified RPMh transport (sm8750_rpmh_write_batch).
int writeBatch(const uint32_t *addresses, const uint32_t *values, unsigned count, const char *why) {
    if (!count || count > 3) return -22;
    sm8750_rpmh_cmd batch[3];
    for (unsigned i = 0; i < count; ++i) batch[i] = {addresses[i], values[i], 1u};
    const int kr = sm8750_rpmh_write_batch(0u, batch, count);
    const int rc = kr == 0 ? 0 : kr == 6 ? -16 : kr == 49 ? -60 : -5;
    say("rsc: %s count %u value0 %u value1 %u via sm8750_rpmh_write_batch rc %d (kr %d)",
        why, count, values[0], count > 1 ? values[1] : 0, rc, kr);
    return rc;
}

int vote(uint32_t lcx, uint32_t lmx, const char *why) {
    const uint32_t addresses[] = {gLcx.addr, gLmx.addr};
    const uint32_t values[] = {lcx, lmx};
    return writeBatch(addresses, values, 2, why);
}

// ---- secure world calls (Sm8750Scm: INTERRUPTED, WAITQ_SLEEP polled, EBUSY) ----
Sm8750Scm gScm;
IOLock *gScmLock;
uint64_t nowUs(void *) {uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000;}
void sleepUs(void *, uint32_t us) {if (us >= 1000) IOSleep(us / 1000); else IODelay(us);}
// The kernel-wide secure-call lock (package/include/Sm8750ScmLock.h, docs/scm-lock.md): Sm8750Gpu's word, imported (Sm8750Power.json
// names Sm8750Gpu as a library). Taken after our own SCM mutex around every yielding request, and once around each image's PAS
// sequence (startImage), so no other kext's secure call runs between init_image and auth_and_reset.
SM8750_SCM_KERNEL_LOCK(gScmShared, Sm8750ScmTagPower, "Sm8750Power");
void scmLock(void *) {IOLockLock(gScmLock); sm8750_scm_kernel_take(&gScmShared);}
void scmUnlock(void *) {sm8750_scm_kernel_give(&gScmShared); IOLockUnlock(gScmLock);}
const Sm8750ScmOps gScmOps = {nullptr, Sm8750ScmSmcInstruction, nowUs, sleepUs, scmLock, scmUnlock, nullptr, nullptr};
// A secure call with a line before it (and a moment for the console) and one after it: a call the secure world does not return from
// leaves the first line last in the log.
template <typename F> bool secure(const char *what, F call) {
    say("smc: %s: calling", what);
    IOSleep(20);
    Sm8750SmcResult r = {};
    const uint64_t t0 = nowUs(nullptr);
    const Sm8750ScmStatus status = call(&r);
    const uint64_t us = nowUs(nullptr) - t0;
    say("smc: %s: %s (status %d, x0 %lld, x1 %#llx, %u SMCs: %u interrupted, %u wait-queue, %u busy; %llu us)", what,
        status == Sm8750ScmOk ? "ok" : "FAILED", (int)status, (long long)r.x0, (unsigned long long)r.x1, r.calls, r.interrupted, r.waitq,
        r.busy, (unsigned long long)us);
    return status == Sm8750ScmOk;
}
bool shutdownPas(uint32_t pas) {
    char what[32];
    snprintf(what, sizeof what, "PAS %u shutdown", pas);
    return secure(what, [&](Sm8750SmcResult *out) {
        return sm8750_dsp_shutdown(&gScm, pas, out);
    });
}

void cleanToPoc(const void *start, size_t length) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

// ---- a firmware image: parsed from its file, metadata handed over, segments written into the carveout ----
struct Image {  // plain data, zero at start: the two live in static storage (a few KiB of header table each, kept off the stack)
    void *file;
    uint64_t size;
    QcomMdtImage mdt;
    IOBufferMemoryDescriptor *meta;
    bool initialized;  // PAS shutdown is valid only after init_image succeeded.
};
Image gDtbImage, gAdspImage;
int fileRead(void *context, uint64_t offset, void *to, size_t length) {return sm8750_fw_read(context, offset, to, length);}
void release(Image &image) {
    if (image.file) sm8750_fw_close(image.file);
    if (image.meta) image.meta->release();
    image.file = nullptr; image.meta = nullptr;
}
int openImage(Image &image, const char *name) {
    image.initialized = false;
    int rc = sm8750_fw_open(name, &image.file, &image.size);
    if (rc) {image.file = nullptr; return rc;}
    rc = qcom_mdt_parse(&image.mdt, image.size, fileRead, image.file);
    return rc ? 1000 - rc : 0;
}
// The metadata (ELF and program headers, then the hash segment) in physically contiguous memory, cleaned to the point of coherency.
int prepareMetadata(Image &image, uint64_t *phys) {
    const uint64_t bytes = qcom_mdt_metadata_size(&image.mdt);
    image.meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, bytes,
                                                                 0xfffffffffffff000ull);
    if (!image.meta || image.meta->prepare() != kIOReturnSuccess) return -12;
    uint8_t *va = static_cast<uint8_t *>(image.meta->getBytesNoCopy());
    if (qcom_mdt_metadata(&image.mdt, fileRead, image.file, va, bytes)) return -5;
    cleanToPoc(va, bytes);
    *phys = image.meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    say("metadata: %llu bytes at %#llx (%s image, cleaned)", (unsigned long long)bytes, (unsigned long long)*phys,
        image.mdt.relocatable ? "a relocatable" : "a fixed");
    return *phys && !(*phys & 0xfff) ? 0 : -14;
}
// Stores of 8 aligned bytes (bytes at the ends), no memcpy/bzero: the copy works on every mapping type and uses no DC ZVA.
void copyOut(volatile uint8_t *to, const uint8_t *from, uint64_t n) {
    while (n && (reinterpret_cast<uintptr_t>(to) & 7)) {*to++ = *from++; --n;}
    for (; n >= 8; n -= 8, to += 8, from += 8) {
        uint64_t v;
        memcpy(&v, from, 8);
        *reinterpret_cast<volatile uint64_t *>(to) = v;
    }
    while (n--) *to++ = *from++;
}
void zeroOut(volatile uint8_t *to, uint64_t n) {
    while (n && (reinterpret_cast<uintptr_t>(to) & 7)) {*to++ = 0; --n;}
    for (; n >= 8; n -= 8, to += 8) *reinterpret_cast<volatile uint64_t *>(to) = 0;
    while (n--) *to++ = 0;
}
int loadSegments(Image &image, uint64_t base, uint64_t size) {
    Window region = {};
    // A relocatable image is mapped only as far as mem_setup declared it (its span), a fixed one as the whole carveout.
    const uint64_t span = image.mdt.relocatable ? qcom_mdt_span(&image.mdt) : size;
    if (span < size) size = span;
    say("carveout %#llx + %#llx: mapping write-combined", (unsigned long long)base, (unsigned long long)size);
    if (!mapWindow(region, base, size, kIOMapWriteCombineCache)) return -12;
    constexpr size_t kChunk = 256 * 1024;
    uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(kChunk));
    int rc = bounce ? 0 : -12;
    unsigned written = 0;
    for (unsigned i = 0; !rc && i < image.mdt.count; ++i) {
        const QcomMdtSegment &s = image.mdt.segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(&image.mdt, i, base, size, &at)) {rc = -7; break;}
        volatile uint8_t *to = region.va + at;
        for (uint64_t done = 0; !rc && done < s.file_size;) {
            const size_t n = s.file_size - done < kChunk ? (size_t)(s.file_size - done) : kChunk;
            if (sm8750_fw_read(image.file, s.file_offset + done, bounce, n)) {rc = -5; break;}
            copyOut(to + done, bounce, n);
            done += n;
        }
        if (!rc && s.memory_size > s.file_size) zeroOut(to + s.file_size, s.memory_size - s.file_size);
        written++;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (bounce) IOFreeData(bounce, kChunk);
    unmap(region);
    say("carveout: %u segments written, unmapped (%d)", written, rc);
    return rc;
}

// One image: metadata, init_image, mem_setup (relocatable images), segments, auth_and_reset, each its own step (firstStep .. +4).
// Returns 0 when started, negative on a failure. startImage holds the secure-call lock across it.
// A negative firstStep is an image outside the DSP's steps (the SoCCP): the same calls, without the step bookkeeping.
void beginOf(int first, int offset, const char *name) {if (first >= 0) begin(first + offset, name);}
void stageOf(int first, int offset) {if (first >= 0) stage(first + offset);}
int startImageHeld(Image &image, const char *name, uint32_t pas, uint64_t base, uint64_t size, int firstStep) {
    char what[64];
    uint64_t phys = 0;
    int rc;
    if (!size || base % 4096 || size % 4096 || qcom_mdt_span(&image.mdt) > size) return -22;
    for (uint64_t off = 0; off < size; off += 4096) {
        if (!pmap_valid_address(base + off)) continue;
        say("refusing firmware write to XNU-managed page %#llx", (unsigned long long)(base + off));
        return -22;
    }
    beginOf(firstStep, 0, name);
    if ((rc = prepareMetadata(image, &phys))) return rc;

    stageOf(firstStep, 0);
    beginOf(firstStep, 1, name);
    snprintf(what, sizeof what, "PAS init_image (%s, PAS %u)", name, pas);
    if (!secure(what, [&](Sm8750SmcResult *r) {return Sm8750ScmPasInitImage(&gScm, pas, phys, r);})) return -1;
    image.initialized = true;
    stageOf(firstStep, 1);
    if (image.mdt.relocatable) {
        beginOf(firstStep, 2, name);
        const uint64_t span = qcom_mdt_span(&image.mdt);
        snprintf(what, sizeof what, "PAS mem_setup (%s, %#llx + %#llx)", name, (unsigned long long)base, (unsigned long long)span);
        if (!secure(what, [&](Sm8750SmcResult *r) {return Sm8750ScmPasMemSetup(&gScm, pas, base, span, r);})) return -2;
        stageOf(firstStep, 2);
    } else {
        if (firstStep >= 0) say("step %d (%s): not needed, a fixed image", firstStep + 2, sm8750_adsp_stage_name(firstStep + 2));
    }
    beginOf(firstStep, 3, name);
    if ((rc = loadSegments(image, base, size))) return rc;
    stageOf(firstStep, 3);
    beginOf(firstStep, 4, name);
    snprintf(what, sizeof what, "PAS auth_and_reset (%s, PAS %u)", name, pas);
    if (!secure(what, [&](Sm8750SmcResult *r) {return Sm8750ScmPasAuthAndReset(&gScm, pas, r);})) return -3;
    stageOf(firstStep, 4);
    return 0;
}
int startImage(Image &image, const char *name, uint32_t pas, uint64_t base, uint64_t size, int firstStep) {
    sm8750_scm_kernel_take(&gScmShared);
    const int rc = startImageHeld(image, name, pas, base, size, firstStep);
    sm8750_scm_kernel_give(&gScmShared);
    return rc;
}

// ---- events ----
uint32_t gSlave;
bool gHandedOver;
uint32_t gSlaveChanges, gHandoverAgain;
void serviceSmp2p() {
    if (!gP2p.in) {
        if (volatile uint8_t *in = item(kItemIn, nullptr)) gP2p.in = reinterpret_cast<volatile uint32_t *>(in);
        else return;
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&gP2p, "slave-kernel", &value, &changed)) kickSmp2p();
    // The piano ADSP raises handover again after every power collapse (kernel.md §2.5, K:9adeb3213d24), so the bits may change often:
    // the first 16 changes are logged, then every 64th; fatal and ready changes always are (below).
    if (value != gSlave && (++gSlaveChanges <= 16 || gSlaveChanges % 64 == 0)) say("slave-kernel bits %#x (change %u)", value, gSlaveChanges);
    gSlave = value;
    gSlaveBits = (int32_t)value;
    if ((changed & value & kFatal)) {
        erhai_adsp_charger_transport_lost();
        // Every DSP crash puts the charger back on its defaults (Ubuntu #3: a sensor-framework loop restarted the ADSP about 8
        // times a minute; natively nothing serves the sensors' files). Nothing here restarts it: the count and the reason are logged.
        gRestarts = gRestarts + 1;
        say("the DSP reports a FATAL error (%u since the start)", gRestarts);
        noteCrash();
    }
    if ((changed & ~value & kReady) && gStage >= Sm8750AdspReady) say("the DSP is no longer ready (slave-kernel %#x)", value);
    if ((changed & value & kHandover) && gHandedOver && ++gHandoverAgain <= 3)
        say("handover raised again (%u; a DSP power collapse): ignored, it is one-shot per DSP boot", gHandoverAgain);
    if ((value & kHandover) && !gHandedOver) {
        gHandedOver = true;
        sm8750_rpmh_adsp_handover();
        say("handover: the DSP holds its own votes now");
        if (gVoted) {vote(0, 0, "proxy votes off at handover"); gVoted = false;}
    }
}
void logReplyExpiredDiag(uint32_t opcode, uint32_t token, uint32_t port) {
    static unsigned logged;
    if (logged >= 8) return;
    ++logged;
    serviceSmp2p();
    char crash[80];
    readCrashReason(crash, sizeof crash);
    const uint32_t txH = gGlink.tx.head ? *gGlink.tx.head : 0xffffffffu;
    const uint32_t txT = gGlink.tx.tail ? *gGlink.tx.tail : 0xffffffffu;
    const uint32_t rxH = gGlink.rx.head ? *gGlink.rx.head : 0xffffffffu;
    const uint32_t rxT = gGlink.rx.tail ? *gGlink.rx.tail : 0xffffffffu;
    say("ADSP reply timeout #%u: op=%#x tok=%u port=%#x slave=%#x tx=%u/%u rx=%u/%u broken=%u crash=\"%s\"",
        logged, opcode, token, port, gSlave, txH, txT, rxH, rxT, gGlink.broken, crash);
}

void applyClients();
void pumpSends();
uint32_t gUnknownSeen, gReturnsSeen, gReturnRetrySeen, gReturnLogs;
bool gReturnsLogged, gReturnRecoveryLogged;
void serviceGlink() {
    if (!gGlinkStarted) return;
    if (!gGlink.rx.data) {
        uint32_t size = 0;
        if (volatile uint8_t *rx = item(kItemGlinkRx, &size)) {
            qcom_glink_set_rx(&gGlink, rx, size);
            say("GLINK: the DSP's FIFO is there (%u bytes)", size);
        }
    }
    const bool agreed = gGlink.version_agreed;
    qcom_glink_poll(&gGlink);
    if (gGlink.rx.head) gLastRxHead = *gGlink.rx.head;
    if ((gGlink.broken != 0) != (gLinkTrack.broken != 0)) {
        adsp_link_broken(&gLinkTrack, gGlink.broken != 0);
        linkChanged();
        if (gGlink.broken) {
            erhai_adsp_charger_transport_lost();
            say("GLINK: the transport is broken (link generation %u)", gLinkTrack.generation);
        }
    }
    pumpSends();
    const uint32_t retired = gGlink.done_retried + gGlink.reply_retried;
    const uint32_t returns = gGlink.done_deferred + gGlink.reply_deferred + retired;
    const bool changed = returns != gReturnsSeen || gGlink.retry_pending != gReturnRetrySeen;
    if (!gReturnsLogged || (changed && (gReturnLogs < 8 || !(returns & 63u))) || (!gReturnRecoveryLogged && retired)) {
        say("GLINK returns: done %u deferred/%u retired, replies %u/%u, tx-full %u, retry %u [sens-ab2:rx-return-debt]",
            gGlink.done_deferred, gGlink.done_retried, gGlink.reply_deferred, gGlink.reply_retried, gGlink.tx_blocked,
            gGlink.retry_pending);
        gReturnsLogged = true; gReturnsSeen = returns; gReturnRetrySeen = gGlink.retry_pending;
        if (retired) gReturnRecoveryLogged = true;
        ++gReturnLogs;
    }
    if (!agreed && gGlink.version_agreed) say("GLINK: version agreed (features %#x)", gGlink.features);
    if (gGlink.unknown_opens != gUnknownSeen) {
        gUnknownSeen = gGlink.unknown_opens;
        if (strncmp(gText, "crash: ", 7)) note("open: ", gGlink.unknown_names);
    }
    if (gGlink.version_agreed && gStage >= Sm8750AdspReady && gStage < Sm8750AdspGlink) stage(Sm8750AdspGlink);
    uint32_t up = 0;
    for (unsigned i = 0; i < gClientCount; ++i) if (gClients[i].glink && gClients[i].glink->up) up |= 1u << i;
    if (up && gStage >= Sm8750AdspGlink && gStage < Sm8750AdspChannelUp) stage(Sm8750AdspChannelUp);
}
void service(uint32_t bits) {
    if (bits & kEvCdsp) serviceCompute();
    if ((bits & kEvAop) && gQmp.ram) qcom_qmp_step(&gQmp);
    if (bits & (kEvSmp2p | kEvGlink | kEvSend)) {serviceSmp2p(); watchSoccp();}
    if (bits & (kEvGlink | kEvSend)) {applyClients(); serviceGlink();}
    sm8750_qrtr_poll();   // server changes a client's open asked for (Sm8750Qrtr.c)
}
// Runs events until done() holds or ms pass; returns done().
template <typename F> bool waitUntil(uint32_t ms, F done) {
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!done()) {
        const uint64_t now = mach_absolute_time();
        if (now >= deadline) return done();
        uint64_t left = 0;
        absolutetime_to_nanoseconds(deadline - now, &left);
        service(waitEvents((uint32_t)(left / 1000000) + 1));
    }
    return true;
}

// ---- client glue (DSP thread side) ----
// No lock is held across these: a client's callback may queue sends (gClientLock, taken and dropped inside) and nothing else waits.
void timed(uint64_t since, const char *name) {
    const uint64_t ms = nowMs() - since;
    if (ms > kSlowCallbackMs) sm8750_adsp_slow_callback(name, (uint32_t)ms);
}
void clientState(void *context, QcomGlinkChannel *, int up) {
    Sm8750AdspChannel *c = static_cast<Sm8750AdspChannel *>(context);
    if (!up) for (auto &r : gReplyWait) if (r.channel == c) r.channel = nullptr;
    adsp_link_channel(&gLinkTrack, (unsigned)(c - gClients), up);
    linkChanged();
    say("channel %s %s%s", c->name, up ? "up" : "down", up ? "" : " (link generation moves)");
    if (c->client.state) {
        const uint64_t t = nowMs();
        c->client.state(c->context, up);
        timed(t, c->name);
    }
}
void clientReceive(void *context, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    Sm8750AdspChannel *c = static_cast<Sm8750AdspChannel *>(context);
    replyReceived(c, data, length);
    if (c->client.receive) {
        const uint64_t t = nowMs();
        c->client.receive(c->context, data, length);
        timed(t, c->name);
    }
}
void applyClients() {
    if (!gGlinkStarted) return;
    const QcomGlinkClient glue = {clientState, clientReceive};
    IOLockLock(gClientLock);
    for (unsigned i = 0; i < gClientCount; ++i) {
        Sm8750AdspChannel &c = gClients[i];
        if (!c.glink) c.glink = qcom_glink_channel(&gGlink, c.name, c.intent_size, c.intent_count, c.storage, &glue, &c, c.initiator);
    }
    IOLockUnlock(gClientLock);
}
// One message per channel per round, so a busy channel (a client's) never holds the charger's behind it in the shared FIFO.
void pumpSends() {
    uint32_t blocked = 0;
    for (bool progress = true; progress;) {
        progress = false;
        for (unsigned i = 0; i < gClientCount; ++i) {
            Sm8750AdspChannel &c = gClients[i];
            if ((blocked >> i) & 1 || !c.glink || !c.glink->up) continue;
            IOLockLock(gClientLock);
            Message *m = c.count ? &c.queue[c.head] : nullptr;
            IOLockUnlock(gClientLock);
            if (!m) continue;
            // Only this thread takes messages off the queue, so m stays valid while the lock is dropped for the send.
            const int rc = qcom_glink_send(&gGlink, c.glink, m->data, m->length);
            if (!firstSpfPublished && isSpfQuery(&c, m->data, m->length)) {
                unsigned valid = 0, fit = 0;
                for (const auto &intent : c.glink->remote) {
                    valid += intent.valid;
                    fit += intent.valid && !intent.busy && intent.size >= m->length;
                }
                const unsigned asked = c.glink->intent_asked;
                if (!spfTxEvents || rc != spfLastResult || valid != spfLastValid || fit != spfLastFit || asked != spfLastAsked) {
                    if (spfTxEvents < 8 || rc == QcomGlinkOk)
                        say("SPF GLINK send rc %d token %u remote-valid %u free-fit-after-send %u intent-asked %u",
                            rc, replyWord(m->data + 16), valid, fit, asked);
                    ++spfTxEvents;
                    spfLastResult = rc; spfLastValid = valid; spfLastFit = fit; spfLastAsked = asked;
                }
                firstSpfPublished = rc == QcomGlinkOk;
            }
            if (rc != QcomGlinkOk) {blocked |= 1u << i; continue;}
            replySent(&c, m->data, m->length);
            IOLockLock(gClientLock);
            c.head = (c.head + 1) % kQueue;
            c.count--;
            IOLockUnlock(gClientLock);
            progress = true;
        }
    }
}

// ---- the bring-up ----
bool enableDoorbells() {
    const uint32_t enable[3] = {ipccId(kClientLpass, kSignalSmp2p), ipccId(kClientLpass, kSignalGlinkQmp), ipccId(kClientAop, kSignalGlinkQmp)};
    // Mirror Linux qcom_ipcc_probe(): disable clear-on-read so clears are explicit via RECV_SIGNAL_CLEAR.
    const uint32_t cfg = rd(gIpcc, kIpccConfig);
    if (cfg & kIpccClearOnRecvRd) wr(gIpcc, kIpccConfig, cfg & ~kIpccClearOnRecvRd);
    // Mask our signals and drain any stale boot-era pending doorbells before attaching level-high SPI 229.
    for (unsigned i = 0; i < 3; ++i) wr(gIpcc, kIpccRecvDisable, enable[i]);
    for (unsigned n = 0; n < 32; ++n) {
        const uint32_t id = rd(gIpcc, kIpccRecvId);
        if (id == kIpccNone) break;
        if (id != enable[0] && id != enable[1] && id != enable[2]) wr(gIpcc, kIpccRecvDisable, id);
        wr(gIpcc, kIpccRecvClear, id);
    }
    uint32_t readback = 0;
    uint64_t router = 0;
    const IOReturn rc = armcpu_spi_attach(kIpccIntid, false, ipccPrimaryIrq, nullptr, &readback, &router);
    // Group 1 (bit 0), enabled (bit 1), level-triggered (bit 2 == 0).
    if (rc != kIOReturnSuccess || (readback & 0x7u) != 0x3u) {
        if (rc == kIOReturnSuccess) armcpu_spi_set_enabled(kIpccIntid, false);
        say("irq: SPI %u (INTID %u) attach failed rc %#x readback %#x", kIpccSpi, kIpccIntid, unsigned(rc), readback);
        erhai_adsp_publish_irq(false, kIpccSpi);
        return false;
    }
    for (unsigned i = 0; i < 3; ++i) wr(gIpcc, kIpccRecvEnable, enable[i]);
    gDoorbellsOn = true;
    erhai_adsp_publish_irq(true, kIpccSpi);
    return true;
}

// name: the image that did not open.
int openPair(Image &dtb, Image &adsp, const char *&name) {
    int rc = openImage(dtb, name = "adsp_dtb");
    if (rc) return rc;
    if ((rc = openImage(adsp, name = "adsp"))) release(dtb);
    return rc;
}
// Shared FAT and IPCC stay on the ADSP worker. Board verification must
// cover XO, interconnect and global-sync before enabling this path.
struct CdspOwner {
    Image dtb, main;
    QcomSmemPartition part;
    bool enabled, loadState, auxActive, xoVoted, co0Voted;
    uint32_t votes[3];
    bool preserve[3];
    unsigned held;
    uint32_t xoAddr, co0Addr;
    template<class Done> void wait(uint32_t ms, Done done) {waitUntil(ms, done);}
    bool sleeping() {return __atomic_load_n(&gComputePower, __ATOMIC_ACQUIRE) == ComputeStopping;}
    bool available() {
        return gQmp.state == QcomQmpOpen &&
               !qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, ERHAI_CDSP_REMOTE_PID, &part);
    }
    bool open() {
        if (openImage(dtb, "cdsp_dtb")) return false;
        if (openImage(main, "cdsp")) {release(dtb); return false;}
        return true;
    }
    void close() {release(dtb); release(main);}
    bool powerMessage(bool on) {
        if (qcom_qmp_send(&gQmp, on ? "{class: image, res: load_state, name: cdsp, val: on}" :
                                    "{class: image, res: load_state, name: cdsp, val: off}") != QcomQmpSending) return false;
        loadState = on;
        // Same AOSS timeout as the ADSP load_state transaction.
        if (waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen;})) return true;
        qcom_qmp_abandon(&gQmp);
        return false;
    }
    bool acquire() {
        if (!powerMessage(true)) return false;
        // qcom_q6v5_pas.c:152-174 requests the highest performance state.
        // Resolve ARC levels from cmd-db as soccpProxy does, never raw votes.
        uint8_t *db = sm8750CmdDbCopy();
        bool ok = db != nullptr;
        for (const auto &rail : Sm8750Cdsp::kProxyRails) {
            Sm8750CmdDbArc arc{};
            if (!ok || sm8750_cmd_db_arc(db, rail.name, &arc) || !arc.addr || arc.count < 2u) {
                ok = false;
                break;
            }
            const uint32_t level = arc.count - 1u;
            if (sm8750_rpmh_proxy_arc(ERHAI_CDSP_PAS, arc.addr, level)) {
                ok = false;
                break;
            }
            votes[held] = arc.addr;
            preserve[held] = rail.preserveOnDrop;
            ++held;
        }
        sm8750CmdDbFree(db);
        return ok;
    }
    void assignGlobalSync() {
        // Linux qcom_q6v5_pas.c sm8650_cdsp_resource: region_assign_shared=true on
        // memory-region[2] (global-sync@82600000 + 0x100000) to HLOS | VMID_CDSP (0x1e).
        auto *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
            4096, 0xfffffffffffff000ull);
        if (!desc || desc->prepare() != kIOReturnSuccess) {
            if (desc) desc->release();
            say("CDSP global-sync assign skipped: DMA alloc failed");
            return;
        }
        auto *buf = static_cast<Sm8750DspAssignMemBuf *>(desc->getBytesNoCopy());
        bzero(buf, 4096);
        const uint64_t phys = desc->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
        if (phys && !(phys & 0xfff)) {
            sm8750_dsp_prepare_assign_shared(buf, phys, ERHAI_CDSP_SHARED_BASE, ERHAI_CDSP_SHARED_SIZE,
                                             Sm8750Cdsp::kVmidHlos, Sm8750Cdsp::kVmidCdsp, Sm8750Cdsp::kPermRw);
            cleanToPoc(buf, sizeof(*buf));
            sm8750_scm_kernel_take(&gScmShared);
            (void)secure("MP assign (CDSP global-sync)", [&](Sm8750SmcResult *out) {
                return sm8750_dsp_assign_shared(&gScm, phys, out);
            });
            sm8750_scm_kernel_give(&gScmShared);
        }
        desc->release();
    }
    bool acquireAux() {
        // DT clocks=["xo"] (xo.lvl) + interconnects=[nsp_noc MASTER_CDSP_PROC -> mc_virt SLAVE_EBI1] (BCM CO0)
        // + global-sync shared VMID assignment.
        uint8_t *db = sm8750CmdDbCopy();
        bool ok = db != nullptr;
        Sm8750CmdDbArc xo{};
        Sm8750CmdDbBcm co0{};
        uint32_t xoLevel = 0;
        if (ok && !sm8750_cmd_db_arc(db, Sm8750Cdsp::kAuxClockName, &xo) && xo.addr && xo.count >= 2u) {
            xoLevel = xo.count - 1u;
            if (sm8750_rpmh_proxy_arc(ERHAI_CDSP_PAS, xo.addr, xoLevel)) ok = false;
            else { xoAddr = xo.addr; xoVoted = true; }
        } else {
            ok = false;
        }
        if (ok && !sm8750_cmd_db_bcm(db, Sm8750Cdsp::kAuxBcmName, &co0) && co0.addr && (co0.addr >> 16) == 5u) {
            const uint32_t bcmOn = Sm8750Cdsp::kAuxBcmOn;
            if (writeBatch(&co0.addr, &bcmOn, 1u, "CDSP CO0 on")) ok = false;
            else { co0Addr = co0.addr; co0Voted = true; }
        } else {
            ok = false;
        }
        sm8750CmdDbFree(db);
        if (ok) {
            say("CDSP aux acquired: xo.lvl %#x level %u, CO0 %#x word %#x",
                xoAddr, xoLevel, co0Addr, Sm8750Cdsp::kAuxBcmOn);
            assignGlobalSync();
            auxActive = true;
        } else {
            say("CDSP aux acquire failed (xo=%#x voted=%u co0=%#x voted=%u)", xoAddr, xoVoted, co0Addr, co0Voted);
        }
        return ok;
    }
    bool dropAux() {
        bool ok = true;
        if (co0Voted && co0Addr) {
            const uint32_t bcmOff = Sm8750Cdsp::kAuxBcmOff;
            if (writeBatch(&co0Addr, &bcmOff, 1u, "CDSP CO0 off")) ok = false;
            else co0Voted = false;
        }
        if (xoVoted && xoAddr) {
            // Releases only voter ERHAI_CDSP_PAS; XNU's own xo.lvl=3 stays active.
            if (sm8750_rpmh_proxy_arc(ERHAI_CDSP_PAS, xoAddr, 0)) ok = false;
            else xoVoted = false;
        }
        if (ok) auxActive = false;
        return ok;
    }
    bool drop() {
        bool ok = true;
        for (unsigned i = held; i; --i) {
            // Never zero global shared rails (mxc.lvl) on handover or teardown,
            // protecting concurrent VPU/Camera/Display consumers on DRV-2.
            if (preserve[i-1]) continue;
            if (sm8750_rpmh_proxy_arc(ERHAI_CDSP_PAS, votes[i-1], 0)) ok = false;
        }
        if (ok) held = 0;
        return ok;
    }
    bool unload() {return !loadState || powerMessage(false);}
    bool start(Image &fw, Sm8750Cdsp::Region r, bool &owned) {
        int rc = startImage(fw, r.pas == ERHAI_CDSP_PAS ? "CDSP" : "CDSP DTB", r.pas, r.base, r.size, -1);
        owned = fw.initialized;
        return !rc && owned;
    }
    bool shutdown(uint32_t pas) {return shutdownPas(pas);}
    void kick() {ring(ERHAI_CDSP_IPCC_CLIENT, ERHAI_CDSP_SMP2P_SIGNAL);}
    static void bell(void *) {ring(ERHAI_CDSP_IPCC_CLIENT, ERHAI_CDSP_GLINK_SIGNAL);}
    void mask() {
        if (!enabled) return;
        wr(gIpcc, kIpccRecvDisable, kCdspP2p);
        wr(gIpcc, kIpccRecvDisable, kCdspGlink);
        enabled = false;
    }
    volatile uint32_t *words(uint16_t id, uint32_t expected) {
        uint32_t bytes = 0;
        auto *data = itemIn(part, id, &bytes);
        if (!data || bytes < expected || (uintptr_t(data) & 3)) return nullptr;
        return reinterpret_cast<volatile uint32_t *>(data);
    }
    volatile uint32_t *inbound() {
        uint32_t bytes = 0;
        auto *data = itemIn(part, ERHAI_CDSP_SMP2P_IN, &bytes);
        if (!data || bytes < 20u || (uintptr_t(data) & 3)) return nullptr;
        auto *w = reinterpret_cast<volatile uint32_t *>(data);
        // After SSR PAS shutdown, ERHAI_CDSP_SMP2P_IN is zeroed until the rebuilt
        // CDSP firmware writes QCOM_SMP2P_MAGIC; treat a cleared item as absent.
        if (w[0] == 0u) return nullptr;
        const uint32_t total = w[3] & 0xffffu;
        if (total > QCOM_SMP2P_MAX_ENTRIES || 20u + 20u * total > bytes) return nullptr;
        return w;
    }
    bool prepare(QcomSmp2p &signals) {
        QcomSmp2p previous = {};
        previous.in = inbound();
        if (previous.in) {
            if (qcom_smp2p_check_in(previous.in, QCOM_SMEM_HOST_APPS, ERHAI_CDSP_REMOTE_PID)) {
                say("CDSP prepare failed: stale/corrupt SMP2P inbound header (magic=%#x)", previous.in[0]);
                return false;
            }
            int index = qcom_smp2p_find_in(&previous, "slave-kernel");
            if (index >= 0 && qcom_smp2p_in_value(&previous, index)) {
                say("CDSP prepare failed: slave-kernel still non-zero (%#x)", qcom_smp2p_in_value(&previous, index));
                return false;
            }
        }
        if (allocItemIn(part, ERHAI_CDSP_SMP2P_OUT, QCOM_SMP2P_ITEM_BYTES)) {
            say("CDSP prepare failed: alloc SMP2P_OUT");
            return false;
        }
        auto *out = words(ERHAI_CDSP_SMP2P_OUT, QCOM_SMP2P_ITEM_BYTES);
        if (!out) {
            say("CDSP prepare failed: map SMP2P_OUT");
            return false;
        }
        qcom_smp2p_init_out(&signals, out, QCOM_SMEM_HOST_APPS, ERHAI_CDSP_REMOTE_PID);
        if (qcom_smp2p_add_entry(&signals, "master-kernel") < 0) {
            say("CDSP prepare failed: add master-kernel entry");
            return false;
        }
        enabled = true;
        wr(gIpcc, kIpccRecvEnable, kCdspP2p);
        wr(gIpcc, kIpccRecvEnable, kCdspGlink);
        kick();
        return true;
    }
    bool connect(QcomGlink &link) {
        // qcom_glink_smem.c:280-306, same descriptor layout as startGlink().
        if (allocItemIn(part, ERHAI_CDSP_GLINK_DESC, 32) || allocItemIn(part, ERHAI_CDSP_GLINK_TX, kGlinkFifo)) return false;
        auto *d = words(ERHAI_CDSP_GLINK_DESC, 32);
        uint32_t bytes = 0;
        auto *tx = itemIn(part, ERHAI_CDSP_GLINK_TX, &bytes);
        if (!d || !tx || bytes < kGlinkFifo || (bytes & 7) || d[0] >= bytes || (d[0] & 7)) return false;
        qcom_glink_init(&link, {d+1, d, tx, bytes},
                        {d+3, d+2, nullptr, 0}, bell, nullptr);
        return true;
    }
    void receive(QcomGlink &link) {
        uint32_t bytes = 0;
        auto *rx = itemIn(part, ERHAI_CDSP_GLINK_RX, &bytes);
        if (rx && bytes && !(bytes & 7)) qcom_glink_set_rx(&link, rx, bytes);
    }
};
constexpr uint32_t kCdspRxIntentSize = 256u;
constexpr uint32_t kCdspRxIntentCount = 16u;
constexpr uint32_t kCdspTxDepth = 32u;
constexpr uint32_t kCdspTxMaxBytes = 64u;
struct CdspTxSlot {
    uint32_t bytes;
    uint8_t data[kCdspTxMaxBytes];
};
IOLock *gCdspTxLock = nullptr;
IOLock *gCdspPolicyLock = nullptr;
IOLock *gCdspSsrLock = nullptr;
CdspTxSlot gCdspTxQueue[kCdspTxDepth]{};
uint32_t gCdspTxHead = 0, gCdspTxCount = 0;
using CdspRxCallback = void (*)(uint64_t generation, const uint8_t *data, uint32_t bytes);
CdspRxCallback gCdspRxCb = nullptr;
using CdspSsrFaultCb = void (*)(uint64_t faultGen);
using CdspSsrRebuiltCb = void (*)(uint64_t newGen);
CdspSsrFaultCb gCdspSsrFaultCb = nullptr;
CdspSsrRebuiltCb gCdspSsrRebuiltCb = nullptr;
uint32_t gCdspSsrReq = 0;
uint32_t gCdspSsrDone = 0;
int gCdspSsrRc = 0;
uint64_t gCdspSsrNewGen = 0;
uint32_t gCdspSsrRestarts = 0;
uint32_t gCdspSsrOnline = 0;
uint32_t gCdspSsrPhase = 0;

struct CdspPolicyVoteOps {
    bool ready = false;
    uint32_t cxAddr = 0, nspAddr = 0, co0Addr = 0;
    uint32_t cxLevels[4]{};
    uint32_t nspLevels[4]{};

    bool ensureReady() {
        if (ready) return true;
        uint8_t *db = sm8750CmdDbCopy();
        bool ok = db != nullptr;
        Sm8750CmdDbArc cx{}, nsp{};
        Sm8750CmdDbBcm co0{};
        if (ok && !sm8750_cmd_db_arc(db, "cx.lvl", &cx) && cx.addr && cx.count >= 2u &&
            !sm8750_cmd_db_arc(db, "nsp.lvl", &nsp) && nsp.addr && nsp.count >= 2u &&
            !sm8750_cmd_db_bcm(db, Sm8750Cdsp::kAuxBcmName, &co0) && co0.addr && (co0.addr >> 16) == 5u) {
            const uint32_t cxMax = cx.count - 1u;
            const uint32_t nspMax = nsp.count - 1u;
            cxAddr = cx.addr;
            nspAddr = nsp.addr;
            co0Addr = co0.addr;
            cxLevels[0] = 0u;
            cxLevels[1] = 1u;
            cxLevels[2] = (cxMax > 1u) ? (cxMax / 2u) : cxMax;
            cxLevels[3] = cxMax;
            nspLevels[0] = 0u;
            nspLevels[1] = 1u;
            nspLevels[2] = (nspMax > 1u) ? (nspMax / 2u) : nspMax;
            nspLevels[3] = nspMax;
            ready = true;
        }
        sm8750CmdDbFree(db);
        return ready;
    }

    bool voteRail(const char *rail, uint32_t level) {
        if (!rail || level > Sm8750CdspPowerPolicy::PerfTurbo) return false;
        if (!strcmp(rail, "mxc.lvl")) return false; // shared rail: never touched by policy
        if (!ensureReady()) return false;
        if (!strcmp(rail, "cx.lvl")) {
            const int rc = sm8750_rpmh_proxy_arc(ERHAI_CDSP_PAS, cxAddr, cxLevels[level]);
            say("CDSP policy rail cx.lvl -> lvl=%u (arc=%u) rc=%d", level, cxLevels[level], rc);
            return rc == 0;
        }
        if (!strcmp(rail, "nsp.lvl")) {
            const int rc = sm8750_rpmh_proxy_arc(ERHAI_CDSP_PAS, nspAddr, nspLevels[level]);
            say("CDSP policy rail nsp.lvl -> lvl=%u (arc=%u) rc=%d", level, nspLevels[level], rc);
            return rc == 0;
        }
        return false;
    }

    bool voteInterconnect(uint32_t level) {
        if (!ensureReady()) return false;
        const uint32_t word = level ? Sm8750Cdsp::kAuxBcmOn : Sm8750Cdsp::kAuxBcmOff;
        return writeBatch(&co0Addr, &word, 1u, level ? "CDSP policy CO0 on" : "CDSP policy CO0 off") == 0;
    }
};

struct CdspSession {
    Sm8750Cdsp edge;
    Sm8750CdspSsr ssr;
    Sm8750CdspPowerPolicy policy;
    CdspPolicyVoteOps voteOps;
    CdspOwner owner;
    alignas(8) uint8_t rxIntents[kCdspRxIntentCount * kCdspRxIntentSize];
};
CdspSession *gCompute;

void tickComputeIdle() {
    if (!gCompute || !gCdspPolicyLock) return;
    IOLockLock(gCdspPolicyLock);
    const auto before = gCompute->policy.state;
    const uint32_t beforeLvl = gCompute->policy.heldNspLevel;
    gCompute->policy.tickIdle(gCompute->voteOps, nowMs());
    const auto after = gCompute->policy.state;
    const uint32_t afterLvl = gCompute->policy.heldNspLevel;
    const bool zeroVotes = gCompute->policy.hasZeroResidualVotes();
    IOLockUnlock(gCdspPolicyLock);
    if (before != after || beforeLvl != afterLvl) {
        say("CDSP policy idle transition state %u -> %u nsp %u -> %u zeroVotes=%u",
            unsigned(before), unsigned(after), beforeLvl, afterLvl, zeroVotes ? 1u : 0u);
    }
}

bool computeNeedsIdleTick() {
    if (!gCompute || !gCdspPolicyLock) return false;
    IOLockLock(gCdspPolicyLock);
    const bool need = (gCompute->policy.state == Sm8750CdspPowerPolicy::Active) &&
                      (gCompute->policy.inflightInvokes == 0u) &&
                      (gCompute->policy.heldNspLevel > 0u || gCompute->policy.activeSessions == 0u);
    IOLockUnlock(gCdspPolicyLock);
    return need;
}
uint32_t gComputeDemand;

void cdspGlinkReceive(void *context, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    auto *sess = static_cast<CdspSession *>(context);
    auto cb = __atomic_load_n(&gCdspRxCb, __ATOMIC_ACQUIRE);
    if (cb && sess && data && length) cb(sess->edge.generation, data, length);
}

void publishComputeState(const Sm8750Cdsp &edge) {
    erhai_cdsp_publish_status(unsigned(edge.state), edge.generation, edge.handed,
                              edge.link.version_agreed != 0, edge.channel && edge.channel->up);
}
void drainComputeTx(Sm8750Cdsp &edge) {
    if (!gCdspTxLock || edge.state != Sm8750Cdsp::Online) return;
    for (;;) {
        CdspTxSlot msg{};
        IOLockLock(gCdspTxLock);
        if (!gCdspTxCount) {
            IOLockUnlock(gCdspTxLock);
            return;
        }
        msg = gCdspTxQueue[gCdspTxHead];
        IOLockUnlock(gCdspTxLock);
        const int rc = edge.send(msg.data, msg.bytes);
        if (rc == QcomGlinkAgain) {
            (void)qcom_glink_poll(&edge.link);
            return;
        }
        IOLockLock(gCdspTxLock);
        if (gCdspTxCount) {
            gCdspTxHead = (gCdspTxHead + 1u) % kCdspTxDepth;
            --gCdspTxCount;
        }
        IOLockUnlock(gCdspTxLock);
        if (rc != QcomGlinkOk) say("CDSP GLINK send rc=%d (%u bytes)", rc, msg.bytes);
        (void)qcom_glink_poll(&edge.link);
    }
}
void serviceCompute() {
    if (!gCompute) return;
    auto &edge = gCompute->edge;
    auto &ssr = gCompute->ssr;
    auto before = edge.state;
    edge.service(gCompute->owner);
    if (before != edge.state) {
        if (edge.state == Sm8750Cdsp::Online) {
            ssr.markOnline(edge.generation);
            if (gCdspPolicyLock) {
                IOLockLock(gCdspPolicyLock);
                gCompute->policy.start(nowMs());
                IOLockUnlock(gCdspPolicyLock);
            }
        } else if (before == Sm8750Cdsp::Online && (edge.state == Sm8750Cdsp::Fault || edge.state == Sm8750Cdsp::Quarantined)) {
            auto faultCb = __atomic_load_n(&gCdspSsrFaultCb, __ATOMIC_ACQUIRE);
            ssr.trip(Sm8750CdspSsr::ReasonSmp2pFatal, nowMs(), [&](uint64_t faultGen) {
                if (faultCb) faultCb(faultGen);
            });
        }
        publishComputeState(edge);
        say("CDSP state %u -> %u gen %llu ssr %u handover %u GLINK version agreed %u channel up %u",
            unsigned(before), unsigned(edge.state), (unsigned long long)edge.generation, unsigned(ssr.phase),
            edge.handed, edge.link.version_agreed, edge.channel && edge.channel->up);
    }
    drainComputeTx(edge);
}
void startCompute() {
    unsigned request = 0;
    if (!PE_parse_boot_argn("sm8750-cdsp", &request, sizeof request) ||
        (request != Sm8750Cdsp::BringupBootTime && request != Sm8750Cdsp::BringupOnDemand)) return;
    const bool demanded = __atomic_load_n(&gComputeDemand, __ATOMIC_ACQUIRE) != 0;
    if (!ERHAI_CDSP_VERIFIED) {
        say("CDSP blocked: unverified live DT, power ownership and modem");
        return;
    }
    if (!Sm8750Cdsp::shouldStart(static_cast<Sm8750Cdsp::BringupMode>(request), demanded, ERHAI_CDSP_VERIFIED)) {
        say("CDSP deferred: on-demand mode awaiting FastRPC client");
        return;
    }
    if (gCompute) {
        // Only an acknowledged shutdown with both PAS owners released may rearm.
        if (!gCompute->edge.rearm()) return;
        bzero(&gCompute->owner, sizeof gCompute->owner);
    } else {
        gCompute = static_cast<CdspSession *>(IOMallocZeroData(sizeof(CdspSession)));
        if (gCompute) {
            gCompute->ssr = Sm8750CdspSsr{};
            gCompute->policy = Sm8750CdspPowerPolicy{};
        }
    }
    if (!gCompute) return;
    auto &edge = gCompute->edge;
    auto &owner = gCompute->owner;
    if (!gCdspTxLock) gCdspTxLock = IOLockAlloc();
    if (!gCdspPolicyLock) gCdspPolicyLock = IOLockAlloc();
    edge.rxStorage = gCompute->rxIntents;
    edge.rxIntentSize = kCdspRxIntentSize;
    edge.rxIntentCount = kCdspRxIntentCount;
    edge.rxClient = {nullptr, cdspGlinkReceive};
    edge.rxContext = gCompute;
    say("CDSP bringup starting (mode %u, PAS %u->%u)", request, ERHAI_CDSP_DTB_PAS, ERHAI_CDSP_PAS);
    if (!edge.boot(owner, ERHAI_CDSP_VERIFIED)) {
        publishComputeState(edge);
        say("CDSP boot failed in state %u (avail=%u ownDtb=%u ownImg=%u proxy=%u)",
            unsigned(edge.state), owner.available(), edge.ownDtb, edge.ownImage, edge.proxy);
        return;
    }
    edge.handshake(owner);
    if (edge.state == Sm8750Cdsp::Online) {
        gCompute->ssr.markOnline(edge.generation);
        if (gCdspPolicyLock) {
            IOLockLock(gCdspPolicyLock);
            gCompute->policy.start(nowMs());
            IOLockUnlock(gCdspPolicyLock);
        }
    }
    publishComputeState(edge);
    uint32_t inBytes = 0, rxBytes = 0;
    auto *rawIn = itemIn(owner.part, ERHAI_CDSP_SMP2P_IN, &inBytes);
    (void)itemIn(owner.part, ERHAI_CDSP_GLINK_RX, &rxBytes);
    const uint32_t inMagic = (rawIn && inBytes >= 4u) ? *reinterpret_cast<volatile uint32_t *>(rawIn) : 0u;
    const int slaveIdx = edge.signals.in ? qcom_smp2p_find_in(&edge.signals, "slave-kernel") : -1;
    const uint32_t slaveVal = slaveIdx >= 0 ? qcom_smp2p_in_value(&edge.signals, slaveIdx) : 0u;
    char cdspCrash[80] = {};
    if (edge.state != Sm8750Cdsp::Online) readCrashReasonItem(Sm8750Cdsp::kCrashReasonSmemItem, cdspCrash, sizeof cdspCrash);
    say("CDSP handshake ended in state %u gen %llu handover %u GLINK v1 %u channel up %u (smp2pIn=%u magic=%#x slave=%#x glinkRx=%u crash=\"%s\")",
        unsigned(edge.state), (unsigned long long)edge.generation, edge.handed,
        edge.link.version_agreed, edge.channel && edge.channel->up,
        inBytes, inMagic, slaveVal, rxBytes, cdspCrash);
}

void runComputeSsr(Sm8750CdspSsr::Reason reason) {
    if (!gCompute) return;
    auto &edge = gCompute->edge;
    auto &ssr = gCompute->ssr;
    auto &owner = gCompute->owner;
    auto faultCb = __atomic_load_n(&gCdspSsrFaultCb, __ATOMIC_ACQUIRE);
    auto rebuiltCb = __atomic_load_n(&gCdspSsrRebuiltCb, __ATOMIC_ACQUIRE);

    const uint64_t tStart = nowMs();
    const bool tripped = ssr.trip(reason, tStart, [&](uint64_t faultGen) {
        say("CDSP SSR trip: reason=%u faultGen=%llu (blocking new RPCs and draining in-flight)",
            unsigned(reason), (unsigned long long)faultGen);
        if (faultCb) faultCb(faultGen);
        if (gCdspTxLock) {
            IOLockLock(gCdspTxLock);
            gCdspTxHead = 0;
            gCdspTxCount = 0;
            IOLockUnlock(gCdspTxLock);
        }
        if (gCdspPolicyLock) {
            IOLockLock(gCdspPolicyLock);
            (void)gCompute->policy.onSsrStart(gCompute->voteOps);
            IOLockUnlock(gCdspPolicyLock);
        }
    });
    if (!tripped) {
        say("CDSP SSR trip ignored: phase=%u state=%u", unsigned(ssr.phase), unsigned(edge.state));
        return;
    }
    publishComputeState(edge);

    struct LiveSsrClients {
        CdspSession *sess;
        CdspSsrRebuiltCb onRebuiltCb;
        bool readyForPasShutdown(uint64_t) { return true; }
        bool onRemoteStopped(uint64_t faultGen) {
            say("CDSP SSR PAS 18->37 shutdown complete (faultGen=%llu, mxc.lvl preserved); resetting SMEM for rebuild",
                (unsigned long long)faultGen);
            // Reset SMEM SMP2P inbound item & GLINK descriptor while CDSP is powered off
            // so the rebuilt CDSP starts with a clean cold-boot handshake.
            QcomSmemPartition part = {};
            if (!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, ERHAI_CDSP_REMOTE_PID, &part)) {
                uint32_t inBytes = 0;
                if (auto *inData = itemIn(part, ERHAI_CDSP_SMP2P_IN, &inBytes); inData && inBytes >= 20u) {
                    auto *w = reinterpret_cast<volatile uint32_t *>(inData);
                    for (uint32_t i = 0; i < inBytes / 4u; ++i) w[i] = 0u;
                }
                uint32_t descBytes = 0;
                if (auto *descData = itemIn(part, ERHAI_CDSP_GLINK_DESC, &descBytes); descData && descBytes >= 16u) {
                    auto *d = reinterpret_cast<volatile uint32_t *>(descData);
                    for (uint32_t i = 0; i < descBytes / 4u; ++i) d[i] = 0u;
                }
                __asm__ volatile("dmb oshst" ::: "memory");
            }
            bzero(&sess->owner, sizeof(sess->owner));
            return true;
        }
        void onRebuilt(uint64_t newGen) {
            if (onRebuiltCb) onRebuiltCb(newGen);
        }
    } clients{gCompute, rebuiltCb};

    const bool rebuilt = ssr.step(edge, owner, clients, nowMs(), ERHAI_CDSP_VERIFIED);
    if (!rebuilt) {
        say("CDSP SSR rebuild detail: state=%u avail=%u ownDtb=%u ownImg=%u proxy=%u aux=%u handed=%u v1=%u chUp=%u",
            unsigned(edge.state), owner.available(), edge.ownDtb, edge.ownImage,
            edge.proxy, edge.auxHeld, edge.handed, edge.link.version_agreed,
            edge.channel && edge.channel->up);
    }
    if (gCdspPolicyLock) {
        IOLockLock(gCdspPolicyLock);
        (void)gCompute->policy.onSsrComplete(gCompute->voteOps, rebuilt, nowMs());
        IOLockUnlock(gCdspPolicyLock);
    }
    publishComputeState(edge);
    say("CDSP SSR finished: rebuilt=%u state=%u gen=%llu restarts=%u phase=%u took=%llu ms",
        rebuilt ? 1u : 0u, unsigned(edge.state), (unsigned long long)edge.generation,
        ssr.totalRestarts, unsigned(ssr.phase), (unsigned long long)(nowMs() - tStart));
}

// Only the outer worker loop transitions power. Nested waitUntil calls still
// pump ADSP and IPCC but cannot recursively start or stop compute.
void computePower() {
    if (computeTransition(ComputeRequested, ComputeActive)) startCompute();
    if (__atomic_exchange_n(&gCdspSsrReq, 0u, __ATOMIC_ACQ_REL) != 0u) {
        runComputeSsr(Sm8750CdspSsr::ReasonWatchdog);
        if (gCdspSsrLock) {
            IOLockLock(gCdspSsrLock);
            gCdspSsrNewGen = gCompute ? gCompute->edge.generation : 0u;
            gCdspSsrRestarts = gCompute ? gCompute->ssr.totalRestarts : 0u;
            gCdspSsrOnline = (gCompute && gCompute->edge.state == Sm8750Cdsp::Online) ? 1u : 0u;
            gCdspSsrPhase = gCompute ? unsigned(gCompute->ssr.phase) : 0u;
            gCdspSsrRc = gCdspSsrOnline ? 0 : EIO;
            gCdspSsrDone = 1u;
            IOLockWakeup(gCdspSsrLock, &gCdspSsrDone, false);
            IOLockUnlock(gCdspSsrLock);
        }
    }
    if (__atomic_load_n(&gComputePower, __ATOMIC_ACQUIRE) != ComputeStopping) return;
    if (gCompute) gCompute->edge.suspend(gCompute->owner);
    bool safe = !gCompute || gCompute->edge.state != Sm8750Cdsp::Quarantined;
    __atomic_store_n(&gComputePower, ComputeAsleep, __ATOMIC_RELEASE);
    erhai_cdsp_ack(safe);
}

int openFirmware(Image &dtb, Image &adsp, const char *&name) {
    static const uint32_t pauses[] = {1, 2, 4, 8, 16, 30, 30, 30};
    for (unsigned i = 0;; ++i) {
        const int rc = openPair(dtb, adsp, name);
        if (!rc) return 0;
        if (rc != ENOENT && rc != ENXIO && rc != EIO) return rc;  // found but unusable
        if (i == sizeof pauses / sizeof pauses[0]) return rc;
        if (!i) say("firmware not readable yet (%s: %d); trying again for about two minutes", name, rc);
        IOSleep(pauses[i] * 1000);
    }
}

void shutdownDsp(bool dtb, bool adsp) {
    if (adsp) shutdownPas(kPasAdsp);
    if (dtb) shutdownPas(kPasDtb);
}

void dropVotes() {
    if (gVoted) {vote(0, 0, "proxy votes off after a failure"); gVoted = false;}
}

bool start() {
    const char *name = "";
    Image &dtb = gDtbImage, &adsp = gAdspImage;
    begin(Sm8750AdspFirmware, "modem_a (else modem_b) image/ through NativeUfs, read only");
    int rc = openFirmware(dtb, adsp, name);
    if (rc) {note("fw: ", name); fail(Sm8750AdspFirmware, rc); return false;}
    say("firmware: %llu KiB, %u segments; DTB image %u segments", (unsigned long long)(adsp.size >> 10), adsp.mdt.count, dtb.mdt.count);
    stage(Sm8750AdspFirmware);
    if (gSlaveBits > 0) {  // running already: left alone
        note("", "the DSP is running already");
        fail(Sm8750AdspFirmware, -114); release(dtb); release(adsp); return false;
    }

    // Our SMP2P item, before the DSP starts (it looks for it at boot).
    begin(Sm8750AdspSmp2p, "SMEM item 429 under TCSR mutex 3 (0x1f43000)");
    if ((rc = allocItem(kItemOut, QCOM_SMP2P_ITEM_BYTES))) {fail(Sm8750AdspSmp2p, rc); release(dtb); release(adsp); return false;}
    qcom_smp2p_init_out(&gP2p, reinterpret_cast<volatile uint32_t *>(item(kItemOut, nullptr)), 0, kRemotePid);
    (void)qcom_smp2p_add_entry(&gP2p, "master-kernel");
    stage(Sm8750AdspSmp2p);
    begin(Sm8750AdspDoorbells, "IPCC 0x406000: receive LPASS SMP2P/GLINK and AOP, ring LPASS SMP2P");
    if (!enableDoorbells()) {fail(Sm8750AdspDoorbells, -5); release(dtb); release(adsp); return false;}
    kickSmp2p();
    stage(Sm8750AdspDoorbells);

    begin(Sm8750AdspLoadState, "AOSS QMP 0xc300000: open, then {class: image, res: load_state, name: adsp, val: on}");
    qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gAoss.va), 0x400, kickAop, nullptr);
    for (int phase = 0; phase < 4 && qcom_qmp_step(&gQmp) > 0 && gQmp.state != QcomQmpOpen; ++phase) {
        waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen || gQmp.state < 0;});
        say("qmp: state %d after phase %d", gQmp.state, phase);
    }
    if (gQmp.state != QcomQmpOpen) {fail(Sm8750AdspLoadState, gQmp.state); release(dtb); release(adsp); return false;}
    say("qmp: open; sending load_state");
    qcom_qmp_send(&gQmp, "{class: image, res: load_state, name: adsp, val: on}");
    if (!waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen;})) {
        qcom_qmp_abandon(&gQmp);
        fail(Sm8750AdspLoadState, -60); release(dtb); release(adsp); return false;
    }
    say("qmp: the AOP took the message");
    stage(Sm8750AdspLoadState);

    begin(Sm8750AdspRails, "cmd-db lcx.lvl/lmx.lvl, highest level, the kernel's RPMh transport");
    if (!rails("lcx.lvl", gLcx, "lmx.lvl", gLmx)) {
        fail(Sm8750AdspRails, -2); release(dtb); release(adsp); return false;
    }
    const uint32_t lcx = gLcx.count - 1, lmx = gLmx.count - 1;
    say("cmd-db: lcx.lvl at %#x (%u levels, top %u), lmx.lvl at %#x (%u levels, top %u)", gLcx.addr, gLcx.count, gLcx.vlvl[lcx],
        gLmx.addr, gLmx.count, gLmx.vlvl[lmx]);
    gVoted = true;   // a vote that did not complete may still take effect: it is taken back at handover or on a failure
    if ((rc = vote(lcx, lmx, "proxy votes for the DSP start"))) {
        fail(Sm8750AdspRails, rc); dropVotes(); release(dtb); release(adsp); return false;
    }
    stage(Sm8750AdspRails);

    // The DSP's devicetree image first, as its own authenticated image, then the DSP image.
    rc = startImage(dtb, "DTB", kPasDtb, kDtbBase, kDtbSize, Sm8750AdspDtbMeta);
    if (rc) {
        const int step = gCurrent;
        fail(step, rc);
        if (step > Sm8750AdspDtbInit) shutdownDsp(true, false);
        dropVotes(); release(dtb); release(adsp); return false;
    }
    rc = startImage(adsp, "DSP", kPasAdsp, kAdspBase, kAdspSize, Sm8750AdspMeta);
    if (rc) {
        const int step = gCurrent;
        fail(step, rc);
        shutdownDsp(true, step > Sm8750AdspInit);
        dropVotes(); release(dtb); release(adsp); return false;
    }
    begin(Sm8750AdspReady, "SMP2P slave-kernel ready (bit 1) or fatal (bit 0), at most 5 s");
    const uint64_t began = nowMs();
    const bool ready = waitUntil(5000, [] {return (gSlave & (kReady | kFatal)) != 0;});
    const uint64_t took = nowMs() - began;
    release(dtb);
    release(adsp);  // the metadata may go once the images are authenticated
    if (!ready || (gSlave & kFatal)) {
        noteCrash();
        fail(Sm8750AdspReady, ready ? -5 : -60);
        shutdownDsp(true, true);
        if (!gHandedOver) dropVotes();
        return false;
    }
    say("ready after %llu ms", (unsigned long long)took);
    stage(Sm8750AdspReady);
    return true;
}

bool startGlink() {
    say("GLINK: SMEM items 478 (descriptor) and 479 (our FIFO, %u bytes); the DSP's FIFO is item 480", kGlinkFifo);
    int rc = allocItem(kItemGlinkDesc, 32);
    if (!rc) rc = allocItem(kItemGlinkTx, kGlinkFifo);
    uint32_t size = 0;
    volatile uint8_t *desc = item(kItemGlinkDesc, nullptr), *txf = item(kItemGlinkTx, &size);
    if (rc || !desc || !txf) {fail(Sm8750AdspGlink, rc ? rc : -2); return false;}
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
    // Descriptor words: our FIFO's tail and head, then the DSP's FIFO's tail and head.
    const QcomGlinkFifo tx = {&d[1], &d[0], txf, size}, rx = {&d[3], &d[2], nullptr, 0};
    qcom_glink_init(&gGlink, tx, rx, kickGlink, nullptr);
    gGlink.intent_alloc = allocIntent;
    gGlink.intent_free = freeIntent;
    gGlink.intent_event = intentEvent;
    gGlinkStarted = true;
    say("GLINK: our FIFO %u bytes, version sent", size);
    applyClients();
    serviceGlink();
    return true;
}

// ---- the SoCCP ----
// The bootloader leaves an early SoCCP image running in D0 with no bus vote of its own; it reaches DDR through aggre2 and the
// system NoC. The vendor's image, soccp.mbn from the device's own firmware partition (read as the DSP's images are), parks itself
// in D3 once started through PAS 51. The kernel holds the SoCCP's path to DDR and the boot chain's bus votes in the sleep set until
// a suspend's entry reads D3 (sm8750_rpmh_soccp_gate in sm8750_rpmh.h): that read is the gate, so this code only starts the image
// and says how it went. Facts as Linux's erhai remoteproc qcom_q6v5_pas.c (the SM8750 SoCCP) and sm8750.dtsi have them: PAS 51,
// the carveout soccp_mem, the CX and MX proxy domains while it starts, SMP2P with remote pid 19 over SMEM items 617 (in) and 616
// (out), IPCC client 46, a start that waits at most 5 s; the D-state bits 2 D0, 4 D1, 8 D3. Runs on the DSP thread: the firmware
// reads and the secure calls are its own.
constexpr uint32_t kPasSoccp = 51, kSoccpPid = 19, kSoccpItemIn = 617, kSoccpItemOut = 616, kClientSoccp = 46;
constexpr uint32_t kSoccpD3 = 1u << 3, kSoccpStartMs = 5000, kSoccpPollMs = 10;
constexpr uint64_t kSoccpBase = ERHAI_ADSP_SOCCP_BASE, kSoccpSize = ERHAI_ADSP_SOCCP_SIZE;
constexpr uint16_t kSdamPpid = ERHAI_ADSP_SDAM_PPID;
constexpr uint8_t kSoccpMark = ERHAI_ADSP_SOCCP_SDAM_OFFSET;   // 0: the board names no byte
Image gSoccpImage;
QcomSmp2p gSoccpP2p;
QcomSmemPartition gSoccpPart;
bool gSoccpWatch;
uint32_t gSoccpBits;
Sm8750CmdDbArc gCx, gMx;
const char *soccpDstateName(uint32_t v) {
    return v == 0xffffffffu ? "not read" : v & kSoccpD3 ? "D3" : v & 4u ? "D1" : v & 2u ? "D0" : "unknown";
}

// CX and MX at their highest level while the image starts (Linux's proxy power domains), beside the other votes on DRV-2.
bool soccpProxy(bool on) {
    if (!on) {
        if (!gCx.count) return true;
        const kern_return_t cx = sm8750_rpmh_proxy_arc(kPasSoccp, gCx.addr, 0), mx = sm8750_rpmh_proxy_arc(kPasSoccp, gMx.addr, 0);
        say("soccp: CX/MX proxy votes taken back (kr %d, %d)", cx, mx);
        gCx = {}; gMx = {};
        return !cx && !mx;
    }
    if (!rails("cx.lvl", gCx, "mx.lvl", gMx)) {
        gCx = {}; gMx = {};
        say("soccp: cx.lvl/mx.lvl not found in cmd-db: no proxy votes, the start goes on at the rails' current levels");
        return false;
    }
    const uint32_t cx = gCx.count - 1, mx = gMx.count - 1;
    const kern_return_t krc = sm8750_rpmh_proxy_arc(kPasSoccp, gCx.addr, cx), krm = sm8750_rpmh_proxy_arc(kPasSoccp, gMx.addr, mx);
    say("soccp: CX/MX proxy votes for the start: cx.lvl %#x level %u (kr %d), mx.lvl %#x level %u (kr %d)", gCx.addr, cx, krc,
        gMx.addr, mx, krm);
    return !krc && !krm;
}

// SMP2P with the SoCCP, polled (its doorbell is not taken): our item made before the start, as Linux's smp2p does at its probe;
// returns the slave-kernel bits seen so far (fatal 0, ready 1, handover 2), 0 before the SoCCP has made its item.
uint32_t serviceSoccpSmp2p(const QcomSmemPartition &part) {
    if (!gSoccpP2p.out) return 0;
    if (!gSoccpP2p.in) {
        if (volatile uint8_t *in = itemIn(part, kSoccpItemIn, nullptr)) gSoccpP2p.in = reinterpret_cast<volatile uint32_t *>(in);
        else return 0;
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&gSoccpP2p, "slave-kernel", &value, &changed)) ring(kClientSoccp, kSignalSmp2p);
    return value;
}

// After the start, at every SMP2P event (each system wake drains them): a change of the SoCCP's slave-kernel bits (fatal 0, ready 1,
// handover 2), with the D-state then. Linux takes the same bits as interrupts; an image that crashed or started again shows here.
void watchSoccp() {
    if (!gSoccpWatch) return;
    const uint32_t bits = serviceSoccpSmp2p(gSoccpPart);
    if (bits == gSoccpBits) return;
    const uint32_t now = sm8750_soccp_dstate();
    say("soccp: slave-kernel %#x -> %#x, D-state %#x (%s)%s", gSoccpBits, bits, now, soccpDstateName(now),
        bits & ~gSoccpBits & kFatal ? ": FATAL" : "");
    gSoccpBits = bits;
}

// Names the image in the one byte that lives across a reset while it starts: its metadata carries every segment's hash. 0: none.
uint8_t soccpDigest(const Image &image) {
    if (!kSoccpMark) return 0;
    const uint64_t bytes = qcom_mdt_metadata_size(&image.mdt);
    uint8_t *meta = static_cast<uint8_t *>(IOMallocData(bytes));
    if (!meta) return 0;
    uint32_t crc = 0;
    if (!qcom_mdt_metadata(&image.mdt, fileRead, image.file, meta, bytes)) crc = crc32(0, meta, bytes);
    IOFreeData(meta, bytes);
    return uint8_t(crc ^ crc >> 8 ^ crc >> 16 ^ crc >> 24);
}
void soccpMark(uint8_t digest) {if (kSoccpMark) (void)sm8750_sdam_write8(kSdamPpid, kSoccpMark, digest);}

// Every outcome ends in one line that starts "soccp: result:", with the load's result and how long D3 took. The start only saves power
// asleep, and some firmware versions stop the whole tablet in it: the boot after one that never got past it leaves that image alone.
void startSoccp(bool serviceDsp) {
    const uint32_t before = sm8750_soccp_dstate();
    if (before != 0xffffffffu && (before & kSoccpD3)) {
        say("soccp: result: already in D3 (D-state %#x), nothing loaded; the kernel withdraws its votes asleep", before);
        return;
    }
    Image &image = gSoccpImage;
    int rc = openImage(image, "soccp");
    if (rc) {
        release(image);
        say("soccp: result: image/soccp.mbn not readable (%d), nothing loaded; the early image stays in %s (D-state %#x) and the "
            "kernel keeps its votes asleep", rc, soccpDstateName(before), before);
        return;
    }
    say("soccp: image/soccp.mbn, %llu bytes, %u segments (%s); the early image is in %s (D-state %#x)", (unsigned long long)image.size,
        image.mdt.count, image.mdt.relocatable ? "relocatable" : "fixed", soccpDstateName(before), before);
    const uint8_t digest = soccpDigest(image);
    uint8_t mark = 0;
    if (digest && !sm8750_sdam_read8(kSdamPpid, kSoccpMark, &mark) && mark == digest) {
        release(image);
        say("soccp: result: an earlier boot stopped while this image (%#x) started, nothing loaded; the kernel keeps its votes asleep", mark);
        return;
    }
    QcomSmemPartition &part = gSoccpPart;
    const bool smp2p = !qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kSoccpPid, &part) &&
        !allocItemIn(part, kSoccpItemOut, QCOM_SMP2P_ITEM_BYTES);
    if (volatile uint8_t *out = smp2p ? itemIn(part, kSoccpItemOut, nullptr) : nullptr) {
        qcom_smp2p_init_out(&gSoccpP2p, reinterpret_cast<volatile uint32_t *>(out), 0, kSoccpPid);
        (void)qcom_smp2p_add_entry(&gSoccpP2p, "master-kernel");
        ring(kClientSoccp, kSignalSmp2p);
        say("soccp: SMP2P item %u (master-kernel) made for pid %u", kSoccpItemOut, kSoccpPid);
    } else {
        say("soccp: no SMEM partition or item for SMP2P with pid %u: the image starts without it", kSoccpPid);
    }
    (void)soccpProxy(true);
    soccpMark(digest);
    rc = startImage(image, "SoCCP", kPasSoccp, kSoccpBase, kSoccpSize, -1);
    release(image);
    if (rc) {
        soccpMark(0);
        (void)soccpProxy(false);
        const uint32_t now = sm8750_soccp_dstate();
        say("soccp: result: PAS %u start FAILED (%d); the SoCCP is in %s (D-state %#x) and the kernel keeps its votes asleep",
            kPasSoccp, rc, soccpDstateName(now), now);
        return;
    }
    // D3, a fatal report or kSoccpStartMs after auth_and_reset, whichever comes first.
    const uint64_t started = nowMs();
    uint32_t now = sm8750_soccp_dstate(), bits = serviceSoccpSmp2p(part);
    while (!(now & kSoccpD3) && !(bits & kFatal) && nowMs() - started < kSoccpStartMs) {
        if (serviceDsp) service(waitEvents(kSoccpPollMs));
        else IOSleep(kSoccpPollMs);
        bits = serviceSoccpSmp2p(part);
        now = sm8750_soccp_dstate();
    }
    const uint64_t took = nowMs() - started;
    gSoccpBits = bits;   // watchSoccp from here on
    gSoccpWatch = true;
    soccpMark(0);
    (void)soccpProxy(false);
    if (now & kSoccpD3)
        say("soccp: result: started through PAS %u, in D3 %llu ms after auth_and_reset (D-state %#x, SMP2P slave-kernel %#x); the "
            "kernel withdraws its votes asleep from the next suspend", kPasSoccp, (unsigned long long)took, now, bits);
    else
        say("soccp: result: started through PAS %u but %s %llu ms after auth_and_reset (D-state %#x, SMP2P slave-kernel %#x%s); the "
            "kernel keeps its votes asleep and reads the D-state again at each suspend", kPasSoccp, soccpDstateName(now),
            (unsigned long long)took, now, bits, bits & kFatal ? ", FATAL" : "");
}

void adspThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "erhai-adsp");
    __atomic_store_n(&gThread, current_thread(), __ATOMIC_RELEASE);
    if (const int window = mapAll()) {fail(Sm8750AdspMapped, window); return;}
    stage(Sm8750AdspMapped);
    findDsp();
    stage(Sm8750AdspSurveyed);
    const bool dsp = start() && startGlink();
    startSoccp(dsp);   // whether or not the DSP came up: the SoCCP's image is its own
    if (!dsp) return;
    // Interrupt-driven loop: wait without a periodic poll timer unless a TX retry or tracked
    // control reply carries a bounded deadline.
    for (;;) {
        if (ERHAI_CDSP_VERIFIED) {
            computePower();
            tickComputeIdle();
        }
        bool pending = gGlinkStarted && gGlink.retry_pending;
        for (unsigned i = 0; i < gClientCount; ++i) pending |= gClients[i].count != 0;
        const uint32_t waitMs = pending ? 1000u : (ERHAI_CDSP_VERIFIED && computeNeedsIdleTick() ? 250u : 0u);
        service(waitEvents(waitMs) | (pending ? kEvSend : 0));
    }
}

bool gStarted;
}  // namespace

extern "C" void erhai_adsp_irq_counters(uint64_t *irqs, uint64_t *wakeups, uint64_t *fallbacks) {
    if (irqs) *irqs = __atomic_load_n(&gIrqCount, __ATOMIC_RELAXED);
    if (wakeups) *wakeups = __atomic_load_n(&gIrqWakeups, __ATOMIC_RELAXED);
    if (fallbacks) *fallbacks = __atomic_load_n(&gIrqFallbackTimeouts, __ATOMIC_RELAXED);
}

extern "C" int erhai_adsp_vrm_enable(const char *resource, uint32_t millivolts) {
    if (!resource) return -22;
    uint8_t *db = sm8750CmdDbCopy();
    Sm8750CmdDbEntry vrm;
    int rc = sm8750_cmd_db_find(db, resource, Sm8750CmdDbSlaveVrm, &vrm);
    sm8750CmdDbFree(db);
    if (rc) return rc;
    const uint32_t base = vrm.addr;
    const uint32_t address[] = {base, base + 8, base + 4};
    const uint32_t data[] = {millivolts, 7, 1};
    // Preserve programmable system regulators when millivolts is zero.
    const unsigned first = millivolts ? 0 : 1;
    rc = writeBatch(address + first, data + first, 3 - first, resource);
    return rc;
}

extern "C" int32_t sm8750_smem_gauge_auth_info(void *out, uint32_t capacity) {
    QcomSmemPartition global;
    uint32_t at = 0, size = 0;
    if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) ||
        qcom_smem_find(&gSmem, &global, kItemGaugeAuth, &at, &size))
        return -1;
    auto *bytes = static_cast<uint8_t *>(out);
    for (uint32_t n = 0; n < capacity && n < size; n += 4) {
        const uint32_t word = qcom_smem_read32(&gSmem, at + n);
        for (uint32_t k = 0; k < 4 && n + k < capacity && n + k < size; ++k) bytes[n + k] = uint8_t(word >> (8 * k));
    }
    return int32_t(size);
}

extern "C" Sm8750AdspChannel *sm8750_adsp_channel(const char *name, uint32_t intent_size, uint32_t intent_count, int initiator,
                                                const Sm8750AdspClient *client, void *context) {
    IOLock *lock = clientLock();
    if (!lock || !name || !name[0] || strlen(name) >= QCOM_GLINK_NAME || !client || !intent_size || intent_size > 0x10000 ||
        !intent_count || intent_count > QCOM_GLINK_MAX_LOCAL_INTENTS)
        return nullptr;
    uint8_t *storage = static_cast<uint8_t *>(IOMallocData((vm_size_t)intent_size * intent_count));
    Message *queue = static_cast<Message *>(IOMallocData(sizeof(Message) * kQueue));
    IOLockLock(lock);
    // One owner per channel name (a second registration of IPCRTR or PMIC_RTR_ADSP_APPS is refused), and two of the six slots stay
    // Sm8750Power's own whatever registers first: a client kext may start before Sm8750Power's level 2.
    bool taken = false;
    unsigned others = 0;
    for (unsigned i = 0; i < gClientCount; ++i) {
        taken |= !strncmp(gClients[i].name, name, sizeof gClients[i].name);
        others += !ownChannel(gClients[i].name);
    }
    const bool room = adsp_channel_room(gClientCount, others, ownChannel(name), kClients);
    Sm8750AdspChannel *c = !taken && room && storage && queue ? &gClients[gClientCount] : nullptr;
    if (c) {
        bzero(c, sizeof *c);
        strlcpy(c->name, name, sizeof c->name);
        c->intent_size = intent_size; c->intent_count = intent_count; c->initiator = initiator;
        c->client = *client; c->context = context; c->storage = storage; c->queue = queue;
        __atomic_store_n(&gClientCount, gClientCount + 1, __ATOMIC_RELEASE);
    }
    IOLockUnlock(lock);
    if (!c) {
        if (storage) IOFreeData(storage, (vm_size_t)intent_size * intent_count);
        if (queue) IOFreeData(queue, sizeof(Message) * kQueue);
        say("channel %s: not registered (%s)", name, taken ? "the name is taken" : "no slot or no memory");
        return nullptr;
    }
    wake(kEvSend);
    return c;
}

extern "C" int sm8750_adsp_send_keep(Sm8750AdspChannel *c, const void *data, uint32_t length, uint32_t keep_free) {
    if (!c || !data || !length) return -2;
    if (length > SM8750_ADSP_MAX_MESSAGE) return -1;
    IOLock *lock = clientLock();
    if (!lock) return -1;
    IOLockLock(lock);
    if (c->count + keep_free >= kQueue) {IOLockUnlock(lock); return -1;}
    Message &m = c->queue[(c->head + c->count) % kQueue];
    memcpy(m.data, data, length);
    m.length = length;
    c->count++;
    const bool firstSpf = !firstSpfQueued && isSpfQuery(c, m.data, m.length);
    if (firstSpf) firstSpfQueued = true;
    const unsigned depth = c->count;
    IOLockUnlock(lock);
    if (firstSpf) say("first SPF query accepted by ADSP queue, depth %u", depth);
    wake(kEvSend);
    return 0;
}

extern "C" int sm8750_adsp_send(Sm8750AdspChannel *c, const void *data, uint32_t length) {
    return sm8750_adsp_send_keep(c, data, length, 0);
}

extern "C" int sm8750_adsp_on_thread(void) {
    return current_thread() == __atomic_load_n(&gThread, __ATOMIC_ACQUIRE);
}

// The PM callback only posts work. An off racing the initial start either
// cancels the request before it runs or gets an asynchronous acknowledgement.
extern "C" bool sm8750_cdsp_power(bool on) {
    if (!ERHAI_CDSP_VERIFIED) return false;
    if (on) {
        if (computeTransition(ComputeAsleep, ComputeRequested)) wake(kEvCdspPower);
    } else if (!computeTransition(ComputeRequested, ComputeAsleep) &&
               computeTransition(ComputeActive, ComputeStopping)) {
        wake(kEvCdspPower);
        return true;
    }
    return false;
}

extern "C" bool sm8750_cdsp_request_on_demand(void) {
    if (!ERHAI_CDSP_VERIFIED) return false;
    __atomic_store_n(&gComputeDemand, 1u, __ATOMIC_RELEASE);
    if (computeTransition(ComputeAsleep, ComputeRequested) ||
        computeTransition(ComputeActive, ComputeRequested)) {
        wake(kEvCdspPower);
    }
    return true;
}

extern "C" bool sm8750_cdsp_snapshot(uint32_t *state, uint64_t *generation, bool *handed,
                                     bool *versionAgreed, bool *channelUp) {
    if (!gCompute) {
        if (state) *state = 0;
        if (generation) *generation = 0;
        if (handed) *handed = false;
        if (versionAgreed) *versionAgreed = false;
        if (channelUp) *channelUp = false;
        return false;
    }
    const auto &edge = gCompute->edge;
    if (state) *state = unsigned(edge.state);
    if (generation) *generation = edge.generation;
    if (handed) *handed = edge.handed;
    if (versionAgreed) *versionAgreed = edge.link.version_agreed != 0;
    if (channelUp) *channelUp = edge.channel && edge.channel->up;
    return edge.state == Sm8750Cdsp::Online;
}

extern "C" void sm8750_cdsp_glink_register_rx(CdspRxCallback cb) {
    __atomic_store_n(&gCdspRxCb, cb, __ATOMIC_RELEASE);
}

extern "C" int sm8750_cdsp_assign_mem(uint64_t phys, uint64_t size, bool toCdsp) {
    if (!gStarted || !phys || !size || (phys & 0xfffu) || (size & 0xfffu)) return -22;
    auto *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        4096, 0xfffffffffffff000ull);
    if (!desc || desc->prepare() != kIOReturnSuccess) {
        if (desc) desc->release();
        return -12;
    }
    auto *buf = static_cast<Sm8750DspAssignMemBuf *>(desc->getBytesNoCopy());
    bzero(buf, 4096);
    const uint64_t bufPhys = desc->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    bool ok = false;
    if (bufPhys && !(bufPhys & 0xfffu)) {
        const uint32_t src = toCdsp ? Sm8750Cdsp::kVmidHlos : Sm8750Cdsp::kVmidCdsp;
        const uint32_t dst = toCdsp ? Sm8750Cdsp::kVmidCdsp : Sm8750Cdsp::kVmidHlos;
        sm8750_dsp_prepare_assign_single(buf, bufPhys, phys, size, src, dst, Sm8750Cdsp::kPermRwx);
        cleanToPoc(buf, sizeof(*buf));
        sm8750_scm_kernel_take(&gScmShared);
        ok = secure(toCdsp ? "MP assign (CDSP init_mem)" : "MP unassign (CDSP init_mem)",
                    [&](Sm8750SmcResult *out) { return sm8750_dsp_assign_shared(&gScm, bufPhys, out); });
        sm8750_scm_kernel_give(&gScmShared);
    }
    desc->complete();
    desc->release();
    return ok ? 0 : -5;
}

extern "C" int sm8750_cdsp_glink_send(const void *data, uint32_t bytes) {
    if (!data || !bytes || bytes > kCdspTxMaxBytes) return QcomGlinkArgument;
    if (!gCompute || gCompute->edge.state != Sm8750Cdsp::Online) return QcomGlinkNotOpen;
    if (!gCdspTxLock) return QcomGlinkNotOpen;
    IOLockLock(gCdspTxLock);
    if (gCdspTxCount >= kCdspTxDepth) {
        IOLockUnlock(gCdspTxLock);
        return QcomGlinkAgain;
    }
    const uint32_t tail = (gCdspTxHead + gCdspTxCount) % kCdspTxDepth;
    gCdspTxQueue[tail].bytes = bytes;
    memcpy(gCdspTxQueue[tail].data, data, bytes);
    ++gCdspTxCount;
    IOLockUnlock(gCdspTxLock);
    wake(kEvCdsp);
    return QcomGlinkOk;
}

extern "C" int sm8750_cdsp_power_control(uint32_t sessionId, uint32_t req, uint32_t perfLevel,
                                         uint32_t latencyUs, uint32_t *outActiveLevel,
                                         uint32_t *outVoteCount, uint32_t *outIdleSuspended,
                                         uint32_t *outStateFlags) {
    if (!gCompute || !gCdspPolicyLock) return ENODEV;
    IOLockLock(gCdspPolicyLock);
    auto &pol = gCompute->policy;
    auto &ops = gCompute->voteOps;
    const uint64_t tNow = nowMs();
    pol.tickIdle(ops, tNow);
    struct { uint32_t activePerfLevel; uint32_t dvfsVoteCount; uint32_t idleSuspended; uint32_t reserved; } out{};
    int rc = 0;
    uint32_t extraFlags = 0u;
    if (req == 6u) {
        if (perfLevel == 0u) {
            pol.tickIdle(ops, tNow + latencyUs);
            out = {pol.heldNspLevel, pol.activeVoteCount, pol.state == Sm8750CdspPowerPolicy::IdleSuspended ? 1u : 0u, 0u};
        } else if (perfLevel == 1u) {
            const bool sleepOk = pol.beginSleep(ops, tNow);
            const bool zeroDuringSleep = pol.hasZeroResidualVotes();
            const bool wakeOk = pol.completeWake(ops, tNow + 10u);
            say("CDSP policy controlled sleep/wake self-test: sleepOk=%u zeroVotes=%u wakeOk=%u state=%u nsp=%u",
                sleepOk ? 1u : 0u, zeroDuringSleep ? 1u : 0u, wakeOk ? 1u : 0u,
                unsigned(pol.state), pol.heldNspLevel);
            if (sleepOk && zeroDuringSleep && wakeOk) extraFlags |= 0x200u;
            else rc = EIO;
            out = {pol.heldNspLevel, pol.activeVoteCount, pol.state == Sm8750CdspPowerPolicy::IdleSuspended ? 1u : 0u, 0u};
        } else {
            rc = EINVAL;
        }
    } else {
        Sm8750CdspPowerPolicy::ControlReq in{req, perfLevel, latencyUs, 0u};
        rc = pol.handleControl(ops, sessionId, in, tNow, out);
    }
    const uint32_t flags = static_cast<uint32_t>(pol.state) | (pol.hasZeroResidualVotes() ? 0x100u : 0u) | extraFlags;
    IOLockUnlock(gCdspPolicyLock);
    if (outActiveLevel) *outActiveLevel = out.activePerfLevel;
    if (outVoteCount) *outVoteCount = out.dvfsVoteCount;
    if (outIdleSuspended) *outIdleSuspended = out.idleSuspended;
    if (outStateFlags) *outStateFlags = flags;
    wake(kEvCdsp);
    return rc;
}

extern "C" void sm8750_cdsp_power_release_session(uint32_t sessionId) {
    if (!gCompute || !gCdspPolicyLock || !sessionId) return;
    IOLockLock(gCdspPolicyLock);
    (void)gCompute->policy.releaseSession(gCompute->voteOps, sessionId, nowMs());
    IOLockUnlock(gCdspPolicyLock);
    wake(kEvCdsp);
}

extern "C" bool sm8750_cdsp_power_begin_invoke(void) {
    if (!gCompute || !gCdspPolicyLock) return true;
    IOLockLock(gCdspPolicyLock);
    const bool ok = gCompute->policy.beginInvoke(gCompute->voteOps, nowMs());
    IOLockUnlock(gCdspPolicyLock);
    return ok;
}

extern "C" void sm8750_cdsp_power_end_invoke(void) {
    if (!gCompute || !gCdspPolicyLock) return;
    IOLockLock(gCdspPolicyLock);
    gCompute->policy.endInvoke(gCompute->voteOps, nowMs());
    IOLockUnlock(gCdspPolicyLock);
}

extern "C" void sm8750_cdsp_register_ssr_cb(CdspSsrFaultCb onFault, CdspSsrRebuiltCb onRebuilt) {
    __atomic_store_n(&gCdspSsrFaultCb, onFault, __ATOMIC_RELEASE);
    __atomic_store_n(&gCdspSsrRebuiltCb, onRebuilt, __ATOMIC_RELEASE);
}

extern "C" int sm8750_cdsp_trigger_ssr(uint64_t *outNewGen, uint32_t *outRestarts,
                                       uint32_t *outOnline, uint32_t *outPhase) {
    if (!ERHAI_CDSP_VERIFIED || !gCompute || gCompute->edge.state != Sm8750Cdsp::Online) return ENODEV;
    if (!gCdspSsrLock) gCdspSsrLock = IOLockAlloc();
    if (!gCdspSsrLock) return ENOMEM;
    IOLockLock(gCdspSsrLock);
    gCdspSsrDone = 0u;
    gCdspSsrRc = ETIMEDOUT;
    __atomic_store_n(&gCdspSsrReq, 1u, __ATOMIC_RELEASE);
    wake(kEvCdspPower);
    AbsoluteTime deadline = 0;
    clock_interval_to_deadline(15000u, kMillisecondScale, &deadline);
    while (!gCdspSsrDone) {
        if (IOLockSleepDeadline(gCdspSsrLock, &gCdspSsrDone, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
            break;
        }
    }
    const int rc = gCdspSsrDone ? gCdspSsrRc : ETIMEDOUT;
    if (outNewGen) *outNewGen = gCdspSsrNewGen;
    if (outRestarts) *outRestarts = gCdspSsrRestarts;
    if (outOnline) *outOnline = gCdspSsrOnline;
    if (outPhase) *outPhase = gCdspSsrPhase;
    IOLockUnlock(gCdspSsrLock);
    return rc;
}

extern "C" void sm8750_adsp_wake(void) {wake(kEvSend);}

extern "C" uint64_t sm8750_adsp_now_ms(void) {return nowMs();}

extern "C" void sm8750_adsp_slow_callback(const char *who, uint32_t ms) {
    const uint32_t n = __atomic_add_fetch(&gSlowCallbacks, 1u, __ATOMIC_RELAXED);
    if (n <= 8 || (n & (n - 1)) == 0)
        say("%s: a client callback took %u ms on the DSP thread (the charger waited; %u so far)", who, ms, n);
}

extern "C" void sm8750_adsp_health(Sm8750AdspHealth *out) {
    if (!out) return;
    bzero(out, sizeof *out);
    out->version = SM8750_ADSP_HEALTH_VERSION;
    out->stage = gStage;
    const uint32_t slave = gSlaveBits < 0 ? 0 : (uint32_t)gSlaveBits;
    out->fatal = (slave & kFatal) ? 1 : 0;
    out->fatal_reports = gRestarts;
    out->link_generation = __atomic_load_n(&gLinkGeneration, __ATOMIC_ACQUIRE);
    out->dsp_up = adsp_health_dsp_up(gStage, slave, gGlinkStarted && gGlink.version_agreed && !gGlink.broken, sm8750_qrtr_link_up());
    out->charger_pd = sm8750_qrtr_charger_pd(&out->charger_generation);
    if (IOLock *lock = clientLock()) {
        IOLockLock(lock);
        strlcpy(out->crash, gCrash, sizeof out->crash);
        IOLockUnlock(lock);
    }
}

// Unconditionally wake the ADSP thread on system resume to drain any GLINK FIFO
// messages whose IPCC doorbell was cleared in s2idle.
extern "C" void sm8750_adsp_wake_drain(void) {
    if (gStarted) wake(kEvGlink | kEvSmp2p | kEvAop | (ERHAI_CDSP_VERIFIED ? kEvCdsp : 0));
}

extern "C" void sm8750_adsp_start(void) {
    if (gStarted) return;
    gStarted = true;
    gScmLock = IOLockAlloc();
    if (!clientLock() || !gScmLock) {fail(Sm8750AdspMapped, -12); return;}
    Sm8750ScmInit(&gScm, &gScmOps);
    gScm.budget_us = 30u * 1000u * 1000u;  // a large image's authentication takes longer than the default second
    sm8750_qrtr_start();                    // the router link registers before the DSP can open it
    thread_t thread = nullptr;
    if (kernel_thread_start(adspThread, nullptr, &thread) != KERN_SUCCESS) {fail(Sm8750AdspMapped, -7); return;}
    thread_deallocate(thread);
}

extern "C" const char *sm8750_adsp_stage_name(int stage) {
    static const char *const names[] = {"none", "windows mapped", "surveyed", "firmware opened", "SMP2P item", "doorbells",
                                        "AOSS load_state", "lcx/lmx votes", "DTB metadata", "DTB PAS init_image", "DTB PAS mem_setup",
                                        "DTB segments", "DTB PAS auth_and_reset", "DSP metadata", "DSP PAS init_image",
                                        "DSP PAS mem_setup", "DSP segments", "DSP PAS auth_and_reset", "DSP ready",
                                        "GLINK version agreed", "a channel up"};
    const int s = stage < 0 ? -stage : stage;
    return s < (int)(sizeof names / sizeof names[0]) ? names[s] : "?";
}
