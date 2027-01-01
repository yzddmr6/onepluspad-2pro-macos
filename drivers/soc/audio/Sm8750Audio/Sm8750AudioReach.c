/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UniXNU-sheng package/ShengAudioReach.c (UPSTREAM): the writer, graph_open, the graph, memory, buffer and PRM commands and ar_parse
 * as there; piano's graphs, the logger, MFC, TDM and I2S parameters, the channel maps and the DSP address are this file's. */
#include "Sm8750AudioReach.h"
#include "Sm8750Gpr.h"

#define PARAM_HEADER 16u
#define CMD_HEADER 16u
#define PARAM_SG_CONFIG 0x08001001u
#define PARAM_CONTAINER_CONFIG 0x08001000u
#define PARAM_MODULE_LIST 0x08001002u
#define PARAM_MODULE_PROP 0x08001003u
#define PARAM_MODULE_CONN 0x08001004u
#define PARAM_SG_LIST 0x08001005u
#define PROP_SG_PERF 0x0800100Eu
#define PROP_SG_DIRECTION 0x0800100Fu
#define PROP_SG_SCENARIO 0x08001010u
#define PROP_CONT_CAPS 0x08001011u
#define PROP_CONT_POS 0x08001012u
#define PROP_CONT_STACK 0x08001013u
#define PROP_CONT_DOMAIN 0x08001014u
#define PROP_PORT_INFO 0x08001015u
#define PARAM_HW_EP_MF 0x08001017u
#define PARAM_FRAME_SIZE_FACTOR 0x08001018u
#define PARAM_I2S_INTF 0x08001019u
#define PARAM_TDM_INTF 0x0800101Bu
#define PARAM_PCM_OUTPUT 0x08001008u
#define PARAM_MEDIA_FORMAT 0x0800100Cu
#define PARAM_MFC_OUTPUT 0x08001024u
#define PARAM_LOGGING 0x08001031u
#define PARAM_CONTROL_LINK 0x08001061u
#define PROP_CONTROL_INTENTS 0x08001062u
#define PROP_CONTROL_HEAP 0x0800136Fu
#define PARAM_CODEC_DMA_INTF 0x08001063u
#define PARAM_HW_EP_SRC_CHANNEL_MAP 0x0800108Au /* AudioReach/audioreach-graphservices spf/api/modules/hw_intf_cmn_api.h:314 */
#define PARAM_DP_INTF 0x08001154u
#define PARAM_HW_EP_POWER_MODE 0x08001176u
#define CONTAINER_GC 0x0B001001u
#define MEDIA_PCM 0x09001000u
#define FIXED_POINT 1u
#define PERF_LOW_LATENCY 2u
#define DIR_TX 1u
#define DIR_RX 2u
#define SCENARIO_PLAYBACK 1u
#define SCENARIO_RECORD 2u
#define POS_STREAM 1u
#define POS_GLOBAL_DEV 4u
#define DOMAIN_ADSP 2u
/* Stock OPD2413 A.25 acdb_cal.acdb RX container 0xE0000002 PROP_CONT_STACK is 4096 <= 8192; VI container stack comes from board.toml. */
#define STACK 8192u
#define OUT_PORT 1u
#define IN_PORT 2u
#define LPAIF 0u
#define LPAIF_RXTX 1u
#define CODEC_TX3 4u
#define INTERLEAVED 1u
#define DEINTERLEAVED_UNPACKED 3u
/* The protection's parameters: libar-pal.so, calibration library, and OnePlusOSS d50b305f7da9 aw882xx_v1.13.0/aw882xx_dsp.{h,c}. */
#define PARAM_AW_STATE 0x10013d21u              /* AW_MSG_ID_REAL_DATA_L (+1 for R, aw882xx_dsp.c:57-58) */
#define PARAM_AW_MESSAGE 0x10013d37u            /* AW_MSG_ID_PARAMS_DEFAULT (aw882xx_dsp.c:73, write path :591-634) */
#define PARAM_AW_UNIT 0x10013d4du               /* RE_F0_ALL; OPD2413 A.25 adsp.b39 0xb070aac8/0xb070ab4b checks re and f0 separately, skipping a zero */
#define AW_CONTROL_PORT 0x80000000u
#define AW_CONTROL_INTENT 0x08001231u
#define AW_MESSAGE_VERSION 0x10000000u          /* AW_DSP_MSG_VER (aw882xx_dsp.h:35) */
#define AW_MESSAGE_WRITE 1u                     /* DSP_MSG_TYPE_WRITE_DATA (aw882xx_dsp.h:62) */
#define AW_MESSAGE_VOLTAGE_OFFSET 0x1fu

typedef struct {uint8_t *p; uint32_t n, cap; int bad;} W;

