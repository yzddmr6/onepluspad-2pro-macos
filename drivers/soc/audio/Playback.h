// SPDX-License-Identifier: BSD-2-Clause-Patent
// One playback at the DSP, from the open of its device to the close: the graph sequence, the period pump and the device's clock. The
// speaker and the external display each run one; what they do not share is in their Route. Host-tested.
// Env supplies the audio lock (lock, unlock, sleep, wakeup), send(packet, size), property(name, value), log(format...), the period
// memory (at(offset), clean, kIova, kWindow), irqs(counters) and nowUs(). A Route supplies
//   kName, kTag, kProperties      in log lines, before the lines both write, before the names of the service's properties
//   kTokens, kPort, kOffset       its band of command and period tokens, its data port, its window of the period memory
//   usable()                      under the lock: whether its sink can play now
//   prepare(), release()          the hardware around a graph
//   steps(cleanup, count), plan(plan)
//   closed(seq, uncertain), cleaned(), lost()   what is left of the graph
//   fill(dst, sink, hostTime)     a period out of the device, returns its frames
//   ask(out, capacity, token)     a question to the DSP twice a second while periods run, 0 for none
//   answered(bytes, size)         its answer, empty if none came; false: this graph is not to go on
#pragma once
#include <stdint.h>
#include <string.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include "AudioPcm.h"
#include "AudioRecovery.h"
#include "AudioSequence.h"
#include "Sm8750Gpr.h"

