// SPDX-License-Identifier: BSD-2-Clause-Patent
// One ADSP client services both directions and dispatches their independent graph and data replies.
// Portable AudioReach encoders, sequencing and completion tracking are from Sm8750Audio.
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <kern/thread.h>
#include <LogLine.h>
#include "Hardware.h"
#include "HardwareJobs.h"
#include "AudioRecovery.h"
#include "AudioPcm.h"
#include "CapturePipeline.h"
#include "OutputVolume.h"
#include "SpeakerRoute.h"
#include "TouchRotation.h"
#include "../../common/privilege/CallerPrivilege.h"
#include "AudioSequence.h"
#include "Sm8750Gpr.h"
#include "Sm8750AdspContract.h"
#include "Sm8750PowerContract.h"
extern "C" void erhai_adsp_irq_counters(uint64_t *irqs,uint64_t *wakeups,uint64_t *fallbacks);
namespace {
using namespace erhai;
// Linux AudioReach constrains playback periods to 480-frame (10 ms) steps (q6apm-dai.c); depth=4 (40 ms in-flight).
constexpr unsigned periodFrames=480, periodBytes=periodFrames*4*sizeof(int16_t), depth=4;
constexpr unsigned queueSize=40, slots=16;
// Linux audioreach_send_cmd_sync and q6apm_send_cmd_sync wait 5 s for an answer.
constexpr unsigned answerMs=5000, spfPauseMs=500;
constexpr const char *speakerRotationKey="erhai-speaker-rotation";
static_assert(slots*periodBytes<=pcmDirectionBytes,"periods must fit their actual mapping");
IOService *service;
IOLock *lock;
Sm8750AdspChannel *channel;
struct Message { uint8_t bytes[GPR_MAX_PACKET]; unsigned size; uint64_t rxTime; };
RxRing<Message,queueSize> rx;
uint64_t rxOversize;
DspLink link;
unsigned volume=100;
uint32_t speakerDegrees;
bool wakeup, requested, mute, available, inputAvailable, servicePublished;
// This predicate is shared with a free worker function, not IOService's PM state.
bool gChannelRegistrationComplete;
ArSpeakerPlan plan;
ArSeq seq;
ArPump pump;
GprSpfProbe probe;
uint64_t commandDeadline, probeDeadline, probeSentAt;
unsigned generation, graphStarts, graphStops;
bool started, cleaning, streaming, tdmClockHeld, acquiringHeldClock, releasingHeldClock;
DspSession dsp;
GraphLeftovers leftovers;
Amplifiers amps;
Sm8750OutputSink outputSink;
uint32_t playbackEpoch, openedEpoch, attemptedEpoch=~0u, failedEpoch;
bool priming, primeHaveBase, readyNotified;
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
Sm8750OutputSink snapshotSink() {
    IOLockLock(lock);
    Sm8750OutputSink s=outputSink;
    IOLockUnlock(lock);
    return s;
}

void wake() {
    wakeup=true;
    IOLockWakeup(lock,&wakeup,true);
}
void linkState(void *,int state) {
    IOLockLock(lock);
    const bool changed=link.state(state);
    wake(); IOLockUnlock(lock);
    if(changed) IOLog("ErhaiAudio: adsp_apps link callback up=%d\n",state);
}
void receive(void *,const uint8_t *data,uint32_t size) {
    const uint64_t rxTime=mach_absolute_time();
    IOLockLock(lock);
    Message *m=size>GPR_MAX_PACKET?nullptr:rx.reserve();
    if(size>GPR_MAX_PACKET) ++rxOversize;
    if(m) { m->size=size; m->rxTime=rxTime; memcpy(m->bytes,data,size); rx.commit(); }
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
void bindOutput(void *,const Sm8750OutputSink *sink) {
    IOLockLock(lock);
    outputSink=sink?*sink:Sm8750OutputSink{};
    IOLockUnlock(lock);
}
void control(void *,int level,int muted) {
    IOLockLock(lock);
    if(level>=0) volume=level>100?100:level;
    if(muted>=0) mute=muted;
    const uint32_t gainQ15=mute?0u:uint32_t(erhai_output_volume_q15(int(volume)));
    IOLockUnlock(lock);
    if(service) service->setProperty("PlaybackGainQ15",gainQ15,32);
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
const Sm8750PcmTransport transport={"Erhai AudioReach",nullptr,periodFrames*depth,240u*4u,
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
    const Sm8750OutputSink sink=snapshotSink();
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
    const int32_t gain=muted?0:erhai_output_volume_q15(int(vol));
    const unsigned *route=erhai_speaker_route_for(__atomic_load_n(&speakerDegrees,__ATOMIC_ACQUIRE));
    for(unsigned j=0;j<n;++j) {
        int left=erhai_output_scale_sample(stereo[2*j],gain);
        int right=erhai_output_scale_sample(stereo[2*j+1],gain);
        erhai_speaker_frame(dst,left,right,route);
        dst+=4;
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
void notifyStopped() {
    const Sm8750OutputSink sink=snapshotSink();
    if(sink.stopped) sink.stopped(sink.context,1);
}
void speakerPlan() {
    pump = {};
    ar_speaker_defaults(&plan);
    plan.buffer_phys=pcmIova;
    plan.buffer_bytes=pcmDirectionBytes;
    plan.amps_on=ampsOnJob; plan.amps_off=ampsOffJob;
}
// One build per open; a failed one is tried again at the next open.
bool beginGraph(uint32_t epoch) {
    attemptedEpoch=openedEpoch=epoch;
    if(!preparePlaybackHardware()) {
        IOLog("ErhaiAudio: playback hardware preparation failed\n");
        service->setProperty("PlaybackStartupPhase","hardware preparation failed; tried again at the next open");
        return false;
    }
    if(amps.probeAtOpen()) {
        amps.probed(ampsProbe());
        service->setProperty("PlaybackAmplifiers",amps.ready?"ready":"probe failed; probed again at the next open");
        if(!amps.ready) return false;
    }
    speakerPlan();
    unsigned n;
    if(leftovers.uncertain) {
        auto *steps=ar_speaker_steps(&n);
        ar_seq_init_cleanup(&seq,steps,n,AR_PORT_APM,AR_PORT_PRM,0x1000+(generation++%255)*0x200,&plan,leftovers.handle);
        cleaning=true;
        IOLog("ErhaiAudio: clearing the unconfirmed state of the last speaker graph before this open\n");
    } else {
        const bool holdClock=!sm8750power::llccIslandReady();
        acquiringHeldClock=!tdmClockHeld && holdClock;
        releasingHeldClock=tdmClockHeld && !holdClock;
        auto *steps=ar_speaker_steps_held(tdmClockHeld?1:0,holdClock?1:0,&n);
        ar_seq_init(&seq,steps,n,AR_PORT_APM,AR_PORT_PRM,0x1000+(generation++%255)*0x200,&plan);
        cleaning=false;
    }
    erhai_adsp_irq_counters(&sessionIrqStart,&sessionWakeStart,&sessionFallbackStart);
    priming=false; primeHaveBase=false; readyNotified=false;
    started=true; setStreaming(false);
    return true;
}
void closeGraph(uint32_t currentEpoch) {
    if(cleaning) {
        leftovers.cleaned(seq);
        tdmClockHeld=false; cleaning=false; started=false;
        IOLog("ErhaiAudio: speaker cleanup %s, undo answers refused %u, unanswered %u\n",
              leftovers.uncertain?"unconfirmed":"done",seq.undo_errors,seq.timeouts);
        IOLockLock(lock);
        const bool wanted=requested && playbackEpoch==openedEpoch;
        IOLockUnlock(lock);
        if(!leftovers.uncertain && wanted && beginGraph(openedEpoch)) return;
        releasePlaybackHardware();
        if(wanted) notifyStopped();
        return;
    }
    if(acquiringHeldClock && seq.done>=1 && !seq.dsp_down) {
        tdmClockHeld=true;
        service->setProperty("PlaybackPRMHeldForIsland",kOSBooleanTrue);
        IOLog("ErhaiAudio: holding TDM PRM clock across closes (LLCC ISLAND1 not reserved)\n");
    }
    if(releasingHeldClock && !seq.undo_errors && !seq.dsp_down) {
        tdmClockHeld=false;
        service->setProperty("PlaybackPRMHeldForIsland",kOSBooleanFalse);
    }
    acquiringHeldClock=releasingHeldClock=false;
    leftovers.closed(seq);
    amps.closed(seq);
    if(leftovers.uncertain) tdmClockHeld=false;   // the cleanup at the next open releases it
    if(!tdmClockHeld) releasePlaybackHardware();
    if(seq.state==ArSeqDown) {
        ++graphStops;
        service->setProperty("PlaybackGraphStops",graphStops,32);
        service->setProperty("PlaybackLastReturnedPeriods",pump.returned,32);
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
    service->setProperty("PlaybackUnconfirmedClose",leftovers.uncertain?kOSBooleanTrue:kOSBooleanFalse);
    uint64_t irqNow=0, wakeNow=0, fallbackNow=0;
    erhai_adsp_irq_counters(&irqNow,&wakeNow,&fallbackNow);
    erhai_log::logf("ErhaiAudio: ",
          "playback stats session %u periods %llu zero-pad %llu missing-frames %llu dropped-frames %llu fifo-min %u fifo-max %u max-return-us %llu adsp-irqs %llu adsp-wakeups %llu adsp-fallbacks %llu",
          graphStarts,(unsigned long long)snap.periods,(unsigned long long)snap.zeroPadPeriods,
          (unsigned long long)snap.missingFrames,(unsigned long long)snap.droppedFrames,
          snap.fifoMin,snap.fifoMax,(unsigned long long)snap.maxReturnUs,
          (unsigned long long)(irqNow-sessionIrqStart),
          (unsigned long long)(wakeNow-sessionWakeStart),
          (unsigned long long)(fallbackNow-sessionFallbackStart));
    IOLog("ErhaiAudio: graph closed error %d step %s status %#x undo errors %u, returned periods %u, starts %u stops %u\n",
          seq.error,ar_seq_step_name(&seq,seq.failed_step),seq.error_status,seq.undo_errors,pump.returned,
          graphStarts,graphStops);
    // A stream that ran and then failed is rebuilt for the same open.
    if(readyNotified && seq.error) attemptedEpoch=~0u;
    const bool wakeStart=!readyNotified && openedEpoch==currentEpoch;
    started=false; priming=false; readyNotified=false;
    if(wakeStart) notifyStopped();
}
void advance(uint64_t now,bool output,bool allowCommand,uint32_t currentEpoch) {
    uint8_t packet[GPR_MAX_PACKET];
    if(seq.state==ArSeqWaiting && now>=commandDeadline) ar_seq_timeout(&seq);
    if(!cleaning && seq.state==ArSeqUp && !output && (!streaming||!pump.in_flight)) {
        ar_seq_stop(&seq); setStreaming(false);
    }
    uint32_t n=allowCommand?ar_seq_next(&seq,packet,sizeof(packet)):0;
    if(n) {
        if(sm8750_adsp_send(channel,packet,n)) ar_seq_timeout(&seq);
        commandDeadline=now+answerMs;
    }
    if(!cleaning && seq.state==ArSeqUp && !streaming && output) {
        uint64_t address;
        if(ar_dsp_address(pcmIova,plan.stream_id,&address) ||
           ar_pump_init(&pump,address,seq.handle,AR_PORT_DATA,slots,periodBytes,depth,500)) {
            abortGraph(ArSeqErrBuild,false); return;
        }
        pump.token_base=0x4000u+((generation-1)&0xffu)*slots;
        priming=true; primeHaveBase=false; readyNotified=false;
        setStreaming(true);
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
            if(!n || sm8750_adsp_send(channel,packet,n)) { abortGraph(ArSeqErrAnswer,false); return; }
        }
        if(ar_pump_check(&pump,uint32_t(now))) { abortGraph(ArSeqErrTimeout,false); return; }
    }
    if(seq.state==ArSeqDown || seq.state==ArSeqFailed) closeGraph(currentEpoch);
}
void packet(const Message &m) {
    if(probe.state!=SpfReady) {
        const unsigned replies=probe.answers+probe.errors+probe.ignored;
        const int result=gpr_spf_receive(&probe,m.bytes,m.size);
        if(probe.state==SpfIdle) probeDeadline=probeSentAt+spfPauseMs;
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
                    const Sm8750OutputSink sink=outputSink;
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
    const bool captureResources=erhaicapture::initialize(service,lock,channel,wake);
    bool spfAnnounced=false;
    uint64_t dspCheck=0, droppedSeen=0;
    Sm8750AdspHealth health={};
    for(;;) {
        Message m;
        bool has,output;
        DspLink seen;
        uint32_t epoch;
        uint64_t dropped;
        IOLockLock(lock);
        has=rx.pop(m); seen=link; output=requested; epoch=playbackEpoch; dropped=rx.dropped+rxOversize;
        IOLockUnlock(lock);
        if(dropped!=droppedSeen) {
            droppedSeen=dropped;
            service->setProperty("AdspReceiveDropped",dropped,64);
        }
        const uint64_t now=nowMs();
        if(now>=dspCheck) { sm8750_adsp_health(&health); dspCheck=now+100; }
        const unsigned events=dsp.observe(seen,health.fatal_reports,health.fatal!=0);
        if(events&DspSession::Lost) {
            IOLog("ErhaiAudio: DSP state lost (channel %s, fatal reports %u%s): graphs unwound, rebuilt on the next link\n",
                  seen.up?"up":"down",health.fatal_reports,health.fatal?", fatal now":"");
            tdmClockHeld=false; acquiringHeldClock=releasingHeldClock=false;
            if(started) abortGraph(ArSeqErrDspDown,true);
            erhaicapture::disconnect(true);
            service->setProperty("PlaybackStartupPhase","waiting for the DSP to come back");
            service->setProperty("CaptureStartupPhase","waiting for the DSP to come back");
        }
        if(events&DspSession::Back) {
            IOLog("ErhaiAudio: adsp_apps link up: probing SPF\n");
            gpr_spf_init(&probe,GPR_PORT_APM,0);
            probeDeadline=0; spfAnnounced=false;
            leftovers.reset();
            erhaicapture::reconnect();
            service->setProperty("PlaybackStartupPhase","probing SPF");
        }
        if(has) packet(m);
        if(!dsp.down && probe.state!=SpfReady && now>=probeDeadline) {
            if(probe.state==SpfWaiting) gpr_spf_timeout(&probe);
            uint8_t message[GPR_HEADER_BYTES];
            const unsigned bytes=gpr_spf_next(&probe,message);
            if(bytes) {
                const int result=sm8750_adsp_send(channel,message,bytes);
                if(probe.queries==1) {
                    IOLog("ErhaiAudio: first SPF enqueue rc %d token %u port %#x bytes %u\n",result,probe.token,probe.port,bytes);
                    service->setProperty("PlaybackFirstSpfEnqueueResult",uint64_t(uint32_t(result)),32);
                }
                service->setProperty("PlaybackSpfQueries",probe.queries,32);
                if(result) gpr_spf_timeout(&probe);
                probeSentAt=now;
                probeDeadline=now+(result?spfPauseMs:answerMs);
            }
        }
        if(!dsp.down && !spfAnnounced && probe.state==SpfReady) {
            spfAnnounced=true;
            if(captureResources) service->setProperty("CaptureStartupPhase","idle");
            if(amps.probeAtOpen()) {
                amps.probed(ampsProbe());
                service->setProperty("PlaybackAmplifiers",amps.ready?"ready":"probe failed; probed again at the next open");
            }
            service->setProperty("PlaybackStartupPhase","ready");
            IOLog("ErhaiAudio: AudioReach transports ready (amplifiers %s)\n",amps.ready?"ready":"probed again at the next open");
        }
        const bool ready=!dsp.down && spfAnnounced;
        if(ready && output && !started && attemptedEpoch!=epoch && !beginGraph(epoch)) {
            releasePlaybackHardware();
            failedEpoch=epoch;
            notifyStopped();
        }
        if(started) advance(now,output && openedEpoch==epoch && !dsp.down,!erhaicapture::commandPending(),epoch);
        if(output && !started && !ready && failedEpoch!=epoch) {
            failedEpoch=epoch;
            notifyStopped();
        }
        if(probe.state==SpfReady || erhaicapture::active())
            erhaicapture::advance(now,!started || seq.state!=ArSeqWaiting);
        publishReady(ready,ready && erhaicapture::usable());
        IOLockLock(lock);
        // Run a pending new open after its previous graph has finished unwinding.
        bool needStart=(available && requested && !started && attemptedEpoch!=playbackEpoch) ||
                       (inputAvailable && !erhaicapture::active() && erhaicapture::needsStartLocked());
        if(!wakeup && !rx.count && !needStart) {
            if(started || erhaicapture::active() || (link.up && !dsp.down && probe.state!=SpfReady)) {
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
                    for(unsigned s=0;s<AR_PUMP_MAX_SLOTS;++s)
                        if(pump.busy[s]) pump.sent_ms[s]+=uint32_t(slept);
                }
            } else IOLockSleep(lock,&wakeup,THREAD_UNINT);
        }
        wakeup=false; IOLockUnlock(lock);
    }
}
}
extern "C" const Sm8750PcmTransport *sm8750_pcm_dsp() {
    if(!lock) return nullptr;
    IOLockLock(lock); bool ready=available||inputAvailable; IOLockUnlock(lock);
    return ready?&transport:nullptr;
}
class ErhaiAudio : public IOService {
    OSDeclareDefaultStructors(ErhaiAudio);
public:
    IOReturn setProperties(OSObject *properties) override {
        auto *dict=OSDynamicCast(OSDictionary,properties);
        auto *value=dict?dict->getObject(speakerRotationKey):nullptr;
        if(!value) return IOService::setProperties(properties);
        auto *number=OSDynamicCast(OSNumber,value);
        if(!number || dict->getCount()!=1) return kIOReturnBadArgument;
        if(callerPrivilege(current_task())==CallerPrivilege::None) return kIOReturnNotPrivileged;
        const uint64_t degrees=number->unsigned64BitValue();
        if(degrees>270 || !pat_valid(uint32_t(degrees))) return kIOReturnBadArgument;
        lockForArbitration();
        const bool published=setProperty(speakerRotationKey,degrees,32);
        if(published) __atomic_store_n(&speakerDegrees,uint32_t(degrees),__ATOMIC_RELEASE);
        unlockForArbitration();
        return published?kIOReturnSuccess:kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        if(!IOService::start(provider)||service) return false;
        lock=IOLockAlloc(); if(!lock) return false;
        static const Sm8750AdspClient client={linkState,receive};
        service=this;
        setProperty("PlaybackStartupPhase","starting worker");
        setProperty("PlaybackTransportReady",kOSBooleanFalse);
        setProperty("CaptureTransportReady",kOSBooleanFalse);
        setProperty("PlaybackGainQ15",uint64_t(erhai_output_volume_q15(int(volume))),32);
        thread_t th=THREAD_NULL;
        if(kernel_thread_start(worker,nullptr,&th)!=KERN_SUCCESS) {
            service=nullptr; IOLockFree(lock); lock=nullptr;
            return false;
        }
        thread_deallocate(th);
        // The contract may notify synchronously and retains registered clients for the boot.
        Sm8750AdspChannel *registered=sm8750_adsp_channel("adsp_apps",GPR_MAX_PACKET,16,0,&client,nullptr);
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