static void put8(W *w, uint32_t v) {if (w->n + 1 > w->cap) {w->bad = 1; return;} w->p[w->n++] = (uint8_t)v;}
static void put16(W *w, uint32_t v) {put8(w, v); put8(w, v >> 8);}
static void put32(W *w, uint32_t v) {put16(w, v); put16(w, v >> 16);}
static void pad_to(W *w, uint32_t end) {while (!w->bad && w->n < end) put8(w, 0);}
static uint32_t align8(uint32_t v) {return (v + 7u) & ~7u;}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void set32(W *w, uint32_t at, uint32_t v) {if (at + 4 <= w->n) {w->p[at] = (uint8_t)v; w->p[at + 1] = (uint8_t)(v >> 8); w->p[at + 2] = (uint8_t)(v >> 16); w->p[at + 3] = (uint8_t)(v >> 24);}}

/* GPR header with the packet size patched in at the end (finish). */
static void begin(W *w, uint8_t *out, uint32_t capacity, uint32_t port, uint32_t dst, uint32_t token, uint32_t opcode)
{
    w->p = out; w->n = 0; w->cap = capacity < GPR_MAX_PACKET ? capacity : GPR_MAX_PACKET; w->bad = 0;
    put32(w, 0); put32(w, GPR_DOMAIN_ADSP | GPR_DOMAIN_APPS << 8); put32(w, port); put32(w, dst); put32(w, token); put32(w, opcode);
}
static uint32_t finish(W *w)
{
    if (w->bad) return 0;
    set32(w, 0, (GPR_VERSION & 0xfu) | (GPR_HEADER_BYTES / 4) << 4 | w->n << 8);
    return w->n;
}
/* The APM command header: in-band payload of the given size follows. */
static void cmd_header(W *w, uint32_t payload) {put32(w, 0); put32(w, 0); put32(w, 0); put32(w, payload);}
static uint32_t cmd_payload_start(W *w) {uint32_t at = w->n; cmd_header(w, 0); return at;}
static void cmd_payload_end(W *w, uint32_t at) {set32(w, at + 12, w->n - at - CMD_HEADER);}
/* One parameter block: header, body written by the caller, then padding to 8 bytes; param_size counts body and padding. */
static uint32_t param_begin(W *w, uint32_t iid, uint32_t id) {uint32_t at = w->n; put32(w, iid); put32(w, id); put32(w, 0); put32(w, 0); return at;}
static void param_end(W *w, uint32_t at) {pad_to(w, at + align8(w->n - at)); set32(w, at + 8, w->n - at - PARAM_HEADER);}
/* A block that is the packet's only one, sized as the reference client sizes it: the body padded to `align` (1: exact). */
static void param_end_aligned(W *w, uint32_t at, uint32_t align)
{
    const uint32_t body = w->n - at - PARAM_HEADER;
    pad_to(w, at + PARAM_HEADER + (body + align - 1u) / align * align);
    set32(w, at + 8, w->n - at - PARAM_HEADER);
}

typedef struct {uint32_t id, perf, direction, scenario;} Sg;
typedef struct {uint32_t id, position, stack;} Container;
typedef struct {uint32_t module, iid, inputs, outputs;} Module;
typedef struct {uint32_t from, to;} Link;

/* One subgraph with one container (all the board topology uses). Every link goes from output port 1 to input port 2. control: a link
 * that carries the protection's feedback, or null. */
static uint32_t graph_open(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const Sg *sg, const Container *c,
                           const Module *m, unsigned modules, const Link *l, unsigned links, const Link *control)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_GRAPH_OPEN);
    const uint32_t cmd = cmd_payload_start(&w);
    uint32_t at = param_begin(&w, AR_APM_IID, PARAM_SG_CONFIG);
    put32(&w, 1);
    put32(&w, sg->id); put32(&w, 3);
    put32(&w, PROP_SG_PERF); put32(&w, 4); put32(&w, sg->perf);
    put32(&w, PROP_SG_DIRECTION); put32(&w, 4); put32(&w, sg->direction);
    put32(&w, PROP_SG_SCENARIO); put32(&w, 4); put32(&w, sg->scenario);
    param_end(&w, at);
    at = param_begin(&w, AR_APM_IID, PARAM_CONTAINER_CONFIG);
    put32(&w, 1);
    put32(&w, c->id); put32(&w, 4);
    put32(&w, PROP_CONT_CAPS); put32(&w, 8); put32(&w, 1); put32(&w, CONTAINER_GC);
    put32(&w, PROP_CONT_POS); put32(&w, 4); put32(&w, c->position);
    put32(&w, PROP_CONT_STACK); put32(&w, 4); put32(&w, c->stack);
    put32(&w, PROP_CONT_DOMAIN); put32(&w, 4); put32(&w, DOMAIN_ADSP);
    param_end(&w, at);
    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_LIST);
    put32(&w, 1);
    put32(&w, sg->id); put32(&w, c->id); put32(&w, modules);
    for (unsigned i = 0; i < modules; ++i) {put32(&w, m[i].module); put32(&w, m[i].iid);}
    param_end(&w, at);
    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_PROP);
    put32(&w, modules);
    for (unsigned i = 0; i < modules; ++i) {
        put32(&w, m[i].iid); put32(&w, 1); put32(&w, PROP_PORT_INFO); put32(&w, 8); put32(&w, m[i].inputs); put32(&w, m[i].outputs);
    }
    param_end(&w, at);
    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_CONN);
    put32(&w, links);
    for (unsigned i = 0; i < links; ++i) {
        put32(&w, l[i].from); put32(&w, OUT_PORT); put32(&w, l[i].to); put32(&w, IN_PORT);
    }
    param_end(&w, at);
    if (control) {
        at = param_begin(&w, AR_APM_IID, PARAM_CONTROL_LINK);
        put32(&w, 1);
        put32(&w, control->from); put32(&w, AW_CONTROL_PORT); put32(&w, control->to); put32(&w, AW_CONTROL_PORT); put32(&w, 2);
        put32(&w, PROP_CONTROL_INTENTS); put32(&w, 8); put32(&w, 1); put32(&w, AW_CONTROL_INTENT);
        put32(&w, PROP_CONTROL_HEAP); put32(&w, 4); put32(&w, 1);
        param_end(&w, at);
    }
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

