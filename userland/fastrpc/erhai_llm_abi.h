/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room ABI shared between macOS arm64e host (erhai-npu-llm) and
 * Hexagon v79 + HVX 128B CDSP skeleton (liberhai_llm_skel.so).
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ERHAI_LLM_ABI_VERSION 1u

/* remote_handle64 method IDs (0=open, 1=close reserved by FastRPC EABI) */
enum {
    ERHAI_LLM_METHOD_OPEN             = 0u,
    ERHAI_LLM_METHOD_CLOSE            = 1u,
    ERHAI_LLM_METHOD_POWER_CTRL       = 2u,
    ERHAI_LLM_METHOD_GEMV_BENCH       = 3u,
    ERHAI_LLM_METHOD_TRANSFORMER_STEP = 4u,
    ERHAI_LLM_METHOD_HMX_BENCH        = 5u,
    ERHAI_LLM_METHOD_LORA_GEMV        = 6u,
};

/* GGML-compatible quantization type IDs + N6-4 Apple FM LUT Palettization */
enum {
    ERHAI_QUANT_F32    = 0u,
    ERHAI_QUANT_Q4_0   = 2u,
    ERHAI_QUANT_Q8_0   = 8u,
    ERHAI_QUANT_Q4_128 = 12u, /* 128-elem HVX super-block (4.125 bpw planar / 2176B V128 chunk) */
    ERHAI_QUANT_LUT2   = 20u, /* 2-bit Palettization: 512-elem group, 4-entry FP16+i8 LUT (2.125 bpw planar / 1152B V128) */
    ERHAI_QUANT_LUT4   = 21u, /* 4-bit Palettization: 256-elem group, 16-entry FP16 LUT (5.0 bpw planar / 2560B V128) */
    ERHAI_QUANT_I8     = 100u, /* raw int8 for direct N2-2 16 MiB comparison */
};

/* Weight memory layout IDs */
enum {
    ERHAI_LAYOUT_PLANAR    = 0u, /* per-row contiguous qs + per-row fp16 d[] */
    ERHAI_LAYOUT_V128_4ROW = 1u, /* 4-row HVX 128B interleaved super-blocks */
};

/* Profiling stage indices in erhai_llm_step_stats_t.prof_ticks[] (19.2 MHz ticks) */
enum {
    ERHAI_PROF_RMSNORM  = 0u,
    ERHAI_PROF_QUANT    = 1u,
    ERHAI_PROF_QKV      = 2u,
    ERHAI_PROF_ROPE_KV  = 3u,
    ERHAI_PROF_ATTN     = 4u,
    ERHAI_PROF_OPROJ    = 5u,
    ERHAI_PROF_GATE_UP  = 6u,
    ERHAI_PROF_SWIGLU   = 7u,
    ERHAI_PROF_DOWN     = 8u,
    ERHAI_PROF_RESIDUAL = 9u,
    ERHAI_PROF_SYNC     = 10u,
    ERHAI_PROF_COUNT    = 11u,
};

/* Execution phase bitmask for TRANSFORMER_STEP */
#define ERHAI_LLM_PHASE_ATTN        (1u << 0)
#define ERHAI_LLM_PHASE_FFN_UP      (1u << 1)
#define ERHAI_LLM_PHASE_FFN_DOWN    (1u << 2)
#define ERHAI_LLM_PHASE_DISABLE_HMX (1u << 3) /* Force HVX-only path for A/B testing */
#define ERHAI_LLM_PHASE_PAGED_KV    (1u << 4) /* KV buffer uses erhai_kv_paged_hdr_t page table */
#define ERHAI_LLM_PHASE_ALL         (ERHAI_LLM_PHASE_ATTN | ERHAI_LLM_PHASE_FFN_UP | ERHAI_LLM_PHASE_FFN_DOWN)

/* N6-4 LUT Palettization group sizes */
#define ERHAI_QK_LUT2 512u /* 128B packed 2-bit indices + 8B (4 x fp16) LUT = 136B/group */
#define ERHAI_QK_LUT4 256u /* 128B packed 4-bit indices + 32B (16 x fp16) LUT = 160B/group */

/* N6-4 Dynamic LoRA Adapter header (passed zero-copy via IOSurface weightsBuffer) */
#define ERHAI_LORA_MAGIC     0x41524F4Cu /* "LORA" */
#define ERHAI_LORA_MAX_RANK  64u

typedef struct {
    uint32_t magic;      /* ERHAI_LORA_MAGIC */
    uint32_t adapter_id; /* Task ID (e.g. 1=WritingTools, 2=Summarize, 3=SmartReply) */
    uint32_t rank;       /* 8, 16, or 32 (1..ERHAI_LORA_MAX_RANK) */
    uint32_t N;          /* output dim */
    uint32_t K;          /* input dim */
    float    scale;      /* alpha / rank */
    uint32_t off_A;      /* byte offset to fp16 A[rank * K] (64B aligned) */
    uint32_t off_B;      /* byte offset to fp16 B[N * rank] (64B aligned) */
} erhai_lora_hdr_t;

