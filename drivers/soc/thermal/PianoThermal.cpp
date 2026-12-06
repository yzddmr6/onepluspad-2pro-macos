// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: lenzhang/UniXNU-xiaomipad8pro@2438556c77c90c22c7b76e57eb8b40c44b35f1af
// GPU ceiling ABI and SCMI/TSENS transport follow PianoThermal, copyright 2026 Leo Zhang.
// Hardware reference: linux-sm8750 91cf63eb6f80c6dec942f7bdc95cb6b031677387 (erhai-v0.12.2),
// drivers/cpufreq/scmi-cpufreq.c, drivers/firmware/arm_scmi/{driver.c,perf.c,quirks.c},
// kernel/sched/cpufreq_schedutil.c, drivers/thermal/qcom/tsens-v2.c and arch/arm64/boot/dts/qcom/sm8750-erhai.dts.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <sys/reboot.h>
#include <sys/sysctl.h>
#include <machine/machine_routines.h>
#include "Scmi.h"
#include "PmicAdc.h"
#include "ErhaiThermalConnectors.h"   // generated from boards/erhai/board.toml [thermal] (board-header.py)
#include "Governor.h"
using namespace pianothermal;

extern "C" {
void adreno830_dcvs_park(void);
int32_t adreno830_thermal_state(uint32_t *flags);
volatile int32_t piano_thermal_state;
int reboot_kernel(int howto, char *message);
}