void ar_sm8750_link(ArLink *t)
{
    t->i2s_line = ERHAI_AUDIO_I2S_LINE; t->feedback_line = ERHAI_AUDIO_FEEDBACK_LINE;
    t->lpaif_type = LPAIF; t->intf_idx = 1; t->sync_src = 1; t->data_out_enable = 1; t->slot_mask = (1u << ERHAI_AUDIO_LINK_SLOTS) - 1;
    t->slots = ERHAI_AUDIO_LINK_SLOTS; t->slot_width = ERHAI_AUDIO_SLOT_WIDTH; t->sync_mode = 0; t->invert_sync = 0; t->data_delay = 0;
}

unsigned ar_channel_map(unsigned channels, uint8_t map[8])
{
    static const uint8_t four[4] = {AR_CH_FL, AR_CH_FR, AR_CH_LS, AR_CH_RS};
    if (channels == 8) {
        static const uint8_t eight[8] = {1, 2, 6, 3, 4, 5, 8, 9};
        for (unsigned i = 0; i < 8; ++i) map[i] = eight[i];
        return 8;
    }
    if (channels != 1 && channels != 2 && channels != 4) return 0;
    for (unsigned i = 0; i < channels; ++i) map[i] = four[i];
    return channels;
}
static void channel_map8(W *w, unsigned channels) {uint8_t m[8] = {0}; ar_channel_map(channels, m); for (unsigned i = 0; i < channels; ++i) put8(w, m[i]);}
static void channel_map16(W *w, unsigned channels) {uint8_t m[8] = {0}; ar_channel_map(channels, m); for (unsigned i = 0; i < channels; ++i) put16(w, m[i]);}
static uint32_t container_bits(const ArFormat *f) {return f->bits == 24 ? 32 : f->bits;}
static int format_ok(const ArFormat *f) {return f && f->rate && (f->bits == 16 || f->bits == 24 || f->bits == 32) && (f->channels == 1 || f->channels == 2 || f->channels == 4 || f->channels == 8);}

const ArPlayback ar_speaker = {AR_SG_PLAY, AR_IID_PLAY_SHMEM, AR_IID_PLAY_DEC, AR_IID_PLAY_CNV, AR_IID_PLAY_LOG,
                               AR_SG_SPEAKER, AR_IID_SPK_LOG, AR_IID_SPK_MFC, AR_IID_SPK_LINK,
                               ERHAI_AUDIO_I2S_LINE ? AR_MOD_I2S_SINK : AR_MOD_TDM_SINK};
const ArPlayback ar_display = {0x4002, 0x6030, 0x6031, 0x6032, 0x6035, 0x4011, 0x6120, 0x6122, 0x6121, AR_MOD_DP_SINK};

