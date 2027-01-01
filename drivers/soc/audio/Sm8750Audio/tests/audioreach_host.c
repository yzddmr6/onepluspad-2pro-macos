// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750AudioReach.c's packets for the board's graphs (board.toml's TDM frame and speaker mix), a few byte for byte against
// hand-assembled ones. The harness (blocks(), CHECK) is UniXNU-sheng's tests/audioreach_host.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../Sm8750AudioReach.h"
#include "../Sm8750Gpr.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static uint32_t le16(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8;}

/* Walks the parameter blocks of an APM command; returns the count and checks each stays inside the payload. Blocks are 8-byte sized
 * except a packet's last, which may be exact (the reference client sizes the logger's 12 bytes and the MFC's to 4). */
static unsigned blocks(const uint8_t *pkt, uint32_t n, uint32_t *iid, uint32_t *id, uint32_t *offset, uint32_t *size, unsigned max)
{
    GprPacket p;
    CHECK(gpr_decode(pkt, n, &p) == GprOk && p.size == n && n <= GPR_MAX_PACKET);
    CHECK(p.payload_bytes >= 16 && le32(p.payload + 12) == p.payload_bytes - 16);   /* in-band, size matches */
    unsigned count = 0;
    for (uint32_t at = 16; at < p.payload_bytes; ) {
        CHECK(at + 16 <= p.payload_bytes);
        const uint32_t s = le32(p.payload + at + 8);
        CHECK(at + 16 + s <= p.payload_bytes && le32(p.payload + at + 12) == 0);
        CHECK(s % 8 == 0 || at + 16 + s == p.payload_bytes);
        CHECK(count < max);
        iid[count] = le32(p.payload + at); id[count] = le32(p.payload + at + 4); offset[count] = 24 + at + 16; size[count] = s;
        ++count; at += 16 + s;
    }
    return count;
}

/* The connection list (block 4 of a graph open): link i's source, its port, destination and its port. */
static void link_at(const uint8_t *b, uint32_t off, unsigned i, uint32_t from, uint32_t to)
{
    const uint8_t *l = b + off + 4 + 16 * i;
    CHECK(le32(l) == from && le32(l + 4) == 1 && le32(l + 8) == to && le32(l + 12) == 2);
}

int main(void)
{
    uint8_t b[GPR_MAX_PACKET];
    uint32_t iid[8], id[8], off[8], sz[8];
    const ArFormat stream4 = {48000, 16, 4}, slots = {48000, 32, ERHAI_AUDIO_LINK_SLOTS}, mic = {48000, 16, 2};
    GprPacket p;

    /* ---- the speaker device graph: LOG -> MFC -> TDM sink; subgraph TX, playback, low latency; container at the stream position. */
    uint32_t n = ar_open_playback_device(b, sizeof b, AR_PORT_APM, 7, &ar_speaker, 0);
    CHECK(n && gpr_decode(b, n, &p) == GprOk && p.opcode == AR_OP_GRAPH_OPEN && p.dst_port == AR_APM_IID && p.src_port == 1 && p.token == 7);
    CHECK(p.dst_domain == GPR_DOMAIN_ADSP && p.src_domain == GPR_DOMAIN_APPS);
    CHECK(blocks(b, n, iid, id, off, sz, 8) == 5);
    CHECK(id[0] == 0x08001001 && id[1] == 0x08001000 && id[2] == 0x08001002 && id[3] == 0x08001003 && id[4] == 0x08001004);
    for (int i = 0; i < 5; ++i) CHECK(iid[i] == AR_APM_IID);
    CHECK(le32(b + off[0]) == 1 && le32(b + off[0] + 4) == AR_SG_SPEAKER && le32(b + off[0] + 8) == 3);
    CHECK(le32(b + off[0] + 12) == 0x0800100E && le32(b + off[0] + 20) == 2 && le32(b + off[0] + 32) == 1 && le32(b + off[0] + 44) == 1);
    CHECK(le32(b + off[1] + 4) == AR_SG_SPEAKER && le32(b + off[1] + 24) == 0x0B001001 && le32(b + off[1] + 36) == 1);   /* GC, stream */
    CHECK(le32(b + off[1] + 48) == 8192 && le32(b + off[1] + 60) == 2);
    CHECK(le32(b + off[2] + 12) == 3 && le32(b + off[2] + 16) == AR_MOD_LOG && le32(b + off[2] + 20) == AR_IID_SPK_LOG);
    CHECK(le32(b + off[2] + 24) == AR_MOD_MFC && le32(b + off[2] + 28) == AR_IID_SPK_MFC);
    CHECK(le32(b + off[2] + 32) == (ERHAI_AUDIO_I2S_LINE ? AR_MOD_I2S_SINK : AR_MOD_TDM_SINK) && le32(b + off[2] + 36) == AR_IID_SPK_LINK);
    CHECK(le32(b + off[3]) == 3);
    CHECK(le32(b + off[3] + 4 + 48) == AR_IID_SPK_LINK && le32(b + off[3] + 4 + 64) == 1 && le32(b + off[3] + 4 + 68) == 0);   /* sink: 1 in, 0 out */
    CHECK(le32(b + off[4]) == 2);
    link_at(b, off[4], 0, AR_IID_SPK_LOG, AR_IID_SPK_MFC);
    link_at(b, off[4], 1, AR_IID_SPK_MFC, AR_IID_SPK_LINK);

    /* ---- the playback stream graph: WR_SH (no input, output port 1) -> DEC -> CNV -> LOG, and the link into the device's logger. */
    n = ar_open_playback_stream(b, sizeof b, AR_PORT_APM, 8, &ar_speaker);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 5);
    CHECK(le32(b + off[0] + 4) == AR_SG_PLAY && le32(b + off[0] + 32) == 2);     /* direction RX */
    CHECK(le32(b + off[2] + 12) == 4 && le32(b + off[2] + 16) == AR_MOD_WR_SHMEM && le32(b + off[2] + 40) == AR_MOD_LOG);
    CHECK(le32(b + off[3]) == 4 && le32(b + off[3] + 4) == AR_IID_PLAY_SHMEM && le32(b + off[3] + 20) == 0 && le32(b + off[3] + 24) == 1);
    CHECK(le32(b + off[4]) == 4);
    link_at(b, off[4], 0, AR_IID_PLAY_SHMEM, AR_IID_PLAY_DEC);
    link_at(b, off[4], 1, AR_IID_PLAY_DEC, AR_IID_PLAY_CNV);
    link_at(b, off[4], 2, AR_IID_PLAY_CNV, AR_IID_PLAY_LOG);
    link_at(b, off[4], 3, AR_IID_PLAY_LOG, AR_IID_SPK_LOG);

    /* ---- the speaker link: TDM or I2S from board.toml, plus explicit TDM and I2S endpoint formats. */
    ArLink t;
    ar_sm8750_link(&t);
    CHECK(t.lpaif_type == 0 && t.intf_idx == 1 && t.sync_src == 1 && t.data_out_enable == 1);
    CHECK(t.slot_width == 32 && t.sync_mode == 0 && t.invert_sync == 0 && t.data_delay == 0);
    CHECK(t.feedback_line == ERHAI_AUDIO_FEEDBACK_LINE && t.i2s_line == ERHAI_AUDIO_I2S_LINE);
    CHECK(ar_config_speaker_link(b, sizeof b, AR_PORT_APM, 9, &t, &slots) > 0);
