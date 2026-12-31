/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
/*
 * Clean-room SM8750 Hexagon v79 + HVX 128B ML/vision operator ABI shared
 * between Hexagon freestanding skel (erhai_ml_skel.c), macOS arm64e host
 * benchmark (erhai-npu-bench.c), and host ASan/UBSan tests.
 */

#ifdef __hexagon__
typedef __UINT8_TYPE__   erhai_u8_t;
typedef __INT8_TYPE__    erhai_i8_t;
typedef __UINT16_TYPE__  erhai_u16_t;
typedef __INT16_TYPE__   erhai_i16_t;
typedef __UINT32_TYPE__  erhai_u32_t;
typedef __INT32_TYPE__   erhai_i32_t;
typedef __UINT64_TYPE__  erhai_u64_t;
typedef __INT64_TYPE__   erhai_i64_t;
typedef __UINTPTR_TYPE__ erhai_uptr_t;
#else
#include <stdint.h>
typedef uint8_t   erhai_u8_t;
typedef int8_t    erhai_i8_t;
typedef uint16_t  erhai_u16_t;
typedef int16_t   erhai_i16_t;
typedef uint32_t  erhai_u32_t;
typedef int32_t   erhai_i32_t;
typedef uint64_t  erhai_u64_t;
typedef int64_t   erhai_i64_t;
typedef uintptr_t erhai_uptr_t;
#endif

#define ERHAI_ML_ABI_VERSION 1u

#define ERHAI_ML_SKEL_URI "file:///liberhai_ml_skel.so?erhai_ml_skel_handle_invoke&_modver=1.0"

/* FastRPC method numbers (0/1 reserved for remote_handle64 open/close). */
enum {
    ERHAI_ML_METHOD_OPEN                 = 0u,
    ERHAI_ML_METHOD_CLOSE                = 1u,
    ERHAI_ML_METHOD_CAP_PROBE            = 2u, /* out[0]=erhai_ml_cap_probe_t */
    ERHAI_ML_METHOD_GEMM_I8_I32          = 3u, /* in: params, A[M,K], B_T[N,K]; out: C[M,N], stats */
    ERHAI_ML_METHOD_GEMV_I8_I32          = 4u, /* in: params, x[K], W[N,K]; out: y[N], stats */
    ERHAI_ML_METHOD_CONV2D_DW3X3_I8      = 5u, /* in: params, in[H,W,C], w[9,C], bias[C]; out: out[H,W,C], stats */
    ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6 = 6u, /* in: params, in[H,W,Cin], w[Cout,Cin], bias[Cout]; out: out[H,W,Cout], stats */
    ERHAI_ML_METHOD_CNN_F16_EXEC         = 7u, /* in: plan, in_f16, weights, scratch; out: out_f16, stats */
    ERHAI_ML_METHOD_MLP_F16_EXEC         = 8u, /* in: plan, in_f16, weights; out: scratch, out_f16, stats */
    ERHAI_ML_METHOD_MLP_F16_CACHED_EXEC  = 9u, /* in: plan, in_f16; out: out_f16, stats (VTCM-resident weights) */
    ERHAI_ML_METHOD_VISION_F16_EXEC      = 10u,/* in: plan, in_f16, weights; out: scratch, out_f16, stats */
};

#define ERHAI_ML_ERR_CACHE_MISS (-11)

/* Execution control flags. */
#define ERHAI_ML_FLAG_DISABLE_HVX (1u << 0)
#define ERHAI_ML_FLAG_DISABLE_HMX (1u << 1)
#define ERHAI_ML_FLAG_PROFILE     (1u << 2)

/* Max HVX worker threads supported per invoke (SM8750 CDSP has 6x128B HVX contexts). */
#define ERHAI_ML_MAX_THREADS 6u

#define ERHAI_ML_CNN_MAX_LAYERS 16u

enum {
    ERHAI_ML_CNN_OP_CONV3X3_F16 = 1u, /* 3x3 pad=1 stride=1 planar CHW FP16, optional fused ReLU */
    ERHAI_ML_CNN_OP_GAP_F16     = 2u, /* GlobalAvgPool CHW FP16 -> C FP32 */
    ERHAI_ML_CNN_OP_FC_F32      = 3u, /* InnerProduct Cin FP32 -> Cout FP32 (+ optional FP32 bias) */
    ERHAI_ML_CNN_OP_SOFTMAX_F32 = 4u, /* Softmax over C FP32 -> C FP16 output */
};