uint32_t ar_open_playback_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, int protection)
{
    const Sg sg = {g->device, PERF_LOW_LATENCY, DIR_TX, SCENARIO_PLAYBACK};
    const Container c = {g->device, POS_STREAM, STACK};
    if (protection) {
#if ERHAI_AUDIO_TUNING
        const Module m[] = {{AR_MOD_LOG, g->device_log, 1, 1}, {AR_MOD_MFC, g->mfc, 1, 1}, {AR_MOD_AW_TUNING, AR_IID_SPK_TUNING, 1, 1},
                            {AR_MOD_AW_PROTECTION, AR_IID_SPK_PROTECTION, 1, 1}, {g->sink_module, g->sink, 1, 0}};
        const Link l[] = {{g->device_log, g->mfc}, {g->mfc, AR_IID_SPK_TUNING}, {AR_IID_SPK_TUNING, AR_IID_SPK_PROTECTION},
                          {AR_IID_SPK_PROTECTION, g->sink}};
        return graph_open(out, capacity, port, token, &sg, &c, m, 5, l, 4, 0);
#else
        const Module m[] = {{AR_MOD_LOG, g->device_log, 1, 1}, {AR_MOD_MFC, g->mfc, 1, 1},
                            {AR_MOD_AW_PROTECTION, AR_IID_SPK_PROTECTION, 1, 1}, {g->sink_module, g->sink, 1, 0}};
        const Link l[] = {{g->device_log, g->mfc}, {g->mfc, AR_IID_SPK_PROTECTION}, {AR_IID_SPK_PROTECTION, g->sink}};
        return graph_open(out, capacity, port, token, &sg, &c, m, 4, l, 3, 0);
#endif
    }
    const Module m[] = {{AR_MOD_LOG, g->device_log, 1, 1}, {AR_MOD_MFC, g->mfc, 1, 1}, {g->sink_module, g->sink, 1, 0}};
    const Link l[] = {{g->device_log, g->mfc}, {g->mfc, g->sink}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 3, l, 2, 0);
}

/* The stock graph has a logger, a power meter for the battery statistics and a splitter in between; none changes the samples. */
uint32_t ar_open_speaker_feedback(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_FEEDBACK, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container c = {AR_SG_FEEDBACK, POS_GLOBAL_DEV, ERHAI_AUDIO_FEEDBACK_STACK};
    static const Module m[] = {{ERHAI_AUDIO_I2S_LINE ? AR_MOD_I2S_SOURCE : AR_MOD_TDM_SOURCE, AR_IID_SPK_FEEDBACK_LINK, 0, 1},
                               {AR_MOD_AW_FEEDBACK, AR_IID_SPK_FEEDBACK, 1, 0}};
    static const Link l[] = {{AR_IID_SPK_FEEDBACK_LINK, AR_IID_SPK_FEEDBACK}};
    static const Link control = {AR_IID_SPK_PROTECTION, AR_IID_SPK_FEEDBACK};
    return graph_open(out, capacity, port, token, &sg, &c, m, 2, l, 1, &control);
}

uint32_t ar_open_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g)
{
    const Sg sg = {g->stream, PERF_LOW_LATENCY, DIR_RX, SCENARIO_PLAYBACK};
    const Container c = {g->stream, POS_STREAM, STACK};
    const Module m[] = {{AR_MOD_WR_SHMEM, g->shmem, 0, 1}, {AR_MOD_PCM_DEC, g->dec, 1, 1}, {AR_MOD_PCM_CNV, g->cnv, 1, 1}, {AR_MOD_LOG, g->stream_log, 1, 1}};
    /* WR_SH's output port is 1: Ubuntu's piano fix (with 0 the kernel dropped this link and the DSP refused GRAPH_OPEN). */
    const Link l[] = {{g->shmem, g->dec}, {g->dec, g->cnv}, {g->cnv, g->stream_log}, {g->stream_log, g->device_log}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 4, l, 4, 0);
}

uint32_t ar_open_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_MIC, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container c = {AR_SG_MIC, POS_GLOBAL_DEV, STACK};
    static const Module m[] = {{AR_MOD_CODEC_DMA_SOURCE, AR_IID_MIC_DMA, 0, 1}, {AR_MOD_LOG, AR_IID_MIC_LOG, 1, 1}};
    static const Link l[] = {{AR_IID_MIC_DMA, AR_IID_MIC_LOG}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 2, l, 1, 0);
}

uint32_t ar_open_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_CAPTURE, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container c = {AR_SG_CAPTURE, POS_GLOBAL_DEV, STACK};
    static const Module m[] = {{AR_MOD_LOG, AR_IID_CAP_LOG, 1, 1}, {AR_MOD_MFC, AR_IID_CAP_MFC, 1, 1}, {AR_MOD_PCM_CNV, AR_IID_CAP_CNV, 1, 1},
                               {AR_MOD_PCM_ENC, AR_IID_CAP_ENC, 1, 1}, {AR_MOD_RD_SHMEM, AR_IID_CAP_SHMEM, 1, 0}};
    static const Link l[] = {{AR_IID_MIC_LOG, AR_IID_CAP_LOG}, {AR_IID_CAP_LOG, AR_IID_CAP_MFC}, {AR_IID_CAP_MFC, AR_IID_CAP_CNV},
                             {AR_IID_CAP_CNV, AR_IID_CAP_ENC}, {AR_IID_CAP_ENC, AR_IID_CAP_SHMEM}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 5, l, 5, 0);
}