typedef struct {
    uint32_t K;
    uint32_t N;
    uint32_t quant_type;       /* ERHAI_QUANT_LUT2 / LUT4 / Q4_0 / Q4_128 / Q8_0 */
    uint32_t weight_layout;    /* ERHAI_LAYOUT_PLANAR or ERHAI_LAYOUT_V128_4ROW */
    uint32_t n_threads;
    uint32_t use_vtcm;
    uint32_t iters_inside_dsp;
    uint32_t enable_lora;      /* 1 = fuse y = W*x + scale*B*(A*x), 0 = base only */
} erhai_llm_lora_gemv_cfg_t;

/* N6-4 Paged KV-Cache header (2K-4K long-context support with bounds checking) */
#define ERHAI_KV_PAGE_TOKENS 16u
#define ERHAI_KV_PAGE_MAGIC  0x504B5643u /* "PKVC" */

typedef struct {
    uint32_t magic;             /* ERHAI_KV_PAGE_MAGIC */
    uint32_t page_tokens;       /* must be ERHAI_KV_PAGE_TOKENS (16) */
    uint32_t n_layers;          /* total logical layers */
    uint32_t max_logical_pages; /* ceil(max_seq_len / 16), e.g. 128 (2K) or 256 (4K) */
    uint32_t num_phys_pages;    /* allocated physical pages in pool */
    uint32_t kv_dim;            /* n_kv_heads * head_dim */
    uint32_t shared_layers;     /* 1 = all layers share layer 0 page table */
    uint32_t pool_byte_offset;  /* 128B-aligned byte offset from hdr to fp16 page pool */
} erhai_kv_paged_hdr_t;

/* GGML Q4_0 block: 32 weights in 18 bytes (2B fp16 scale + 16B nibbles). */
#define ERHAI_QK4_0 32u
typedef struct __attribute__((packed)) {
    uint16_t d;
    uint8_t  qs[ERHAI_QK4_0 / 2u];
} erhai_block_q4_0_t;

/* GGML Q8_0 block: 32 weights in 34 bytes (2B fp16 scale + 32B int8). */
#define ERHAI_QK8_0 32u
typedef struct __attribute__((packed)) {
    uint16_t d;
    int8_t   qs[ERHAI_QK8_0];
} erhai_block_q8_0_t;

/* N5-1 Q4_128 super-block: 128 weights in 66 bytes (2B fp16 scale + 64B nibbles = 4.125 bpw).
 * Nibbles are stored as 4 consecutive 32-elem sub-blocks (16B each: lo=0..15, hi=16..31)
 * sharing a single fp16 scale d, enabling direct reuse of Q8_0 32-elem activation quant. */
#define ERHAI_QK4_128 128u
typedef struct __attribute__((packed)) {
    uint16_t d;
    uint8_t  qs[ERHAI_QK4_128 / 2u];
} erhai_block_q4_128_t;

/* Power control & capability probe */
typedef struct {
    uint32_t enable_boost; /* 1 = request Turbo+DDR BW+HVX, 0 = release vote */
    uint32_t probe_iters;  /* spin iterations for est_mhz measurement (e.g. 8192) */
    uint32_t reserved[2];
} erhai_llm_power_in_t;

typedef struct {
    uint32_t abi_version;
    uint32_t boost_active;
    int32_t  rc_apptype;
    int32_t  rc_hvx;
    int32_t  rc_dcvs_v3;
    int32_t  rc_dcvs_v2;
    int32_t  rc_mips_bw;
    uint32_t pool_threads;
    uint32_t pool_hvx_locked;
    uint32_t vtcm_bytes;
    uint32_t hw_ticks_avail;
    uint32_t udma_status; /* bit16=ok, low16=probe_rc/dmwait_status */
    uint64_t upcycle_delta;
    uint64_t ticks_delta;
} erhai_llm_power_out_t;

/* Raw GEMV benchmark descriptor (Q4_0 / Q8_0 / I8) */
typedef struct {
    uint32_t K;
    uint32_t N;
    uint32_t quant_type;
    uint32_t n_threads;
    uint32_t use_vtcm;
    uint32_t iters_inside_dsp; /* repeat count inside DSP to amortize RPC */
    uint32_t weight_layout;    /* ERHAI_LAYOUT_PLANAR or ERHAI_LAYOUT_V128_4ROW */
    uint32_t reserved;
} erhai_llm_gemv_cfg_t;