namespace {
// Configuration is atomic; mode 2 switches in IRQ-disabled csw via SCMI fast channels,
// while the 100 ms poll loop computes per-domain thermal/cap ceilings and publishes stats.
// 0 restores the boot level, 1 fixes the requested kHz, 2 follows schedutil event-driven demand (Governor.h).
constexpr unsigned kThermalPeriodMs = 100;
int cpuMode = 2, fixed0 = 0, fixed1 = 0, cap0 = 0, cap1 = 0, allClusters = 1;
int config SYSCTL_HANDLER_ARGS;
SYSCTL_NODE_MANUAL(_kern, OID_AUTO, erhai_cpu, CTLFLAG_RW, 0, "CPU frequency policy");
#define CPU_CTL(name, ptr, description) \
    SYSCTL_OID_MANUAL(_kern_erhai_cpu, OID_AUTO, name, CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED, ptr, 0, config, "I", description)
CPU_CTL(mode, &cpuMode, "0 boot, 1 fixed, 2 schedutil governor");
CPU_CTL(all_clusters, &allClusters, "Allow utility/background thread groups on all CPU clusters");
CPU_CTL(fixed0_khz, &fixed0, "Domain 0 fixed kHz; 0 firmware maximum");
CPU_CTL(fixed1_khz, &fixed1, "Domain 1 fixed kHz; 0 firmware maximum");
CPU_CTL(cap0_khz, &cap0, "Domain 0 ceiling; 0 firmware maximum");
CPU_CTL(cap1_khz, &cap1, "Domain 1 ceiling; 0 firmware maximum");
struct sysctl_oid *controls[] = {&sysctl__kern_erhai_cpu, &sysctl__kern_erhai_cpu_mode,
    &sysctl__kern_erhai_cpu_fixed0_khz, &sysctl__kern_erhai_cpu_fixed1_khz,
    &sysctl__kern_erhai_cpu_cap0_khz, &sysctl__kern_erhai_cpu_cap1_khz,
    &sysctl__kern_erhai_cpu_all_clusters};
uint64_t nowUs(void *) {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}
void delayUs(void *, uint32_t us) {
    if (us >= 1000) IOSleep((us + 999) / 1000);
    else IODelay(us);
}
struct Region {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *base = nullptr;
    bool open(uint64_t pa, uint32_t bytes) {
        auto *mem = IODeviceMemory::withRange(pa, bytes);
        map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        OSSafeReleaseNULL(mem);
        if (map) base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        return map;
    }
    uint32_t read(unsigned offset) const { return base[offset / 4]; }
    void write(unsigned offset, uint32_t value) {
        base[offset / 4] = value;
        __builtin_arm_dsb(0xf);
    }
    void close() { OSSafeReleaseNULL(map); base = nullptr; }
};
struct MmioMap {
    IOMemoryMap *map = nullptr;
    volatile void *addr = nullptr;
    bool open(uint64_t pa, uint32_t bytes) {
        if (!pa || !bytes) return false;
        const uint64_t page = pa & ~0xfffULL;
        const uint64_t offset = pa & 0xfffULL;
        const uint64_t span = (offset + bytes + 0xfffULL) & ~0xfffULL;
        auto *mem = IODeviceMemory::withRange(page, span);
        map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        OSSafeReleaseNULL(mem);
        if (!map) return false;
        addr = reinterpret_cast<volatile void *>(map->getVirtualAddress() + offset);
        return true;
    }
    void close() { OSSafeReleaseNULL(map); addr = nullptr; }
};
// The connector thermistors' last good readings, for the charge pump driver (piano_thermal_connector). The lock lives
// as long as the kernel: a reader may come at any time.
struct ConnectorReading { int32_t milliC; uint64_t atMs; bool valid; };
constexpr unsigned kConnectors = sizeof(adc::connectors) / sizeof(adc::connectors[0]);
IOSimpleLock *connectorLock;
ConnectorReading connectorReadings[kConnectors];
void storeConnector(unsigned i, const ConnectorReading &r) {
    IOSimpleLock *lock = __atomic_load_n(&connectorLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    IOSimpleLockLock(lock);
    connectorReadings[i] = r;
    IOSimpleLockUnlock(lock);
}
void halt(thread_call_param_t, thread_call_param_t) {
    static char reason[] = "Critical TSENS temperature";
    reboot_kernel(RB_HALT, reason);
}
// Each thread's utilisation follows it across cores (Governor.h). The scheduler calls this on
// every context switch, interrupts disabled, from the core doing the switch.
governor::Tracker tracker;
// Per-domain state shared between the IRQ-disabled csw fast-switch path and the 100 ms poll loop.
struct SchedState {
    scmi::Domain domains[2]{};
    scmi::FastChannel fcSet[2]{};
    int8_t coreDomain[governor::Tracker::kCores]{};
    uint64_t domainMask[2]{};
    uint32_t maxKhz[2]{};
    uint32_t curKhz[2]{};
    governor::SchedutilDomain sched[2]{};
    IOSimpleLock *fcLock[2]{};
    uint64_t levelChanges[2]{};
    uint64_t cswUpdates[2]{};
    uint32_t active = 0;
    uint32_t fastSwitchReady = 0;
} schedState;
int config SYSCTL_HANDLER_ARGS {
    int value = __atomic_load_n(static_cast<int *>(arg1), __ATOMIC_RELAXED);
    int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || (arg1 == &cpuMode && value > 2) || (arg1 == &allClusters && value > 1)) return EINVAL;
    if (arg1 == &cpuMode && value == 2 && !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE))
        return EOPNOTSUPP;
    __atomic_store_n(static_cast<int *>(arg1), value, __ATOMIC_RELAXED);
    return 0;
}
// Serialises a domain's fast-channel writers (Linux sugov_update_shared's update_lock): the csw
// callback on any of its cores and the thermal poll. Allocated once and never freed.
struct FcGuard {
    IOSimpleLock *lock;
    IOInterruptState state;
    explicit FcGuard(IOSimpleLock *l) : lock(l), state(IOSimpleLockLockDisableInterrupt(l)) {}
    ~FcGuard() { IOSimpleLockUnlockEnableInterrupt(lock, state); }
    FcGuard(const FcGuard &) = delete;
    FcGuard &operator=(const FcGuard &) = delete;
};
// The scheduler keeps 64 bytes per thread for the controller (osfmk/arm/thread.h perfcontrol_state).
static_assert(sizeof(governor::ThreadLoad) <= 64, "perfcontrol state");
governor::ThreadLoad *threadLoad(struct perfcontrol_thread_data *thread) {
    return thread && thread->perfctl_class != PERFCONTROL_CLASS_IDLE ?
        static_cast<governor::ThreadLoad *>(thread->perfctl_state) : nullptr;
}
void contextSwitch(perfcontrol_event, uint32_t cpu, uint64_t timestamp, uint32_t,
                   struct perfcontrol_thread_data *offcore, struct perfcontrol_thread_data *oncore,
                   struct perfcontrol_cpu_counters *, uint64_t *) {
    const int8_t d = cpu < governor::Tracker::kCores ? schedState.coreDomain[cpu] : -1;
    const uint32_t curKhz = d >= 0 ? __atomic_load_n(&schedState.curKhz[d], __ATOMIC_RELAXED) : 0;
    const uint32_t maxKhz = d >= 0 ? schedState.maxKhz[d] : 0;
    tracker.contextSwitch(cpu, timestamp, threadLoad(offcore), threadLoad(oncore), curKhz, maxKhz);
    if (d < 0 || !schedState.domains[d].count ||
        !__atomic_load_n(&schedState.active, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
        !schedState.fcSet[d].ready() ||
        __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2) return;
    auto &ds = schedState.sched[d];
    if (!ds.shouldUpdate(timestamp)) return;
    const uint32_t reqKhz = tracker.domainDemandKhz(schedState.domainMask[d], timestamp, curKhz, maxKhz);
    unsigned target = scmi::slowestAtLeast(schedState.domains[d], reqKhz);
    const uint32_t curTarget = __atomic_load_n(&ds.nextLevel, __ATOMIC_RELAXED);
    const uint32_t idleNow = tracker.idleCount(cpu);
    if (target < curTarget) {
        if (ds.holdFreq(cpu, idleNow)) target = curTarget;
    } else {
        __atomic_store_n(&ds.savedIdle[cpu], idleNow, __ATOMIC_RELAXED);
    }
    target = ds.clampLevel(target);
    if (target == curTarget) return;
    FcGuard guard(schedState.fcLock[d]);
    if (!__atomic_load_n(&schedState.active, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2 ||
        !schedState.fcSet[d].ready()) return;
    unsigned appliedTarget = 0;
    if (ds.commitFast(timestamp, target, false, &appliedTarget)) {
        scmi::fastLevelSet(schedState.fcSet[d], schedState.domains[d], appliedTarget);
        __atomic_store_n(&schedState.curKhz[d], schedState.domains[d].levels[appliedTarget].khz, __ATOMIC_RELEASE);
        __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&schedState.cswUpdates[d], 1u, __ATOMIC_RELAXED);
    }
}
struct sched_perfcontrol_callbacks callbacks;
void setArray(IOService *service, const char *name, const uint64_t *values, unsigned count) {
    auto *array = OSArray::withCapacity(count);
    for (unsigned i = 0; array && i < count; ++i) {
        auto *number = OSNumber::withNumber(values[i], 64);
        if (number) array->setObject(number);
        OSSafeReleaseNULL(number);
    }
    if (array) service->setProperty(name, array);
    OSSafeReleaseNULL(array);
}
bool gpuCeiling(unsigned khz) {
    auto *matching = IOService::serviceMatching("PianoA830");
    auto *service = matching ? IOService::copyMatchingService(matching) : nullptr;
    OSSafeReleaseNULL(matching);
    if (!service) return false;
    auto ret = service->callPlatformFunction("piano-gpu-ceiling", false,
                           reinterpret_cast<void *>(uintptr_t(khz)), nullptr, nullptr, nullptr);
    service->release();
    return ret == kIOReturnSuccess;
}
}
// The last good reading of the connector thermistor `name` (board.toml [thermal]) and its uptime in ms: 0, or -61 for
// a channel without one (not read yet, or failed for the boot), -2 for a name that is not a connector.
extern "C" int piano_thermal_connector(const char *name, int32_t *milliC, uint64_t *atMs) {
    IOSimpleLock *lock = __atomic_load_n(&connectorLock, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; name && i < kConnectors; ++i) {
        if (strcmp(adc::connectors[i].name, name)) continue;
        if (!lock) return -61;
        IOSimpleLockLock(lock);
        const ConnectorReading r = connectorReadings[i];
        IOSimpleLockUnlock(lock);
        if (!r.valid) return -61;
        *milliC = r.milliC;
        *atMs = r.atMs;
        return 0;
    }
    return -2;
}