typedef struct {
    erhai_u32_t op;
    erhai_u32_t Cin;
    erhai_u32_t Cout;
    erhai_u32_t fused_relu;
    erhai_u32_t has_bias;
    erhai_u32_t w_off;     /* byte offset into weights_blob (OIHW FP16 for HVX/scalar) */
    erhai_u32_t b_off;     /* byte offset into weights_blob */
    erhai_u32_t w_hmx_off; /* byte offset into weights_blob (pre-packed HMX 32x32 Croton tiles, 0=none) */
} erhai_ml_cnn_layer_t;

typedef struct {
    erhai_u32_t num_layers;
    erhai_u32_t H;
    erhai_u32_t W;
    erhai_u32_t W_pad;      /* >= W + 2, multiple of 64 (for 1-px zero border + 64-lane HVX) */
    erhai_u32_t max_C;      /* max channels across conv layers (for ping-pong scratch sizing) */
    erhai_u32_t num_threads;/* 1..ERHAI_ML_MAX_THREADS (6 on SM8750) */
    erhai_u32_t flags;
    erhai_u32_t out_elems;  /* number of FP16 outputs written to out[0] */
    erhai_ml_cnn_layer_t layers[ERHAI_ML_CNN_MAX_LAYERS];
} erhai_ml_cnn_plan_t;

#define ERHAI_ML_MLP_MAX_LAYERS 16u

typedef struct {
    erhai_u32_t K;          /* input features */
    erhai_u32_t N;          /* output features */
    erhai_u32_t fused_relu; /* 1 = apply max(0, y) */
    erhai_u32_t has_bias;   /* 1 = add FP16 bias[N] at b_off */
    erhai_u32_t w_off;      /* byte offset of row-major W[N, K] FP16 in weights_blob */
    erhai_u32_t b_off;      /* byte offset of bias[N] FP16 in weights_blob */
    erhai_u32_t w_hmx_off;  /* byte offset of pre-packed HMX 32x32 Croton tiles (0 = none) */
    erhai_u32_t reserved;
} erhai_ml_mlp_layer_t;

typedef struct {
    erhai_u32_t num_layers;
    erhai_u32_t M;          /* batch size (rows) */
    erhai_u32_t max_dim;    /* max(K, N) across layers for scratch sizing */
    erhai_u32_t num_threads;/* 1..ERHAI_ML_MAX_THREADS */
    erhai_u32_t flags;
    erhai_u32_t reserved;
    erhai_ml_mlp_layer_t layers[ERHAI_ML_MLP_MAX_LAYERS];
} erhai_ml_mlp_plan_t;

typedef struct {
    void *pv;
    erhai_u32_t nLen;
} erhai_ml_remote_buf_t;

typedef union {
    erhai_ml_remote_buf_t buf;
    erhai_u32_t h;
} erhai_ml_remote_arg_t;

typedef struct {
    erhai_u32_t abi_version;
    erhai_u32_t hvx_lock_ok;
    erhai_u32_t qurt_thread_ok;
    erhai_u32_t vtcm_avail_bytes;
    erhai_u32_t vtcm_probe_rc;
    erhai_u32_t hw_ticks_ok;
    erhai_u64_t upcycle_delta;
    erhai_u64_t hw_ticks_delta;
} erhai_ml_cap_probe_t;

typedef struct {
    erhai_u32_t M;
    erhai_u32_t N;
    erhai_u32_t K;
    erhai_u32_t num_threads;
    erhai_u32_t flags;
    erhai_u32_t reserved;
} erhai_ml_gemm_params_t;

typedef struct {
    erhai_u32_t H;
    erhai_u32_t W;
    erhai_u32_t C;
    erhai_u32_t shift;
    erhai_i32_t mult;
    erhai_i32_t out_min;
    erhai_i32_t out_max;
    erhai_u32_t num_threads;
    erhai_u32_t flags;
    erhai_u32_t reserved;
} erhai_ml_conv_dw3x3_params_t;