typedef struct {
    uint64_t dsp_ticks;
    uint64_t dsp_upcycles;
    uint32_t hvx_used;
    uint32_t threads_used;
    uint32_t vtcm_used;
    int32_t  status;
} erhai_llm_gemv_stats_t;

/* Fused multi-layer Transformer Decode / Prefill descriptor */
typedef struct {
    uint32_t dim;
    uint32_t hidden_dim;
    uint32_t n_heads;
    uint32_t n_kv_heads;
    uint32_t head_dim;
    uint32_t max_seq_len;
    uint32_t n_layers;             /* total layers in KV-cache & norm table */
    uint32_t layer_start;          /* first layer index to execute */
    uint32_t layer_count;          /* number of layers to execute in this INVOKE */
    uint32_t seq_pos;              /* starting KV-cache position */
    uint32_t n_tokens;             /* 1 for decode, >1 for prefill */
    uint32_t weight_quant;         /* ERHAI_QUANT_Q4_0 or ERHAI_QUANT_Q8_0 */
    uint32_t phase_mask;           /* ERHAI_LLM_PHASE_* bitmask */
    uint32_t shared_layer_weights; /* 1 = reuse layer 0 weight slab across layers */
    uint32_t n_threads;            /* 1..4 */
    uint32_t use_vtcm;             /* 1 = place hot activations in VTCM */
    float    rms_eps;
    uint32_t weight_layout;        /* ERHAI_LAYOUT_PLANAR or ERHAI_LAYOUT_V128_4ROW */

    /* Byte offsets inside attn_weights buffer (in[1]) */
    uint32_t off_wq;
    uint32_t off_wk;
    uint32_t off_wv;
    uint32_t off_wo;
    uint32_t attn_layer_stride;    /* 0 if shared_layer_weights=1 */

    /* Byte offsets inside ffn_weights buffer (in[2]) */
    uint32_t off_wgate;
    uint32_t off_wup;
    uint32_t off_wdown;
    uint32_t ffn_layer_stride;     /* 0 if shared_layer_weights=1 */
    uint32_t decode_steps;         /* 0 or 1 = single step; >1 (with n_tokens==1) = multi-step autoregressive decode */
} erhai_llm_step_cfg_t;

typedef struct {
    uint64_t dsp_ticks;
    uint64_t dsp_upcycles;
    uint64_t weight_bytes_read;
    uint32_t layers_executed;
    uint32_t tokens_executed;
    uint32_t hvx_used;
    uint32_t threads_used;
    uint32_t vtcm_used_bytes;
    int32_t  status;
    uint64_t prof_ticks[ERHAI_PROF_COUNT];
} erhai_llm_step_stats_t;

/* Turbo HMX 32x32 FP16 peak MAC probe (ERHAI_LLM_METHOD_HMX_BENCH) */
typedef struct {
    uint32_t iters;   /* sustained MAC loop count (e.g. 10000) */
    uint32_t mode;    /* 0 = sustained MAC loop, 1 = end-to-end tile loop */
    uint32_t reserved[2];
} erhai_llm_hmx_bench_in_t;

typedef struct {
    int32_t  status;
    uint32_t hmx_ready;
    int32_t  rc_hmx_power;
    uint32_t cr_ctx_id;
    uint32_t vtcm_bytes;
    uint32_t bit_mismatches;
    uint64_t hmx_ticks;      /* 19.2 MHz XO ticks for iters */
    uint64_t hmx_upcycles;   /* CDSP core cycles for iters */
} erhai_llm_hmx_bench_out_t;

/* Pure-C IEEE-754 half-precision <-> single-precision helpers (no libm). */
static inline float erhai_fp16_to_fp32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exp  = (uint32_t)(h >> 10) & 0x1Fu;
    uint32_t mant = (uint32_t)(h & 0x03FFu);
    uint32_t bits;

    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            exp = 127u - 14u;
            while ((mant & 0x0400u) == 0u) {
                mant <<= 1;
                exp--;
            }
            mant &= 0x03FFu;
            bits = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
    }

    union { uint32_t u; float f; } v;
    v.u = bits;
    return v.f;
}