class PianoThermal : public IOService {
    OSDeclareDefaultStructors(PianoThermal)
    Region tm[4], shm, mbox, spmi[4];
    MmioMap fcSetChanMap[2], fcSetDbMap[2], fcGetMap[2];
    adc::Adc adc;
    bool adcReady = false;
    scmi::Channel channel;
    scmi::Domain domains[2]{};
    scmi::FastChannel fcGet[2]{};
    int saved[2] = {-1, -1}, applied[2] = {-1, -1};
    uint64_t boostSamples[2]{};
    uint64_t residency[2][scmi::kMaxLevels]{}, residencyStamp[2]{};
    int residencyLevel[2] = {-1, -1};
    bool taskDemand = false, fastSwitchReady = false;
    char fastSwitchReason[128]{};
    int appliedClassPolicy = -1;
    void applyClassPolicy();
    unsigned active[3]{}, gpuKhz = 0, xoStage = 0, lastPressure[2]{};
    adc::Err connectorErr[sizeof(adc::connectors) / sizeof(adc::connectors[0])]{};
    bool parked = false, halting = false, attached = false;
    uint64_t polls = 0;
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *timer = nullptr;
    thread_call_t shutdownCall = nullptr;
    void initScmi();
    void initAdc();
    void readConnectors();
    void scaleCpu(unsigned domain, unsigned pressure, uint64_t now, bool critical);
    void poll();
    void cleanup();
    static void tick(OSObject *owner, IOTimerEventSource *) { static_cast<PianoThermal *>(owner)->poll(); }
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
};
OSDefineMetaClassAndStructors(PianoThermal, IOService)