#if ERHAI_AUDIO_LINK_SLOTS == 8
    CHECK(t.slot_mask == 0xff && t.slots == 8 && AR_LINK_BIT_CLOCK == 12288000u);
#else
    CHECK(t.slot_mask == 0x3 && t.slots == 2 && AR_LINK_BIT_CLOCK == 3072000u);
#endif
    const ArLink tdm = {.lpaif_type = 0, .intf_idx = 1, .sync_src = 1, .data_out_enable = 1, .slot_mask = 0xff, .slots = 8, .slot_width = 32};
    const ArFormat slots8 = {48000, 32, 8};
    n = ar_config_speaker_link(b, sizeof b, AR_PORT_APM, 9, &tdm, &slots8);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 5);
    CHECK(iid[0] == AR_IID_SPK_LINK && id[0] == 0x0800101B && sz[0] == 32);
    CHECK(le32(b + off[0]) == 0 && le32(b + off[0] + 4) == 1 && le16(b + off[0] + 8) == 1 && le16(b + off[0] + 10) == 1);
    CHECK(le32(b + off[0] + 12) == 0xff && le16(b + off[0] + 16) == 8 && le16(b + off[0] + 18) == 32 && le16(b + off[0] + 20) == 0);
    CHECK(le16(b + off[0] + 22) == 0 && le16(b + off[0] + 24) == 0 && le16(b + off[0] + 26) == 0 && le32(b + off[0] + 28) == 0);
    CHECK(iid[1] == AR_IID_SPK_LINK && id[1] == 0x08001017 && sz[1] == 16 && le32(b + off[1]) == 48000 && le16(b + off[1] + 4) == 32 &&
          le16(b + off[1] + 6) == 8 && le32(b + off[1] + 8) == 1);
    CHECK(id[2] == 0x08001018 && sz[2] == 8 && le32(b + off[2]) == 1);
    CHECK(id[3] == 0x0800113c && sz[3] == 16 && !le32(b + off[3]) && !le32(b + off[3] + 4) && !le32(b + off[3] + 8) && !le32(b + off[3] + 12));
    CHECK(id[4] == 0x0800106a && sz[4] == 4 && le32(b + off[4]) == 2);
    CHECK(ar_config_speaker_link(b, sizeof b, AR_PORT_APM, 9, &tdm, &stream4) == 0);   /* 16-bit data does not fit 32-bit slots */
    ArLink three = tdm; three.slots = 3;
    CHECK(ar_config_speaker_link(b, sizeof b, AR_PORT_APM, 9, &three, &slots8) == 0);
    /* As one data line of an I2S interface (SD1, the SoC's word select): Linux audioreach_i2s_set_media_format's three blocks. */
    const ArLink i2s = {.i2s_line = 2, .intf_idx = 1, .sync_src = 1, .slots = 2, .slot_width = 32};
    const ArFormat pair = {48000, 32, 2};
    n = ar_config_speaker_link(b, sizeof b, AR_PORT_APM, 9, &i2s, &pair);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 3);
    CHECK(iid[0] == AR_IID_SPK_LINK && id[0] == 0x08001019 && sz[0] == 16);
    CHECK(le32(b + off[0]) == 0 && le32(b + off[0] + 4) == 1 && le16(b + off[0] + 8) == 2 && le16(b + off[0] + 10) == 1);
    CHECK(id[1] == 0x08001017 && le16(b + off[1] + 4) == 32 && le16(b + off[1] + 6) == 2 && id[2] == 0x08001018);

    /* ---- the protection: 5 modules with tuning or 4 without; the feedback graph with board stack and control link; the
     * library's parameters by reference, the unit's own in one packet; direct and per-channel state queries. */
    n = ar_open_playback_device(b, sizeof b, AR_PORT_APM, 7, &ar_speaker, 1);
