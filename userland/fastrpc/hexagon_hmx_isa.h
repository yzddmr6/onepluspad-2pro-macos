/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room Hexagon v79 HMX (Hexagon Matrix Extensions) ISA encoding helpers,
 * 32x32 FP16 croton tile / 256B bias-scale block layout builders, and FastRPC
 * hardware probe ABI (liberhai_hmx_probe_skel.so).
 *
 * Zero closed-source SDK headers or binaries. Bit-field encodings cross-checked
 * against upstream open-source QEMU target/hexagon/imported/hmx/{encode_ext.def,ext.idef}
 * (qualcomm/qemu@096b0687e608d8b29fb16768af27c46bb4a44da1, GPL-2.0-or-later)
 * and Qualcomm Hexagon V81 HMX PRM (80-N2040-62).
 */
#ifndef ERHAI_HEXAGON_HMX_ISA_H
#define ERHAI_HEXAGON_HMX_ISA_H

#include <stddef.h>
#include <stdint.h>

#define ERHAI_HMX_PROBE_ABI_VERSION 2u

/* FastRPC method IDs for liberhai_hmx_probe_skel.so */
enum {
    ERHAI_HMX_METHOD_OPEN      = 0u,
    ERHAI_HMX_METHOD_CLOSE     = 1u,
    ERHAI_HMX_METHOD_HW_PROBE  = 2u,
    ERHAI_HMX_METHOD_VTCM_EXEC = 3u,
};

/* Execution modes for ERHAI_HMX_METHOD_VTCM_EXEC */
enum {
    ERHAI_HMX_EXEC_PLUMBING     = 0u, /* Safe lock + VTCM alignment + scalar ref */
    ERHAI_HMX_EXEC_CLRACC_ONLY  = 1u, /* Execute mxclracc.hf only inside lock */
    ERHAI_HMX_EXEC_FP16_DEEP    = 2u, /* Full 32x32 FP16 HMX matmul (:deep act) */
    ERHAI_HMX_EXEC_FP16_MACLOOP = 3u, /* Sustained iters x MAC throughput benchmark */
    ERHAI_HMX_EXEC_FP16_BLK     = 4u, /* Full 32x32 FP16 HMX matmul (block act) */
};

/* Symbol resolution bitmask reported by ERHAI_HMX_METHOD_HW_PROBE */
enum {
    ERHAI_HMX_SYM_HAP_POWER_SET       = (1u << 0),
    ERHAI_HMX_SYM_CR_ATTR_INIT        = (1u << 1),
    ERHAI_HMX_SYM_CR_SET_HMX          = (1u << 2),
    ERHAI_HMX_SYM_CR_SET_VTCM         = (1u << 3),
    ERHAI_HMX_SYM_CR_GET_VTCM_PTR     = (1u << 4),
    ERHAI_HMX_SYM_CR_ACQUIRE          = (1u << 5),
    ERHAI_HMX_SYM_CR_RELEASE          = (1u << 6),
    ERHAI_HMX_SYM_CR_HMX_LOCK         = (1u << 7),
    ERHAI_HMX_SYM_CR_HMX_UNLOCK       = (1u << 8),
    ERHAI_HMX_SYM_CR_HMX_LOCK2        = (1u << 9),
    ERHAI_HMX_SYM_CR_HMX_UNLOCK2      = (1u << 10),
    ERHAI_HMX_SYM_QURT_HMX_LOCK       = (1u << 11),
    ERHAI_HMX_SYM_QURT_HMX_UNLOCK     = (1u << 12),
    ERHAI_HMX_SYM_QURT_HMX_LOCK2      = (1u << 13),
    ERHAI_HMX_SYM_QURT_HMX_UNLOCK2    = (1u << 14),
    ERHAI_HMX_SYM_HMX_CLK_QUERY       = (1u << 15),
};