void PianoThermal::initScmi() {
    fastSwitchReady = false;
    fastSwitchReason[0] = 0;
    for (auto &lock : schedState.fcLock)
        if (!lock) lock = IOSimpleLockAlloc();
    if (!schedState.fcLock[0] || !schedState.fcLock[1] || !shm.open(scmi::kShmemTx, 4096) || !mbox.open(scmi::kMboxTx, 4096)) {
        snprintf(fastSwitchReason, sizeof(fastSwitchReason), "scmi transport setup failed");
        __atomic_store_n(&cpuMode, 0, __ATOMIC_RELEASE);
        setProperty("cpu-fast-switch", false);
        setProperty("cpu-mode2-disabled-reason", fastSwitchReason);
        return;
    }
    channel.io = {this,
        [](void *p, uint32_t o) { return static_cast<PianoThermal *>(p)->shm.read(o); },
        [](void *p, uint32_t o, uint32_t v) { static_cast<PianoThermal *>(p)->shm.write(o, v); },
        [](void *p) { static_cast<PianoThermal *>(p)->mbox.write(scmi::kDoorbell, 1); }, nowUs, delayUs};
    scmi::Protocol protocol{};
    int r = scmi::queryProtocol(channel, protocol);
    if (r) {
        snprintf(fastSwitchReason, sizeof(fastSwitchReason), "scmi protocol unavailable (%d)", r);
        __atomic_store_n(&cpuMode, 0, __ATOMIC_RELEASE);
        setProperty("cpu-fast-switch", false);
        setProperty("cpu-mode2-disabled-reason", fastSwitchReason);
        IOLog("PianoThermal: SCMI protocol unavailable (%d)\n", r);
        return;
    }
    int32_t fcSetStatus[2] = {-1, -1};
    bool anyDomain = false, allFast = true;
    for (unsigned d = 0; d < 2 && d < protocol.domains; ++d) {
        r = scmi::describeDomain(channel, protocol.version, d, domains[d]);
        if (r) domains[d].count = 0;
        if (domains[d].count) {
            anyDomain = true;
            scmi::DomainFastChannels fcDesc{};
            scmi::describeDomainFastChannels(channel, domains[d], d, fcDesc);
            fcSetStatus[d] = fcDesc.setStatus;
            if (fcDesc.get.valid && fcGetMap[d].open(fcDesc.get.chanAddr, fcDesc.get.chanSize)) {
                fcGet[d].chan = reinterpret_cast<volatile uint32_t *>(fcGetMap[d].addr);
                fcGet[d].rateLimitUs = fcDesc.get.rateLimitUs;
            }
            if (fcDesc.set.valid && fcSetChanMap[d].open(fcDesc.set.chanAddr, fcDesc.set.chanSize)) {
                if (!fcDesc.set.hasDoorbell || fcSetDbMap[d].open(fcDesc.set.dbAddr, fcDesc.set.dbWidth)) {
                    schedState.fcSet[d].chan = reinterpret_cast<volatile uint32_t *>(fcSetChanMap[d].addr);
                    schedState.fcSet[d].db = fcSetDbMap[d].addr;
                    schedState.fcSet[d].dbWidth = fcDesc.set.dbWidth;
                    schedState.fcSet[d].dbSet = fcDesc.set.dbSet;
                    schedState.fcSet[d].dbPreserve = fcDesc.set.dbPreserve;
                    schedState.fcSet[d].rateLimitUs = fcDesc.set.rateLimitUs;
                } else {
                    fcSetChanMap[d].close();
                }
            }
            if (!domains[d].canSet || !schedState.fcSet[d].ready()) {
                allFast = false;
                if (!fastSwitchReason[0]) {
                    if (!domains[d].canSet)
                        snprintf(fastSwitchReason, sizeof(fastSwitchReason), "domain %u cannot set level", d);
                    else if (!(domains[d].attributes & scmi::kDomFastChannel))
                        snprintf(fastSwitchReason, sizeof(fastSwitchReason), "domain %u has no fastchannel attribute", d);
                    else if (fcSetStatus[d])
                        snprintf(fastSwitchReason, sizeof(fastSwitchReason),
                                 "domain %u LEVEL_SET fastchannel status %d (%s)",
                                 d, fcSetStatus[d], scmi::statusName(fcSetStatus[d]));
                    else
                        snprintf(fastSwitchReason, sizeof(fastSwitchReason),
                                 "domain %u LEVEL_SET fastchannel map failed", d);
                }
            }
            if (!fcGet[d].ready() || !scmi::fastLevelGet(fcGet[d], domains[d], saved[d]))
                scmi::levelGet(channel, domains[d], d, saved[d]);
            applied[d] = saved[d];
            char name[48];
            snprintf(name, sizeof(name), "cpu%u-boot-khz", d);
            if (saved[d] >= 0) setProperty(name, domains[d].levels[saved[d]].khz, 32);
            snprintf(name, sizeof(name), "cpu%u-levels-khz", d);
            uint32_t levels[scmi::kMaxLevels];
            for (unsigned i = 0; i < domains[d].count; ++i) levels[i] = domains[d].levels[i].khz;
            setProperty(name, levels, domains[d].count * sizeof(uint32_t));
            snprintf(name, sizeof(name), "cpu%u-max-khz", d);
            setProperty(name, domains[d].levels[domains[d].count - 1].khz, 32);
            snprintf(name, sizeof(name), "cpu%u-can-set", d);
            setProperty(name, domains[d].canSet);
            snprintf(name, sizeof(name), "cpu%u-fc-set", d);
            setProperty(name, schedState.fcSet[d].ready());
            snprintf(name, sizeof(name), "cpu%u-fc-get", d);
            setProperty(name, fcGet[d].ready());
        }
        IOLog("PianoThermal: SCMI domain %u levels %u status %d fcSet %d(%s) fcGet %d(%s)\n",
              d, domains[d].count, r,
              schedState.fcSet[d].ready() ? 1 : 0, scmi::statusName(fcSetStatus[d]),
              fcGet[d].ready() ? 1 : 0, fcGet[d].ready() ? "ready" : "msg");
    }
    fastSwitchReady = anyDomain && allFast;
    if (fastSwitchReady) {
        __atomic_store_n(&schedState.fastSwitchReady, 1u, __ATOMIC_RELEASE);
        setProperty("cpu-fast-switch", true);
    } else {
        if (!fastSwitchReason[0]) snprintf(fastSwitchReason, sizeof(fastSwitchReason), "no perf domains");
        __atomic_store_n(&cpuMode, 0, __ATOMIC_RELEASE);
        setProperty("cpu-fast-switch", false);
        setProperty("cpu-mode2-disabled-reason", fastSwitchReason);
        IOLog("PianoThermal: mode 2 unavailable (%s); running in mode 0\n", fastSwitchReason);
    }
}

