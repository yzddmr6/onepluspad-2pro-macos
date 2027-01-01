/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The DSP's APM and PRM commands as GPR packets, each within one GLINK intent (packet writer and layouts: UniXNU-sheng, UPSTREAM).
 * Graphs: speaker device 0x4010 (LOG, MFC, TDM or I2S sink) and its stream 0x4001, external display 0x4011 (LOG, MFC, DisplayPort sink) and its
 * stream 0x4002, mic device 0x4009 (codec DMA TX3, LOG), capture 0x4003. */
#ifndef SM8750_AUDIOREACH_H
#define SM8750_AUDIOREACH_H
#include <stdint.h>
#include "ErhaiAudioBoard.h"
#ifdef __cplusplus
extern "C" {
#endif

#define AR_APM_IID 1u
#define AR_OP_GRAPH_OPEN 0x01001000u
#define AR_OP_GRAPH_PREPARE 0x01001001u
#define AR_OP_GRAPH_START 0x01001002u
#define AR_OP_GRAPH_STOP 0x01001003u
#define AR_OP_GRAPH_CLOSE 0x01001004u
#define AR_OP_SET_CFG 0x01001006u
#define AR_OP_GET_CFG 0x01001007u
#define AR_OP_RSP_GET_CFG 0x02001000u           /* payload {status}, then (in-band only) the parameters */
#define AR_OP_MEM_MAP 0x0100100Cu
#define AR_OP_MEM_UNMAP 0x0100100Du
#define AR_OP_MEM_MAP_DONE 0x02001001u          /* payload {handle} */
#define AR_OP_WRITE 0x0400100Au                 /* DATA_CMD_WR_SH_MEM_EP_DATA_BUFFER_V2 */
#define AR_OP_WRITE_DONE 0x05001004u
#define AR_OP_READ 0x0400100Bu                  /* DATA_CMD_RD_SH_MEM_EP_DATA_BUFFER_V2 */
#define AR_OP_READ_DONE 0x05001005u
#define AR_READ_DONE_BYTES 56u                 /* V2: 14 words, no data offset */
#define AR_OP_EOS_RENDERED 0x05001001u

/* GPR ports of the application side. Ubuntu on piano (Linux gpr/q6apm) sends APM commands from port 1 and PRM requests from port 2
 * (the DT's service numbers) and data commands from a dynamic port (the first is 0x10000000); sheng used one port, 0x2001, for all. */
#define AR_PORT_APM 1u
#define AR_PORT_PRM 2u
#define AR_PORT_DATA 0x10000000u

/* Module ids. */
#define AR_MOD_WR_SHMEM 0x07001000u
#define AR_MOD_RD_SHMEM 0x07001001u
#define AR_MOD_PCM_CNV 0x07001003u
#define AR_MOD_PCM_ENC 0x07001004u
#define AR_MOD_PCM_DEC 0x07001005u
#define AR_MOD_I2S_SINK 0x0700100Au
#define AR_MOD_I2S_SOURCE 0x0700100Bu
#define AR_MOD_TDM_SINK 0x0700100Eu
#define AR_MOD_TDM_SOURCE 0x0700100Fu             /* Linux audioreach.h:26 MODULE_ID_TDM_SOURCE */
#define AR_MOD_MFC 0x07001015u
#define AR_MOD_LOG 0x0700101Au
#define AR_MOD_CODEC_DMA_SOURCE 0x07001024u
#define AR_MOD_DP_SINK 0x07001069u
/* Awinic's speaker protection, built into the DSP's firmware: the tuning, the protection, and what hands it the amplifiers' current
 * and voltage. */
#define AR_MOD_AW_TUNING 0x10013d02u
#define AR_MOD_AW_PROTECTION 0x10013d01u
#define AR_MOD_AW_FEEDBACK 0x10013d00u

/* piano's subgraphs and the instance ids the topology gives their modules. */
#define AR_SG_PLAY 0x4001u
#define AR_SG_CAPTURE 0x4003u
#define AR_SG_SPEAKER 0x4010u
#define AR_SG_FEEDBACK 0x4012u
#define AR_SG_MIC 0x4009u
#define AR_IID_PLAY_SHMEM 0x6001u
#define AR_IID_PLAY_DEC 0x6002u
#define AR_IID_PLAY_CNV 0x6003u
#define AR_IID_PLAY_LOG 0x6004u
#define AR_IID_SPK_LOG 0x6100u
#define AR_IID_SPK_MFC 0x6101u
#define AR_IID_SPK_LINK 0x6102u
#define AR_IID_SPK_TUNING 0x6103u
#define AR_IID_SPK_PROTECTION 0x6104u
#define AR_IID_SPK_FEEDBACK_LINK 0x6105u
#define AR_IID_SPK_FEEDBACK 0x6106u
#define AR_IID_CAP_LOG 0x6020u
#define AR_IID_CAP_MFC 0x6021u
#define AR_IID_CAP_CNV 0x6022u
#define AR_IID_CAP_ENC 0x6023u
#define AR_IID_CAP_SHMEM 0x6024u
#define AR_IID_MIC_DMA 0x6090u
#define AR_IID_MIC_LOG 0x6091u
#define AR_LOG_CODE_DEVICE 0x19abu   /* the topology's logger codes (tap point 1, mode 0) */
#define AR_LOG_CODE_STREAM 0x19afu

/* PCM channel types (the AudioReach API's) of a 4-channel stream. */
#define AR_CH_FL 1u
#define AR_CH_FR 2u
#define AR_CH_LS 4u
#define AR_CH_RS 5u

/* One playback as the topology numbers it: the stream's subgraph with its shared memory endpoint, decoder, converter and logger, and the
 * device's with its logger, MFC and sink. */
typedef struct {
    uint32_t stream, shmem, dec, cnv, stream_log;
    uint32_t device, device_log, mfc, sink, sink_module;
} ArPlayback;
extern const ArPlayback ar_speaker, ar_display;

typedef struct {
    uint32_t rate;           /* Hz */
    uint16_t bits;           /* 16, 24 (in the low bits of 32) or 32 */
    uint16_t channels;       /* 1, 2 or 4 */
} ArFormat;

/* The amplifiers' link: a TDM frame (PARAM_ID_TDM_INTF_CFG) or, with i2s_line, one data line of an I2S interface (PARAM_ID_I2S_INTF_CFG),
 * and which LPAIF interface it is. */
typedef struct {
    uint32_t i2s_line;       /* AudioReach's data line, 1 for SD0; 0: TDM */
    uint32_t feedback_line;  /* I2S data line, or TDM lane_mask (PARAM_ID_TDM_LANE_CFG 0x0800106a, 1 = first lane) */
    uint32_t lpaif_type;     /* 0 LPAIF */
    uint32_t intf_idx;       /* 1 secondary */
    uint16_t sync_src;       /* 1 internal (the SoC drives bit clock and frame sync) */
    uint16_t data_out_enable;   /* from here on, but for the slots, TDM's */
    uint32_t slot_mask;
    uint16_t slots, slot_width;
    uint16_t sync_mode;
    uint16_t invert_sync, data_delay;
} ArLink;
/* The board's link (board.toml): every slot at the slot width; a TDM has internal short sync and no data delay. */
void ar_sm8750_link(ArLink *t);
#define AR_LINK_BIT_CLOCK (ERHAI_AUDIO_SAMPLE_RATE * ERHAI_AUDIO_LINK_SLOTS * ERHAI_AUDIO_SLOT_WIDTH)

/* The default channel map of n channels (1: FL; 2: FL FR; 4: FL FR LS RS); returns 0 for any other count. */
unsigned ar_channel_map(unsigned channels, uint8_t map[8]);

/* Each builder writes one complete GPR packet into out (capacity bytes) and returns its size, or 0 when it does not fit.
 * port: the GPR port the answers come back to; token: echoed in the answer. */
/* protection: the speaker's sink behind the tuning and the protection. */
uint32_t ar_open_playback_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, int protection);
uint32_t ar_config_device_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g);
/* f: the device's format (the speaker's slots: 48000, 32, ERHAI_AUDIO_LINK_SLOTS). Non-speaker MFCs use ar_channel_map(f->channels);
 * the speaker MFC uses erhai_speaker_mix's output channel types (0x08001024) and mixing matrix (0x0800101f), zeroing
 * ERHAI_AUDIO_FEEDFORWARD_MASK rows when protection == 0. */
