// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: lenzhang/UniXNU-xiaomipad8pro@2438556c77c90c22c7b76e57eb8b40c44b35f1af
// GPU ceiling ABI and SCMI/TSENS transport follow PianoThermal, copyright 2026 Leo Zhang.
// Hardware reference: linux-sm8750 658c139dd9f3f51acd019545febb65f7a7956be2,
// drivers/thermal/qcom/tsens-v2.c and arch/arm64/boot/dts/qcom/sm8750-erhai.dts.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <sys/reboot.h>
#include <sys/sysctl.h>
#include <mach/processor_info.h>
#include <machine/machine_routines.h>
#include "Scmi.h"
#include "PmicAdc.h"
#include "PonObserver.h"
#include "ErhaiThermalConnectors.h"   // generated from boards/erhai/board.toml [thermal] (board-header.py)
#include "Governor.h"
using namespace pianothermal;

extern "C" {
kern_return_t processor_info(processor_t, processor_flavor_t, host_t *, processor_info_t, mach_msg_type_number_t *);
processor_t cpu_to_processor(int);
void adreno830_dcvs_park(void);
int32_t adreno830_thermal_state(uint32_t *flags);
volatile int32_t piano_thermal_state;
int reboot_kernel(int howto, char *message);
}

namespace {
// Configuration is atomic; only the workloop owns the SCMI channel.
// 0 restores the boot level, 1 fixes the requested kHz, 2 follows the CPU demand (Governor.h).
int cpuMode=2, fixed0=0, fixed1=0, cap0=0, cap1=0, allClusters=1;
int config SYSCTL_HANDLER_ARGS {
    int value=__atomic_load_n(static_cast<int *>(arg1),__ATOMIC_RELAXED);
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<0 || (arg1==&cpuMode && value>2) || (arg1==&allClusters && value>1)) return EINVAL;
    __atomic_store_n(static_cast<int *>(arg1),value,__ATOMIC_RELAXED);
    return 0;
}
SYSCTL_NODE_MANUAL(_kern, OID_AUTO, erhai_cpu, CTLFLAG_RW, 0, "CPU frequency policy");
#define CPU_CTL(name, ptr, description) \
    SYSCTL_OID_MANUAL(_kern_erhai_cpu, OID_AUTO, name, CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED, ptr, 0, config, "I", description)
CPU_CTL(mode,&cpuMode,"0 boot, 1 fixed, 2 load governor");
CPU_CTL(all_clusters,&allClusters,"Allow utility/background thread groups on all CPU clusters");
CPU_CTL(fixed0_khz,&fixed0,"Domain 0 fixed kHz; 0 firmware maximum");
CPU_CTL(fixed1_khz,&fixed1,"Domain 1 fixed kHz; 0 firmware maximum");
CPU_CTL(cap0_khz,&cap0,"Domain 0 ceiling; 0 firmware maximum");
CPU_CTL(cap1_khz,&cap1,"Domain 1 ceiling; 0 firmware maximum");
struct sysctl_oid *controls[]={&sysctl__kern_erhai_cpu,&sysctl__kern_erhai_cpu_mode,
    &sysctl__kern_erhai_cpu_fixed0_khz,&sysctl__kern_erhai_cpu_fixed1_khz,
    &sysctl__kern_erhai_cpu_cap0_khz,&sysctl__kern_erhai_cpu_cap1_khz,
    &sysctl__kern_erhai_cpu_all_clusters};