void PianoThermal::initAdc() {
    using namespace adc;
    if (!spmi[0].open(kSpmiCore, kCoreBytes) || !spmi[1].open(kSpmiCnfg, kCnfgBytes) ||
        !spmi[2].open(kSpmiObsv, kObsvBytes)) return;
    Io io = {spmi, [](void *p, Win w, uint32_t o) { return static_cast<Region *>(p)[unsigned(w)].read(o); },
          [](void *p, Win w, uint32_t o, uint32_t v) { static_cast<Region *>(p)[unsigned(w)].write(o, v); }, delayUs, nowUs};
    if (adc.find(io) != Err::none ||
        !spmi[3].open(kSpmiChnls + uint64_t(kChnlStride) * adc.where.apid, kChnlBytes)) return;
    Survey survey;
    if (adc.survey(survey) != Err::none) return;
    adc.enableWrites();
    adcReady = true;
}

// The connector thermistors (board.toml [thermal]), published for the charge pump's guard. A channel that fails stays
// off for the boot with its reason published, as the ADC driver's per-channel errors mean.
void PianoThermal::readConnectors() {
    for (unsigned i = 0; i < sizeof(adc::connectors) / sizeof(adc::connectors[0]) && adcReady; ++i) {
        const auto &c = adc::connectors[i];
        if (connectorErr[i] != adc::Err::none) continue;
        adc::Reading reading;
        connectorErr[i] = adc.convert(c, reading);
        char key[48];
        snprintf(key, sizeof(key), "%s-code", c.name);
        setProperty(key, reading.code, 32);
        snprintf(key, sizeof(key), "%s-status", c.name);
        setProperty(key, adc::errName(connectorErr[i]));
        snprintf(key, sizeof(key), "%s-mC", c.name);
        storeConnector(i, {reading.milliC, nowUs(nullptr) / 1000, connectorErr[i] == adc::Err::none});
        if (connectorErr[i] == adc::Err::none) setProperty(key, uint64_t(uint32_t(reading.milliC)), 32);
        else {
            removeProperty(key);
            IOLog("PianoThermal: %s unavailable (%s)\n", c.name, adc::errName(connectorErr[i]));
            if (adc.stopped != adc::Err::none) adcReady = false;
        }
    }
}

void PianoThermal::applyClassPolicy() {
    const int value = __atomic_load_n(&allClusters, __ATOMIC_RELAXED);
    if (value == appliedClassPolicy) return;
    // The native platform supplies no Apple performance controller. AMP's
    // static default otherwise confines utility/background work to E cores,
    // even with a runnable queue and idle P cores (processor.c).
    // Follow the thread group's recommendation; QoS priorities stay in force.
    sched_perfcontrol_inherit_recommendation_from_tg(PERFCONTROL_CLASS_UTILITY, value != 0);
    sched_perfcontrol_inherit_recommendation_from_tg(PERFCONTROL_CLASS_BACKGROUND, value != 0);
    appliedClassPolicy = value;
    setProperty("all-clusters", value != 0);
}