/* Hexagon VLIW packet parse bits (bits [15:14] of every 32-bit instruction) */
#define ERHAI_HEX_PARSE_DUPLEX 0x0u
#define ERHAI_HEX_PARSE_CONT   0x1u
#define ERHAI_HEX_PARSE_LOOP0  0x2u
#define ERHAI_HEX_PARSE_END    0x3u

static inline uint32_t erhai_hex_set_parse(uint32_t insn, uint32_t parse_bits) {
    return (insn & ~(3u << 14)) | ((parse_bits & 3u) << 14);
}

static inline uint32_t erhai_hex_get_parse(uint32_t insn) {
    return (insn >> 14) & 3u;
}

/*
 * Exact 32-bit Hexagon v73+/v79 HMX instruction bit-field encoders.
 *
 * Register fields:
 *   Rs: bits [20:16]  ((rs & 0x1Fu) << 16)
 *   PP: bits [15:14]  ((parse & 0x3u) << 14)  (01 = continue, 11 = end-of-packet)
 *   Rt: bits [12:8]   ((rt & 0x1Fu) << 8)
 */
#define ERHAI_HMX_FIELD_RS(rs)    (((uint32_t)(rs) & 0x1Fu) << 16)
#define ERHAI_HMX_FIELD_PP(pp)    (((uint32_t)(pp) & 0x03u) << 14)
#define ERHAI_HMX_FIELD_RT(rt)    (((uint32_t)(rt) & 0x1Fu) << 8)

/* Accumulator clear / swap (Slot 0 only, standalone packet PP=11) */
#define ERHAI_HMX_OP_CLRACC_FXP   0xA6E00011u /* mxclracc          */
#define ERHAI_HMX_OP_CLRACC_HF    0xA6E00013u /* mxclracc.hf       */
#define ERHAI_HMX_OP_SWAPACC_FXP  0xA6E00014u /* mxswapacc         */
#define ERHAI_HMX_OP_SWAPACC_HF   0xA6E00015u /* mxswapacc.hf      */

/* Activation loads (A_PAIR_1OF2: paired with weight in same VLIW packet, PP=01) */
#define ERHAI_HMX_OP_ACT_UB_DEEP  0x920000E0u /* activation.ub = mxmem(Rs,Rt):deep */
#define ERHAI_HMX_OP_ACT_HF_DEEP  0x920000E2u /* activation.hf = mxmem(Rs,Rt):deep */
#define ERHAI_HMX_OP_ACT_HF_BLK   0x920000E4u /* activation.hf = mxmem(Rs,Rt)      */
#define ERHAI_HMX_OP_ACT_HF_SGL   0x920000F8u /* activation.hf = mxmem(Rs,Rt):single */

/* Weight loads (A_PAIR_2OF2, Slot 0 only: end of MAC packet, PP=11) */
#define ERHAI_HMX_OP_WGT_B        0x920020E0u /* weight.b  = mxmem(Rs,Rt)          */
#define ERHAI_HMX_OP_WGT_HF       0x920020EFu /* weight.hf = mxmem(Rs,Rt)          */
#define ERHAI_HMX_OP_WGT_HF_SGL   0x920020F2u /* weight.hf = mxmem(Rs,Rt):single   */
#define ERHAI_HMX_OP_WGT_HF_DEEP  0x920020F4u /* weight.hf = mxmem(Rs,Rt):deep     */

/* Bias/scale 256B load (Slot 0 only, standalone packet PP=11) */
#define ERHAI_HMX_OP_BIAS_MXMEM2  0x920003FEu /* bias = mxmem2(Rs) (v73+ 256B)     */
#define ERHAI_HMX_OP_BIAS_MXMEM   0x920003FFu /* bias = mxmem(Rs)  (legacy v68)    */

/* Accumulator -> Convert transfer (Slot 0 only, standalone packet PP=11) */
#define ERHAI_HMX_OP_CVT_UB       0xA6E01710u /* cvt.ub = acc(Rs)                  */
#define ERHAI_HMX_OP_CVT_HF       0xA6E01A10u /* cvt.hf = acc(Rs)                  */