static inline uint16_t erhai_fp32_to_fp16(float f) {
    union { float f; uint32_t u; } v;
    v.f = f;
    uint32_t bits = v.u;
    uint32_t sign = (bits >> 16) & 0x8000u;
    int32_t  exp  = (int32_t)((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;

    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant = (mant | 0x00800000u) >> (1 - exp);
        return (uint16_t)(sign | ((mant + 0x00001000u) >> 13));
    }
    if (exp >= 31) {
        if (exp == 128 + 15 && mant != 0u) {
            return (uint16_t)(sign | 0x7E00u | (mant >> 13));
        }
        return (uint16_t)(sign | 0x7C00u);
    }
    mant += 0x00001000u;
    if (mant & 0x00800000u) {
        mant = 0u;
        exp++;
        if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
    }
    return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

static inline size_t erhai_llm_row_bytes(uint32_t K, uint32_t quant_type) {
    if (quant_type == ERHAI_QUANT_Q4_0) {
        return (size_t)(K / ERHAI_QK4_0) * sizeof(erhai_block_q4_0_t);
    }
    if (quant_type == ERHAI_QUANT_Q4_128) {
        return (size_t)(K / ERHAI_QK4_128) * sizeof(erhai_block_q4_128_t);
    }
    if (quant_type == ERHAI_QUANT_Q8_0) {
        return (size_t)(K / ERHAI_QK8_0) * sizeof(erhai_block_q8_0_t);
    }
    if (quant_type == ERHAI_QUANT_LUT2) {
        /* 512-elem group: 128B packed 2-bit indices + 8B (4 x fp16) LUT = 136B */
        return (size_t)(K / ERHAI_QK_LUT2) * 136u;
    }
    if (quant_type == ERHAI_QUANT_LUT4) {
        /* 256-elem group: 128B packed 4-bit indices + 32B (16 x fp16) LUT = 160B */
        return (size_t)(K / ERHAI_QK_LUT4) * 160u;
    }
    if (quant_type == ERHAI_QUANT_I8) {
        return (size_t)K;
    }
    return (size_t)K * sizeof(float);
}

static inline int erhai_llm_can_v128_4row(uint32_t N, uint32_t K) {
    return ((N & 3u) == 0u) && ((K & 1023u) == 0u) && (N > 0u) && (K > 0u);
}

/* Total byte size for an N x K weight matrix in either PLANAR or V128_4ROW layout. */
static inline size_t erhai_llm_matrix_bytes(uint32_t N, uint32_t K,
                                            uint32_t quant_type,
                                            uint32_t weight_layout) {
    if (weight_layout == ERHAI_LAYOUT_V128_4ROW && erhai_llm_can_v128_4row(N, K)) {
        size_t groups = (size_t)(N >> 2);
        size_t chunks = (size_t)(K >> 10);
        if (quant_type == ERHAI_QUANT_Q4_0)   return groups * chunks * 2304u;
        if (quant_type == ERHAI_QUANT_Q4_128) return groups * chunks * 2176u;
        if (quant_type == ERHAI_QUANT_Q8_0)   return groups * chunks * 4352u;
        if (quant_type == ERHAI_QUANT_LUT2)   return groups * chunks * 1152u;
        if (quant_type == ERHAI_QUANT_LUT4)   return groups * chunks * 2560u;
    }
    return (size_t)N * erhai_llm_row_bytes(K, quant_type);
}

static inline size_t erhai_lora_buffer_bytes(uint32_t N, uint32_t K, uint32_t rank,
                                             uint32_t *out_off_A, uint32_t *out_off_B) {
    uint32_t off_a = (uint32_t)((sizeof(erhai_lora_hdr_t) + 63u) & ~(size_t)63u);
    size_t a_bytes = (size_t)rank * (size_t)K * sizeof(uint16_t);
    uint32_t off_b = (uint32_t)((off_a + a_bytes + 63u) & ~(size_t)63u);
    size_t b_bytes = (size_t)N * (size_t)rank * sizeof(uint16_t);
    size_t total   = (off_b + b_bytes + 63u) & ~(size_t)63u;
    if (out_off_A) *out_off_A = off_a;
    if (out_off_B) *out_off_B = off_b;
    return total;
}

static inline size_t erhai_kv_paged_page_bytes(uint32_t kv_dim) {
    /* K[16 * kv_dim] + V[16 * kv_dim] in fp16 */
    return (size_t)2u * (size_t)ERHAI_KV_PAGE_TOKENS * (size_t)kv_dim * sizeof(uint16_t);
}

static inline size_t erhai_kv_paged_buffer_bytes(uint32_t n_layers, uint32_t max_logical_pages,
                                                 uint32_t num_phys_pages, uint32_t kv_dim,
                                                 uint32_t shared_layers,
                                                 uint32_t *out_pool_off) {
    uint32_t table_layers = shared_layers ? 1u : n_layers;
    size_t tbl_bytes = (size_t)table_layers * (size_t)max_logical_pages * sizeof(int32_t);
    uint32_t pool_off = (uint32_t)((sizeof(erhai_kv_paged_hdr_t) + tbl_bytes + 127u) & ~(size_t)127u);
    if (out_pool_off) *out_pool_off = pool_off;
    return (size_t)pool_off + (size_t)num_phys_pages * erhai_kv_paged_page_bytes(kv_dim);
}

#ifdef __cplusplus
}
#endif
