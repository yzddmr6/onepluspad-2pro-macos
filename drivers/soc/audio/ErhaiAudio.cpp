// SPDX-License-Identifier: BSD-2-Clause-Patent
// One ADSP client services both directions and dispatches their independent graph and data replies.
// Portable AudioReach encoders, sequencing and completion tracking are from PianoAudio.
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <kern/thread.h>
#include "Hardware.h"
#include "HardwareJobs.h"
#include "AudioPcm.h"
#include "CapturePipeline.h"
#include "AudioSequence.h"
#include "PianoGpr.h"
#include "PianoAdspContract.h"
#include "PianoPowerContract.h"
extern "C" void erhai_adsp_irq_counters(uint64_t *irqs,uint64_t *wakeups,uint64_t *fallbacks);
namespace {
using namespace erhai;
// Linux AudioReach constrains playback periods to 480-frame (10 ms) steps (q6apm-dai.c); depth=4 (40 ms in-flight).
constexpr unsigned periodFrames=480, periodBytes=periodFrames*4*sizeof(int16_t), depth=4;
constexpr unsigned queueSize=40, slots=16;
static_assert(slots*periodBytes<=pcmDirectionBytes,"periods must fit their actual mapping");
IOService *service;
IOLock *lock;
PianoAdspChannel *channel;
struct Message { uint8_t bytes[GPR_MAX_PACKET]; unsigned size; uint64_t rxTime; };
Message queue[queueSize];
unsigned producer, consumer, queued, volume=100;
bool up, lost, wakeup, requested, mute, available, inputAvailable, servicePublished;
// This predicate is shared with a free worker function, not IOService's PM state.
bool gChannelRegistrationComplete;
ArSpeakerPlan plan;
ArSeq seq;
ArPump pump;
GprSpfProbe probe;
uint64_t commandDeadline, probeDeadline, healthDeadline;
unsigned generation, graphStarts, graphStops;
bool started, streaming, speakerFailed, dspFailed, tdmClockHeld, acquiringHeldClock;
PianoOutputSink outputSink;
uint32_t playbackEpoch, openedEpoch, failedEpoch;
bool priming, primeHaveBase, readyNotified, healthPending;
uint64_t primeBaseHost, lastWriteDoneTime, periodTicks;
struct PlaybackStats {
    uint64_t periods, zeroPadPeriods, missingFrames, droppedFrames, maxReturnUs, lastReturnUs;
    uint32_t fifoMin, fifoMax;
};
PlaybackStats stats;
uint64_t sessionIrqStart, sessionWakeStart, sessionFallbackStart;

void setStreaming(bool on) {
    IOLockLock(lock);
    streaming=on;
    IOLockUnlock(lock);
}
PianoOutputSink snapshotSink() {
    IOLockLock(lock);
    PianoOutputSink s=outputSink;
    IOLockUnlock(lock);
    return s;
}

void wake() {
    wakeup=true;
    IOLockWakeup(lock,&wakeup,true);
}
void linkState(void *,int state) {
    IOLockLock(lock);
    bool changed=up!=bool(state);
    if(up && !state) lost=true;
    up=state; wake(); IOLockUnlock(lock);
    if(changed) IOLog("ErhaiAudio: adsp_apps link callback up=%d\n",state);
}
void receive(void *,const uint8_t *data,uint32_t size) {
    const uint64_t rxTime=mach_absolute_time();
    IOLockLock(lock);
    if(size>GPR_MAX_PACKET || queued==queueSize) lost=true;
    else {
        auto &m=queue[producer]; m.size=size; m.rxTime=rxTime; memcpy(m.bytes,data,size);
        producer=(producer+1)%queueSize; ++queued;
    }
    wake(); IOLockUnlock(lock);
}
void running(void *,int out,int input) {
    IOLockLock(lock);
    const bool wasOut=requested;
    requested=out;
    if(out && !wasOut) ++playbackEpoch;
    erhaicapture::requestLocked(input);
    wake(); IOLockUnlock(lock);
}
unsigned play(void *,const int16_t *,unsigned count) {
    IOLockLock(lock);
    if(requested) stats.droppedFrames+=count;
    IOLockUnlock(lock);
    return 0;
}
void bindOutput(void *,const PianoOutputSink *sink) {
    IOLockLock(lock);
    outputSink=sink?*sink:PianoOutputSink{};
    IOLockUnlock(lock);
}
void control(void *,int level,int muted) {
    IOLockLock(lock);
    if(level>=0) volume=level>100?100:level;
    if(muted>=0) mute=muted;
    IOLockUnlock(lock);
}
unsigned capture(void *,int16_t *stereo,unsigned count) {
    IOLockLock(lock);
    unsigned n=inputAvailable ? erhaicapture::popLocked(stereo,count) : 0;
    IOLockUnlock(lock);
    return n;
}
void inputControl(void *,int level,int muted) {
    IOLockLock(lock);
    erhaicapture::controlLocked(level,muted);
    IOLockUnlock(lock);
}
const PianoPcmTransport transport={"Erhai AudioReach",nullptr,periodFrames*depth,240u*4u,
                                    running,play,capture,control,inputControl,bindOutput};

void publishReady(bool out,bool input) {
    IOLockLock(lock);
    bool outChanged=available!=out, inputChanged=inputAvailable!=input;
    available=out; inputAvailable=input;
    IOLockUnlock(lock);
    if(!outChanged && !inputChanged) return;
    if(outChanged) service->setProperty("PlaybackTransportReady",out?kOSBooleanTrue:kOSBooleanFalse);
    if(inputChanged) service->setProperty("CaptureTransportReady",input?kOSBooleanTrue:kOSBooleanFalse);
    if(!servicePublished && (out || input)) { servicePublished=true; service->registerService(); }
    service->messageClients(kIOMessageServicePropertyChange);
}
void fill(unsigned slot,bool pullNow,uint64_t hostTime) {
    auto *dst=static_cast<int16_t *>(pcmAt(slot*periodBytes));
    if(!pullNow) {
        bzero(dst,periodBytes);
        dmaClean(dst,periodBytes);
        return;
    }
    int16_t stereo[periodFrames*2];
    const PianoOutputSink sink=snapshotSink();
    unsigned n=sink.pull?sink.pull(sink.context,stereo,periodFrames,hostTime):0;
    if(n>periodFrames) n=periodFrames;
    IOLockLock(lock);
    const unsigned vol=volume;
    const bool muted=mute;
    ++stats.periods;
    if(n<periodFrames) {
        ++stats.zeroPadPeriods;
        stats.missingFrames+=periodFrames-n;
    }
    IOLockUnlock(lock);
    for(unsigned j=0;j<n;++j) {
        int left=muted?0:int(stereo[2*j])*int(vol)/100;
        int right=muted?0:int(stereo[2*j+1])*int(vol)/100;
        *dst++=left; *dst++=right; *dst++=left; *dst++=right;
    }
    if(n<periodFrames) bzero(dst,(periodFrames-n)*8);
    dmaClean(pcmAt(slot*periodBytes),periodBytes);
}
void abortGraph(int error, bool disconnected) {
    if(!started) return;
    ar_seq_abort(&seq,error,disconnected);
    setStreaming(false);
}
int ampsOnJob(void *context) { return runHardwareAction(ampsOn,context); }
int ampsOffJob(void *context) { return runHardwareAction(ampsOff,context); }
int ampsHealthyAction(void *) { return ampsHealthy()?0:-1; }
void beginGraph(uint32_t epoch) {
    if(!preparePlaybackHardware()) {
        speakerFailed=true;
        IOLog("ErhaiAudio: playback hardware preparation failed\n");
        return;
    }
    pump = {};
    ar_speaker_defaults(&plan);
    plan.buffer_phys=pcmIova;
    plan.buffer_bytes=pcmDirectionBytes;
    plan.amps_on=ampsOnJob; plan.amps_off=ampsOffJob;
    const bool holdClock=!pianopower::llccIslandReady();
    acquiringHeldClock=!tdmClockHeld && holdClock;
    unsigned n; auto *steps=ar_speaker_steps_held(tdmClockHeld?1:0,holdClock?1:0,&n);
    ar_seq_init(&seq,steps,n,AR_PORT_APM,AR_PORT_PRM,0x1000+(generation++%255)*0x200,&plan);
    erhai_adsp_irq_counters(&sessionIrqStart,&sessionWakeStart,&sessionFallbackStart);
    openedEpoch=epoch;
    priming=false; primeHaveBase=false; readyNotified=false;
    started=true; setStreaming(false);
}
void advance(uint64_t now,bool output,bool allowCommand,uint32_t currentEpoch) {
    uint8_t packet[GPR_MAX_PACKET];
    if(healthPending) {
        if(!streaming && !hasHardwareAction(ampsHealthyAction)) {
            healthPending=false;
        } else {
            int rc=runHardwareAction(ampsHealthyAction,nullptr);
            if(rc!=ArLocalPending) {
                healthPending=false;
                if(rc && streaming) { abortGraph(ArSeqErrLocal,false); return; }
            }
        }
    }
    if(seq.state==ArSeqWaiting && now>=commandDeadline) ar_seq_timeout(&seq);
    if(seq.state==ArSeqUp && !output && (!streaming||!pump.in_flight) && !healthPending) {
        ar_seq_stop(&seq); setStreaming(false);
    }
    uint32_t n=allowCommand?ar_seq_next(&seq,packet,sizeof(packet)):0;
    if(n) {
        if(piano_adsp_send(channel,packet,n)) ar_seq_timeout(&seq);
        commandDeadline=now+1000;
    }
    if(seq.state==ArSeqUp && !streaming && output) {
        uint64_t address;
        if(ar_dsp_address(pcmIova,plan.stream_id,&address) ||
           ar_pump_init(&pump,address,seq.handle,AR_PORT_DATA,slots,periodBytes,depth,500)) {
            abortGraph(ArSeqErrBuild,false); return;
        }
        pump.token_base=0x4000u+((generation-1)&0xffu)*slots;
        priming=true; primeHaveBase=false; readyNotified=false;
        setStreaming(true); healthDeadline=now+2000;
        ++graphStarts;
        service->setProperty("PlaybackGraphStarts",graphStarts,32);
        IOLog("ErhaiAudio: speaker graph running, handle %#x, period %u frames, starts %u\n",
              seq.handle,periodFrames,graphStarts);
    }
    if(streaming) {
        while(output) {
            int slot=ar_pump_free_slot(&pump);
            if(slot<0) break;
            const bool pullNow=!priming && readyNotified && pump.returned>depth;
            fill(slot,pullNow,lastWriteDoneTime);
            n=ar_pump_write(&pump,packet,sizeof(packet),uint32_t(now));
            if(!n || piano_adsp_send(channel,packet,n)) { abortGraph(ArSeqErrAnswer,false); return; }
        }
        if(ar_pump_check(&pump,uint32_t(now))) { abortGraph(ArSeqErrTimeout,false); return; }
        if(now>=healthDeadline && !healthPending) {
            healthDeadline=now+2000;
            int rc=runHardwareAction(ampsHealthyAction,nullptr);
            if(rc==ArLocalPending) healthPending=true;
            else if(rc) { abortGraph(ArSeqErrLocal,false); return; }
        }
    }
    if(seq.state==ArSeqDown || seq.state==ArSeqFailed) {
        if(acquiringHeldClock && seq.done>=1 && !seq.dsp_down) {
            tdmClockHeld=true;
            service->setProperty("PlaybackPRMHeldForIsland",kOSBooleanTrue);
            IOLog("ErhaiAudio: holding TDM PRM clock across closes (LLCC ISLAND1 not reserved)\n");
        }
        acquiringHeldClock=false;
        // An uncertain DSP completion on MEM_MAP/UNMAP keeps both the mapping and its backing pinned.
        // A pre-map failure whose unwind completed cleanly leaves the SID domain reusable.
        const bool mapUncertain=seq.dsp_down || seq.undo_errors ||
            (seq.timed_out_step>=0 && (seq.handle!=0 || !strcmp(ar_seq_step_name(&seq,seq.timed_out_step),"map buffer")));
        if(mapUncertain) {
            speakerFailed=true;
        } else {
            if(!tdmClockHeld) releasePlaybackHardware();
            if(seq.state==ArSeqDown) {
                ++graphStops;
                service->setProperty("PlaybackGraphStops",graphStops,32);
                service->setProperty("PlaybackLastReturnedPeriods",pump.returned,32);
            }
        }
        PlaybackStats snap;
        IOLockLock(lock);
        snap=stats;
        stats={};
        streaming=false;
        IOLockUnlock(lock);
        service->setProperty("PlaybackLastPeriods",snap.periods,64);
        service->setProperty("PlaybackLastZeroPadPeriods",snap.zeroPadPeriods,64);
        service->setProperty("PlaybackLastMissingFrames",snap.missingFrames,64);
        service->setProperty("PlaybackLastDroppedFrames",snap.droppedFrames,64);
        service->setProperty("PlaybackLastFifoMinFrames",snap.fifoMin,32);
        service->setProperty("PlaybackLastFifoMaxFrames",snap.fifoMax,32);
        service->setProperty("PlaybackLastMaxReturnUs",snap.maxReturnUs,64);
        uint64_t irqNow=0, wakeNow=0, fallbackNow=0;
        erhai_adsp_irq_counters(&irqNow,&wakeNow,&fallbackNow);
        IOLog("ErhaiAudio: playback stats session %u periods %llu zero-pad %llu missing-frames %llu dropped-frames %llu fifo-min %u fifo-max %u max-return-us %llu adsp-irqs %llu adsp-wakeups %llu adsp-fallbacks %llu\n",
              graphStarts,(unsigned long long)snap.periods,(unsigned long long)snap.zeroPadPeriods,
              (unsigned long long)snap.missingFrames,(unsigned long long)snap.droppedFrames,
              snap.fifoMin,snap.fifoMax,(unsigned long long)snap.maxReturnUs,
              (unsigned long long)(irqNow-sessionIrqStart),
              (unsigned long long)(wakeNow-sessionWakeStart),
              (unsigned long long)(fallbackNow-sessionFallbackStart));
        IOLog("ErhaiAudio: graph closed error %d step %s status %#x undo errors %u, returned periods %u, starts %u stops %u\n",
              seq.error,ar_seq_step_name(&seq,seq.failed_step),seq.error_status,seq.undo_errors,pump.returned,
              graphStarts,graphStops);
        const bool wakeStart=!readyNotified && (openedEpoch==currentEpoch || speakerFailed || dspFailed);
        started=false; priming=false; readyNotified=false;
        if(wakeStart) {
            const PianoOutputSink sink=snapshotSink();
            if(sink.stopped) sink.stopped(sink.context,1);
        }
    }
}
void packet(const Message &m) {
    if(probe.state!=SpfReady) {
        const unsigned replies=probe.answers+probe.errors+probe.ignored;
        const int result=gpr_spf_receive(&probe,m.bytes,m.size);
        if(!replies || result==SpfIsReady) {
            GprPacket packet={};
            const int decoded=gpr_decode(m.bytes,m.size,&packet);
            IOLog("ErhaiAudio: SPF rx decode %d result %d opcode %#x token %u dst_port %#x status %#x\n",
                  decoded,result,packet.opcode,packet.token,packet.dst_port,probe.last_status);
        }
        return;
    }
    ArAnswer answer={};
    int kind=ar_parse(m.bytes,m.size,&answer);
    if(answer.src_domain!=GPR_DOMAIN_ADSP || answer.dst_domain!=GPR_DOMAIN_APPS) return;
    if(started && seq.state==ArSeqWaiting && answer.token==seq.pending_token &&
       answer.dst_port==seq.pending_port) ar_seq_receive(&seq,m.bytes,m.size);
    if(streaming && answer.opcode==AR_OP_WRITE_DONE && answer.dst_port==AR_PORT_DATA &&
       answer.token>=pump.token_base && answer.token-pump.token_base<slots) {
        if(kind!=ArWriteDone || ar_pump_done(&pump,&answer)<0) abortGraph(ArSeqErrAnswer,false);
        else {
            const uint64_t nowUs=nowNs()/1000;
            if(stats.lastReturnUs) {
                const uint64_t gap=nowUs>stats.lastReturnUs?nowUs-stats.lastReturnUs:0;
                if(gap>stats.maxReturnUs) stats.maxReturnUs=gap;
            }
            stats.lastReturnUs=nowUs;
            lastWriteDoneTime=m.rxTime;
            if(priming) {
                const uint64_t base=m.rxTime-uint64_t(pump.returned)*periodTicks;
                if(!primeHaveBase || int64_t(base-primeBaseHost)<0) {
                    primeBaseHost=base; primeHaveBase=true;
                }
                if(pump.returned>=depth) {
                    priming=false;
                    const uint64_t anchor=primeBaseHost+uint64_t(depth)*periodTicks;
                    IOLockLock(lock);
                    const bool active=requested && openedEpoch==playbackEpoch;
                    const PianoOutputSink sink=outputSink;
                    IOLockUnlock(lock);
                    if(active && sink.ready) {
                        readyNotified=true;
                        sink.ready(sink.context,anchor);
                    }
                }
            }
        }
    }
    erhaicapture::packet(m.bytes,m.size,answer,kind);
}
void worker(void *,wait_result_t) {
    service->setProperty("PlaybackStartupPhase","waiting for channel registration");
    IOLog("ErhaiAudio: playback worker entered\n");
    IOLockLock(lock);
    while (!gChannelRegistrationComplete)
        IOLockSleep(lock,&gChannelRegistrationComplete,THREAD_UNINT);
    bool registered = channel != nullptr;
    IOLockUnlock(lock);
    IOLog("ErhaiAudio: initialization gate released, channel registered=%d\n",registered);
    if (!registered) {
        IOLockFree(lock);
        lock = nullptr;
        return;
    }
    nanoseconds_to_absolutetime(uint64_t(periodFrames)*1000000000ULL/48000ULL,&periodTicks);
    service->setProperty("PlaybackStartupPhase","waiting for channel up");
    gpr_spf_init(&probe,GPR_PORT_APM,32);
    bool captureResources=erhaicapture::initialize(service,lock,channel,wake);
    bool speakerChecked=false, speakerReady=false;
    uint64_t dspCheck=0;
    for(;;) {
        Message m;
        bool has,link,error,output;
        uint32_t epoch;
        IOLockLock(lock);
        has=queued; link=up; error=lost; output=requested; epoch=playbackEpoch;
        if(has) { m=queue[consumer]; consumer=(consumer+1)%queueSize; --queued; }
        IOLockUnlock(lock);
        if(error && !dspFailed) {
            tdmClockHeld=false; acquiringHeldClock=false;
            if(started) abortGraph(ArSeqErrDspDown,!link);
            erhaicapture::disconnect(!link);
            dspFailed=true;
        }
        if(has) packet(m);
        const uint64_t now=nowMs();
        if(!dspFailed && link && now>=dspCheck) {
            PianoAdspHealth health={};
            if(!dspCheck) {
                service->setProperty("PlaybackStartupPhase","checking ADSP health");
                IOLog("ErhaiAudio: worker observed channel up\n");
            }
            piano_adsp_health(&health);
            dspCheck=now+100;
            if(health.fatal || health.fatal_reports) {
                IOLog("ErhaiAudio: stopping on ADSP fatal report %u\n",health.fatal_reports);
                dspFailed=true;
                if(started) abortGraph(ArSeqErrDspDown,true);
                erhaicapture::disconnect(true);
            }
        }
        if(!dspFailed && link && probe.state!=SpfReady && now>=probeDeadline) {
            if(probe.state==SpfWaiting) gpr_spf_timeout(&probe);
            uint8_t message[GPR_HEADER_BYTES];
            unsigned bytes=gpr_spf_next(&probe,message);
            if(bytes) {
                if(probe.queries==1)
                    service->setProperty("PlaybackStartupPhase","queuing first SPF query");
                const int result=piano_adsp_send(channel,message,bytes);
                if(probe.queries==1) {
                    IOLog("ErhaiAudio: first SPF enqueue rc %d token %u port %#x bytes %u\n",result,probe.token,probe.port,bytes);
                    service->setProperty("PlaybackFirstSpfEnqueueResult",uint64_t(uint32_t(result)),32);
                    service->setProperty("PlaybackStartupPhase",result?"SPF enqueue refused":"waiting for SPF reply");
                }
                if(result) gpr_spf_timeout(&probe);
                probeDeadline=now+500;
            } else if(probe.state==SpfGaveUp) {
                dspFailed=true;
                erhaicapture::disconnect(true);
                service->setProperty("CaptureStartupPhase","SPF unavailable");
                service->setProperty("PlaybackStartupPhase","SPF unavailable");
                IOLog("ErhaiAudio: SPF unavailable, queries %u replies %u errors %u timeouts %u ignored %u last %#x\n",
                      probe.queries,probe.answers,probe.errors,probe.timeouts,probe.ignored,probe.last_status);
            }
        }
        if(!dspFailed && !speakerChecked && probe.state==SpfReady) {
            if(captureResources) service->setProperty("CaptureStartupPhase","idle");
            publishReady(false,captureResources);
            service->setProperty("PlaybackStartupPhase","probing amplifiers");
            speakerChecked=true;
            speakerReady=ampsProbe();
            service->setProperty("PlaybackStartupPhase",speakerReady?"ready":"amplifier probe failed");
            publishReady(speakerReady,captureResources);
            if(speakerReady) IOLog("ErhaiAudio: AudioReach playback transport ready\n");
        }
        if(speakerReady && !speakerFailed && !dspFailed && output && !started) beginGraph(epoch);
        if(started) advance(now,output && openedEpoch==epoch && !speakerFailed && !dspFailed,!erhaicapture::commandPending(),epoch);
        if(output && !started && (!speakerReady || speakerFailed || dspFailed) && failedEpoch!=epoch) {
            failedEpoch=epoch;
            const PianoOutputSink sink=snapshotSink();
            if(sink.stopped) sink.stopped(sink.context,1);
        }
        if(probe.state==SpfReady && (erhaicapture::active() || (!dspFailed && captureResources)))
            erhaicapture::advance(now,!started || seq.state!=ArSeqWaiting);
        if(speakerChecked || dspFailed) publishReady(speakerReady && !speakerFailed && !dspFailed,
                                                     captureResources && erhaicapture::usable() && !dspFailed);
        if(dspFailed && !started && !erhaicapture::active()) return;
        IOLockLock(lock);
        // Run a pending new open after its previous graph has finished unwinding.
        bool needStart=(available && requested && !started) ||
                       (inputAvailable && !erhaicapture::active() && erhaicapture::needsStartLocked());
        if(!wakeup && !queued && !needStart) {
            if(started || erhaicapture::active() || (link && !speakerChecked)) {
                const unsigned waitMs=(started||erhaicapture::active())?10:100;
                const uint64_t sleepStart=nowMs();
                uint64_t deadline;
                clock_interval_to_deadline(waitMs,kMillisecondScale,&deadline);
                IOLockSleepDeadline(lock,&wakeup,deadline,THREAD_UNINT);
                const uint64_t wokeAt=nowMs();
                if(wokeAt>sleepStart+waitMs+1500) {
                    const uint64_t slept=wokeAt-sleepStart;
                    if(commandDeadline) commandDeadline+=slept;
                    if(probeDeadline) probeDeadline+=slept;
                    if(healthDeadline) healthDeadline+=slept;
                    for(unsigned s=0;s<AR_PUMP_MAX_SLOTS;++s)
                        if(pump.busy[s]) pump.sent_ms[s]+=uint32_t(slept);
                }
            } else IOLockSleep(lock,&wakeup,THREAD_UNINT);
        }
        wakeup=false; IOLockUnlock(lock);
    }
}
}
extern "C" const PianoPcmTransport *piano_pcm_dsp() {
    if(!lock) return nullptr;
    IOLockLock(lock); bool ready=available||inputAvailable; IOLockUnlock(lock);
    return ready?&transport:nullptr;
}
class ErhaiAudio : public IOService {
    OSDeclareDefaultStructors(ErhaiAudio);
public:
    bool start(IOService *provider) override {
        if(!IOService::start(provider)||service) return false;
        lock=IOLockAlloc(); if(!lock) return false;
        static const PianoAdspClient client={linkState,receive};
        service=this;
        setProperty("PlaybackStartupPhase","starting worker");
        setProperty("PlaybackTransportReady",kOSBooleanFalse);
        setProperty("CaptureTransportReady",kOSBooleanFalse);
        thread_t th=THREAD_NULL;
        if(kernel_thread_start(worker,nullptr,&th)!=KERN_SUCCESS) {
            service=nullptr; IOLockFree(lock); lock=nullptr;
            return false;
        }
        thread_deallocate(th);
        // The contract may notify synchronously and retains registered clients for the boot.
        PianoAdspChannel *registered=piano_adsp_channel("adsp_apps",GPR_MAX_PACKET,16,0,&client,nullptr);
        if(registered) retain();
        IOLockLock(lock);
        channel=registered; gChannelRegistrationComplete=true;
        IOLockWakeup(lock,&gChannelRegistrationComplete,true);
        IOLockUnlock(lock);
        if(!registered) return false;
        return true;
    }
};
OSDefineMetaClassAndStructors(ErhaiAudio,IOService)
