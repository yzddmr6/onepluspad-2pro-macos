/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The rule of every DSP exchange of Sm8750Audio (docs/drivers/audio.md 10.1: the DSP also runs the charger firmware and nothing restarts
 * it natively): one command at a time, each answer checked; at the first error (an answer with a non-zero status, a missing answer, the
 * DSP going down, the owner's abort, e.g. its watchdog) the steps already done are undone in reverse order, and the amplifiers are
 * powered down whatever else fails. Steps are DSP commands (a packet builder and the answer it waits for) or local actions the owner
 * runs (the amplifiers' power). Then the plans of the two playbacks built from it, and the period pump of a running stream.
 * Pure logic, new code for Sm8750Audio: no I/O, no clock, no waits; the owner sends what ar_seq_next returns, feeds back the packets
 * that arrive and its timer, and runs the steps' local actions through the callbacks. */
#ifndef SM8750_AUDIO_SEQUENCE_H
#define SM8750_AUDIO_SEQUENCE_H
#include <stdint.h>
#include "Sm8750AudioReach.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ArSeq ArSeq;
/* A DSP command: writes the packet (token given) and returns its size, 0 when it cannot be built. */
typedef uint32_t (*ArBuild)(const ArSeq *s, uint8_t *out, uint32_t capacity, uint32_t token);
/* A local action: 0 done, else an error. */
typedef int (*ArLocal)(const ArSeq *s);
enum {ArLocalPending = -0x4152};

typedef struct {
    const char *name;
    ArBuild build;           /* a DSP command, or null for a local action */
    uint32_t opcode;         /* the command's opcode (what a basic result names) */
    int answer;              /* the answer that completes it: ArBasicResult, ArMapped, ArPrmDone or ArFrameworkState */
    ArLocal local;           /* the local action when build is null */
    ArBuild undo;            /* how it is undone: a DSP command, or null */
    uint32_t undo_opcode;
    int undo_answer;
    ArLocal undo_local;      /* or a local action, or nothing to undo */
    int prm;                 /* a PRM request: sent from, and answered to, the PRM port */
} ArStep;

enum {ArSeqIdle, ArSeqWaiting, ArSeqUp, ArSeqUnwinding, ArSeqDown, ArSeqFailed};
enum {ArSeqOk = 0, ArSeqErrStatus = 1, ArSeqErrTimeout = 2, ArSeqErrBuild = 3, ArSeqErrLocal = 4, ArSeqErrAbort = 5,
      ArSeqErrDspDown = 6, ArSeqErrAnswer = 7};
enum {ArSeqIgnored = 0, ArSeqAdvanced = 1, ArSeqError = 2};

struct ArSeq {
    const ArStep *steps;
    unsigned count;
    uint32_t port;           /* our GPR port for APM commands (their answers come back to it) */
    uint32_t prm_port;       /* and for PRM requests (a step with prm set) */
    uint32_t token_base;     /* step i's token: base + i; its undo's: base + 0x100 + i */
    void *context;           /* the owner's (the builders and local actions read it) */
    uint32_t handle;         /* the MEM_MAP handle, from the ArMapped answer (0: none) */
    int state, error, failed_step;
    unsigned done;           /* steps completed, forward */
    unsigned undo_next;      /* while unwinding: steps [0, undo_next) are still to undo */
    int dsp_down;            /* unwinding without the DSP: only local undos run */
    int timed_out_step;      /* the forward step that may have half run (no answer, a failed local action): undone too, or -1 */
    uint32_t pending_token, pending_opcode, pending_port;
    int pending_answer, pending_undo, local_pending;
    uint32_t last_status, last_opcode;   /* of the last answer */
    uint32_t error_status;               /* the status of the answer that failed the sequence */
    unsigned answers, ignored, timeouts, undo_errors, locals;
};

void ar_seq_init(ArSeq *s, const ArStep *steps, unsigned count, uint32_t port, uint32_t prm_port, uint32_t token_base, void *context);
/* Runs local steps inline and returns the next packet to send (the sequence then waits for its answer), or 0: waiting, up, down or
 * failed. Call again after every receive/timeout/abort/stop. */
uint32_t ar_seq_next(ArSeq *s, uint8_t *out, uint32_t capacity);
/* A packet from the channel: ArSeqIgnored (not the awaited answer), ArSeqAdvanced, or ArSeqError (the sequence now unwinds). */
int ar_seq_receive(ArSeq *s, const uint8_t *in, uint32_t length);
/* The owner's answer timer ran out for the packet in flight. */
void ar_seq_timeout(ArSeq *s);
/* Stop now with an error (ArSeqErrAbort, ArSeqErrDspDown...): unwind what was done; dsp_down: skip the DSP commands (the amplifiers'
 * local undo still runs). From up, waiting or unwinding; a no-op when down or failed. */
void ar_seq_abort(ArSeq *s, int error, int dsp_down);
/* The normal stop of a sequence that is up: everything undone in reverse order, then down. */
void ar_seq_stop(ArSeq *s);
/* Every undo of the plan, last first, before it runs again after an unconfirmed close; refusals (a graph not open) do not stop
 * the pass, timeouts leave it unconfirmed. handle: the earlier MEM_MAP handle, 0 if none. */
void ar_seq_init_cleanup(ArSeq *s, const ArStep *steps, unsigned count, uint32_t port, uint32_t prm_port, uint32_t token_base,
                         void *context, uint32_t handle);
const char *ar_seq_step_name(const ArSeq *s, int step);

/* ---- a playback's plan: the device graph (LOG, MFC, sink) and the stream graph (WR_SH, DEC, CNV, LOG) opened and configured, the period
 * buffer mapped, both prepared and started; undone in reverse. The speaker's has the TDM bit clock (PRM) before all of it and the
 * amplifiers powered up last, with the bit clock running. The external display's link carries sound before its graphs start, as Linux
 * prepares the codec before it triggers the stream. */
typedef struct {
    const ArPlayback *graph;
    ArTdm tdm;               /* the speaker's */
    ArFormat stream;         /* what the kernel writes: 48000, and 16, 4 (FL FR LS RS) for the speaker or 24, 2 for the display */
    ArFormat device;         /* the TDM slots: 48000, 32, 4; the display as the stream */
    uint64_t buffer_phys;    /* the period buffer: physical address (below 4 GiB, 4 KiB aligned) and size; mapped for the DSP as */
    uint32_t buffer_bytes;   /* ar_dsp_address(buffer_phys, stream_id) */
    uint32_t stream_id;      /* the DSP's SMMU stream for PCM buffers: 0x1001 */
    void *owner;
    int (*sink_on)(void *owner);    /* the amplifiers or the link's sound; 0, an error or ArLocalPending */
    int (*sink_off)(void *owner);   /* must not fail silently: its error is counted, never stops the unwinding */
} ArPlaybackPlan;
/* The plans' steps (static, ArPlaybackPlan as the sequence's context) and their number. */
const ArStep *ar_speaker_steps(unsigned *count);
/* clock_already_on: held from an earlier session, released at this close unless keep_clock_on. */
const ArStep *ar_speaker_steps_held(int clock_already_on, int keep_clock_on, unsigned *count);
/* The optional experimental variant: the speaker device graph opens with the Awinic COPP and RX modules and enables COPP's AWDSP
 * parameter; a failure unwinds the same steps and the owner falls back to the default graph. */
const ArStep *ar_speaker_steps_adsp(int clock_already_on, int keep_clock_on, unsigned *count);
const ArStep *ar_display_steps(unsigned *count);
void ar_speaker_defaults(ArPlaybackPlan *p);
void ar_display_defaults(ArPlaybackPlan *p);

/* ---- the capture plans: the VA clocks (the LPASS macro and digital codec votes, then the mclk, in the order Ubuntu's VA macro
 * enables them) and the RX core mclk; then the mic device graph and the capture stream opened, configured, mapped, prepared and
 * started. Each undone in reverse. */
typedef struct {
    ArFormat device;         /* VA TX0: 48000, 16, 2 (Ubuntu's topology) */
    ArFormat stream;         /* what the kernel reads: 48000, 16, 2 */
    uint32_t channel_mask;   /* VA TX0's codec DMA channels: 0x3 (DEC0, DEC1) */
    uint64_t buffer_phys;    /* the capture buffer: below 4 GiB, 4 KiB aligned */
    uint32_t buffer_bytes;
    uint32_t stream_id;      /* 0x1001 */
} ArMicPlan;
void ar_mic_defaults(ArMicPlan *p);
/* The host runs SoundWire/codec setup between the clock and graph sequences. */
const ArStep *ar_capture_clock_steps(unsigned *count);
const ArStep *ar_capture_graph_steps(unsigned *count);

/* ---- the period pump: a running stream keeps up to `depth` periods queued at the DSP, each slot of the mapped buffer written by the
 * owner before its WRITE goes out, refilled as WRITE_DONE returns it. A WRITE_DONE with an error, for an unknown slot, or a period out
 * longer than late_ms is an error: the owner then zeroes, aborts the sequence and powers the amplifiers down.
 * The capture pump is the same with READs of empty slots to the capture stream's RD_SH module, answered by READ_DONE with
 * the bytes the DSP filled (data_bytes from offset into the slot); the owner copies them out before the slot goes out again. */
#define AR_PUMP_MAX_SLOTS 16u
typedef struct {
    uint64_t base;           /* the buffer's DSP address */
    uint32_t handle, port, token_base;
    uint32_t shmem;          /* the playback's endpoint the WRITEs go to */
    uint32_t slots, period_bytes, depth, late_ms;
    int capture;             /* READs (the capture stream) instead of WRITEs */
    uint32_t next;           /* the slot the next WRITE uses */
    uint32_t in_flight;
    uint32_t sent_ms[AR_PUMP_MAX_SLOTS];
    uint8_t busy[AR_PUMP_MAX_SLOTS];
    uint32_t last_slot;      /* the slot of the last period returned */
    uint32_t sent, returned, errors, late, last_status;
    uint32_t bad_origin, bad_alignment, bad_range, short_returns, zero_returns;
    uint32_t min_bytes, max_bytes, min_offset, max_offset;
    uint64_t returned_bytes;
} ArPump;
/* 0, or -1 for a geometry that does not fit (slots 2..16, depth 1..slots, period > 0). */
int ar_pump_init(ArPump *p, uint32_t shmem, uint64_t base, uint32_t handle, uint32_t port, uint32_t slots, uint32_t period_bytes, uint32_t depth,
                 uint32_t late_ms);
/* The capture pump: the same geometry, READs (tokens from 0x5000). */
int ar_pump_init_capture(ArPump *p, uint64_t base, uint32_t handle, uint32_t port, uint32_t slots, uint32_t period_bytes, uint32_t depth,
                         uint32_t late_ms);
/* The slot the owner fills next, or -1 when `depth` periods are in flight (or that slot is still the DSP's). */
int ar_pump_free_slot(const ArPump *p);
/* The WRITE (the capture pump: the READ) for that slot, stamped now_ms; returns its size or 0. */
uint32_t ar_pump_write(ArPump *p, uint8_t *out, uint32_t capacity, uint32_t now_ms);
/* A parsed answer: 1 a period returned (its slot in last_slot), 0 not this pump's, -1 an error (bad status, an unknown or idle slot;
 * a capture's READ_DONE that claims more bytes than its slot holds). */
int ar_pump_done(ArPump *p, const ArAnswer *a);
/* -1 when a period has been out more than late_ms at now_ms, else 0. */
int ar_pump_check(ArPump *p, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
#endif