static void hw_ep_mf(W *w, uint32_t iid, const ArFormat *f)
{
    const uint32_t at = param_begin(w, iid, PARAM_HW_EP_MF);
    put32(w, f->rate); put16(w, f->bits); put16(w, f->channels); put32(w, FIXED_POINT);
    param_end(w, at);
}
static void frame_size_factor(W *w, uint32_t iid)
{
    const uint32_t at = param_begin(w, iid, PARAM_FRAME_SIZE_FACTOR);
    put32(w, 1);
    param_end(w, at);
}

/* The data logger of each subgraph: its code, tap point 1, mode 0 (the topology's), sized exactly as the reference client does. */
static uint32_t logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t iid, uint32_t code)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, iid, PARAM_LOGGING);
    put32(&w, code); put32(&w, 1); put32(&w, 0);
    param_end_aligned(&w, at, 1);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}
uint32_t ar_config_device_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g) {return logger(out, capacity, port, token, g->device_log, AR_LOG_CODE_DEVICE);}
uint32_t ar_config_playback_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g) {return logger(out, capacity, port, token, g->stream_log, AR_LOG_CODE_STREAM);}
uint32_t ar_config_mic_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token) {return logger(out, capacity, port, token, AR_IID_MIC_LOG, AR_LOG_CODE_DEVICE);}
uint32_t ar_config_capture_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token) {return logger(out, capacity, port, token, AR_IID_CAP_LOG, AR_LOG_CODE_STREAM);}

/* The MFC's output media format: rate, bit width, channels, then one 16-bit channel type per channel (the body padded to 4).
 * For the speaker MFC, output channel types come from erhai_speaker_mix so 0x08001024 and 0x0800101f share one board table. */
static void mfc_output(W *w, uint32_t iid, const ArFormat *f, int speaker, int last)
{
    const uint32_t at = param_begin(w, iid, PARAM_MFC_OUTPUT);
    put32(w, f->rate); put16(w, f->bits); put16(w, f->channels);
    if (speaker) {
        for (unsigned i = 0; i < ERHAI_AUDIO_LINK_SLOTS; ++i)
            put16(w, (erhai_speaker_mix[2u + i / 2u] >> (16u * (i & 1u))) & 0xffffu);
    } else {
        channel_map16(w, f->channels);
    }
    if (last) param_end_aligned(w, at, 4); else param_end(w, at);
}