#if ERHAI_AUDIO_TUNING
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 5 && le32(b + off[2] + 12) == 5 && le32(b + off[4]) == 4);
    CHECK(le32(b + off[2] + 32) == 0x10013d02 && le32(b + off[2] + 36) == AR_IID_SPK_TUNING);
    CHECK(le32(b + off[2] + 40) == 0x10013d01 && le32(b + off[2] + 44) == AR_IID_SPK_PROTECTION && le32(b + off[2] + 52) == AR_IID_SPK_LINK);
    link_at(b, off[4], 1, AR_IID_SPK_MFC, AR_IID_SPK_TUNING);
    link_at(b, off[4], 2, AR_IID_SPK_TUNING, AR_IID_SPK_PROTECTION);
    link_at(b, off[4], 3, AR_IID_SPK_PROTECTION, AR_IID_SPK_LINK);
#else
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 5 && le32(b + off[2] + 12) == 4 && le32(b + off[4]) == 3);
    CHECK(le32(b + off[2] + 32) == 0x10013d01 && le32(b + off[2] + 36) == AR_IID_SPK_PROTECTION && le32(b + off[2] + 44) == AR_IID_SPK_LINK);
    link_at(b, off[4], 1, AR_IID_SPK_MFC, AR_IID_SPK_PROTECTION);
    link_at(b, off[4], 2, AR_IID_SPK_PROTECTION, AR_IID_SPK_LINK);
#endif
    const ArFormat tuned = {48000, 24, 2};
    n = ar_config_speaker_link(b, sizeof b, AR_PORT_APM, 9, &i2s, &tuned);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 3 && le16(b + off[1] + 4) == 24);
    n = ar_open_speaker_feedback(b, sizeof b, AR_PORT_APM, 7);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 6 && le32(b + off[0] + 4) == AR_SG_FEEDBACK && le32(b + off[2] + 12) == 2);
    CHECK(le32(b + off[1] + 48) == ERHAI_AUDIO_FEEDBACK_STACK);
    CHECK(le32(b + off[2] + 16) == (ERHAI_AUDIO_I2S_LINE ? AR_MOD_I2S_SOURCE : AR_MOD_TDM_SOURCE) && le32(b + off[2] + 24) == 0x10013d00);
    link_at(b, off[4], 0, AR_IID_SPK_FEEDBACK_LINK, AR_IID_SPK_FEEDBACK);
    static const uint32_t control[] = {1, AR_IID_SPK_PROTECTION, 0x80000000, AR_IID_SPK_FEEDBACK, 0x80000000, 2, 0x08001062, 8, 1, 0x08001231, 0x0800136f, 4, 1};
    CHECK(id[5] == 0x08001061 && sz[5] == sizeof control + 4);
    for (unsigned i = 0; i < sizeof control / 4; ++i) CHECK(le32(b + off[5] + 4 * i) == control[i]);
    CHECK(ar_config_feedback_link(b, sizeof b, AR_PORT_APM, 9, &i2s) == 0);   /* a link nothing comes back on */
    ArLink back = i2s; back.feedback_line = 1;
    n = ar_config_feedback_link(b, sizeof b, AR_PORT_APM, 9, &back);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 3 && iid[0] == AR_IID_SPK_FEEDBACK_LINK && le16(b + off[0] + 8) == 1 && le16(b + off[1] + 4) == 32);
    ArLink tdm_back = tdm; tdm_back.feedback_line = 1;
    n = ar_config_feedback_link(b, sizeof b, AR_PORT_APM, 9, &tdm_back);
#if ERHAI_AUDIO_HAS_FEEDBACK_MAP
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 6 && iid[0] == AR_IID_SPK_FEEDBACK_LINK && id[0] == 0x0800101B && id[4] == 0x0800106a && le32(b + off[4]) == 1);
    static const uint16_t vi_map[8] = {48, 49, 50, 51, 52, 54, 55, 56};
    CHECK(id[5] == 0x0800108a && sz[5] == 20 && le16(b + off[5]) == 8);
    for (unsigned i = 0; i < 8; ++i) CHECK(le16(b + off[5] + 2 + 2 * i) == vi_map[i]);
#else
    CHECK(n == 0);
#endif
    n = ar_config_shared(b, sizeof b, AR_PORT_APM, 9, 0x140007800ull, 0x77, 23776);
    CHECK(gpr_decode(b, n, &p) == GprOk && p.opcode == AR_OP_SET_CFG && p.payload_bytes == 16);
    CHECK(le32(p.payload) == 0x40007800 && le32(p.payload + 4) == 1 && le32(p.payload + 8) == 0x77 && le32(p.payload + 12) == 23776);
#if AR_SPEAKERS == 8
    const ArSpeakerUnit speakers = {{6000, 6100, 6200, 6300, 0, 6400, 6500, 0},
                                    {750, 760, 770, 780, 0, 790, 800, 0},
                                    {4, -6, 2, -2, 0, 1, -1, 0}};
#else
    const ArSpeakerUnit speakers = {{6000, 6100}, {750, 760}, {4, -6}};