namespace erhai {
// Linux AudioReach constrains playback periods to 480-frame (10 ms) steps (q6apm-dai.c); depth=4 (40 ms in-flight).
// A frame is 8 bytes to the DSP either way: four 16-bit channels, or two of 24 bits in 32.
constexpr unsigned periodFrames=480, frameBytes=8, periodBytes=periodFrames*frameBytes, depth=4, slots=8;
// Linux audioreach_send_cmd_sync and q6apm_send_cmd_sync wait 5 s for an answer.
constexpr unsigned answerMs=5000, askMs=500;

template<class Env, class Route> class Playback {
public:
    Route route;
    bool requested=false;    // under the lock, as `open`
    bool open=false;         // the DSP may have a graph of this playback

    void requestLocked(bool on) {
        if(on && !requested) ++epoch;
        requested=on;
    }
    void dropLocked(unsigned frames) { if(requested) stats.droppedFrames+=frames; }
    bool wantsStartLocked() const { return requested && !started && attempted!=epoch && route.usable(); }
    // The last sink is not called any more when this returned.
    void bind(const Sm8750OutputSink *to) {
        Env::lock();
        sink=to?*to:Sm8750OutputSink{};
        while(calling) Env::sleep(&calling);
        Env::unlock();
    }

    // The rest is the worker's.
    bool active() const { return started; }
    bool commandPending() const { return started && (seq.state==ArSeqWaiting || asked); }
    void lost() {
        route.lost();
        if(started) abort(ArSeqErrDspDown,true);
    }
    void back() { leftovers.reset(); }
    void slept(uint64_t ms) {
        if(deadline) deadline+=ms;
        askAt+=ms;
        for(unsigned s=0;s<AR_PUMP_MAX_SLOTS;++s)
            if(pump.busy[s]) pump.sent_ms[s]+=uint32_t(ms);
    }
    void run(uint64_t now,bool dspReady,bool allowCommand,uint64_t ticksPerPeriod) {
        periodTicks=ticksPerPeriod;
        Env::lock();
        const bool usable=route.usable(), output=requested;
        const uint32_t current=epoch;
        Env::unlock();
        const bool ready=dspReady && usable;
        if(!usable) cut=true;
        if(ready && output && !started && attempted!=current && !begin(current)) {
            route.release();
            failed=current;
            notifyStopped();
        }
        if(started) advance(now,output && opened==current && ready && !cut,allowCommand,current);
        if(output && !started && !ready && failed!=current) {
            failed=current;
            notifyStopped();
        }
        if(!started) {
            Env::lock();
            if(open) { open=false; Env::wakeup(&open); }
            Env::unlock();
        }
    }
    void packet(const uint8_t *bytes,unsigned size,uint64_t rxTime,const ArAnswer &answer,int kind) {
        if(started && seq.state==ArSeqWaiting && answer.token==seq.pending_token &&
           answer.dst_port==seq.pending_port) ar_seq_receive(&seq,bytes,size);
        if(asked && answer.token==asked && answer.dst_port==AR_PORT_APM) {
            askAt-=answerMs-askMs;
            answered(bytes,size,ArSeqErrStatus);
            return;
        }
        if(!streaming || answer.opcode!=AR_OP_WRITE_DONE || answer.dst_port!=Route::kPort ||
           answer.token<pump.token_base || answer.token-pump.token_base>=slots) return;
        if(kind!=ArWriteDone || ar_pump_done(&pump,&answer)<0) { abort(ArSeqErrAnswer,false); return; }
        const uint64_t nowUs=Env::nowUs();
        if(stats.lastReturnUs) {
            const uint64_t gap=nowUs>stats.lastReturnUs?nowUs-stats.lastReturnUs:0;
            if(gap>stats.maxReturnUs) stats.maxReturnUs=gap;
        }
        stats.lastReturnUs=nowUs;
        lastDone=rxTime;
        if(!priming) return;
        const uint64_t base=rxTime-uint64_t(pump.returned)*periodTicks;
        if(!haveBase || int64_t(base-primeBase)<0) { primeBase=base; haveBase=true; }
        if(pump.returned<depth) return;
        priming=false;
        Env::lock();
        const bool wanted=requested && opened==epoch;
        Env::unlock();
        if(wanted) tell([this](const Sm8750OutputSink &s) {
            if(!s.ready) return;
            readyNotified=true;
            s.ready(s.context,primeBase+uint64_t(depth)*periodTicks);
        });
    }

private:
    ArPlaybackPlan plan={};
    ArSeq seq={};
    ArPump pump={};
    GraphLeftovers leftovers;
    Sm8750OutputSink sink={};   // under the lock, as `calling`, `epoch` and `streaming`
    bool calling=false, streaming=false, started=false, cleaning=false, cut=false;
    bool priming=false, haveBase=false, readyNotified=false;
    uint32_t epoch=0, opened=0, attempted=~0u, failed=0;
    unsigned generation=0, starts=0, stops=0;
    uint32_t asked=0, questions=0;   // the token of the question the DSP has
    uint64_t askAt=0;                // when the next one goes out, or when that one is given up
    uint64_t deadline=0, primeBase=0, lastDone=0, periodTicks=0, irqStart[3]={};
    struct Stats {
        uint64_t periods, zeroPadPeriods, missingFrames, droppedFrames, maxReturnUs, lastReturnUs;
        uint32_t fifoMin, fifoMax;
    } stats={};

    template<class T> static void property(const char *name,T value) {
        char key[64];
        snprintf(key,sizeof key,"%s%s",Route::kProperties,name);
        Env::property(key,value);
    }
    template<class F> void tell(F call) {
        Env::lock();
        const Sm8750OutputSink s=sink;
        calling=true;
        Env::unlock();
        call(s);
        Env::lock();
        calling=false;
        Env::wakeup(&calling);
        Env::unlock();
    }
    void notifyStopped() { tell([](const Sm8750OutputSink &s) { if(s.stopped) s.stopped(s.context,1); }); }
    void setStreaming(bool on) {
        Env::lock();
        streaming=on;
        Env::unlock();
    }
    void abort(int error,bool disconnected) {
        ar_seq_abort(&seq,error,disconnected);
        setStreaming(false);
    }
    // It says nothing any more about a graph already on its way down.
    void answered(const uint8_t *bytes,unsigned size,int error) {
        asked=0;
        if(seq.state==ArSeqUp && !route.answered(bytes,size)) abort(error,false);
    }
    void fill(unsigned slot,bool pullNow) {
        auto *dst=static_cast<uint8_t *>(Env::at(Route::kOffset+slot*periodBytes));
        unsigned n=0;
        if(pullNow) {
            tell([&](const Sm8750OutputSink &s) { n=s.pull?route.fill(dst,s,lastDone):0; });
            Env::lock();
            ++stats.periods;
            if(n<periodFrames) {
                ++stats.zeroPadPeriods;
                stats.missingFrames+=periodFrames-n;
            }
            Env::unlock();
        }
        if(n<periodFrames) memset(dst+n*frameBytes,0,(periodFrames-n)*frameBytes);
        Env::clean(dst,periodBytes);
    }
    // One build per open; a failed one is tried again at the next open.
    bool begin(uint32_t current) {
        Env::lock();
        const bool usable=route.usable();
        if(usable) open=true;
        Env::unlock();
        if(!usable) return false;
        attempted=opened=current;
        if(!route.prepare()) return false;
        pump={};
        route.plan(plan);
        plan.buffer_phys=Env::kIova+Route::kOffset;
        plan.buffer_bytes=Env::kWindow;
        cleaning=leftovers.uncertain;
        const uint32_t tokens=Route::kTokens+0x1000+(generation++%255)*0x200;
        unsigned n;
        const ArStep *steps=route.steps(cleaning,&n);
        if(cleaning) {
            ar_seq_init_cleanup(&seq,steps,n,AR_PORT_APM,AR_PORT_PRM,tokens,&plan,leftovers.handle);
            Env::log("clearing the unconfirmed state of the last %s graph before this open",Route::kName);
        } else ar_seq_init(&seq,steps,n,AR_PORT_APM,AR_PORT_PRM,tokens,&plan);
        Env::irqs(irqStart);
        priming=haveBase=readyNotified=cut=false;
        asked=0;
        started=true;
        setStreaming(false);
        return true;
    }
    void close(uint32_t current) {
        started=false;
        if(cut) attempted=~0u;   // for the same open once the sink is back
        if(cleaning) {
            leftovers.cleaned(seq);
            route.cleaned();
            Env::log("%s cleanup %s, undo answers refused %u, unanswered %u",Route::kName,
                     leftovers.uncertain?"unconfirmed":"done",seq.undo_errors,seq.timeouts);
            Env::lock();
            const bool wanted=requested && epoch==opened;
            Env::unlock();
            if(!leftovers.uncertain && !seq.dsp_down && wanted && begin(opened)) return;
            route.release();
            if(wanted) notifyStopped();
            return;
        }
        leftovers.closed(seq);
        route.closed(seq,leftovers.uncertain);
        if(seq.state==ArSeqDown) {
            property("GraphStops",++stops);
            property("LastReturnedPeriods",pump.returned);
        }
        Env::lock();
        const Stats snap=stats;
        stats={};
        streaming=false;
        Env::unlock();
        property("LastPeriods",snap.periods);
        property("LastZeroPadPeriods",snap.zeroPadPeriods);
        property("LastMissingFrames",snap.missingFrames);
        property("LastDroppedFrames",snap.droppedFrames);
        property("LastFifoMinFrames",snap.fifoMin);
        property("LastFifoMaxFrames",snap.fifoMax);
        property("LastMaxReturnUs",snap.maxReturnUs);
        property("UnconfirmedClose",leftovers.uncertain);
        uint64_t irq[3]={};
        Env::irqs(irq);
        Env::log("%splayback stats session %u periods %llu zero-pad %llu missing-frames %llu dropped-frames %llu fifo-min %u fifo-max %u max-return-us %llu adsp-irqs %llu adsp-wakeups %llu adsp-fallbacks %llu",
                 Route::kTag,starts,(unsigned long long)snap.periods,(unsigned long long)snap.zeroPadPeriods,
                 (unsigned long long)snap.missingFrames,(unsigned long long)snap.droppedFrames,
                 snap.fifoMin,snap.fifoMax,(unsigned long long)snap.maxReturnUs,
                 (unsigned long long)(irq[0]-irqStart[0]),(unsigned long long)(irq[1]-irqStart[1]),
                 (unsigned long long)(irq[2]-irqStart[2]));
        Env::log("%sgraph closed error %d step %s status %#x undo errors %u, returned periods %u, starts %u stops %u",
                 Route::kTag,seq.error,ar_seq_step_name(&seq,seq.failed_step),seq.error_status,seq.undo_errors,pump.returned,starts,stops);
        // A stream that ran and then failed is rebuilt for the same open.
        if(readyNotified && seq.error) attempted=~0u;
        const bool wakeStart=!readyNotified && opened==current;
        priming=readyNotified=false;
        if(wakeStart) notifyStopped();
    }
    void advance(uint64_t now,bool output,bool allowCommand,uint32_t current) {
        uint8_t message[GPR_MAX_PACKET];
        if(seq.state==ArSeqWaiting && now>=deadline) ar_seq_timeout(&seq);
        if(asked && now>=askAt) answered(nullptr,0,ArSeqErrTimeout);
        allowCommand=allowCommand && !asked;
        if(!cleaning && seq.state==ArSeqUp && !output && (!streaming||!pump.in_flight)) {
            ar_seq_stop(&seq);
            setStreaming(false);
        }
        uint32_t n=ar_seq_next(&seq,allowCommand?message:nullptr,sizeof message);
        if(n) {
            if(Env::send(message,n)) ar_seq_timeout(&seq);
            deadline=now+answerMs;
        }
        if(!cleaning && seq.state==ArSeqUp && !streaming && output) {
            uint64_t address;
            if(ar_dsp_address(plan.buffer_phys,plan.stream_id,&address) ||
               ar_pump_init(&pump,plan.graph->shmem,address,seq.handle,Route::kPort,slots,periodBytes,depth,500)) {
                abort(ArSeqErrBuild,false); return;
            }
            pump.token_base=Route::kTokens+0x4000u+((generation-1)&0xffu)*slots;
            priming=true; haveBase=readyNotified=false;
            setStreaming(true);
            askAt=now+askMs;
            property("GraphStarts",++starts);
            Env::log("%s graph running, handle %#x, period %u frames, starts %u",Route::kName,seq.handle,periodFrames,starts);
        }
        if(streaming) {
            while(output) {
                const int slot=ar_pump_free_slot(&pump);
                if(slot<0) break;
                fill(unsigned(slot),!priming && readyNotified && pump.returned>depth);
                n=ar_pump_write(&pump,message,sizeof message,uint32_t(now));
                if(!n || Env::send(message,n)) { abort(ArSeqErrAnswer,false); return; }
            }
            if(ar_pump_check(&pump,uint32_t(now))) { abort(ArSeqErrTimeout,false); return; }
            if(output && allowCommand && now>=askAt) {
                const uint32_t token=Route::kTokens+0x30000+(questions++&0xfff);
                askAt=now+askMs;
                n=route.ask(message,sizeof message,token);
                if(n && !Env::send(message,n)) { asked=token; askAt=now+answerMs; }
            }
        }
        if(seq.state==ArSeqDown || seq.state==ArSeqFailed) close(current);
    }
};
}