uint32_t ar_config_playback_mfc(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f, int protection)
{
    if (!format_ok(f) || (g == &ar_speaker && f->channels != ERHAI_AUDIO_LINK_SLOTS)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    mfc_output(&w, g->mfc, f, g == &ar_speaker, g != &ar_speaker);
    if (g == &ar_speaker) {
        /* PARAM_ID_CHMIXER_COEFF (0x0800101f): AudioReach/audioreach-engine modules/processing/channel_mixer/api/chmixer_common_api.h:28-80, 109. */
        const uint32_t mixing = param_begin(&w, g->mfc, 0x0800101fu);
        const unsigned num_out = erhai_speaker_mix[1] & 0xffffu;
        const unsigned num_in = erhai_speaker_mix[1] >> 16;
        const unsigned hdr_u16 = 4u + num_out + num_in;
        const unsigned words = sizeof(erhai_speaker_mix) / sizeof(*erhai_speaker_mix);
        for (unsigned i = 0; i < words; ++i) {
            uint32_t v = erhai_speaker_mix[i];
            if (!protection && ERHAI_AUDIO_FEEDFORWARD_MASK != 0u) {
                for (unsigned half = 0; half < 2u; ++half) {
                    const unsigned u16_idx = 2u * i + half;
                    if (u16_idx >= hdr_u16) {
                        const unsigned row = (u16_idx - hdr_u16) / num_in;
                        if ((ERHAI_AUDIO_FEEDFORWARD_MASK >> row) & 1u)
                            v &= ~(0xffffu << (16u * half));
                    }
                }
            }
            put32(&w, v);
        }
        param_end(&w, mixing);
    }
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

static uint32_t i2s_endpoint(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t iid, const ArLink *t, uint32_t line, const ArFormat *f)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t i2s = param_begin(&w, iid, PARAM_I2S_INTF);
    put32(&w, t->lpaif_type); put32(&w, t->intf_idx); put16(&w, line); put16(&w, t->sync_src);
    param_end(&w, i2s);
    hw_ep_mf(&w, iid, f);
    frame_size_factor(&w, iid);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

static uint32_t tdm_endpoint(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t iid, const ArLink *t, uint32_t line, const ArFormat *f, int feedback_map)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, iid, PARAM_TDM_INTF);
    put32(&w, t->lpaif_type); put32(&w, t->intf_idx); put16(&w, t->sync_src); put16(&w, t->data_out_enable);
    put32(&w, t->slot_mask); put16(&w, t->slots); put16(&w, t->slot_width); put16(&w, t->sync_mode); put16(&w, t->invert_sync);
    put16(&w, t->data_delay); put16(&w, 0);
    param_end(&w, at);
    hw_ep_mf(&w, iid, f);
    frame_size_factor(&w, iid);
    const uint32_t clock = param_begin(&w, iid, 0x0800113cu);
    for (unsigned i = 0; i < 4; ++i) put32(&w, 0);
    param_end(&w, clock);
    const uint32_t lane = param_begin(&w, iid, 0x0800106au);
    put32(&w, line);
    if (feedback_map) {
#if ERHAI_AUDIO_HAS_FEEDBACK_MAP
        param_end(&w, lane);
        const uint32_t chmap = param_begin(&w, iid, PARAM_HW_EP_SRC_CHANNEL_MAP);
        put16(&w, f->channels);
        for (unsigned i = 0; i < f->channels; ++i) put16(&w, erhai_feedback_channel_map[i]);
        param_end_aligned(&w, chmap, 4);
#else
        return 0;
#endif
    } else {
        param_end_aligned(&w, lane, 4);
    }
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_feedback_link(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArLink *t)
{
    if (!t || !t->feedback_line) return 0;
    const ArFormat f = {ERHAI_AUDIO_SAMPLE_RATE, t->slot_width, t->slots};
    if (!format_ok(&f)) return 0;
    if (t->i2s_line) return i2s_endpoint(out, capacity, port, token, AR_IID_SPK_FEEDBACK_LINK, t, t->feedback_line, &f);
    if (f.channels != ERHAI_AUDIO_LINK_SLOTS) return 0;
    return tdm_endpoint(out, capacity, port, token, AR_IID_SPK_FEEDBACK_LINK, t, t->feedback_line, &f, 1);
}

uint32_t ar_config_speaker_link(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArLink *t, const ArFormat *f)
{
    if (!t || !format_ok(f) || f->channels != t->slots || container_bits(f) != t->slot_width) return 0;
    if (t->i2s_line) return i2s_endpoint(out, capacity, port, token, AR_IID_SPK_LINK, t, t->i2s_line, f);
    return tdm_endpoint(out, capacity, port, token, AR_IID_SPK_LINK, t, 2u, f, 0);
}

uint32_t ar_config_shared(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, handle); put32(&w, bytes);
    return finish(&w);
}