void PianoThermal::scaleCpu(unsigned d, unsigned pressure, uint64_t now, bool critical) {
    auto &dom = domains[d];
    if (!dom.count) return;
    const int rawMode = __atomic_load_n(&cpuMode, __ATOMIC_RELAXED);
    const int effectiveMode = (rawMode == 2 && !fastSwitchReady) ? 0 : rawMode;
    const unsigned cap = __atomic_load_n(d ? &cap1 : &cap0, __ATOMIC_RELAXED);
    const unsigned fixed = __atomic_load_n(d ? &fixed1 : &fixed0, __ATOMIC_RELAXED);

    unsigned ceiling = dom.count - 1;
    if (critical) {
        ceiling = 0;
    } else {
        if (effectiveMode == 0 && saved[d] >= 0) ceiling = unsigned(saved[d]);
        else if (effectiveMode == 1 && fixed) ceiling = scmi::fastestAtMost(dom, fixed);
        if (cap) {
            const unsigned capLevel = scmi::fastestAtMost(dom, cap);
            if (ceiling > capLevel) ceiling = capLevel;
        }
        if (pressure == 2) ceiling = 0;
        else if (pressure == 1 && ceiling) --ceiling;
    }

    auto &ds = schedState.sched[d];
    const uint32_t curKhz = __atomic_load_n(&schedState.curKhz[d], __ATOMIC_RELAXED);
    const uint32_t reqKhz = (taskDemand && !critical)
        ? tracker.domainDemandKhz(schedState.domainMask[d], now, curKhz, schedState.maxKhz[d])
        : 0;

    int status = 0;
    if (schedState.fcSet[d].ready()) {
        FcGuard guard(schedState.fcLock[d]);
        __atomic_store_n(&ds.maxLevel, ceiling, __ATOMIC_RELEASE);
        if (dom.canSet) {
            if (critical) {
                scmi::fastLevelSet(schedState.fcSet[d], dom, 0);
                __atomic_store_n(&ds.lastUpdate, now, __ATOMIC_RELEASE);
                __atomic_store_n(&ds.nextLevel, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&schedState.curKhz[d], dom.levels[0].khz, __ATOMIC_RELEASE);
                if (applied[d] != 0) __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
                applied[d] = 0;
            } else if (effectiveMode != 2) {
                if (applied[d] < 0 || ceiling != __atomic_load_n(&ds.nextLevel, __ATOMIC_RELAXED)) {
                    scmi::fastLevelSet(schedState.fcSet[d], dom, ceiling);
                    __atomic_store_n(&ds.lastUpdate, now, __ATOMIC_RELEASE);
                    __atomic_store_n(&ds.nextLevel, ceiling, __ATOMIC_RELEASE);
                    __atomic_store_n(&schedState.curKhz[d], dom.levels[ceiling].khz, __ATOMIC_RELEASE);
                    applied[d] = int(ceiling);
                    __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
                }
            } else {
                const unsigned curNext = __atomic_load_n(&ds.nextLevel, __ATOMIC_RELAXED);
                const bool overCap = curNext > ceiling;
                const unsigned desired = overCap ? ceiling : scmi::slowestAtLeast(dom, reqKhz);
                unsigned committed = 0;
                if (ds.commitFast(now, desired, overCap, &committed)) {
                    scmi::fastLevelSet(schedState.fcSet[d], dom, committed);
                    __atomic_store_n(&schedState.curKhz[d], dom.levels[committed].khz, __ATOMIC_RELEASE);
                    applied[d] = int(committed);
                    __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
                } else {
                    applied[d] = int(curNext);
                }
            }
        }
    } else {
        __atomic_store_n(&ds.maxLevel, ceiling, __ATOMIC_RELEASE);
        if (dom.canSet && (critical || applied[d] < 0 || int(ceiling) != applied[d])) {
            status = scmi::levelSet(channel, dom, d, ceiling);
            if (!status) {
                applied[d] = int(ceiling);
                __atomic_store_n(&ds.nextLevel, ceiling, __ATOMIC_RELEASE);
                __atomic_store_n(&schedState.curKhz[d], dom.levels[ceiling].khz, __ATOMIC_RELEASE);
                __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
            }
        }
    }

    if (critical) return;

    // Time at each level: the level read at the previous poll held until this one.
    if (residencyLevel[d] >= 0 && now > residencyStamp[d]) residency[d][residencyLevel[d]] += now - residencyStamp[d];
    residencyStamp[d] = now;

    int current = -1;
    int readStatus = 0;
    if (fcGet[d].ready()) {
        if (!scmi::fastLevelGet(fcGet[d], dom, current)) readStatus = -2;
    } else {
        readStatus = scmi::levelGet(channel, dom, d, current);
        if (!readStatus && current < 0) readStatus = -2;
    }
    if (!status) status = readStatus;
    residencyLevel[d] = (!status && current >= 0) ? current : -1;

    const unsigned publishedTarget = (effectiveMode == 2)
        ? __atomic_load_n(&ds.nextLevel, __ATOMIC_RELAXED)
        : ceiling;
    if (!status && current == int(dom.count - 1) && publishedTarget == dom.count - 1) ++boostSamples[d];

    char name[48];
    snprintf(name, sizeof(name), "cpu%u-target-khz", d); setProperty(name, dom.levels[publishedTarget].khz, 32);
    snprintf(name, sizeof(name), "cpu%u-ceiling-khz", d); setProperty(name, dom.levels[ceiling].khz, 32);
    snprintf(name, sizeof(name), "cpu%u-thermal-pressure", d); setProperty(name, pressure, 32);
    snprintf(name, sizeof(name), "cpu%u-boost-samples", d); setProperty(name, boostSamples[d], 64);
    snprintf(name, sizeof(name), "cpu%u-level-changes", d);
    setProperty(name, __atomic_load_n(&schedState.levelChanges[d], __ATOMIC_RELAXED), 64);
    snprintf(name, sizeof(name), "cpu%u-csw-updates", d);
    setProperty(name, __atomic_load_n(&schedState.cswUpdates[d], __ATOMIC_RELAXED), 64);
    uint64_t ms[scmi::kMaxLevels];
    for (unsigned i = 0; i < dom.count; ++i) { absolutetime_to_nanoseconds(residency[d][i], &ms[i]); ms[i] /= 1000000; }
    snprintf(name, sizeof(name), "cpu%u-residency-ms", d); setArray(this, name, ms, dom.count);
    snprintf(name, sizeof(name), "cpu%u-current-khz", d);
    if (!status && current >= 0) setProperty(name, dom.levels[current].khz, 32);
    else removeProperty(name);
    snprintf(name, sizeof(name), "cpu%u-scmi-status", d); setProperty(name, uint32_t(status), 32);
    snprintf(name, sizeof(name), "cpu%u-demand-khz", d); setProperty(name, reqKhz, 32);
}