#endif
    n = ar_config_speaker_unit(b, sizeof b, AR_PORT_APM, 9, &speakers);
    const uint32_t unit_sz = 24u * AR_SPEAKERS, msg_sz = (40u + 4u * AR_SPEAKERS + 7u) & ~7u;
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 2 && iid[0] == AR_IID_SPK_PROTECTION && id[0] == 0x10013d4d && sz[0] == unit_sz && id[1] == 0x10013d37 && sz[1] == msg_sz);
    CHECK(!le32(b + off[0]) && le32(b + off[0] + 4) == 24576 && le32(b + off[0] + 8) == 750 << 12 && le32(b + off[0] + 24) == 1 && le32(b + off[0] + 28) == 24985);
    for (unsigned i = 0; i < AR_SPEAKERS; ++i) {
        CHECK(le32(b + off[0] + 24u * i) == i);
        CHECK(le32(b + off[0] + 24u * i + 4u) == speakers.resistance[i] * 4096u / 1000u);
        CHECK(le32(b + off[0] + 24u * i + 8u) == (speakers.resonance[i] << 12));
    }
    uint32_t sum = 0;
    for (unsigned i = 4; i < 40u + 4u * AR_SPEAKERS; ++i) sum += b[off[1] + i];
    CHECK(le32(b + off[1]) == sum && le32(b + off[1] + 4) == 0x10000000 && le32(b + off[1] + 12) == 31 && le32(b + off[1] + 20) == AR_SPEAKERS);
    for (unsigned i = 0; i < AR_SPEAKERS; ++i) CHECK(le32(b + off[1] + 40u + 4u * i) == (uint32_t)speakers.voltage_offset[i]);
    n = ar_get_speaker_state(b, sizeof b, AR_PORT_APM, 9);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 2 && id[0] == 0x10013d21 && id[1] == 0x10013d22 && sz[0] == 24 && sz[1] == 24);
    CHECK(gpr_decode(b, n, &p) == GprOk && p.opcode == AR_OP_GET_CFG);
    uint8_t answer[GPR_MAX_PACKET], state_payload[84] = {0};
    int32_t state[AR_SPEAKERS][AR_SPEAKER_STATE_WORDS];
    memcpy(state_payload + 4, p.payload + 16, 80);
    state_payload[4 + 16] = 0x34; state_payload[4 + 40 + 16 + 20] = 0x12;
    GprPacket reply = {.dst_domain = GPR_DOMAIN_APPS, .src_domain = GPR_DOMAIN_ADSP, .src_port = 1, .dst_port = 1, .token = 9, .opcode = AR_OP_RSP_GET_CFG};
    n = gpr_encode(answer, sizeof answer, &reply, state_payload, sizeof state_payload);
    CHECK(ar_speaker_state(answer, n, state) == 0 && state[0][0] == 0x34 && state[1][5] == 0x12 && !state[1][0]);
    state_payload[4 + 40 + 12] = 1;   /* one channel refused */
    n = gpr_encode(answer, sizeof answer, &reply, state_payload, sizeof state_payload);
    CHECK(ar_speaker_state(answer, n, state) == -1);
    state_payload[4 + 40 + 12] = 0; state_payload[0] = 2;   /* all of it */
    n = gpr_encode(answer, sizeof answer, &reply, state_payload, sizeof state_payload);
    CHECK(ar_speaker_state(answer, n, state) == -1);
    n = gpr_encode(answer, sizeof answer, &reply, state_payload, 4);
    CHECK(ar_speaker_state(answer, n, state) == -1);

    /* ---- the MFC: the slots' format and channel types, then board.toml's mix of the stream into the slots. */
    n = ar_config_playback_mfc(b, sizeof b, AR_PORT_APM, 10, &ar_speaker, &slots, 1);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 2 && iid[0] == AR_IID_SPK_MFC && id[0] == 0x08001024 &&
          sz[0] == (ERHAI_AUDIO_LINK_SLOTS == 8 ? 24u : 16u));
    CHECK(le32(b + off[0]) == 48000 && le16(b + off[0] + 4) == 32 && le16(b + off[0] + 6) == ERHAI_AUDIO_LINK_SLOTS);
#if ERHAI_AUDIO_LINK_SLOTS == 8 && ERHAI_AUDIO_FEEDBACK_LINE
    static const uint16_t slot_types[8] = {1, 2, 3, 4, 5, 7, 8, 9};
#elif ERHAI_AUDIO_LINK_SLOTS == 8
    static const uint16_t slot_types[8] = {1, 2, 6, 3, 4, 5, 8, 9};
#else
    static const uint16_t slot_types[2] = {1, 2};
#endif
    for (unsigned i = 0; i < ERHAI_AUDIO_LINK_SLOTS; ++i) CHECK(le16(b + off[0] + 8 + 2 * i) == slot_types[i]);
    CHECK(iid[1] == AR_IID_SPK_MFC && id[1] == 0x0800101f && sz[1] == ((sizeof erhai_speaker_mix + 7u) & ~7u));
    for (unsigned i = 0; i < sizeof erhai_speaker_mix / sizeof *erhai_speaker_mix; ++i) CHECK(le32(b + off[1] + 4 * i) == erhai_speaker_mix[i]);
    /* Unprotected fallback zeros feedforward tweeter rows (ERHAI_AUDIO_FEEDFORWARD_MASK) while preserving woofers and header. */
    n = ar_config_playback_mfc(b, sizeof b, AR_PORT_APM, 10, &ar_speaker, &slots, 0);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 2 && id[1] == 0x0800101f);