typedef struct {
    erhai_u32_t H;
    erhai_u32_t W;
    erhai_u32_t Cin;
    erhai_u32_t Cout;
    erhai_u32_t shift;
    erhai_i32_t mult;
    erhai_i32_t out_min;
    erhai_i32_t out_max;
    erhai_u32_t num_threads;
    erhai_u32_t flags;
} erhai_ml_conv_pw1x1_params_t;

typedef struct {
    erhai_u64_t dsp_cycles;
    erhai_u64_t dsp_hw_ticks;
    erhai_u32_t used_hvx;
    erhai_u32_t threads_used;
    erhai_u32_t used_hmx;
    erhai_u32_t hmx_tiles;
} erhai_ml_stats_t;

static inline erhai_u32_t erhai_ml_croton_idx_hf(erhai_u32_t r, erhai_u32_t c)
{
    return 32u * (r & ~1u) + 2u * c + (r & 1u);
}

static inline erhai_u32_t erhai_ml_conv3x3_hmx_weight_bytes(erhai_u32_t Cin, erhai_u32_t Cout)
{
    erhai_u32_t nt_cnt = (Cout + 31u) >> 5;
    if (Cin <= 3u) {
        return nt_cnt * 2048u;
    }
    erhai_u32_t ct_cnt = (Cin + 31u) >> 5;
    return nt_cnt * 9u * ct_cnt * 2048u;
}

static inline void erhai_ml_pack_conv3x3_hmx_weights(erhai_u16_t *dst_croton,
                                                     const erhai_u16_t *src_oihw,
                                                     erhai_u32_t Cin,
                                                     erhai_u32_t Cout)
{
    erhai_u32_t nt_cnt = (Cout + 31u) >> 5;
    if (Cin <= 3u) {
        for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
            erhai_u16_t *tile = dst_croton + (erhai_uptr_t)nt * 1024u;
            for (erhai_u32_t i = 0u; i < 1024u; ++i) tile[i] = 0u;
            for (erhai_u32_t ci = 0u; ci < Cin; ++ci) {
                for (erhai_u32_t tap = 0u; tap < 9u; ++tap) {
                    erhai_u32_t k = ci * 9u + tap;
                    for (erhai_u32_t n = 0u; n < 32u; ++n) {
                        erhai_u32_t co = nt * 32u + n;
                        if (co >= Cout) break;
                        tile[erhai_ml_croton_idx_hf(k, n)] =
                            src_oihw[((erhai_uptr_t)co * Cin + ci) * 9u + tap];
                    }
                }
            }
        }
        return;
    }
    erhai_u32_t ct_cnt = (Cin + 31u) >> 5;
    for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
        for (erhai_u32_t tap = 0u; tap < 9u; ++tap) {
            for (erhai_u32_t ct = 0u; ct < ct_cnt; ++ct) {
                erhai_u16_t *tile = dst_croton +
                    (erhai_uptr_t)((nt * 9u + tap) * ct_cnt + ct) * 1024u;
                for (erhai_u32_t i = 0u; i < 1024u; ++i) tile[i] = 0u;
                for (erhai_u32_t k = 0u; k < 32u; ++k) {
                    erhai_u32_t ci = ct * 32u + k;
                    if (ci >= Cin) break;
                    for (erhai_u32_t n = 0u; n < 32u; ++n) {
                        erhai_u32_t co = nt * 32u + n;
                        if (co >= Cout) break;
                        tile[erhai_ml_croton_idx_hf(k, n)] =
                            src_oihw[((erhai_uptr_t)co * Cin + ci) * 9u + tap];
                    }
                }
            }
        }
    }
}

static inline erhai_u32_t erhai_ml_linear_hmx_weight_bytes(erhai_u32_t K, erhai_u32_t N)
{
    erhai_u32_t kt_cnt = (K + 31u) >> 5;
    erhai_u32_t nt_cnt = (N + 31u) >> 5;
    return nt_cnt * kt_cnt * 2048u;
}

