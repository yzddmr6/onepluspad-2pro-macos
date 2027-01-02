/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The PCM transports under the macOS devices (Sm8750AudioDevice.cpp): one period at a time, interleaved at 48 kHz, S16 for the
 * built-in devices and the top 24 bits of 32 for the external display.
 * running(context, output, input) is called under the device lock to start or stop each direction (input == 0 stops capture;
 * input > 0 starts capture tagged with positive attempt ID uint32_t(input)); capture() runs from the input engine thread only. */
#ifndef SM8750_AUDIO_PCM_H
#define SM8750_AUDIO_PCM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct Sm8750OutputSink {
    void *context;
    void (*ready)(void *context, uint64_t anchor_host_time);
    void (*stopped)(void *context, int failed);
    uint32_t (*pull)(void *context, void *stereo, uint32_t frames, uint64_t host_time);
} Sm8750OutputSink;

typedef struct Sm8750InputSink {
    void *context;
    void (*ready)(void *context, uint32_t attempt);
    void (*stopped)(void *context, uint32_t attempt);
} Sm8750InputSink;

typedef struct Sm8750PcmTransport {
    const char *name;
    void *context;
    uint32_t output_latency;     /* frames past the transport (the DSP's queue, the TDM), added to the published output latency */
    uint32_t input_latency;
    void (*running)(void *context, int output, int input);
    /* Takes up to frames stereo frames; returns how many it took. */
    uint32_t (*play)(void *context, const int16_t *stereo, uint32_t frames);
    /* Gives up to frames stereo frames, as the microphones hear them and at the input volume; returns how many it gave (the
     * engine fills the rest with silence). Mute silences both. */
    uint32_t (*capture)(void *context, int16_t *plain, int16_t *recorded, uint32_t frames);
    /* The kernel's master volume (0..100 percent, -1: unchanged) and mute (0, 1; -1: unchanged); may be null (no such control). */
    void (*control)(void *context, int volume_percent, int mute);
    /* Independent digital input level/mute, applied after FIFO read and before
     * delivery to the mapped HAL ring. Does not change VA gain or clocks. */
    void (*input_control)(void *context, int level_percent, int mute);
    /* Required for output devices: single-clock consumer driven by hardware/DSP period completions. */
    void (*bind_output)(void *context, const Sm8750OutputSink *sink);
    /* Required for input devices: signals readiness on the first captured DSP period or early stop. */
    void (*bind_input)(void *context, const Sm8750InputSink *sink);
} Sm8750PcmTransport;

/* ErhaiAudio.cpp: the DSP transport. */
const Sm8750PcmTransport *sm8750_pcm_dsp(void);
/* An external display that plays sound. Its generation is another one after every plug. */
typedef struct Sm8750PcmDisplay {
    uint32_t generation;
    uint16_t product;
    uint32_t serial;
    char vendor[4], name[14];    /* EDID's; the name may be empty */
} Sm8750PcmDisplay;
/* The one there is and its transport, or null. */
const Sm8750PcmTransport *sm8750_pcm_display(Sm8750PcmDisplay *display);
/* 0 not tried, 1 transport set, 2 family loaded, 3 classes linked, 4 published; negative: failed there. */
int sm8750_audio_devices_stage(void);

#ifdef __cplusplus
}
#endif
#endif