#if ERHAI_AUDIO_FEEDFORWARD_MASK
    CHECK(ERHAI_AUDIO_FEEDFORWARD_MASK == 0x60u);
    for (unsigned i = 0; i < 8u; ++i) CHECK(le32(b + off[1] + 4 * i) == erhai_speaker_mix[i]);
    for (unsigned row = 0; row < ERHAI_AUDIO_LINK_SLOTS; ++row) {
        const uint32_t w0 = le32(b + off[1] + 4 * (8u + 2u * row));
        const uint32_t w1 = le32(b + off[1] + 4 * (9u + 2u * row));
        if ((ERHAI_AUDIO_FEEDFORWARD_MASK >> row) & 1u) CHECK(w0 == 0 && w1 == 0);
        else CHECK(w0 == erhai_speaker_mix[8u + 2u * row] && w1 == erhai_speaker_mix[9u + 2u * row]);
    }
#else
    for (unsigned i = 0; i < sizeof erhai_speaker_mix / sizeof *erhai_speaker_mix; ++i) CHECK(le32(b + off[1] + 4 * i) == erhai_speaker_mix[i]);
#endif
    const ArFormat bad = {48000, 20, 4}, three_ch = {48000, 16, 3}, wrong_slots = {48000, 32, ERHAI_AUDIO_LINK_SLOTS == 8 ? 2 : 8};
    CHECK(ar_config_playback_mfc(b, sizeof b, AR_PORT_APM, 10, &ar_speaker, &bad, 1) == 0 &&
          ar_config_playback_mfc(b, sizeof b, AR_PORT_APM, 10, &ar_speaker, &three_ch, 1) == 0 &&
          ar_config_playback_mfc(b, sizeof b, AR_PORT_APM, 10, &ar_speaker, &wrong_slots, 1) == 0);

    /* ---- the loggers: exact 12-byte bodies, the topology's codes, tap point 1, mode 0. */
    n = ar_config_device_logger(b, sizeof b, AR_PORT_APM, 11, &ar_speaker);
    CHECK(n == 24 + 16 + 16 + 12 && blocks(b, n, iid, id, off, sz, 8) == 1 && iid[0] == AR_IID_SPK_LOG && id[0] == 0x08001031 && sz[0] == 12);
    CHECK(le32(b + off[0]) == 0x19ab && le32(b + off[0] + 4) == 1 && le32(b + off[0] + 8) == 0);
    n = ar_config_playback_logger(b, sizeof b, AR_PORT_APM, 12, &ar_speaker);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 1 && iid[0] == AR_IID_PLAY_LOG && le32(b + off[0]) == 0x19af);
    n = ar_config_mic_logger(b, sizeof b, AR_PORT_APM, 12);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 1 && iid[0] == AR_IID_MIC_LOG && le32(b + off[0]) == 0x19ab);
    n = ar_config_capture_logger(b, sizeof b, AR_PORT_APM, 12);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 1 && iid[0] == AR_IID_CAP_LOG && le32(b + off[0]) == 0x19af);

    /* ---- decoder and converter output formats of the four-channel stream. */
    n = ar_config_playback_stream(b, sizeof b, AR_PORT_APM, 13, &ar_speaker, &stream4);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 2);
    CHECK(iid[0] == AR_IID_PLAY_DEC && iid[1] == AR_IID_PLAY_CNV && id[0] == 0x08001008 && sz[0] == 32);
    CHECK(le32(b + off[0]) == 1 && le32(b + off[0] + 4) == 0x09001000 && le32(b + off[0] + 8) == 20);
    CHECK(le16(b + off[0] + 12) == 16 && le16(b + off[0] + 14) == 1 && le16(b + off[0] + 16) == 16 && le16(b + off[0] + 18) == 15);
    CHECK(le16(b + off[0] + 20) == 1 && le16(b + off[0] + 22) == 1 && le16(b + off[0] + 26) == 4);
    CHECK(b[off[0] + 28] == 1 && b[off[0] + 29] == 2 && b[off[0] + 30] == 4 && b[off[0] + 31] == 5);
    CHECK(le16(b + off[1] + 22) == 3 && le16(b + off[1] + 26) == 4 && b[off[1] + 30] == 4);

    /* ---- the shared memory endpoint's media format goes to the endpoint's own port. */
    n = ar_config_playback_shmem(b, sizeof b, AR_PORT_APM, 14, &ar_speaker, &stream4);
    CHECK(n && gpr_decode(b, n, &p) == GprOk && p.dst_port == AR_IID_PLAY_SHMEM && blocks(b, n, iid, id, off, sz, 8) == 1);
    CHECK(id[0] == 0x0800100C && sz[0] == 32 && le32(b + off[0] + 8) == 36 && le32(b + off[0] + 12) == 48000);
    CHECK(le16(b + off[0] + 26) == 4 && b[off[0] + 28] == 1 && b[off[0] + 29] == 2 && b[off[0] + 30] == 4 && b[off[0] + 31] == 5);

    /* ---- the external display: the same graphs under other ids into the DisplayPort sink, 24 bits in the low part of 32 (Linux
     * audioreach.c, audioreach_display_port_set_media_format). */
    const ArFormat display = {48000, 24, 2};
    n = ar_open_playback_device(b, sizeof b, AR_PORT_APM, 20, &ar_display, 0);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 5 && le32(b + off[0] + 4) == 0x4011 && le32(b + off[1] + 4) == 0x4011);
    CHECK(le32(b + off[2] + 32) == 0x07001069 && le32(b + off[2] + 36) == 0x6121);
    link_at(b, off[4], 0, 0x6120, 0x6122);
    link_at(b, off[4], 1, 0x6122, 0x6121);
    n = ar_open_playback_stream(b, sizeof b, AR_PORT_APM, 21, &ar_display);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 5 && le32(b + off[0] + 4) == 0x4002 && le32(b + off[4]) == 4);
    link_at(b, off[4], 0, 0x6030, 0x6031);
    link_at(b, off[4], 3, 0x6035, 0x6120);
    const uint8_t sink_wire[] = {
        0x60,0x80,0,0, 2,3,0,0, 1,0,0,0, 1,0,0,0, 22,0,0,0, 6,0x10,0,1,
        0,0,0,0, 0,0,0,0, 0,0,0,0, 0x58,0,0,0,
        0x21,0x61,0,0, 0x17,0x10,0,8, 16,0,0,0, 0,0,0,0, 0x80,0xbb,0,0, 24,0,2,0, 1,0,0,0, 0,0,0,0,
        0x21,0x61,0,0, 0x18,0x10,0,8, 8,0,0,0, 0,0,0,0, 1,0,0,0, 0,0,0,0,
        0x21,0x61,0,0, 0x54,0x11,0,8, 16,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0
    };
    n = ar_config_display_sink(b, sizeof b, AR_PORT_APM, 22, &display);
    CHECK(n == sizeof sink_wire && !memcmp(b, sink_wire, n) && ar_config_display_sink(b, sizeof b, AR_PORT_APM, 22, &slots8) == 0);
    n = ar_config_playback_mfc(b, sizeof b, AR_PORT_APM, 23, &ar_display, &display, 0);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 1 && iid[0] == 0x6122 && sz[0] == 12 && le32(b + off[0] + 4) == (2u << 16 | 24));
    n = ar_config_playback_stream(b, sizeof b, AR_PORT_APM, 24, &ar_display, &display);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 2 && iid[0] == 0x6031 && iid[1] == 0x6032);
    for (int i = 0; i < 2; ++i) CHECK(le32(b + off[i] + 12) == (1u << 16 | 24) && le32(b + off[i] + 16) == (23u << 16 | 32));
    n = ar_config_playback_shmem(b, sizeof b, AR_PORT_APM, 25, &ar_display, &display);
    CHECK(n && gpr_decode(b, n, &p) == GprOk && p.dst_port == 0x6030 && blocks(b, n, iid, id, off, sz, 8) == 1);
    CHECK(le32(b + off[0] + 16) == (1u << 16 | 24) && le32(b + off[0] + 20) == (23u << 16 | 32) && le16(b + off[0] + 26) == 2);

    /* ---- the microphones: codec DMA source on VA TX0 (LPAIF type 3, index 1) -> LOG, then the capture stream's five modules. */
    n = ar_open_mic_device(b, sizeof b, AR_PORT_APM, 15);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 5 && le32(b + off[0] + 4) == AR_SG_MIC && le32(b + off[1] + 36) == 4);   /* global device */
    CHECK(le32(b + off[2] + 16) == AR_MOD_CODEC_DMA_SOURCE && le32(b + off[3] + 4 + 16) == 0 && le32(b + off[3] + 4 + 20) == 1);
    link_at(b, off[4], 0, AR_IID_MIC_DMA, AR_IID_MIC_LOG);
    n = ar_open_capture_stream(b, sizeof b, AR_PORT_APM, 16);
    CHECK(n && n <= GPR_MAX_PACKET && blocks(b, n, iid, id, off, sz, 8) == 5 && le32(b + off[2] + 12) == 5 && le32(b + off[4]) == 5);
    link_at(b, off[4], 0, AR_IID_MIC_LOG, AR_IID_CAP_LOG);
    link_at(b, off[4], 4, AR_IID_CAP_ENC, AR_IID_CAP_SHMEM);
    n = ar_config_mic_device(b, sizeof b, AR_PORT_APM, 17, &mic, 0x3);   /* the RX/TX macro's codec DMA TX3 */
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 4 && id[2] == 0x08001063 && le32(b + off[2]) == 1 && le32(b + off[2] + 4) == 4 &&
          le32(b + off[2] + 8) == 3 && id[3] == 0x08001176);
    CHECK(ar_config_mic_device(b, sizeof b, AR_PORT_APM, 17, &mic, 0) == 0);
    n = ar_config_capture_stream(b, sizeof b, AR_PORT_APM, 18, &mic);
    CHECK(n && blocks(b, n, iid, id, off, sz, 8) == 3 && iid[0] == AR_IID_CAP_MFC && sz[0] == 16 && iid[2] == AR_IID_CAP_ENC);
    CHECK(le16(b + off[0] + 6) == 2 && le16(b + off[0] + 8) == 1 && le16(b + off[0] + 10) == 2);

    /* ---- graph commands list one subgraph: GRAPH_START of the speaker device from port 1, token 7, byte for byte. */
    n = ar_graph_command(b, sizeof b, AR_PORT_APM, 7, AR_OP_GRAPH_START, AR_SG_SPEAKER);
    const uint8_t start[64] = {0x60, 0x40, 0, 0, 2, 3, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 7, 0, 0, 0, 0x02, 0x10, 0x00, 0x01,
                               0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 24, 0, 0, 0,
                               1, 0, 0, 0, 0x05, 0x10, 0x00, 0x08, 8, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0x10, 0x40, 0, 0};
    CHECK(n == 64 && !memcmp(b, start, 64));

    /* ---- the PRM: the secondary TDM's bit clock at 12.288 MHz, couple-no, default root; its release; byte for byte. */