void PianoThermal::poll() {
    const uint64_t tickNum = polls++;
    const bool doXo = adcReady && (tickNum % 10) == 1;
    const bool doLog = (tickNum % 600) == 0;
    applyClassPolicy();
    bool critical = false;
    for (unsigned c = 0; c < 4; ++c) {
        if (!tm[c].base) continue;
        int peak = -2049;
        unsigned hottest = 0, valid = 0;
        for (unsigned s = 0; s < erhai::tsens[c].count; ++s) {
            // Linux tsens_read_temp (drivers/thermal/qcom/tsens.c, MAX_READ_RETRY): up to three reads for a sample with the
            // VALID bit; without one, the second read when it equals the first, else the third when it equals the second.
            // A sensor read once and skipped on a clear VALID bit dropped out of 5-9 % of the samples on this tablet.
            uint32_t reads[3] = {}, raw = 0;
            bool got = false;
            for (unsigned r = 0; r < 3 && !got; ++r) {
                reads[r] = tm[c].read(0xa0 + 4 * s);
                if (reads[r] & (1u << 21)) { raw = reads[r]; got = true; }
            }
            if (!got) {
                if ((reads[0] & 0xfff) == (reads[1] & 0xfff)) raw = reads[1];
                else if ((reads[1] & 0xfff) == (reads[2] & 0xfff)) raw = reads[2];
                else continue;
            }
            int temp = int(raw & 0xfff);
            if (temp & 0x800) temp -= 4096;
            if (temp > peak) { peak = temp; hottest = s; }
            ++valid;
            if (temp >= erhai::critical) critical = true;
            if (s == 0 || s > erhai::tsens[c].passiveLast) continue;
            int trip = c == 2 ? erhai::gpuTrip : erhai::cpuTrip;
            int hyst = c == 2 ? erhai::gpuHyst : erhai::cpuHyst;
            if (temp >= trip) active[c] |= 1u << s;
            if (temp < trip - hyst) active[c] &= ~(1u << s);
        }
        if (doLog || critical) {
            if (valid) IOLog("PianoThermal: TSENS%u peak s%u = %d deci-C (%u valid)\n", c, hottest, peak, valid);
            else IOLog("PianoThermal: TSENS%u no valid sensors\n", c);
        }
    }
    if (critical) {
        const uint64_t critNow = mach_absolute_time();
        for (unsigned d = 0; d < 2; ++d) scaleCpu(d, 2, critNow, true);
        piano_thermal_state = 3;
        adreno830_dcvs_park();
        if (!halting) {
            halting = true;
            IOLog("PianoThermal: critical trip, requesting halt\n");
            thread_call_enter(shutdownCall);
        }
        timer->setTimeoutMS(1000);
        return;
    }
    if (doXo) {
        adc::Reading reading;
        auto err = adc.convert(adc::xo, reading);
        if (err == adc::Err::none) {
            int t = reading.milliC;
            if (t >= erhai::xoUpper) xoStage = 2;
            else if (!xoStage && t >= erhai::xoPassive) xoStage = 1;
            else if (t < erhai::xoClear) xoStage = 0;
            if (doLog || t >= erhai::xoHot) IOLog("PianoThermal: XO %d mC stage %u\n", t, xoStage);
        } else if (doLog || adc.stopped != adc::Err::none) {
            IOLog("PianoThermal: XO unavailable (%s)\n", adc::errName(err));
            if (adc.stopped != adc::Err::none) adcReady = false;
        }
        readConnectors();
    }
    const uint64_t now = mach_absolute_time();
    for (unsigned d = 0; d < 2; ++d) {
        lastPressure[d] = active[d] ? 2 : xoStage;
        if (!domains[d].count) continue;
        scaleCpu(d, lastPressure[d], now, false);
    }
    unsigned cap = active[2] ? erhai::lowestGpuKhz : (xoStage ? erhai::xoGpuKhz : 0);
    if (!parked && gpuKhz != cap) {
        if (gpuCeiling(cap)) gpuKhz = cap;
        else if (cap) { adreno830_dcvs_park(); parked = true; }
    }
    piano_thermal_state = (active[0] || active[1] || active[2] || xoStage) ? 2 : 0;
    if (doLog) {
        uint32_t flags = 0;
        int temperature = adreno830_thermal_state(&flags);
        IOLog("PianoThermal: GPU %d deci-C flags %#x; thermal state %d\n", temperature, flags, piano_thermal_state);
    }
    timer->setTimeoutMS(kThermalPeriodMs);
}

void PianoThermal::cleanup() {
    __atomic_store_n(&schedState.fastSwitchReady, 0u, __ATOMIC_RELEASE);
    for (unsigned d = 0; d < 2; ++d) {
        schedState.fcSet[d] = {};
        fcGet[d] = {};
    }
    if (__atomic_exchange_n(&attached, false, __ATOMIC_ACQ_REL)) {
        timer->cancelTimeout();
        loop->removeEventSource(timer);
    }
    if (shutdownCall) {
        thread_call_cancel_wait(shutdownCall);
        thread_call_free(shutdownCall);
        shutdownCall = nullptr;
    }
    OSSafeReleaseNULL(timer);
    OSSafeReleaseNULL(loop);
    for (unsigned d = 0; d < 2; ++d) {
        fcSetChanMap[d].close();
        fcSetDbMap[d].close();
        fcGetMap[d].close();
    }
    for (auto &r : tm) r.close();
    for (auto &r : spmi) r.close();
    shm.close(); mbox.close();
}