uint64_t nowUs(void *) {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}
void delayUs(void *, uint32_t us) {
    if (us >= 1000) IOSleep((us+999)/1000);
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
    uint32_t read(unsigned offset) const { return base[offset/4]; }
    void write(unsigned offset,uint32_t value) {
        base[offset/4]=value;
        __builtin_arm_dsb(0xf);
    }
    void close() { OSSafeReleaseNULL(map); base=nullptr; }
};
// The connector thermistors' last good readings, for the charge pump driver (piano_thermal_connector). The lock lives
// as long as the kernel: a reader may come at any time.
struct ConnectorReading { int32_t milliC; uint64_t atMs; bool valid; };
constexpr unsigned kConnectors=sizeof(adc::connectors)/sizeof(adc::connectors[0]);
IOSimpleLock *connectorLock;
ConnectorReading connectorReadings[kConnectors];
void storeConnector(unsigned i,const ConnectorReading &r) {
    IOSimpleLock *lock=__atomic_load_n(&connectorLock,__ATOMIC_ACQUIRE);
    if (!lock) return;
    IOSimpleLockLock(lock);
    connectorReadings[i]=r;
    IOSimpleLockUnlock(lock);
}
void halt(thread_call_param_t, thread_call_param_t) {
    static char reason[]="Critical TSENS temperature";
    reboot_kernel(RB_HALT,reason);
}
// Each thread's utilisation follows it across cores (Governor.h). The scheduler calls this on
// every context switch, interrupts disabled, from the core doing the switch.
governor::Tracker tracker;
// The scheduler keeps 64 bytes per thread for the controller (osfmk/arm/thread.h perfcontrol_state).
static_assert(sizeof(governor::ThreadLoad)<=64,"perfcontrol state");
governor::ThreadLoad *threadLoad(struct perfcontrol_thread_data *thread) {
    return thread && thread->perfctl_class!=PERFCONTROL_CLASS_IDLE ?
        static_cast<governor::ThreadLoad *>(thread->perfctl_state) : nullptr;
}
void contextSwitch(perfcontrol_event, uint32_t cpu, uint64_t timestamp, uint32_t,
                   struct perfcontrol_thread_data *offcore, struct perfcontrol_thread_data *oncore,
                   struct perfcontrol_cpu_counters *, uint64_t *) {
    tracker.contextSwitch(cpu,timestamp,threadLoad(offcore),threadLoad(oncore));
}
struct sched_perfcontrol_callbacks callbacks;
void setArray(IOService *service,const char *name,const uint64_t *values,unsigned count) {
    auto *array=OSArray::withCapacity(count);
    for (unsigned i=0; array && i<count; ++i) {
        auto *number=OSNumber::withNumber(values[i],64);
        if (number) array->setObject(number);
        OSSafeReleaseNULL(number);
    }
    if (array) service->setProperty(name,array);
    OSSafeReleaseNULL(array);
}
bool gpuCeiling(unsigned khz) {
    auto *matching = IOService::serviceMatching("PianoA830");
    auto *service = matching ? IOService::copyMatchingService(matching) : nullptr;
    OSSafeReleaseNULL(matching);
    if (!service) return false;
    auto ret = service->callPlatformFunction("piano-gpu-ceiling",false,
                           reinterpret_cast<void *>(uintptr_t(khz)),nullptr,nullptr,nullptr);
    service->release();
    return ret == kIOReturnSuccess;
}
}
// The last good reading of the connector thermistor `name` (board.toml [thermal]) and its uptime in ms: 0, or -61 for
// a channel without one (not read yet, or failed for the boot), -2 for a name that is not a connector.
extern "C" int piano_thermal_connector(const char *name,int32_t *milliC,uint64_t *atMs) {
    IOSimpleLock *lock=__atomic_load_n(&connectorLock,__ATOMIC_ACQUIRE);
    for (unsigned i=0; name && i<kConnectors; ++i) {
        if (strcmp(adc::connectors[i].name,name)) continue;
        if (!lock) return -61;
        IOSimpleLockLock(lock);
        const ConnectorReading r=connectorReadings[i];
        IOSimpleLockUnlock(lock);
        if (!r.valid) return -61;
        *milliC=r.milliC;
        *atMs=r.atMs;
        return 0;
    }
    return -2;
}