uint32_t ar_config_speaker_unit(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArSpeakerUnit *u)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    uint32_t at = param_begin(&w, AR_IID_SPK_PROTECTION, PARAM_AW_UNIT);
    for (unsigned i = 0; i < AR_SPEAKERS; ++i) {
        put32(&w, i); put32(&w, u->resistance[i] * 4096u / 1000u); put32(&w, u->resonance[i] << 12);
        put32(&w, 0); put32(&w, 0); put32(&w, 0);
    }
    param_end(&w, at);
    at = param_begin(&w, AR_IID_SPK_PROTECTION, PARAM_AW_MESSAGE);
    const uint32_t sum_at = w.n;
    put32(&w, 0); put32(&w, AW_MESSAGE_VERSION); put32(&w, AW_MESSAGE_WRITE); put32(&w, AW_MESSAGE_VOLTAGE_OFFSET); put32(&w, 0);
    put32(&w, AR_SPEAKERS); put32(&w, 4); put32(&w, 0); put32(&w, 0); put32(&w, 0);
    for (unsigned i = 0; i < AR_SPEAKERS; ++i) put32(&w, (uint32_t)u->voltage_offset[i]);
    uint32_t sum = 0;
    for (uint32_t i = sum_at + 4; !w.bad && i < w.n; ++i) sum += w.p[i];
    set32(&w, sum_at, sum);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_get_speaker_state(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_GET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    for (unsigned i = 0; i < 2u; ++i) {
        const uint32_t at = param_begin(&w, AR_IID_SPK_PROTECTION, PARAM_AW_STATE + i);
        pad_to(&w, w.n + 4 * AR_SPEAKER_STATE_WORDS);
        param_end(&w, at);
    }
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

int ar_speaker_state(const uint8_t *in, uint32_t length, int32_t state[AR_SPEAKERS][AR_SPEAKER_STATE_WORDS])
{
    const uint32_t block = PARAM_HEADER + 4 * AR_SPEAKER_STATE_WORDS;
    GprPacket p;
    if (gpr_decode(in, length, &p) != GprOk || p.opcode != AR_OP_RSP_GET_CFG || p.payload_bytes < 4 + 2u * block || le32(p.payload))
        return -1;
    for (unsigned i = 0; i < 2u; ++i) {
        const uint8_t *d = p.payload + 4 + i * block;
        if (le32(d) != AR_IID_SPK_PROTECTION || le32(d + 4) != PARAM_AW_STATE + i || le32(d + 8) != 4 * AR_SPEAKER_STATE_WORDS || le32(d + 12))
            return -1;
        for (unsigned k = 0; k < AR_SPEAKER_STATE_WORDS; ++k) state[i][k] = (int32_t)le32(d + PARAM_HEADER + 4 * k);
    }
    return 0;
}

uint32_t ar_config_display_sink(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    if (!format_ok(f) || f->channels != 2) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    hw_ep_mf(&w, ar_display.sink, f);
    frame_size_factor(&w, ar_display.sink);
    const uint32_t at = param_begin(&w, ar_display.sink, PARAM_DP_INTF);
    put32(&w, 0); put32(&w, 0); put32(&w, 0);                       /* front left and right (CTA-861), the first stream of controller 0 */
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f, uint32_t channel_mask)
{
    if (!format_ok(f) || !channel_mask) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    hw_ep_mf(&w, AR_IID_MIC_DMA, f);
    frame_size_factor(&w, AR_IID_MIC_DMA);
    uint32_t at = param_begin(&w, AR_IID_MIC_DMA, PARAM_CODEC_DMA_INTF);
    put32(&w, LPAIF_RXTX); put32(&w, CODEC_TX3); put32(&w, channel_mask);
    param_end(&w, at);
    at = param_begin(&w, AR_IID_MIC_DMA, PARAM_HW_EP_POWER_MODE);
    put32(&w, 0);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* PCM output format of a decoder, converter or encoder. */
static void pcm_output(W *w, uint32_t iid, const ArFormat *f, uint32_t interleaving)
{
    const uint32_t at = param_begin(w, iid, PARAM_PCM_OUTPUT);
    put32(w, FIXED_POINT); put32(w, MEDIA_PCM); put32(w, (16u + f->channels + 3u) & ~3u);
    put16(w, f->bits); put16(w, 1); put16(w, container_bits(f)); put16(w, f->bits - 1u); put16(w, 1); put16(w, interleaving); put16(w, 0);
    put16(w, f->channels);
    channel_map8(w, f->channels);
    param_end(w, at);
}

uint32_t ar_config_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f)
{
    if (!format_ok(f)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    pcm_output(&w, g->dec, f, INTERLEAVED);
    pcm_output(&w, g->cnv, f, DEINTERLEAVED_UNPACKED);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    if (!format_ok(f)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    mfc_output(&w, AR_IID_CAP_MFC, f, 0, 0);
    pcm_output(&w, AR_IID_CAP_CNV, f, INTERLEAVED);
    pcm_output(&w, AR_IID_CAP_ENC, f, INTERLEAVED);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* The input media format of the playback shared memory endpoint, sent to the endpoint itself. */
uint32_t ar_config_playback_shmem(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f)
{
    if (!format_ok(f)) return 0;
    W w;
    begin(&w, out, capacity, port, g->shmem, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, g->shmem, PARAM_MEDIA_FORMAT);
    const uint32_t body = align8(12u + 16u + f->channels);
    put32(&w, FIXED_POINT); put32(&w, MEDIA_PCM); put32(&w, body + PARAM_HEADER - 12u);
    put32(&w, f->rate); put16(&w, f->bits); put16(&w, 1); put16(&w, container_bits(f)); put16(&w, f->bits - 1u); put16(&w, 1);
    put16(&w, f->channels);
    channel_map8(&w, f->channels);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_graph_command(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t opcode, uint32_t sg)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, opcode);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_APM_IID, PARAM_SG_LIST);
    put32(&w, 1); put32(&w, sg);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* As the DSP's own client builds it: the region follows the GPR header directly; the command header space trails the packet. */
uint32_t ar_map(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t bytes)
{
    W w;
    if (!bytes || bytes > 0xfffff000u) return 0;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_MEM_MAP);
    put16(&w, 3); put16(&w, 1); put32(&w, 0);                      /* shared 8-byte-aligned 4 KiB pool, one region, no flags */
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, (bytes + 4095u) & ~4095u);
    pad_to(&w, w.n + CMD_HEADER);
    return finish(&w);
}

uint32_t ar_unmap(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t handle)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_MEM_UNMAP);
    put32(&w, handle);
    pad_to(&w, w.n + CMD_HEADER);
    return finish(&w);
}

uint32_t ar_write(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t shmem, uint64_t address, uint32_t handle, uint32_t bytes)
{
    W w;
    begin(&w, out, capacity, port, shmem, token, AR_OP_WRITE);
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, handle); put32(&w, bytes);
    put32(&w, 0); put32(&w, 0); put32(&w, 0);                      /* no time stamp, no flags */
    put32(&w, 0); put32(&w, 0); put32(&w, 0); put32(&w, 0);         /* no metadata */
    return finish(&w);
}