/* Convert -> VTCM store (Slot 0 only, standalone packet PP=11) */
#define ERHAI_HMX_OP_ST_CVT       0xA6E00018u /* mxmem(Rs,Rt) = cvt                */
#define ERHAI_HMX_OP_ST_CVT_DEEP  0xA6E0001Bu /* mxmem(Rs,Rt):deep = cvt           */

/* cvt.hf = acc(Rs) scalar control bits */
#define ERHAI_HMX_CVT_RETAIN_ACC    0x1u /* bit 0: 0 = clear acc, 1 = retain acc */
#define ERHAI_HMX_CVT_NO_RELU       0x2u /* bit 1: 0 = ReLU clamp, 1 = signed    */
#define ERHAI_HMX_CVT_LINEAR_CLEAR  (ERHAI_HMX_CVT_NO_RELU)

static inline uint32_t erhai_hmx_enc_clracc_hf(uint32_t pp) {
    return ERHAI_HMX_OP_CLRACC_HF | ERHAI_HMX_FIELD_PP(pp);
}
static inline uint32_t erhai_hmx_enc_clracc_fxp(uint32_t pp) {
    return ERHAI_HMX_OP_CLRACC_FXP | ERHAI_HMX_FIELD_PP(pp);
}
static inline uint32_t erhai_hmx_enc_act_hf_deep(uint32_t rs, uint32_t rt, uint32_t pp) {
    return ERHAI_HMX_OP_ACT_HF_DEEP | ERHAI_HMX_FIELD_RS(rs) |
           ERHAI_HMX_FIELD_PP(pp) | ERHAI_HMX_FIELD_RT(rt);
}
static inline uint32_t erhai_hmx_enc_act_hf_blk(uint32_t rs, uint32_t rt, uint32_t pp) {
    return ERHAI_HMX_OP_ACT_HF_BLK | ERHAI_HMX_FIELD_RS(rs) |
           ERHAI_HMX_FIELD_PP(pp) | ERHAI_HMX_FIELD_RT(rt);
}
static inline uint32_t erhai_hmx_enc_wgt_hf(uint32_t rs, uint32_t rt, uint32_t pp) {
    return ERHAI_HMX_OP_WGT_HF | ERHAI_HMX_FIELD_RS(rs) |
           ERHAI_HMX_FIELD_PP(pp) | ERHAI_HMX_FIELD_RT(rt);
}
static inline uint32_t erhai_hmx_enc_wgt_hf_deep(uint32_t rs, uint32_t rt, uint32_t pp) {
    return ERHAI_HMX_OP_WGT_HF_DEEP | ERHAI_HMX_FIELD_RS(rs) |
           ERHAI_HMX_FIELD_PP(pp) | ERHAI_HMX_FIELD_RT(rt);
}
static inline uint32_t erhai_hmx_enc_bias2(uint32_t rs, uint32_t pp) {
    return ERHAI_HMX_OP_BIAS_MXMEM2 | ERHAI_HMX_FIELD_RS(rs) | ERHAI_HMX_FIELD_PP(pp);
}
static inline uint32_t erhai_hmx_enc_cvt_hf(uint32_t rs, uint32_t pp) {
    return ERHAI_HMX_OP_CVT_HF | ERHAI_HMX_FIELD_RS(rs) | ERHAI_HMX_FIELD_PP(pp);
}
static inline uint32_t erhai_hmx_enc_store_cvt(uint32_t rs, uint32_t rt, uint32_t pp) {
    return ERHAI_HMX_OP_ST_CVT | ERHAI_HMX_FIELD_RS(rs) |
           ERHAI_HMX_FIELD_PP(pp) | ERHAI_HMX_FIELD_RT(rt);
}
static inline uint32_t erhai_hmx_enc_store_cvt_deep(uint32_t rs, uint32_t rt, uint32_t pp) {
    return ERHAI_HMX_OP_ST_CVT_DEEP | ERHAI_HMX_FIELD_RS(rs) |
           ERHAI_HMX_FIELD_PP(pp) | ERHAI_HMX_FIELD_RT(rt);
}