class PianoThermal : public IOService {
    OSDeclareDefaultStructors(PianoThermal)
    Region tm[4], shm, mbox, spmi[4];
    adc::Adc adc;
    bool adcReady=false;
    scmi::Channel channel;
    scmi::Domain domains[2]{};
    int saved[2]={-1,-1}, applied[2]={-1,-1};
    struct Load { uint32_t ticks[CPU_STATE_MAX]{}; bool valid=false; } loads[64];
    unsigned busy[2]{}, task[2]{}, demand[2]{}, sampleMs=100, cpus=0;
    uint64_t boostSamples[2]{}, raisedSamples[2]{}, levelChanges[2]{}, busyTicks[64]{};
    uint64_t residency[2][scmi::kMaxLevels]{}, residencyStamp[2]{};
    int residencyLevel[2]={-1,-1};
    bool taskDemand=false;
    int appliedClassPolicy=-1;
    void applyClassPolicy();
    void readLoad();
    unsigned active[3]{}, gpuKhz=0, xoStage=0;
    adc::Err connectorErr[sizeof(adc::connectors)/sizeof(adc::connectors[0])]{};
    bool parked=false, halting=false, attached=false;
    uint64_t polls=0;
    IOWorkLoop *loop=nullptr;
    IOTimerEventSource *timer=nullptr;
    thread_call_t shutdownCall=nullptr;
    void initScmi();
    void initPmic();
    void readConnectors();
    void scaleCpu(unsigned domain,unsigned pressure);
    void poll();
    void cleanup();
    static void tick(OSObject *owner,IOTimerEventSource *) { static_cast<PianoThermal *>(owner)->poll(); }
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
};
OSDefineMetaClassAndStructors(PianoThermal,IOService)

void PianoThermal::initScmi() {
    if (!shm.open(scmi::kShmemTx,4096) || !mbox.open(scmi::kMboxTx,4096)) return;
    channel.io={this,
        [](void *p,uint32_t o){return static_cast<PianoThermal *>(p)->shm.read(o);},
        [](void *p,uint32_t o,uint32_t v){static_cast<PianoThermal *>(p)->shm.write(o,v);},
        [](void *p){static_cast<PianoThermal *>(p)->mbox.write(scmi::kDoorbell,1);},nowUs,delayUs};
    scmi::Protocol protocol{};
    int r=scmi::queryProtocol(channel,protocol);
    if (r) { IOLog("PianoThermal: SCMI protocol unavailable (%d)\n",r); return; }
    for (unsigned d=0; d<2 && d<protocol.domains; ++d) {
        r=scmi::describeDomain(channel,protocol.version,d,domains[d]);
        if (r) domains[d].count=0;
        if (domains[d].count) {
            scmi::levelGet(channel,domains[d],d,saved[d]);
            applied[d]=saved[d];
            if (domains[d].rateLimitUs/1000+1>sampleMs) sampleMs=domains[d].rateLimitUs/1000+1;
            char name[48];
            snprintf(name,sizeof(name),"cpu%u-boot-khz",d);
            if (saved[d]>=0) setProperty(name,domains[d].levels[saved[d]].khz,32);
            snprintf(name,sizeof(name),"cpu%u-levels-khz",d);
            uint32_t levels[scmi::kMaxLevels];
            for (unsigned i=0;i<domains[d].count;++i) levels[i]=domains[d].levels[i].khz;
            setProperty(name,levels,domains[d].count*sizeof(uint32_t));
        }
        if (domains[d].count) {
            char name[48];
            snprintf(name,sizeof(name),"cpu%u-max-khz",d);
            setProperty(name,domains[d].levels[domains[d].count-1].khz,32);
            snprintf(name,sizeof(name),"cpu%u-can-set",d);
            setProperty(name,domains[d].canSet);
        }
        IOLog("PianoThermal: SCMI domain %u levels %u status %d\n",d,domains[d].count,r);
    }
}

static void publishPonLog(IOService *service, const adc::Io &io) {
    ponlog::Snapshot snapshot{};
    if (const char *error = ponlog::captureSpmi(io, snapshot)) {
        service->setProperty("pmic-pon-log", error);
        return;
    }
    OSArray *lines = OSArray::withCapacity(snapshot.count + 2);
    const bool ok = lines && ponlog::appendLines(snapshot, [&](const char *line) {
        OSString *s = OSString::withCString(line);
        const bool inserted = s && lines->setObject(s);
        OSSafeReleaseNULL(s);
        return inserted;
    });
    if (!ok || !service->setProperty("pmic-pon-log", lines))
        service->setProperty("pmic-pon-log", "snapshot allocation failed");
    OSSafeReleaseNULL(lines);
}