static inline void erhai_ml_pack_linear_hmx_weights(erhai_u16_t *dst_croton,
                                                    const erhai_u16_t *src_nk,
                                                    erhai_u32_t K,
                                                    erhai_u32_t N)
{
    erhai_u32_t kt_cnt = (K + 31u) >> 5;
    erhai_u32_t nt_cnt = (N + 31u) >> 5;
    for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
        for (erhai_u32_t kt = 0u; kt < kt_cnt; ++kt) {
            erhai_u16_t *tile = dst_croton + (erhai_uptr_t)(nt * kt_cnt + kt) * 1024u;
            for (erhai_u32_t i = 0u; i < 1024u; ++i) tile[i] = 0u;
            for (erhai_u32_t k = 0u; k < 32u; ++k) {
                erhai_u32_t ki = kt * 32u + k;
                if (ki >= K) break;
                for (erhai_u32_t n = 0u; n < 32u; ++n) {
                    erhai_u32_t ni = nt * 32u + n;
                    if (ni >= N) break;
                    tile[erhai_ml_croton_idx_hf(k, n)] = src_nk[(erhai_uptr_t)ni * K + ki];
                }
            }
        }
    }
}

static inline erhai_i8_t erhai_ml_requant_i32_to_i8(erhai_i32_t acc, erhai_i32_t mult,
                                                    erhai_u32_t shift,
                                                    erhai_i32_t out_min, erhai_i32_t out_max)
{
    erhai_i64_t prod = (erhai_i64_t)acc * (erhai_i64_t)mult;
    if (shift > 0u && shift < 63u) {
        erhai_i64_t round = (erhai_i64_t)1 << (shift - 1u);
        prod = (prod + round) >> shift;
    }
    if (prod < (erhai_i64_t)out_min) prod = (erhai_i64_t)out_min;
    if (prod > (erhai_i64_t)out_max) prod = (erhai_i64_t)out_max;
    return (erhai_i8_t)prod;
}

static inline erhai_u32_t erhai_ml_make_sc(erhai_u32_t method, erhai_u32_t inbufs, erhai_u32_t outbufs)
{
    return ((method & 0xffu) << 24) | ((inbufs & 0xffu) << 16) | ((outbufs & 0xffu) << 8);
}

/* ============================================================================
 * General FP16 Vision DAG Execution ABI (ERHAI_ML_METHOD_VISION_F16_EXEC)
 * Supports MobileNetV2 (64+ ops), U-Net/FPN segmentation, and Core ML Vision
 * MLProgram graphs using HMX 32x32 FP16 + 6xHVX 128B + 8 MiB VTCM.
 * ============================================================================ */

#define ERHAI_ML_VIS_MAX_TENSORS 16u
#define ERHAI_ML_VIS_MAX_OPS     128u
#define ERHAI_ML_VIS_SLOT_NONE   0xFFFFFFFFu

enum {
    ERHAI_ML_VIS_ACT_NONE      = 0u,
    ERHAI_ML_VIS_ACT_RELU      = 1u, /* max(0, x) */
    ERHAI_ML_VIS_ACT_RELU6     = 2u, /* clamp(x, 0, 6) */
    ERHAI_ML_VIS_ACT_SIGMOID   = 3u, /* 1 / (1 + exp(-x)) */
    ERHAI_ML_VIS_ACT_SILU      = 4u, /* x * sigmoid(x) */
    ERHAI_ML_VIS_ACT_HARDSWISH = 5u, /* x * clamp(x + 3, 0, 6) / 6 */
    ERHAI_ML_VIS_ACT_CLIP      = 6u, /* clamp(x, clip_min, clip_max) */
};

enum {
    ERHAI_ML_VIS_OP_CONV3X3          = 1u,  /* 3x3 regular conv (s=1/2), HMX 32x32 FP16 */
    ERHAI_ML_VIS_OP_PW1X1            = 2u,  /* 1x1 pointwise conv, HMX 32x32 FP16 */
    ERHAI_ML_VIS_OP_DW3X3            = 3u,  /* 3x3 depthwise conv (s=1/2), 6xHVX 128B */
    ERHAI_ML_VIS_OP_ADD              = 4u,  /* elementwise in0 + in1 (residual skip or broadcast) */
    ERHAI_ML_VIS_OP_MUL              = 5u,  /* elementwise in0 * in1 */
    ERHAI_ML_VIS_OP_SUB              = 6u,  /* elementwise in0 - in1 */
    ERHAI_ML_VIS_OP_ACT              = 7u,  /* standalone activation */
    ERHAI_ML_VIS_OP_GAP              = 8u,  /* GlobalAvgPool [H, W, C] -> [1, 1, C] */
    ERHAI_ML_VIS_OP_AVGPOOL          = 9u,  /* 2D AvgPool */
    ERHAI_ML_VIS_OP_MAXPOOL          = 10u, /* 2D MaxPool */
    ERHAI_ML_VIS_OP_LINEAR           = 11u, /* [M, K] -> [M, N] FP16 */
    ERHAI_ML_VIS_OP_SOFTMAX          = 12u, /* Softmax along C */
    ERHAI_ML_VIS_OP_UPSAMPLE_NEAREST = 13u, /* Nearest-neighbor spatial upsample */
    ERHAI_ML_VIS_OP_RESIZE_BILINEAR  = 14u, /* Bilinear spatial resize */
    ERHAI_ML_VIS_OP_CONCAT_C         = 15u, /* Channel-axis concat [in0, in1] */
};

