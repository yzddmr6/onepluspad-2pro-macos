/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan/UBSan unit tests for hexagon_hmx_isa.h and erhai_hmx_probe_skel.c.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "erhai_hmx_probe_skel.c"

static uint32_t make_sc(uint32_t method, uint32_t in_n, uint32_t out_n) {
    return (method << 24) | (in_n << 16) | (out_n << 8);
}

int main(void) {
    /* 1. VLIW parse-bit encoding helper */
    uint32_t w = erhai_hex_set_parse(0x19000000u, ERHAI_HEX_PARSE_END);
    assert(erhai_hex_get_parse(w) == ERHAI_HEX_PARSE_END);
    assert(w == 0x1900C000u);
    w = erhai_hex_set_parse(w, ERHAI_HEX_PARSE_CONT);
    assert(erhai_hex_get_parse(w) == ERHAI_HEX_PARSE_CONT);
    assert(w == 0x19004000u);

    /* 2. Exact 32-bit HMX instruction encoders cross-checked against QEMU encode_ext.def */
    assert(erhai_hmx_enc_clracc_hf(ERHAI_HEX_PARSE_END) == ERHAI_HMX_WORD_CLRACC_HF);
    assert(erhai_hmx_enc_clracc_fxp(ERHAI_HEX_PARSE_END) == 0xA6E0C011u);
    assert(erhai_hmx_enc_act_hf_deep(0u, 1u, ERHAI_HEX_PARSE_CONT) == ERHAI_HMX_WORD_ACT_HF_DEEP_R0R1);
    assert(erhai_hmx_enc_act_hf_blk(0u, 1u, ERHAI_HEX_PARSE_CONT) == ERHAI_HMX_WORD_ACT_HF_BLK_R0R1);
    assert(erhai_hmx_enc_wgt_hf(2u, 3u, ERHAI_HEX_PARSE_END) == ERHAI_HMX_WORD_WGT_HF_R2R3);
    assert(erhai_hmx_enc_bias2(0u, ERHAI_HEX_PARSE_END) == ERHAI_HMX_WORD_BIAS2_R0);
    assert(erhai_hmx_enc_cvt_hf(0u, ERHAI_HEX_PARSE_END) == ERHAI_HMX_WORD_CVT_HF_R0);
    assert(erhai_hmx_enc_store_cvt(0u, 1u, ERHAI_HEX_PARSE_END) == ERHAI_HMX_WORD_ST_CVT_R0R1);
    assert(erhai_hmx_enc_store_cvt_deep(4u, 5u, ERHAI_HEX_PARSE_END) == 0xA6E4C51Bu);

    /* 3. Croton 32x32 FP16 layout bijection & roundtrip */
    uint16_t raw[ERHAI_HMX_TILE_ELEMS];
    uint16_t croton[ERHAI_HMX_TILE_ELEMS];
    uint16_t unpacked[ERHAI_HMX_TILE_ELEMS];
    for (uint32_t i = 0; i < ERHAI_HMX_TILE_ELEMS; ++i) raw[i] = (uint16_t)(i + 1u);
    erhai_hmx_pack_croton_hf(croton, raw);
    assert(croton[0] == raw[0]);          /* (r=0,c=0) -> idx 0 */
    assert(croton[1] == raw[32]);         /* (r=1,c=0) -> idx 1 */
    assert(croton[2] == raw[1]);          /* (r=0,c=1) -> idx 2 */
    assert(croton[3] == raw[33]);         /* (r=1,c=1) -> idx 3 */
    erhai_hmx_unpack_croton_hf(unpacked, croton);
    assert(memcmp(raw, unpacked, sizeof(raw)) == 0);

    /* 4. 256-byte HMX bias/scale block builder (non-zero scale=1.0h) */
    uint32_t bias[64];
    erhai_hmx_init_bias_block(bias, ERHAI_HMX_FP16_ONE, ERHAI_HMX_FP16_ZERO);
    for (uint32_t i = 0; i < 32u; ++i) assert(bias[i] == 0x00003C00u);
    for (uint32_t i = 32u; i < 64u; ++i) assert(bias[i] == 0u);

    /* 5. Mock skel OPEN -> HW_PROBE -> VTCM_EXEC (modes 0, 1, 2) -> CLOSE */
    uint64_t h = 0;
    hmx_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_hmx_probe_skel_handle_invoke(0, make_sc(ERHAI_HMX_METHOD_OPEN, 0, 1), oargs) == 0);
    assert(h == 0x484D5830ull);

    erhai_hmx_probe_out_t pout;
    hmx_remote_arg_t pargs[1] = { {.buf = {&pout, sizeof(pout)}} };
    assert(erhai_hmx_probe_skel_handle_invoke(h, make_sc(ERHAI_HMX_METHOD_HW_PROBE, 0, 1), pargs) == 0);
    assert(pout.abi_version == ERHAI_HMX_PROBE_ABI_VERSION);
    assert(pout.rc_power_up == 0 && pout.rc_cr_hmx_lock == 0);

    uint16_t A[ERHAI_HMX_TILE_ELEMS], B[ERHAI_HMX_TILE_ELEMS], C[ERHAI_HMX_TILE_ELEMS];
    for (uint32_t i = 0; i < 32u; ++i) {
        for (uint32_t j = 0; j < 32u; ++j) {
            A[i * 32u + j] = (i == j) ? ERHAI_HMX_FP16_ONE : ERHAI_HMX_FP16_ZERO;
            B[i * 32u + j] = erhai_hmx_f32_to_fp16((float)(i + 1u) * 0.5f + (float)(j % 4u));
        }
    }

    uint32_t modes[3] = {
        ERHAI_HMX_EXEC_PLUMBING,
        ERHAI_HMX_EXEC_CLRACC_ONLY,
        ERHAI_HMX_EXEC_FP16_DEEP,
    };
    for (uint32_t mi = 0; mi < 3u; ++mi) {
        erhai_hmx_exec_in_t ein = {modes[mi], 4u, 256u * 1024u, 0u};
        erhai_hmx_exec_out_t eout;
        memset(C, 0xAA, sizeof(C));
        hmx_remote_arg_t eargs[5] = {
            {.buf = {&ein, sizeof(ein)}},
            {.buf = {A, sizeof(A)}},
            {.buf = {B, sizeof(B)}},
            {.buf = {C, sizeof(C)}},
            {.buf = {&eout, sizeof(eout)}},
        };
        assert(erhai_hmx_probe_skel_handle_invoke(h, make_sc(ERHAI_HMX_METHOD_VTCM_EXEC, 3, 2), eargs) == 0);
        assert(eout.status == 0);
        assert(eout.bias_word0 == 0x00003C00u);
        if (modes[mi] != ERHAI_HMX_EXEC_CLRACC_ONLY) {
            assert(memcmp(B, C, sizeof(B)) == 0);
        }
    }

    assert(erhai_hmx_probe_skel_handle_invoke(h, make_sc(ERHAI_HMX_METHOD_CLOSE, 0, 0), NULL) == 0);
    printf("erhai_hmx_host: ALL PASS\n");
    return 0;
}