void PianoThermal::initPmic() {
    using namespace adc;
    if (!spmi[0].open(kSpmiCore,kCoreBytes) || !spmi[1].open(kSpmiCnfg,kCnfgBytes) ||
        !spmi[2].open(kSpmiObsv,kObsvBytes)) {
        setProperty("pmic-pon-log", "SPMI observer mapping unavailable");
        return;
    }
    Io io={spmi, [](void *p,Win w,uint32_t o){return static_cast<Region *>(p)[unsigned(w)].read(o);},
          [](void *p,Win w,uint32_t o,uint32_t v){static_cast<Region *>(p)[unsigned(w)].write(o,v);},delayUs,nowUs};
    publishPonLog(this, io);  // one boot snapshot, before opening the ADC owner channel
    if (adc.find(io)!=Err::none ||
        !spmi[3].open(kSpmiChnls+uint64_t(kChnlStride)*adc.where.apid,kChnlBytes)) return;
    Survey survey;
    if (adc.survey(survey)!=Err::none) return;
    adc.enableWrites();
    adcReady=true;
}

// The connector thermistors (board.toml [thermal]), published for the charge pump's guard. A channel that fails stays
// off for the boot with its reason published, as the ADC driver's per-channel errors mean.
void PianoThermal::readConnectors() {
    for (unsigned i=0; i<sizeof(adc::connectors)/sizeof(adc::connectors[0]) && adcReady; ++i) {
        const auto &c=adc::connectors[i];
        if (connectorErr[i]!=adc::Err::none) continue;
        adc::Reading reading;
        connectorErr[i]=adc.convert(c,reading);
        char key[48];
        snprintf(key,sizeof(key),"%s-code",c.name);
        setProperty(key,reading.code,32);
        snprintf(key,sizeof(key),"%s-status",c.name);
        setProperty(key,adc::errName(connectorErr[i]));
        snprintf(key,sizeof(key),"%s-mC",c.name);
        storeConnector(i,{reading.milliC,nowUs(nullptr)/1000,connectorErr[i]==adc::Err::none});
        if (connectorErr[i]==adc::Err::none) setProperty(key,uint64_t(uint32_t(reading.milliC)),32);
        else {
            removeProperty(key);
            IOLog("PianoThermal: %s unavailable (%s)\n",c.name,adc::errName(connectorErr[i]));
            if (adc.stopped!=adc::Err::none) adcReady=false;
        }
    }
}

void PianoThermal::applyClassPolicy() {
    const int value=__atomic_load_n(&allClusters,__ATOMIC_RELAXED);
    if (value==appliedClassPolicy) return;
    // The native platform supplies no Apple performance controller. AMP's
    // static default otherwise confines utility/background work to E cores,
    // even with a runnable queue and idle P cores (processor.c).
    // Follow the thread group's recommendation; QoS priorities stay in force.
    sched_perfcontrol_inherit_recommendation_from_tg(PERFCONTROL_CLASS_UTILITY,value!=0);
    sched_perfcontrol_inherit_recommendation_from_tg(PERFCONTROL_CLASS_BACKGROUND,value!=0);
    appliedClassPolicy=value;
    setProperty("all-clusters",value!=0);
}