uint32_t ar_read(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes)
{
    W w;
    begin(&w, out, capacity, port, AR_IID_CAP_SHMEM, token, AR_OP_READ);
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, handle); put32(&w, bytes);
    put32(&w, 0); put32(&w, 0); put32(&w, 0); put32(&w, 0);
    return finish(&w);
}

int ar_dsp_address(uint64_t phys, uint32_t stream_id, uint64_t *out)
{
    if (phys >> 32) return -1;
    *out = phys | (uint64_t)(stream_id & 0xfu) << 32;
    return 0;
}

uint32_t ar_prm_clock(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz)
{
    return ar_prm_clock_attr(out, capacity, port, token, clock_id, hz, 1);
}

uint32_t ar_prm_clock_attr(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz, uint32_t attribute)
{
    W w;
    begin(&w, out, capacity, port, AR_PRM_IID, token, hz ? AR_OP_PRM_REQUEST : AR_OP_PRM_RELEASE);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_PRM_IID, 0x0800102Cu);    /* audio hardware clock */
    put32(&w, 1); put32(&w, clock_id);
    if (hz) {put32(&w, hz); put32(&w, attribute); put32(&w, 0);}    /* frequency, attribute (1 "couple no"), default root */
    set32(&w, at + 8, w.n - at - PARAM_HEADER);                      /* exact size: the reference client does not pad these */
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_prm_vote(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t block, int enable)
{
    W w;
    begin(&w, out, capacity, port, AR_PRM_IID, token, enable ? AR_OP_PRM_REQUEST : AR_OP_PRM_RELEASE);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_PRM_IID, 0x08001032u);    /* hardware core */
    put32(&w, block);
    set32(&w, at + 8, w.n - at - PARAM_HEADER);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

int ar_parse(const uint8_t *in, uint32_t length, ArAnswer *a)
{
    GprPacket p;
    for (unsigned i = 0; i < sizeof *a; ++i) ((uint8_t *)a)[i] = 0;
    if (gpr_decode(in, length, &p) != GprOk) return ArBad;
    a->opcode = p.opcode; a->token = p.token; a->src_port = p.src_port; a->dst_port = p.dst_port; a->src_domain = p.src_domain;
    a->dst_domain = p.dst_domain; a->payload_bytes = p.payload_bytes;
    const uint8_t *d = p.payload;
    switch (p.opcode) {
    case GPR_OP_BASIC_RESULT:
        if (p.payload_bytes < 8) return ArBad;
        a->result_opcode = le32(d); a->status = le32(d + 4);
        return ArBasicResult;
    case AR_OP_PRM_REQUEST_DONE:
    case AR_OP_PRM_RELEASE_DONE:
        if (p.payload_bytes < 4) return ArBad;
        a->status = le32(d + (p.payload_bytes >= 8 ? 4 : 0));
        return ArPrmDone;
    case GPR_OP_APM_SPF_STATE:
        if (p.payload_bytes < 4) return ArBad;
        a->status = le32(d);
        return ArFrameworkState;
    case AR_OP_MEM_MAP_DONE:
        if (p.payload_bytes < 4) return ArBad;
        a->handle = le32(d);
        return ArMapped;
    case AR_OP_RSP_GET_CFG:
        if (p.payload_bytes < 4) return ArBad;
        a->status = le32(d);
        return ArGetCfgDone;
    case AR_OP_WRITE_DONE:
        if (p.payload_bytes < 16) return ArBad;
        a->address = le32(d) | (uint64_t)le32(d + 4) << 32; a->handle = le32(d + 8); a->status = le32(d + 12);
        return ArWriteDone;
    case AR_OP_READ_DONE:
        /* The SPF layout is 56 bytes. The Linux AudioReach V2 ABI adds a
         * byte offset immediately after data_size (60 bytes in total). */
        if (p.payload_bytes != AR_READ_DONE_BYTES && p.payload_bytes != AR_READ_DONE_BYTES + 4) return ArBad;
        a->status = le32(d); a->address = le32(d + 4) | (uint64_t)le32(d + 8) << 32;
        a->handle = le32(d + 12); a->data_bytes = le32(d + 16);
        if (p.payload_bytes == AR_READ_DONE_BYTES + 4) {
            a->offset = le32(d + 20);
            d += 4;
        }
        a->timestamp = le32(d + 20) | (uint64_t)le32(d + 24) << 32;
        a->flags = le32(d + 28); a->num_frames = le32(d + 32); a->md_status = le32(d + 36);
        a->md_address = le32(d + 40) | (uint64_t)le32(d + 44) << 32;
        a->md_handle = le32(d + 48); a->md_bytes = le32(d + 52);
        return ArReadDone;
    default:
        return ArUnknown;
    }
}