bool PianoThermal::start(IOService *provider) {
    if (!IOService::start(provider)) return false;
    if (!connectorLock) __atomic_store_n(&connectorLock, IOSimpleLockAlloc(), __ATOMIC_RELEASE);
    for (unsigned c = 0; c < 4; ++c) {
        if (!tm[c].open(erhai::tsens[c].tm, 4096))
            IOLog("PianoThermal: cannot map TSENS%u\n", c);
    }
    loop = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, tick);
    shutdownCall = thread_call_allocate(halt, nullptr);
    const bool ready = loop && timer && shutdownCall &&
                     loop->addEventSource(timer) == kIOReturnSuccess;
    __atomic_store_n(&attached, ready, __ATOMIC_RELEASE);
    if (!ready) {
        cleanup();
        return false;
    }
    initScmi();
    for (auto *oid : controls) sysctl_register_oid(oid);
    for (unsigned d = 0; d < 2; ++d) {
        schedState.domains[d] = domains[d];
        if (!domains[d].count) continue;
        schedState.maxKhz[d] = domains[d].levels[domains[d].count - 1].khz;
        const uint32_t initKhz = saved[d] >= 0 ? domains[d].levels[saved[d]].khz : schedState.maxKhz[d];
        __atomic_store_n(&schedState.curKhz[d], initKhz, __ATOMIC_RELEASE);
        __atomic_store_n(&schedState.sched[d].nextLevel, saved[d] >= 0 ? uint32_t(saved[d]) : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&schedState.sched[d].maxLevel, uint32_t(domains[d].count - 1), __ATOMIC_RELEASE);
        const uint32_t rlUs = governor::rateLimitUs(domains[d], schedState.fcSet[d].rateLimitUs);
        nanoseconds_to_absolutetime(uint64_t(rlUs) * 1000ULL, &schedState.sched[d].rateLimitAbs);
        char name[48];
        snprintf(name, sizeof(name), "cpu%u-rate-limit-us", d);
        setProperty(name, rlUs, 32);
    }
    if (fastSwitchReady) {
        for (auto &cd : schedState.coreDomain) cd = -1;
        schedState.domainMask[0] = schedState.domainMask[1] = 0;
        const auto *topology = ml_get_topology_info();
        for (unsigned i = 0; topology && i < topology->num_cpus && i < governor::Tracker::kCores; ++i) {
            const unsigned d = (topology->cpus[i].phys_id >> 16) & 255;
            const unsigned cid = topology->cpus[i].cpu_id;
            if (d < 2 && cid < governor::Tracker::kCores) {
                schedState.coreDomain[cid] = int8_t(d);
                schedState.domainMask[d] |= uint64_t(1) << cid;
            }
        }
        nanoseconds_to_absolutetime(32 * NSEC_PER_MSEC, &tracker.halfLife);   // PELT's half-life
        tracker.base = mach_absolute_time();
        callbacks = {};
        callbacks.version = SCHED_PERFCONTROL_CALLBACKS_VERSION_5;
        callbacks.csw = contextSwitch;
        __atomic_store_n(&schedState.active, 1u, __ATOMIC_RELEASE);
        sched_perfcontrol_register_callbacks(&callbacks, sizeof(governor::ThreadLoad));
        taskDemand = true;
    }
    setProperty("task-demand", taskDemand);
    applyClassPolicy();
    initAdc();
    IOLog("PianoThermal: XO conversion %s\n", adcReady ? "available" : "unavailable");
    timer->setTimeoutMS(1);
    registerService();
    return true;
}
void PianoThermal::stop(IOService *provider) {
    __atomic_store_n(&schedState.active, 0u, __ATOMIC_RELEASE);
    if (taskDemand) { sched_perfcontrol_register_callbacks(nullptr, 0); taskDemand = false; }
    if (__atomic_exchange_n(&attached, false, __ATOMIC_ACQ_REL)) {
        timer->cancelTimeout();
        loop->removeEventSource(timer);
    }
    for (unsigned i = sizeof(controls) / sizeof(controls[0]); i > 0; --i) sysctl_unregister_oid(controls[i - 1]);
    for (unsigned d = 0; d < 2; ++d) {
        if (saved[d] < 0 || !domains[d].canSet) continue;
        if (schedState.fcSet[d].ready()) {
            FcGuard guard(schedState.fcLock[d]);
            scmi::fastLevelSet(schedState.fcSet[d], domains[d], unsigned(saved[d]));
        } else {
            scmi::levelSet(channel, domains[d], d, saved[d]);
        }
    }
    if (gpuKhz) gpuCeiling(0);
    cleanup();
    IOService::stop(provider);
}