#if ERHAI_AUDIO_LINK_SLOTS == 8
    n = ar_prm_clock(b, sizeof b, AR_PORT_PRM, 0x21, AR_CLK_SEC_TDM_IBIT, AR_LINK_BIT_CLOCK);
#else
    n = ar_prm_clock(b, sizeof b, AR_PORT_PRM, 0x21, AR_CLK_SEC_TDM_IBIT, 12288000u);
#endif
    const uint8_t clk[76] = {0x60, 0x4c, 0, 0, 2, 3, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 0x21, 0, 0, 0, 0x0f, 0x10, 0x00, 0x01,
                             0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 36, 0, 0, 0,
                             2, 0, 0, 0, 0x2c, 0x10, 0x00, 0x08, 20, 0, 0, 0, 0, 0, 0, 0,
                             1, 0, 0, 0, 0x02, 0x02, 0, 0, 0x00, 0x80, 0xbb, 0x00, 1, 0, 0, 0, 0, 0, 0, 0};
    CHECK(n == 76 && !memcmp(b, clk, 76));
    n = ar_prm_clock(b, sizeof b, AR_PORT_PRM, 0x22, AR_CLK_SEC_TDM_IBIT, 0);
    CHECK(n == 24 + 16 + 16 + 8 && gpr_decode(b, n, &p) == GprOk && p.opcode == AR_OP_PRM_RELEASE && le32(b + 60) == 0x202);
    n = ar_prm_vote(b, sizeof b, AR_PORT_PRM, 0x23, AR_HW_MACRO, 1);
    CHECK(n == 24 + 16 + 20 && le32(b + 44) == 0x08001032 && le32(b + 48) == 4 && le32(b + 56) == 1);

    /* ---- the memory map, buffers and the DSP address: a 32-bit physical address with the stream index above it. */
    uint64_t a = 0;
    CHECK(ar_dsp_address(0x9f000000ull, 0x1001, &a) == 0 && a == 0x19f000000ull);
    CHECK(ar_dsp_address(0x8c0000000ull, 0x1001, &a) == -1);   /* XNU's memory on piano: refused */
    CHECK(ar_dsp_address(0xfffff000ull, 0x1041, &a) == 0 && a == 0x1fffff000ull);
    n = ar_map(b, sizeof b, AR_PORT_APM, 13, 0x19f000000ull, 5000);
    CHECK(n == 24 + 20 + 16 && gpr_decode(b, n, &p) == GprOk && p.opcode == AR_OP_MEM_MAP);
    CHECK(le16(b + 24) == 3 && le16(b + 26) == 1 && le32(b + 28) == 0 && le32(b + 32) == 0x9f000000 && le32(b + 36) == 1 && le32(b + 40) == 8192);
    CHECK(ar_map(b, sizeof b, AR_PORT_APM, 13, 0x19f000000ull, 0) == 0);
    n = ar_unmap(b, sizeof b, AR_PORT_APM, 14, 0x55);
    CHECK(n == 24 + 4 + 16 && le32(b + 24) == 0x55);
    n = ar_write(b, sizeof b, AR_PORT_DATA, 14, AR_IID_PLAY_SHMEM, 0x19f000000ull, 0x55, 3840);
    CHECK(n == 24 + 44 && gpr_decode(b, n, &p) == GprOk && p.dst_port == AR_IID_PLAY_SHMEM && p.src_port == AR_PORT_DATA);
    CHECK(le32(b + 24) == 0x9f000000 && le32(b + 28) == 1 && le32(b + 32) == 0x55 && le32(b + 36) == 3840);
    n = ar_read(b, sizeof b, AR_PORT_DATA, 19, 0x19f001000ull, 0x56, 1920);
    CHECK(n == 24 + 32 && gpr_decode(b, n, &p) == GprOk && p.dst_port == AR_IID_CAP_SHMEM);
    /* Independent Linux q6apm_read field-order vector: address, map handle,
     * 480 stereo S16 frames, then four zero metadata words. Saved run handle. */
    const uint8_t read_wire[] = {
        0x60,0x38,0,0, 2,3,0,0, 0,0,0,0x10, 0x24,0x60,0,0,
        0,0x50,0,0, 0x0b,0x10,0,4,
        0,0,0xa1,0x9d, 1,0,0,0, 0x78,0x37,2,0xa1, 0x80,7,0,0,
        0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0
    };
    n = ar_read(b, sizeof b, AR_PORT_DATA, 0x5000, 0x19da10000ull, 0xa1023778, 1920);
    CHECK(n == sizeof read_wire && !memcmp(b, read_wire, sizeof read_wire));
    CHECK(ar_read(b, sizeof read_wire - 1, AR_PORT_DATA, 0x5000, 0x19da10000ull, 0xa1023778, 1920) == 0);
    for (unsigned slot = 0; slot < 8; ++slot) {
        const uint64_t address = 0x19da10000ull + 1920 * slot;
        CHECK(!(address & 63) && address + 1920 <= 0x19da14000ull);
        n = ar_read(b, sizeof b, AR_PORT_DATA, 0x5000 + slot, address, 0xa1023778, 1920);
        CHECK(n == 56 && le32(b + 24) == (uint32_t)address && le32(b + 28) == 1);
        for (unsigned at = 40; at < n; ++at) CHECK(b[at] == 0);
    }

    /* ---- every builder refuses a buffer that is too small, and stays within one intent. */
    CHECK(ar_open_playback_stream(b, 100, 1, 1, &ar_speaker) == 0 && ar_open_capture_stream(b, 400, 1, 1) == 0 && ar_config_speaker_link(b, 60, 1, 1, &t, &slots) == 0);
    CHECK(ar_open_capture_stream(b, sizeof b, 1, 1) <= GPR_MAX_PACKET && ar_open_playback_stream(b, sizeof b, 1, 1, &ar_speaker) <= GPR_MAX_PACKET);
    uint8_t map[8];
    CHECK(ar_channel_map(1, map) == 1 && map[0] == 1 && ar_channel_map(2, map) == 2 && map[1] == 2 && ar_channel_map(3, map) == 0);
    CHECK(ar_channel_map(8, map) == 8 && map[2] == 6 && map[7] == 9);

    /* ---- answers. */
    GprPacket r = {.dst_domain = GPR_DOMAIN_APPS, .src_domain = GPR_DOMAIN_ADSP, .src_port = 1, .dst_port = 1, .token = 5, .opcode = GPR_OP_BASIC_RESULT};
    uint32_t words[14] = {AR_OP_GRAPH_OPEN, 0};
    ArAnswer ans;
    n = gpr_encode(b, sizeof b, &r, words, 8);
    CHECK(ar_parse(b, n, &ans) == ArBasicResult && ans.result_opcode == AR_OP_GRAPH_OPEN && ans.status == 0 && ans.token == 5 &&
          ans.dst_port == 1 && ans.src_domain == GPR_DOMAIN_ADSP);
    r.opcode = AR_OP_MEM_MAP_DONE; words[0] = 0x1234;
    n = gpr_encode(b, sizeof b, &r, words, 4);
    CHECK(ar_parse(b, n, &ans) == ArMapped && ans.handle == 0x1234);
    r.opcode = AR_OP_WRITE_DONE; words[0] = 0x9f000000; words[1] = 1; words[2] = 0x55; words[3] = 0;
    n = gpr_encode(b, sizeof b, &r, words, 32);
    CHECK(ar_parse(b, n, &ans) == ArWriteDone && ans.address == 0x19f000000ull && ans.handle == 0x55 && ans.status == 0);
    r.opcode = AR_OP_READ_DONE; words[0] = 0; words[1] = 0xa000; words[2] = 0; words[3] = 0x56; words[4] = 1920;
    n = gpr_encode(b, sizeof b, &r, words, sizeof words);
    CHECK(ar_parse(b, n, &ans) == ArReadDone && ans.address == 0xa000 && ans.data_bytes == 1920);
    /* SPF V2 has 14 words, no offset. This first short return and timestamp
     * reproduce the values that were wrongly rejected as range errors. */
    const uint32_t sizes[] = {576, 1920, 1920};
    const uint32_t times[] = {261034941, 261063941, 261073941};
    for (unsigned i = 0; i < 3; ++i) {
        words[1] = 0x9da10000u + 1920 * i; words[2] = 1; words[3] = 0xa1023778;
        words[4] = sizes[i]; words[5] = times[i]; words[6] = 7;
        words[7] = 0x80000000u; words[8] = 1; words[9] = 0;
        words[10] = 0; words[11] = 0; words[12] = 0; words[13] = 0;
        n = gpr_encode(b, sizeof b, &r, words, sizeof words);
        CHECK(n == 80 && ar_parse(b, n, &ans) == ArReadDone);
        CHECK(!ans.status && !ans.offset && ans.data_bytes == sizes[i]);
        CHECK(ans.timestamp == ((uint64_t)7 << 32 | times[i]));
        CHECK(ans.flags == 0x80000000u && ans.num_frames == 1 && !ans.md_status && !ans.md_bytes);
    }
    /* Every incomplete V2 tail is malformed; old opcode is not V2. */
    for (unsigned bytes = 0; bytes < 56; ++bytes) {
        n = gpr_encode(b, sizeof b, &r, words, bytes);
        CHECK(ar_parse(b, n, &ans) == ArBad && ans.opcode == AR_OP_READ_DONE && ans.payload_bytes == bytes);
    }
    words[9] = 5; words[10] = 0x12345678; words[11] = 9; words[12] = 0xabcdef; words[13] = 16;
    n = gpr_encode(b, sizeof b, &r, words, sizeof words);
    CHECK(ar_parse(b, n, &ans) == ArReadDone && ans.md_status == 5 && ans.md_address == 0x912345678ull &&
          ans.md_handle == 0xabcdef && ans.md_bytes == 16);
    r.opcode = 0x05001002;
    n = gpr_encode(b, sizeof b, &r, words, 40);
    CHECK(ar_parse(b, n, &ans) == ArUnknown);
    CHECK(ar_parse(b, 10, &ans) == ArBad);
    r.opcode = GPR_OP_APM_SPF_STATE; words[0] = 1;
    n = gpr_encode(b, sizeof b, &r, words, 4);
    CHECK(ar_parse(b, n, &ans) == ArFrameworkState && ans.status == 1);
    r.opcode = AR_OP_PRM_REQUEST_DONE; words[0] = AR_OP_PRM_REQUEST; words[1] = 0;
    n = gpr_encode(b, sizeof b, &r, words, 8);
    CHECK(ar_parse(b, n, &ans) == ArPrmDone && ans.status == 0);
    r.opcode = 0x12345678;
    n = gpr_encode(b, sizeof b, &r, words, 4);
    CHECK(ar_parse(b, n, &ans) == ArUnknown && ans.opcode == 0x12345678);

    printf("PASS audioreach: %u checks\n", checks);
    return 0;
}