void PianoThermal::readLoad() {
    busy[0]=busy[1]=task[0]=task[1]=0;
    const uint64_t now=mach_absolute_time();
    const auto *topology=ml_get_topology_info();
    for (unsigned i=0; topology && i<topology->num_cpus && i<64; ++i) {
        unsigned d=(topology->cpus[i].phys_id>>16)&255;
        if (d>=2) continue;
        auto processor=cpu_to_processor(topology->cpus[i].cpu_id);
        processor_cpu_load_info_data_t info{};
        mach_msg_type_number_t count=PROCESSOR_CPU_LOAD_INFO_COUNT;
        host_t host;
        auto &prev=loads[i];
        if (!processor || processor_info(processor,PROCESSOR_CPU_LOAD_INFO,&host,
            reinterpret_cast<processor_info_t>(&info),&count)!=KERN_SUCCESS) {
            prev.valid=false; continue;
        }
        uint64_t total=0, idle=0;
        for (unsigned j=0;j<CPU_STATE_MAX;++j) {
            uint32_t delta=info.cpu_ticks[j]-prev.ticks[j];
            total+=delta;
            if (j==CPU_STATE_IDLE) idle=delta;
            prev.ticks[j]=info.cpu_ticks[j];
        }
        unsigned load=prev.valid && total ? unsigned((total-idle)*1000/total) : 1000;
        if (load>busy[d]) busy[d]=load;
        if (prev.valid) busyTicks[i]+=total-idle;
        prev.valid=true;
        if (taskDemand) {
            unsigned util=tracker.sample(topology->cpus[i].cpu_id,now)*1000/governor::kSlotOne;
            if (util>task[d]) task[d]=util;
        }
        if (i>=cpus) cpus=i+1;
    }
    for (unsigned d=0; d<2; ++d) demand[d]=task[d]>busy[d]?task[d]:busy[d];
    setArray(this,"cpu-busy-ticks",busyTicks,cpus);
}

void PianoThermal::scaleCpu(unsigned d,unsigned pressure) {
    auto &dom=domains[d];
    if (!dom.count) return;
    int current=-1;
    int status=scmi::levelGet(channel,dom,d,current);
    // Time at each level: the level read back at the previous sample held until this one.
    const uint64_t now=mach_absolute_time();
    if (residencyLevel[d]>=0 && now>residencyStamp[d]) residency[d][residencyLevel[d]]+=now-residencyStamp[d];
    residencyStamp[d]=now;
    const int mode=__atomic_load_n(&cpuMode,__ATOMIC_RELAXED);
    unsigned cap=__atomic_load_n(d?&cap1:&cap0,__ATOMIC_RELAXED);
    unsigned fixed=__atomic_load_n(d?&fixed1:&fixed0,__ATOMIC_RELAXED);
    unsigned target=dom.count-1;
    if (mode==0 && saved[d]>=0) target=saved[d];
    if (mode==1 && fixed) target=scmi::fastestAtMost(dom,fixed);
    if (current>=0) {
        const unsigned level=governor::loadLevel(dom,unsigned(current),demand[d]);
        // Samples where per-core busy time alone would have asked for less: a task between cores.
        if (level>governor::loadLevel(dom,unsigned(current),busy[d])) ++raisedSamples[d];
        if (mode==2) target=level;
    }
    if (cap) { unsigned ceiling=scmi::fastestAtMost(dom,cap); if (target>ceiling) target=ceiling; }
    if (pressure==2) target=0;
    else if (pressure==1 && target) --target;
    char name[48];
    snprintf(name,sizeof(name),"cpu%u-target-khz",d); setProperty(name,dom.levels[target].khz,32);
    snprintf(name,sizeof(name),"cpu%u-thermal-pressure",d); setProperty(name,pressure,32);
    if (dom.canSet && (current<0 || target!=unsigned(current))) {
        status=scmi::levelSet(channel,dom,d,target);
        if (!status) { applied[d]=target; ++levelChanges[d]; }
        // Read back: a requested level is not a measured clock.
        if (!status) status=scmi::levelGet(channel,dom,d,current);
    }
    if (!status && current<0) status=-2;
    residencyLevel[d]=status ? -1 : current;
    if (!status && current==int(dom.count-1) && demand[d]>=governor::kBoostPermille) ++boostSamples[d];
    snprintf(name,sizeof(name),"cpu%u-boost-samples",d); setProperty(name,boostSamples[d],64);
    snprintf(name,sizeof(name),"cpu%u-task-raised-samples",d); setProperty(name,raisedSamples[d],64);
    snprintf(name,sizeof(name),"cpu%u-level-changes",d); setProperty(name,levelChanges[d],64);
    uint64_t ms[scmi::kMaxLevels];
    for (unsigned i=0; i<dom.count; ++i) { absolutetime_to_nanoseconds(residency[d][i],&ms[i]); ms[i]/=1000000; }
    snprintf(name,sizeof(name),"cpu%u-residency-ms",d); setArray(this,name,ms,dom.count);
    snprintf(name,sizeof(name),"cpu%u-current-khz",d);
    if (!status && current>=0) setProperty(name,dom.levels[current].khz,32);
    else removeProperty(name);
    snprintf(name,sizeof(name),"cpu%u-scmi-status",d); setProperty(name,uint32_t(status),32);
    snprintf(name,sizeof(name),"cpu%u-busy-permille",d); setProperty(name,busy[d],32);
    snprintf(name,sizeof(name),"cpu%u-task-permille",d); setProperty(name,task[d],32);
    snprintf(name,sizeof(name),"cpu%u-demand-permille",d); setProperty(name,demand[d],32);
}