typedef struct {
    erhai_u32_t op;
    erhai_u32_t in0;
    erhai_u32_t in1;       /* ERHAI_ML_VIS_SLOT_NONE if unused */
    erhai_u32_t out;
    erhai_u32_t in_H;
    erhai_u32_t in_W;
    erhai_u32_t in_C;      /* in0 channels */
    erhai_u32_t out_H;
    erhai_u32_t out_W;
    erhai_u32_t out_C;     /* output channels */
    erhai_u32_t kH;        /* kernel H or upsample scale H */
    erhai_u32_t kW;        /* kernel W or upsample scale W */
    erhai_u32_t stride_h;
    erhai_u32_t stride_w;
    erhai_u32_t pad_top;
    erhai_u32_t pad_left;
    erhai_u32_t act;       /* ERHAI_ML_VIS_ACT_* */
    erhai_u32_t has_bias;
    erhai_u32_t w_off;     /* raw FP16 weights offset (OIHW for conv/linear, [9, C_pad32] for dw3x3) */
    erhai_u32_t b_off;     /* FP16 bias[out_C] offset */
    erhai_u32_t w_hmx_off; /* pre-packed HMX 32x32 Croton tiles offset (0 = none) */
    float       clip_min;
    float       clip_max;
    erhai_u32_t aux;       /* concat: in1_C; bilinear: align_corners; add/mul/sub: in1_is_1x1_c */
} erhai_ml_vis_op_t;

typedef struct {
    erhai_u32_t num_ops;
    erhai_u32_t num_slots;
    erhai_u32_t in_slot;
    erhai_u32_t out_slot;
    erhai_u32_t in_H;
    erhai_u32_t in_W;
    erhai_u32_t in_C;
    erhai_u32_t in_is_nchw;
    erhai_u32_t out_H;
    erhai_u32_t out_W;
    erhai_u32_t out_C;
    erhai_u32_t out_is_nchw;
    erhai_u32_t in_row_stride_elems;
    erhai_u32_t in_plane_stride_elems;
    erhai_u32_t out_row_stride_elems;
    erhai_u32_t out_plane_stride_elems;
    erhai_u32_t num_threads;
    erhai_u32_t flags;
    erhai_u32_t slot_elems[ERHAI_ML_VIS_MAX_TENSORS]; /* max H * W * C_pad32 per slot */
    erhai_ml_vis_op_t ops[ERHAI_ML_VIS_MAX_OPS];
} erhai_ml_vis_plan_t;

/* Pack depthwise 3x3 OIHW [C, 1, 3, 3] FP16 weights into [9, C_pad32] FP16 for 6xHVX */
static inline erhai_u32_t erhai_ml_dw3x3_packed_bytes(erhai_u32_t C)
{
    erhai_u32_t c_pad = (C + 31u) & ~31u;
    return 9u * c_pad * 2u;
}

static inline void erhai_ml_pack_dw3x3_weights(erhai_u16_t *dst_9_cpad,
                                               const erhai_u16_t *src_c9,
                                               erhai_u32_t C)
{
    erhai_u32_t c_pad = (C + 31u) & ~31u;
    for (erhai_u32_t i = 0u; i < 9u * c_pad; ++i) dst_9_cpad[i] = 0u;
    for (erhai_u32_t c = 0u; c < C; ++c) {
        for (erhai_u32_t tap = 0u; tap < 9u; ++tap) {
            dst_9_cpad[(erhai_uptr_t)tap * c_pad + c] = src_c9[(erhai_uptr_t)c * 9u + tap];
        }
    }
}