/* HMX FP16 32x32 croton tile & 256B per-channel scale/bias block geometry */
#define ERHAI_HMX_TILE_DIM      32u
#define ERHAI_HMX_TILE_ELEMS    (ERHAI_HMX_TILE_DIM * ERHAI_HMX_TILE_DIM)
#define ERHAI_HMX_TILE_BYTES    (ERHAI_HMX_TILE_ELEMS * 2u) /* 2048 B */
#define ERHAI_HMX_TILE_RANGE    (ERHAI_HMX_TILE_BYTES - 1u) /* 2047 B: Rt = [Rs, Rs+Rt] */
#define ERHAI_HMX_TILE_ALIGN    2048u
#define ERHAI_HMX_BIAS_BYTES    256u
#define ERHAI_HMX_BIAS_ALIGN    256u
#define ERHAI_HMX_FP16_ZERO     0x0000u
#define ERHAI_HMX_FP16_ONE      0x3C00u

/*
 * Hexagon HMX FP16 32x32 croton halfword index mapping:
 * Row pairs (2p, 2p+1) are interleaved across 32 columns into 64 halfwords (128 B).
 */
static inline uint32_t erhai_hmx_croton_idx_hf(uint32_t r, uint32_t c) {
    return 32u * (r & ~1u) + 2u * c + (r & 1u);
}

static inline void erhai_hmx_pack_croton_hf(uint16_t *dst_croton, const uint16_t *src_rowmajor) {
    for (uint32_t r = 0; r < 32u; ++r) {
        for (uint32_t c = 0; c < 32u; ++c) {
            dst_croton[erhai_hmx_croton_idx_hf(r, c)] = src_rowmajor[r * 32u + c];
        }
    }
}

static inline void erhai_hmx_unpack_croton_hf(uint16_t *dst_rowmajor, const uint16_t *src_croton) {
    for (uint32_t r = 0; r < 32u; ++r) {
        for (uint32_t c = 0; c < 32u; ++c) {
            dst_rowmajor[r * 32u + c] = src_croton[erhai_hmx_croton_idx_hf(r, c)];
        }
    }
}

/*
 * Build a 256-byte HMX v73+/v79 bias/scale block (64 x uint32_t).
 * Each output channel c in [0..31] stores scale_fp16 in the low 16 bits
 * and bias_fp16 in the high 16 bits. Using scale=0x3C00 (1.0h) avoids the
 * silent zero-output trap when the 256B block is zero-filled.
 */
static inline void erhai_hmx_init_bias_block(uint32_t *bias256,
                                             uint16_t scale_fp16,
                                             uint16_t bias_fp16) {
    uint32_t word = ((uint32_t)bias_fp16 << 16) | (uint32_t)scale_fp16;
    for (uint32_t i = 0; i < 32u; ++i) bias256[i] = word;
    for (uint32_t i = 32u; i < 64u; ++i) bias256[i] = 0u;
}