void PianoThermal::poll() {
    const bool log=!(polls++%600);
    applyClassPolicy();
    readLoad();
    bool critical=false;
    for (unsigned c=0; c<4; ++c) {
        if (!tm[c].base) continue;
        int peak=-2049;
        unsigned hottest=0, valid=0;
        for (unsigned s=0; s<erhai::tsens[c].count; ++s) {
            // Linux tsens_read_temp (drivers/thermal/qcom/tsens.c, MAX_READ_RETRY): up to three reads for a sample with the
            // VALID bit; without one, the second read when it equals the first, else the third when it equals the second.
            // A sensor read once and skipped on a clear VALID bit dropped out of 5-9 % of the samples on this tablet.
            uint32_t reads[3]={}, raw=0;
            bool got=false;
            for (unsigned r=0; r<3 && !got; ++r) {
                reads[r]=tm[c].read(0xa0+4*s);
                if (reads[r]&(1u<<21)) { raw=reads[r]; got=true; }
            }
            if (!got) {
                if ((reads[0]&0xfff)==(reads[1]&0xfff)) raw=reads[1];
                else if ((reads[1]&0xfff)==(reads[2]&0xfff)) raw=reads[2];
                else continue;
            }
            int temp=int(raw&0xfff);
            if (temp&0x800) temp-=4096;
            if (temp>peak) { peak=temp; hottest=s; }
            ++valid;
            if (temp>=erhai::critical) critical=true;
            if (s==0 || s>erhai::tsens[c].passiveLast) continue;
            int trip=c==2 ? erhai::gpuTrip : erhai::cpuTrip;
            int hyst=c==2 ? erhai::gpuHyst : erhai::cpuHyst;
            if (temp>=trip) active[c]|=1u<<s;
            if (temp<trip-hyst) active[c]&=~(1u<<s);
        }
        if (log || critical) {
            if (valid) IOLog("PianoThermal: TSENS%u peak s%u = %d deci-C (%u valid)\n",c,hottest,peak,valid);
            else IOLog("PianoThermal: TSENS%u no valid sensors\n",c);
        }
    }
    if (critical) {
        for (unsigned d=0; d<2; ++d) scaleCpu(d,2);
        piano_thermal_state=3;
        adreno830_dcvs_park();
        if (!halting) {
            halting=true;
            IOLog("PianoThermal: critical trip, requesting halt\n");
            thread_call_enter(shutdownCall);
        }
        timer->setTimeoutMS(1000);
        return;
    }
    if (adcReady && polls%10==1) {
        adc::Reading reading;
        auto err=adc.convert(adc::xo,reading);
        if (err==adc::Err::none) {
            int t=reading.milliC;
            if (t>=erhai::xoUpper) xoStage=2;
            else if (!xoStage && t>=erhai::xoPassive) xoStage=1;
            else if (t<erhai::xoClear) xoStage=0;
            if (log || t>=erhai::xoHot) IOLog("PianoThermal: XO %d mC stage %u\n",t,xoStage);
        } else if (log || adc.stopped!=adc::Err::none) {
            IOLog("PianoThermal: XO unavailable (%s)\n",adc::errName(err));
            if (adc.stopped!=adc::Err::none) adcReady=false;
        }
        readConnectors();
    }
    for (unsigned d=0; d<2; ++d) scaleCpu(d,active[d]?2:xoStage);
    unsigned cap=active[2]?erhai::lowestGpuKhz:(xoStage?erhai::xoGpuKhz:0);
    if (!parked && gpuKhz!=cap) {
        if (gpuCeiling(cap)) gpuKhz=cap;
        else if (cap) { adreno830_dcvs_park(); parked=true; }
    }
    piano_thermal_state=(active[0] || active[1] || active[2] || xoStage) ? 2 : 0;
    if (log) {
        uint32_t flags=0;
        int temperature=adreno830_thermal_state(&flags);
        IOLog("PianoThermal: GPU %d deci-C flags %#x; thermal state %d\n",temperature,flags,piano_thermal_state);
    }
    timer->setTimeoutMS(sampleMs);
}