uint32_t ar_config_playback_mfc(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f, int protection);
/* The link's interface, the hardware endpoint's media format (f) and its frame size factor, in one packet. */
uint32_t ar_config_speaker_link(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArLink *t, const ArFormat *f);
/* The DisplayPort sink on the link's one stream, its endpoint's media format (f, two channels) and frame size factor, in one packet. */
uint32_t ar_config_display_sink(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f);

/* The feedback graph, opened after the protected speaker device: the link's data line in, and the module whose control link to the
 * protection is made here, once. */
uint32_t ar_open_speaker_feedback(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
/* Each slot of t is 16 bits of current and 16 of voltage. */
uint32_t ar_config_feedback_link(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArLink *t);
/* Parameter blocks in mapped memory (address: ar_dsp_address), for what one packet does not hold. */
uint32_t ar_config_shared(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);
/* What the protection must know of one unit, by channel (link slot). */
#define AR_SPEAKERS ERHAI_AUDIO_LINK_SLOTS
typedef struct {
    uint32_t resistance[AR_SPEAKERS];     /* of the voice coil at rest, milliohm */
    uint32_t resonance[AR_SPEAKERS];      /* Hz */
    int32_t voltage_offset[AR_SPEAKERS];  /* the amplifier's voltage sense at zero, as the DSP takes it */
} ArSpeakerUnit;
uint32_t ar_config_speaker_unit(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArSpeakerUnit *u);
/* The protection's own state for channels 0..1 (PARAM_AW_STATE + 0..1), word 0 the resistance it measures in ohm * 4096. It refuses
 * the question while no feedback arrives. The answer: 0, or -1 for a refusal or another packet. */
#define AR_SPEAKER_STATE_WORDS 6u
uint32_t ar_get_speaker_state(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
int ar_speaker_state(const uint8_t *in, uint32_t length, int32_t state[AR_SPEAKERS][AR_SPEAKER_STATE_WORDS]);

uint32_t ar_open_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g);
/* The decoder's (interleaved) and the converter's (deinterleaved unpacked) output formats. */
uint32_t ar_config_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f);
uint32_t ar_config_playback_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g);
uint32_t ar_config_playback_shmem(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArPlayback *g, const ArFormat *f);
uint32_t ar_open_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
/* channel_mask: VA TX0's codec DMA channels in use (bit 0 first channel). */
uint32_t ar_config_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f, uint32_t channel_mask);
uint32_t ar_config_mic_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
uint32_t ar_open_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
/* The MFC's, converter's and encoder's output formats (all interleaved). */
uint32_t ar_config_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f);
uint32_t ar_config_capture_logger(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
/* opcode: AR_OP_GRAPH_PREPARE, _START, _STOP or _CLOSE for the one subgraph sg. */
uint32_t ar_graph_command(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t opcode, uint32_t sg);
/* Maps one physically contiguous region (rounded up to 4 KiB) for the DSP; the answer is AR_OP_MEM_MAP_DONE with the handle.
 * address: a DSP address (ar_dsp_address). */
uint32_t ar_map(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t bytes);
uint32_t ar_unmap(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t handle);
/* One buffer for the playback shared memory endpoint shmem; the answer is AR_OP_WRITE_DONE with the same token. */
uint32_t ar_write(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t shmem, uint64_t address, uint32_t handle, uint32_t bytes);
/* One empty buffer for the capture shared memory endpoint; the answer is AR_OP_READ_DONE. */
uint32_t ar_read(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);

/* The DSP takes a buffer as its 32-bit physical address with the SMMU stream's index in bits 32 and up (Linux q6apm-dai: the low four
 * bits of the stream id, 1 for 0x1001). Returns 0 and the address, or -1 when phys does not fit in 32 bits (piano's XNU memory is all
 * above 4 GiB: such a buffer is not DSP-addressable without a translating bank). */
int ar_dsp_address(uint64_t phys, uint32_t stream_id, uint64_t *out);

/* The DSP's power and resource manager (PRM, module 2): an LPASS clock at hz (0 releases it; attribute 1 "couple no", root 0), and a
 * hardware block vote (1 LPASS core macros, 2 digital codec). The answer is AR_OP_PRM_REQUEST_DONE / _RELEASE_DONE. */
#define AR_PRM_IID 2u
#define AR_OP_PRM_REQUEST 0x0100100Fu
#define AR_OP_PRM_RELEASE 0x01001010u
#define AR_OP_PRM_REQUEST_DONE 0x02001002u
#define AR_OP_PRM_RELEASE_DONE 0x02001003u
#define AR_CLK_SEC_MI2S_IBIT 0x102u  /* the secondary interface's internal bit clock as I2S */
#define AR_CLK_SEC_TDM_IBIT 0x202u   /* the secondary TDM's internal bit clock: PRM's id (the DT's index is 37 = 0x25) */
#define AR_CLK_VA_CORE_MCLK 0x307u   /* PRM's VA core mclk: not what piano's VA macro names (below) */
/* piano's VA macro (DT codec@7660000) names <q6prmcc 0x39 1> as its "mclk": DT index 57 = LPASS_CLK_ID_TX_CORE_MCLK, PRM's 0x30c
 * (the same clock the TX macro names), at twice the macro's 9.6 MHz as Ubuntu's VA macro sets it, attribute 1 ("couple no"); its
 * "macro" and "dcodec" are the votes 0x66 / 0x67 = LPASS_HW_MACRO_VOTE / _DCODEC_VOTE, PRM's hardware cores 1 and 2. */
#define AR_CLK_TX_CORE_MCLK 0x30cu
#define AR_VA_MCLK_HZ 19200000u
#define AR_HW_MACRO 1u
#define AR_HW_DCODEC 2u
uint32_t ar_prm_clock(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz);
uint32_t ar_prm_clock_attr(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz, uint32_t attribute);
uint32_t ar_prm_vote(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t block, int enable);

/* Answers. */
typedef struct {
    uint32_t opcode, token, src_port, dst_port, src_domain, dst_domain;
    uint32_t result_opcode, status;  /* basic result: the command and its status (0 success); framework state: 1 ready; PRM: status */
    uint32_t handle;                 /* AR_OP_MEM_MAP_DONE */
    uint64_t address;                /* write/read done: the buffer */
    uint32_t data_bytes, offset;     /* V2 starts at the returned address; offset is always zero */
    uint64_t timestamp, md_address;
    uint32_t flags, num_frames, md_status, md_handle, md_bytes;
    uint32_t payload_bytes;
} ArAnswer;
/* ArGetCfgDone: APM_CMD_RSP_GET_CFG, status in `status` (an out-of-band GET leaves the parameters in the mapped buffer). */
enum {ArUnknown = 0, ArBasicResult = 1, ArMapped = 2, ArWriteDone = 3, ArReadDone = 4, ArFrameworkState = 5, ArPrmDone = 6, ArGetCfgDone = 7,
      ArBad = -1};
int ar_parse(const uint8_t *in, uint32_t length, ArAnswer *a);

#ifdef __cplusplus
}
#endif
#endif