/* Minimal IEEE-754 FP16 <-> FP32 helpers for clean-room 32x32 reference checks */
static inline float erhai_hmx_fp16_to_f32(uint16_t h) {
    uint32_t sign = ((uint32_t)(h >> 15)) << 31;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    uint32_t f;
    if (exp == 0u) {
        if (mant == 0u) {
            f = sign;
        } else {
            exp = 127u - 14u;
            while ((mant & 0x400u) == 0u) {
                mant <<= 1;
                exp--;
            }
            mant &= 0x3FFu;
            f = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31u) {
        f = sign | 0x7F800000u | (mant << 13);
    } else {
        f = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
    }
    union { uint32_t u; float v; } cvt;
    cvt.u = f;
    return cvt.v;
}

static inline uint16_t erhai_hmx_f32_to_fp16(float x) {
    union { float v; uint32_t u; } cvt;
    cvt.v = x;
    uint32_t sign = (cvt.u >> 16) & 0x8000u;
    int32_t  exp  = (int32_t)((cvt.u >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = cvt.u & 0x7FFFFFu;
    if (exp <= 0) return (uint16_t)sign;
    if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | ((mant + 0x1000u) >> 13));
}

/* Reference 32x32 row-major FP16 matmul: C[32][32] = A[32][32] * B[32][32] */
static inline void erhai_hmx_ref_matmul_fp16_32x32(const uint16_t *A,
                                                   const uint16_t *B,
                                                   uint16_t *C) {
    for (uint32_t i = 0; i < 32u; ++i) {
        for (uint32_t j = 0; j < 32u; ++j) {
            float acc = 0.0f;
            for (uint32_t k = 0; k < 32u; ++k) {
                acc += erhai_hmx_fp16_to_f32(A[i * 32u + k]) *
                       erhai_hmx_fp16_to_f32(B[k * 32u + j]);
            }
            C[i * 32u + j] = erhai_hmx_f32_to_fp16(acc);
        }
    }
}

/*
 * Precomputed ABI-fixed 32-bit HMX instruction words (using r0..r3):
 *   mxclracc.hf                                : 0xA6E0C013
 *   activation.hf = mxmem(r0, r1):deep (PP=01) : 0x920041E2
 *   activation.hf = mxmem(r0, r1)      (PP=01) : 0x920041E4
 *   weight.hf     = mxmem(r2, r3)      (PP=11) : 0x9202E3EF
 *   bias          = mxmem2(r0)         (PP=11) : 0x9200C3FE
 *   cvt.hf        = acc(r0)            (PP=11) : 0xA6E0DA10
 *   mxmem(r0, r1) = cvt                (PP=11) : 0xA6E0C118
 */
#define ERHAI_HMX_WORD_CLRACC_HF         0xA6E0C013u
#define ERHAI_HMX_WORD_ACT_HF_DEEP_R0R1  0x920041E2u
#define ERHAI_HMX_WORD_ACT_HF_BLK_R0R1   0x920041E4u
#define ERHAI_HMX_WORD_WGT_HF_R2R3       0x9202E3EFu
#define ERHAI_HMX_WORD_BIAS2_R0          0x9200C3FEu
#define ERHAI_HMX_WORD_CVT_HF_R0         0xA6E0DA10u
#define ERHAI_HMX_WORD_ST_CVT_R0R1       0xA6E0C118u

#ifdef __hexagon__
/*
 * No-inline Hexagon ABI wrappers: arguments are guaranteed in r0..r3 at entry,
 * matching the fixed register encodings in the .word packets below.
 */
static __attribute__((noinline, unused)) void erhai_hmx_hw_clracc_hf(void) {
    __asm__ volatile(
        ".word 0xA6E0C013\n" /* mxclracc.hf (PP=11) */
        ::: "memory");
}

static __attribute__((noinline, unused)) void erhai_hmx_hw_mac_hf_deep(const void *act,
                                                               uint32_t act_ctrl,
                                                               const void *wgt,
                                                               uint32_t wgt_ctrl) {
    register uint32_t r0 __asm__("r0") = (uint32_t)(uintptr_t)act;
    register uint32_t r1 __asm__("r1") = act_ctrl;
    register uint32_t r2 __asm__("r2") = (uint32_t)(uintptr_t)wgt;
    register uint32_t r3 __asm__("r3") = wgt_ctrl;
    __asm__ volatile(
        ".word 0x920041E2\n" /* { activation.hf = mxmem(r0, r1):deep (PP=01) */
        ".word 0x9202E3EF\n" /*   weight.hf     = mxmem(r2, r3)      (PP=11) } */
        :: "r"(r0), "r"(r1), "r"(r2), "r"(r3)
        : "memory");
}

static __attribute__((noinline, unused)) void erhai_hmx_hw_mac_hf_blk(const void *act,
                                                              uint32_t act_ctrl,
                                                              const void *wgt,
                                                              uint32_t wgt_ctrl) {
    register uint32_t r0 __asm__("r0") = (uint32_t)(uintptr_t)act;
    register uint32_t r1 __asm__("r1") = act_ctrl;
    register uint32_t r2 __asm__("r2") = (uint32_t)(uintptr_t)wgt;
    register uint32_t r3 __asm__("r3") = wgt_ctrl;
    __asm__ volatile(
        ".word 0x920041E4\n" /* { activation.hf = mxmem(r0, r1) (PP=01) */
        ".word 0x9202E3EF\n" /*   weight.hf     = mxmem(r2, r3) (PP=11) } */
        :: "r"(r0), "r"(r1), "r"(r2), "r"(r3)
        : "memory");
}

static __attribute__((noinline, unused)) void erhai_hmx_hw_load_bias2(const void *bias256) {
    register uint32_t r0 __asm__("r0") = (uint32_t)(uintptr_t)bias256;
    __asm__ volatile(
        ".word 0x9200C3FE\n" /* bias = mxmem2(r0) (PP=11) */
        :: "r"(r0)
        : "memory");
}

static __attribute__((noinline, unused)) void erhai_hmx_hw_cvt_hf(uint32_t cvt_ctrl) {
    register uint32_t r0 __asm__("r0") = cvt_ctrl;
    __asm__ volatile(
        ".word 0xA6E0DA10\n" /* cvt.hf = acc(r0) (PP=11) */
        :: "r"(r0)
        : "memory");
}

static __attribute__((noinline, unused)) void erhai_hmx_hw_store_cvt(void *out, uint32_t out_ctrl) {
    register uint32_t r0 __asm__("r0") = (uint32_t)(uintptr_t)out;
    register uint32_t r1 __asm__("r1") = out_ctrl;
    __asm__ volatile(
        ".word 0xA6E0C118\n" /* mxmem(r0, r1) = cvt (PP=11) */
        :: "r"(r0), "r"(r1)
        : "memory");
}
#endif /* __hexagon__ */

typedef struct {
    uint32_t abi_version;
    uint32_t sym_mask;
    int32_t  rc_power_up;
    int32_t  rc_power_down;
    int32_t  rc_attr_init;
    int32_t  rc_set_hmx;
    int32_t  rc_set_vtcm;
    uint32_t cr_ctx_id;
    uint32_t vtcm_ptr_lo;
    uint32_t vtcm_bytes_req;
    int32_t  rc_cr_hmx_lock;
    int32_t  rc_cr_hmx_unlock;
    int32_t  rc_cr_hmx_lock2;
    int32_t  rc_cr_hmx_unlock2;
    int32_t  rc_cr_release;
    int32_t  rc_qurt_hmx_lock;
    int32_t  rc_qurt_hmx_unlock;
    int32_t  rc_clk_query;
    uint32_t hmx_clk_limit;
    uint32_t reserved;
} erhai_hmx_probe_out_t;

typedef struct {
    uint32_t exec_mode;    /* ERHAI_HMX_EXEC_* */
    uint32_t iters;        /* iterations for mode 2/3/4 (0 => 1) */
    uint32_t vtcm_bytes;   /* requested VTCM size (default 262144) */
    uint32_t flags;        /* bit 0: 1 = raw croton (skip pack/unpack) */
} erhai_hmx_exec_in_t;

typedef struct {
    int32_t  status;
    int32_t  rc_power_up;
    int32_t  rc_hmx_lock;
    int32_t  rc_hmx_unlock;
    uint32_t vtcm_a_aligned;
    uint32_t vtcm_b_aligned;
    uint32_t vtcm_out_aligned;
    uint32_t vtcm_bias_aligned;
    uint32_t bias_word0;
    uint32_t vtcm_roundtrip_mismatches;
    uint64_t dsp_ticks;    /* total ticks including setup */
    uint64_t hmx_ticks;    /* inner HMX compute loop ticks (19.2 MHz XO) */
} erhai_hmx_exec_out_t;

#endif /* ERHAI_HEXAGON_HMX_ISA_H */