void PianoThermal::cleanup() {
    if (attached) {
        timer->cancelTimeout();
        loop->removeEventSource(timer);
        attached=false;
    }
    if (shutdownCall) {
        thread_call_cancel_wait(shutdownCall);
        thread_call_free(shutdownCall);
        shutdownCall=nullptr;
    }
    OSSafeReleaseNULL(timer);
    OSSafeReleaseNULL(loop);
    for (auto &r:tm) r.close();
    for (auto &r:spmi) r.close();
    shm.close(); mbox.close();
}

bool PianoThermal::start(IOService *provider) {
    if (!IOService::start(provider)) return false;
    if (!connectorLock) __atomic_store_n(&connectorLock,IOSimpleLockAlloc(),__ATOMIC_RELEASE);
    for (unsigned c=0; c<4; ++c) {
        if (!tm[c].open(erhai::tsens[c].tm,4096))
            IOLog("PianoThermal: cannot map TSENS%u\n",c);
    }
    loop=IOWorkLoop::workLoop();
    timer=IOTimerEventSource::timerEventSource(this,tick);
    shutdownCall=thread_call_allocate(halt,nullptr);
    attached=loop && timer && loop->addEventSource(timer)==kIOReturnSuccess;
    if (!attached || !shutdownCall) { cleanup(); return false; }
    for (auto *oid:controls) sysctl_register_oid(oid);
    initScmi();
    if (domains[0].count || domains[1].count) {
        nanoseconds_to_absolutetime(32*NSEC_PER_MSEC,&tracker.halfLife);   // PELT's half-life
        tracker.base=mach_absolute_time();
        callbacks={};
        callbacks.version=SCHED_PERFCONTROL_CALLBACKS_VERSION_5;
        callbacks.csw=contextSwitch;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        sched_perfcontrol_register_callbacks(&callbacks,sizeof(governor::ThreadLoad));
        taskDemand=true;
    }
    setProperty("task-demand",taskDemand);
    applyClassPolicy();
    initPmic();
    IOLog("PianoThermal: XO conversion %s\n",adcReady?"available":"unavailable");
    timer->setTimeoutMS(1);
    registerService();
    return true;
}
void PianoThermal::stop(IOService *provider) {
    if (attached) {
        timer->cancelTimeout();
        loop->removeEventSource(timer);
        attached=false;
    }
    for (unsigned i=sizeof(controls)/sizeof(controls[0]); i>0; --i) sysctl_unregister_oid(controls[i-1]);
    if (taskDemand) { sched_perfcontrol_register_callbacks(nullptr,0); taskDemand=false; }
    for (unsigned d=0; d<2; ++d)
        if (saved[d]>=0 && domains[d].canSet) scmi::levelSet(channel,domains[d],d,saved[d]);
    if (gpuKhz) gpuCeiling(0);
    cleanup();
    IOService::stop(provider);
}
