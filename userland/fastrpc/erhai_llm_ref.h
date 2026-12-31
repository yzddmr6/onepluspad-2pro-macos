/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room ARM64 CPU (NEON/+dotprod) and scalar reference implementations
 * for N2-3 quantized Transformer (Q4_0 / Q8_0 / I8) verification and
 * CPU vs CDSP benchmarking.
 */
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "erhai_llm_abi.h"

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

static inline uint32_t erhai_llm_xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static inline float erhai_llm_rand_f32(uint32_t *state, float scale) {
    uint32_t r = erhai_llm_xorshift32(state);
    float u = (float)(r & 0xFFFFu) * (1.0f / 32768.0f) - 1.0f;
    return u * scale;
}

static inline void erhai_llm_quantize_q8_0(const float *src, erhai_block_q8_0_t *dst, uint32_t K) {
    uint32_t nb = K / ERHAI_QK8_0;
    for (uint32_t b = 0; b < nb; ++b) {
        const float *x = src + b * ERHAI_QK8_0;
        float amax = 0.0f;
        for (uint32_t i = 0; i < ERHAI_QK8_0; ++i) {
            float a = fabsf(x[i]);
            if (a > amax) amax = a;
        }
        float d = amax / 127.0f;
        float id = (d > 0.0f) ? (127.0f / amax) : 0.0f;
        dst[b].d = erhai_fp32_to_fp16(d);
        for (uint32_t i = 0; i < ERHAI_QK8_0; ++i) {
            float v = x[i] * id;
            int32_t q = (int32_t)(v >= 0.0f ? (v + 0.5f) : (v - 0.5f));
            if (q > 127) q = 127;
            if (q < -127) q = -127;
            dst[b].qs[i] = (int8_t)q;
        }
    }
}

static inline void erhai_llm_quantize_q4_0(const float *src, erhai_block_q4_0_t *dst, uint32_t K) {
    uint32_t nb = K / ERHAI_QK4_0;
    for (uint32_t b = 0; b < nb; ++b) {
        const float *x = src + b * ERHAI_QK4_0;
        float amax = 0.0f;
        float max_v = 0.0f;
        for (uint32_t i = 0; i < ERHAI_QK4_0; ++i) {
            float a = fabsf(x[i]);
            if (a > amax) {
                amax = a;
                max_v = x[i];
            }
        }
        float d = max_v / -8.0f;
        float id = (d != 0.0f) ? (1.0f / d) : 0.0f;
        dst[b].d = erhai_fp32_to_fp16(d);
        for (uint32_t i = 0; i < 16u; ++i) {
            float v0 = x[i] * id;
            float v1 = x[i + 16u] * id;
            int32_t q0 = (int32_t)(v0 + 8.5f);
            int32_t q1 = (int32_t)(v1 + 8.5f);
            if (q0 < 0) q0 = 0;
            if (q0 > 15) q0 = 15;
            if (q1 < 0) q1 = 0;
            if (q1 > 15) q1 = 15;
            dst[b].qs[i] = (uint8_t)((q0 & 0x0F) | ((q1 & 0x0F) << 4));
        }
    }
}

/*
 * Planar HVX-friendly layout (identical total byte size per row as GGML):
 *   Q4_0 row (K elements, nb = K/32):
 *     [0 .. K/2 - 1]           : uint8_t qs[nb * 16] (contiguous for 128B HVX vmemu)
 *     [K/2 .. K/2 + nb*2 - 1]  : uint16_t d[nb]      (fp16 per-block scales)
 *   Q8_0 row (K elements, nb = K/32):
 *     [0 .. K - 1]             : int8_t qs[nb * 32]  (contiguous for 128B HVX vmemu)
 *     [K .. K + nb*2 - 1]      : uint16_t d[nb]      (fp16 per-block scales)
 */
static inline void erhai_llm_repack_q4_0_ggml_to_planar(const void *src_ggml,
                                                        uint8_t *dst_planar,
                                                        uint32_t N, uint32_t K) {
    uint32_t nb = K / ERHAI_QK4_0;
    size_t qs_bytes = (size_t)nb * 16u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    const erhai_block_q4_0_t *src = (const erhai_block_q4_0_t *)src_ggml;
    for (uint32_t r = 0; r < N; ++r) {
        uint8_t *row_qs = dst_planar + (size_t)r * row_bytes;
        uint16_t *row_d = (uint16_t *)(row_qs + qs_bytes);
        for (uint32_t b = 0; b < nb; ++b) {
            const erhai_block_q4_0_t *blk = &src[(size_t)r * nb + b];
            memcpy(row_qs + (size_t)b * 16u, blk->qs, 16u);
            row_d[b] = blk->d;
        }
    }
}

static inline void erhai_llm_repack_q8_0_ggml_to_planar(const void *src_ggml,
                                                        uint8_t *dst_planar,
                                                        uint32_t N, uint32_t K) {
    uint32_t nb = K / ERHAI_QK8_0;
    size_t qs_bytes = (size_t)nb * 32u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    const erhai_block_q8_0_t *src = (const erhai_block_q8_0_t *)src_ggml;
    for (uint32_t r = 0; r < N; ++r) {
        int8_t *row_qs = (int8_t *)(dst_planar + (size_t)r * row_bytes);
        uint16_t *row_d = (uint16_t *)((uint8_t *)row_qs + qs_bytes);
        for (uint32_t b = 0; b < nb; ++b) {
            const erhai_block_q8_0_t *blk = &src[(size_t)r * nb + b];
            memcpy(row_qs + (size_t)b * 32u, blk->qs, 32u);
            row_d[b] = blk->d;
        }
    }
}

/*
 * V128_4ROW HVX 128B interleaved layout (zero byte overhead vs Planar/GGML):
 * Requires N % 4 == 0 and K % 1024 == 0 (nb = K / 32 is a multiple of 32).
 * Each 4-row group (r0..r3) is partitioned into (nb / 32) super-chunks:
 *   Q4_0 super-chunk (2304 B = 18 * 128B vectors):
 *     [0..255]    : fp16 d[4][32]  (r0: 64B, r1: 64B, r2: 64B, r3: 64B)
 *     [256..2303] : 4 groups g=0..3 of 4x128B qs:
 *                   [r0_qs_g(128B), r1_qs_g(128B), r2_qs_g(128B), r3_qs_g(128B)]
 *   Q8_0 super-chunk (4352 B = 34 * 128B vectors):
 *     [0..255]    : fp16 d[4][32]  (r0: 64B, r1: 64B, r2: 64B, r3: 64B)
 *     [256..4351] : 8 groups g=0..7 of 4x128B qs:
 *                   [r0_qs_g(128B), r1_qs_g(128B), r2_qs_g(128B), r3_qs_g(128B)]
 */
static inline void erhai_llm_repack_q4_0_planar_to_v128(const uint8_t *src_planar,
                                                        uint8_t *dst_v128,
                                                        uint32_t N, uint32_t K) {
    uint32_t nb = K / ERHAI_QK4_0;
    size_t qs_bytes = (size_t)nb * 16u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    uint8_t *out = dst_v128;
    for (uint32_t r = 0; r < N; r += 4u) {
        for (uint32_t b = 0; b < nb; b += 32u) {
            /* 4 rows x 32 fp16 scales = 256 B */
            for (uint32_t rr = 0; rr < 4u; ++rr) {
                const uint8_t *row_qs = src_planar + (size_t)(r + rr) * row_bytes;
                const uint16_t *row_d = (const uint16_t *)(row_qs + qs_bytes);
                memcpy(out, row_d + b, 64u);
                out += 64u;
            }
            /* 4 groups x 4 rows x 128 B qs = 2048 B */
            for (uint32_t g = 0; g < 4u; ++g) {
                size_t boff = (size_t)(b + g * 8u) * 16u;
                for (uint32_t rr = 0; rr < 4u; ++rr) {
                    const uint8_t *row_qs = src_planar + (size_t)(r + rr) * row_bytes;
                    memcpy(out, row_qs + boff, 128u);
                    out += 128u;
                }
            }
        }
    }
}

static inline void erhai_llm_repack_q8_0_planar_to_v128(const uint8_t *src_planar,
                                                        uint8_t *dst_v128,
                                                        uint32_t N, uint32_t K) {
    uint32_t nb = K / ERHAI_QK8_0;
    size_t qs_bytes = (size_t)nb * 32u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    uint8_t *out = dst_v128;
    for (uint32_t r = 0; r < N; r += 4u) {
        for (uint32_t b = 0; b < nb; b += 32u) {
            /* 4 rows x 32 fp16 scales = 256 B */
            for (uint32_t rr = 0; rr < 4u; ++rr) {
                const uint8_t *row_qs = src_planar + (size_t)(r + rr) * row_bytes;
                const uint16_t *row_d = (const uint16_t *)(row_qs + qs_bytes);
                memcpy(out, row_d + b, 64u);
                out += 64u;
            }
            /* 8 groups x 4 rows x 128 B qs = 4096 B */
            for (uint32_t g = 0; g < 8u; ++g) {
                size_t boff = (size_t)(b + g * 4u) * 32u;
                for (uint32_t rr = 0; rr < 4u; ++rr) {
                    const uint8_t *row_qs = src_planar + (size_t)(r + rr) * row_bytes;
                    memcpy(out, row_qs + boff, 128u);
                    out += 128u;
                }
            }
        }
    }
}

/*
 * Q4_128 (128-elem super-block) Planar -> V128_4ROW repacking:
 *   Planar row (nb128 = K/128): [qs: nb128*64 B][d: nb128*2 B] (66 B / 128 elem = 4.125 bpw)
 *   V128_4ROW super-chunk (4 rows x 1024 elem = 2176 B = 17 * 128B HVX vectors):
 *     [0..63]     : fp16 d[4][8] (r0: 16B, r1: 16B, r2: 16B, r3: 16B)
 *     [64..127]   : zero padding (aligns qs to 128B HVX boundary; 1x fp16->f32 decode!)
 *     [128..2175] : 4 groups g=0..3 of 4x128B qs (identical nibble layout to Q4_0 V128)
 */
static inline void erhai_llm_quantize_q4_128_planar(const float *src,
                                                    uint8_t *dst_row, uint32_t K) {
    uint32_t nb128 = K / ERHAI_QK4_128;
    size_t qs_bytes = (size_t)nb128 * 64u;
    uint16_t *row_d = (uint16_t *)(dst_row + qs_bytes);
    for (uint32_t sb = 0; sb < nb128; ++sb) {
        const float *x = src + (size_t)sb * ERHAI_QK4_128;
        float amax = 0.0f, max_v = 0.0f;
        for (uint32_t i = 0; i < ERHAI_QK4_128; ++i) {
            float a = fabsf(x[i]);
            if (a > amax) { amax = a; max_v = x[i]; }
        }
        float d = max_v / -8.0f;
        float id = (d != 0.0f) ? (1.0f / d) : 0.0f;
        row_d[sb] = erhai_fp32_to_fp16(d);
        uint8_t *qs = dst_row + (size_t)sb * 64u;
        for (uint32_t sub = 0; sub < 4u; ++sub) {
            const float *xs = x + (size_t)sub * 32u;
            uint8_t *q = qs + (size_t)sub * 16u;
            for (uint32_t i = 0; i < 16u; ++i) {
                int32_t q0 = (int32_t)(xs[i] * id + 8.5f);
                int32_t q1 = (int32_t)(xs[i + 16u] * id + 8.5f);
                if (q0 < 0) q0 = 0; else if (q0 > 15) q0 = 15;
                if (q1 < 0) q1 = 0; else if (q1 > 15) q1 = 15;
                q[i] = (uint8_t)((q0 & 0x0F) | ((q1 & 0x0F) << 4));
            }
        }
    }
}

static inline void erhai_llm_repack_q4_128_planar_to_v128(const uint8_t *src_planar,
                                                          uint8_t *dst_v128,
                                                          uint32_t N, uint32_t K) {
    uint32_t nb128 = K / ERHAI_QK4_128;
    size_t qs_bytes = (size_t)nb128 * 64u;
    size_t row_bytes = qs_bytes + (size_t)nb128 * sizeof(uint16_t);
    uint8_t *out = dst_v128;
    for (uint32_t r = 0; r < N; r += 4u) {
        for (uint32_t sb = 0; sb < nb128; sb += 8u) {
            /* 4 rows x 8 fp16 scales = 64 B + 64 B zero pad = 128 B */
            for (uint32_t rr = 0; rr < 4u; ++rr) {
                const uint8_t *row_qs = src_planar + (size_t)(r + rr) * row_bytes;
                const uint16_t *row_d = (const uint16_t *)(row_qs + qs_bytes);
                memcpy(out, row_d + sb, 16u);
                out += 16u;
            }
            memset(out, 0, 64u);
            out += 64u;
            /* 4 groups x 4 rows x 128 B qs = 2048 B */
            for (uint32_t g = 0; g < 4u; ++g) {
                size_t boff = (size_t)(sb + g * 2u) * 64u;
                for (uint32_t rr = 0; rr < 4u; ++rr) {
                    const uint8_t *row_qs = src_planar + (size_t)(r + rr) * row_bytes;
                    memcpy(out, row_qs + boff, 128u);
                    out += 128u;
                }
            }
        }
    }
}

static inline void erhai_llm_fill_q4_128_matrix(uint8_t *dst, uint32_t N, uint32_t K,
                                                uint32_t *seed, float scale) {
    uint32_t nb128 = K / ERHAI_QK4_128;
    size_t qs_bytes = (size_t)nb128 * 64u;
    size_t row_bytes = qs_bytes + (size_t)nb128 * sizeof(uint16_t);
    uint16_t d_base = erhai_fp32_to_fp16(scale);
    for (uint32_t r = 0; r < N; ++r) {
        uint8_t *row_qs = dst + (size_t)r * row_bytes;
        uint16_t *row_d = (uint16_t *)(row_qs + qs_bytes);
        for (uint32_t sb = 0; sb < nb128; ++sb) {
            uint32_t h = erhai_llm_xorshift32(seed);
            float sf = scale * (0.75f + 0.5f * (float)(h & 0xFFu) * (1.0f / 255.0f));
            row_d[sb] = (r == 0 && sb == 0) ? d_base : erhai_fp32_to_fp16(sf);
            uint8_t *q = row_qs + (size_t)sb * 64u;
            for (uint32_t i = 0; i < 64u; i += 4u) {
                uint32_t w = erhai_llm_xorshift32(seed);
                q[i + 0u] = (uint8_t)(w & 0xFFu);
                q[i + 1u] = (uint8_t)((w >> 8) & 0xFFu);
                q[i + 2u] = (uint8_t)((w >> 16) & 0xFFu);
                q[i + 3u] = (uint8_t)((w >> 24) & 0xFFu);
            }
        }
    }
}

static inline void erhai_llm_fill_q4_0_matrix(uint8_t *dst, uint32_t N, uint32_t K,
                                              uint32_t *seed, float scale) {
    uint32_t nb = K / ERHAI_QK4_0;
    size_t qs_bytes = (size_t)nb * 16u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    uint16_t d_base = erhai_fp32_to_fp16(scale);
    for (uint32_t r = 0; r < N; ++r) {
        uint8_t *row_qs = dst + (size_t)r * row_bytes;
        uint16_t *row_d = (uint16_t *)(row_qs + qs_bytes);
        for (uint32_t b = 0; b < nb; ++b) {
            uint32_t h = erhai_llm_xorshift32(seed);
            float sf = scale * (0.75f + 0.5f * (float)(h & 0xFFu) * (1.0f / 255.0f));
            row_d[b] = (r == 0 && b == 0) ? d_base : erhai_fp32_to_fp16(sf);
            uint8_t *q = row_qs + (size_t)b * 16u;
            for (uint32_t i = 0; i < 16u; i += 4u) {
                uint32_t w = erhai_llm_xorshift32(seed);
                q[i + 0u] = (uint8_t)(w & 0xFFu);
                q[i + 1u] = (uint8_t)((w >> 8) & 0xFFu);
                q[i + 2u] = (uint8_t)((w >> 16) & 0xFFu);
                q[i + 3u] = (uint8_t)((w >> 24) & 0xFFu);
            }
        }
    }
}

static inline void erhai_llm_fill_q8_0_matrix(uint8_t *dst, uint32_t N, uint32_t K,
                                              uint32_t *seed, float scale) {
    uint32_t nb = K / ERHAI_QK8_0;
    size_t qs_bytes = (size_t)nb * 32u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    for (uint32_t r = 0; r < N; ++r) {
        int8_t *row_qs = (int8_t *)(dst + (size_t)r * row_bytes);
        uint16_t *row_d = (uint16_t *)((uint8_t *)row_qs + qs_bytes);
        for (uint32_t b = 0; b < nb; ++b) {
            uint32_t h = erhai_llm_xorshift32(seed);
            float sf = scale * (0.75f + 0.5f * (float)(h & 0xFFu) * (1.0f / 255.0f));
            row_d[b] = erhai_fp32_to_fp16(sf);
            int8_t *q = row_qs + (size_t)b * 32u;
            for (uint32_t i = 0; i < 32u; i += 4u) {
                uint32_t w = erhai_llm_xorshift32(seed);
                q[i + 0u] = (int8_t)(w & 0xFFu);
                q[i + 1u] = (int8_t)((w >> 8) & 0xFFu);
                q[i + 2u] = (int8_t)((w >> 16) & 0xFFu);
                q[i + 3u] = (int8_t)((w >> 24) & 0xFFu);
            }
        }
    }
}

static inline void erhai_llm_precompute_rope(float *cos_tab, float *sin_tab,
                                             uint32_t max_seq, uint32_t head_dim,
                                             float theta) {
    uint32_t half = head_dim / 2u;
    for (uint32_t p = 0; p < max_seq; ++p) {
        for (uint32_t i = 0; i < half; ++i) {
            double freq = 1.0 / pow((double)theta, (double)(2u * i) / (double)head_dim);
            double ang = (double)p * freq;
            cos_tab[p * half + i] = (float)cos(ang);
            sin_tab[p * half + i] = (float)sin(ang);
        }
    }
}

/* CPU GEMV: Planar Q4_0 x fp32 (NEON/+dotprod accelerated when available) */
static inline void erhai_llm_ref_gemv_q4_0(const void *W_raw, const float *x,
                                           float *y, uint32_t N, uint32_t K) {
    uint32_t nb = K / ERHAI_QK4_0;
    size_t qs_bytes = (size_t)nb * 16u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    const uint8_t *W = (const uint8_t *)W_raw;
    erhai_block_q8_0_t *xq = (erhai_block_q8_0_t *)malloc((size_t)nb * sizeof(erhai_block_q8_0_t));
    if (!xq) return;
    erhai_llm_quantize_q8_0(x, xq, K);

#if defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD)
    const int8x16_t v8 = vdupq_n_s8(8);
    const uint8x16_t vmask = vdupq_n_u8(0x0Fu);
#endif
    for (uint32_t r = 0; r < N; ++r) {
        const uint8_t *row_qs = W + (size_t)r * row_bytes;
        const uint16_t *row_d = (const uint16_t *)(row_qs + qs_bytes);
        float sum = 0.0f;
        for (uint32_t b = 0; b < nb; ++b) {
            float dw = erhai_fp16_to_fp32(row_d[b]);
            float dx = erhai_fp16_to_fp32(xq[b].d);
            const uint8_t *q = row_qs + (size_t)b * 16u;
#if defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD)
            uint8x16_t packed = vld1q_u8(q);
            int8x16_t lo = vsubq_s8(vreinterpretq_s8_u8(vandq_u8(packed, vmask)), v8);
            int8x16_t hi = vsubq_s8(vreinterpretq_s8_u8(vshrq_n_u8(packed, 4)), v8);
            int8x16_t x0 = vld1q_s8(xq[b].qs);
            int8x16_t x1 = vld1q_s8(xq[b].qs + 16);
            int32x4_t acc = vdotq_s32(vdupq_n_s32(0), lo, x0);
            acc = vdotq_s32(acc, hi, x1);
            int32_t isum = vaddvq_s32(acc);
            sum += (float)isum * (dw * dx);
#else
            int32_t isum = 0;
            for (uint32_t i = 0; i < 16u; ++i) {
                uint8_t byte = q[i];
                int32_t q0 = (int32_t)(byte & 0x0Fu) - 8;
                int32_t q1 = (int32_t)(byte >> 4) - 8;
                isum += q0 * (int32_t)xq[b].qs[i] + q1 * (int32_t)xq[b].qs[i + 16u];
            }
            sum += (float)isum * (dw * dx);
#endif
        }
        y[r] = sum;
    }
    free(xq);
}

/* CPU GEMV: Planar Q8_0 x fp32 (NEON/+dotprod accelerated when available) */
static inline void erhai_llm_ref_gemv_q8_0(const void *W_raw, const float *x,
                                           float *y, uint32_t N, uint32_t K) {
    uint32_t nb = K / ERHAI_QK8_0;
    size_t qs_bytes = (size_t)nb * 32u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    const uint8_t *W = (const uint8_t *)W_raw;
    erhai_block_q8_0_t *xq = (erhai_block_q8_0_t *)malloc((size_t)nb * sizeof(erhai_block_q8_0_t));
    if (!xq) return;
    erhai_llm_quantize_q8_0(x, xq, K);

    for (uint32_t r = 0; r < N; ++r) {
        const int8_t *row_qs = (const int8_t *)(W + (size_t)r * row_bytes);
        const uint16_t *row_d = (const uint16_t *)((const uint8_t *)row_qs + qs_bytes);
        float sum = 0.0f;
        for (uint32_t b = 0; b < nb; ++b) {
            float dw = erhai_fp16_to_fp32(row_d[b]);
            float dx = erhai_fp16_to_fp32(xq[b].d);
            const int8_t *q = row_qs + (size_t)b * 32u;
#if defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD)
            int8x16_t w0 = vld1q_s8(q);
            int8x16_t w1 = vld1q_s8(q + 16);
            int8x16_t x0 = vld1q_s8(xq[b].qs);
            int8x16_t x1 = vld1q_s8(xq[b].qs + 16);
            int32x4_t acc = vdotq_s32(vdupq_n_s32(0), w0, x0);
            acc = vdotq_s32(acc, w1, x1);
            int32_t isum = vaddvq_s32(acc);
            sum += (float)isum * (dw * dx);
#else
            int32_t isum = 0;
            for (uint32_t i = 0; i < 32u; ++i) {
                isum += (int32_t)q[i] * (int32_t)xq[b].qs[i];
            }
            sum += (float)isum * (dw * dx);
#endif
        }
        y[r] = sum;
    }
    free(xq);
}

static inline void erhai_llm_ref_gemv_i8(const int8_t *W, const int8_t *x,
                                         int32_t *y, uint32_t N, uint32_t K) {
    for (uint32_t r = 0; r < N; ++r) {
        const int8_t *wrow = W + (size_t)r * K;
#if defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD)
        int32x4_t acc = vdupq_n_s32(0);
        uint32_t k = 0;
        for (; k + 16u <= K; k += 16u) {
            acc = vdotq_s32(acc, vld1q_s8(wrow + k), vld1q_s8(x + k));
        }
        int32_t sum = vaddvq_s32(acc);
        for (; k < K; ++k) sum += (int32_t)wrow[k] * (int32_t)x[k];
        y[r] = sum;
#else
        int32_t sum = 0;
        for (uint32_t k = 0; k < K; ++k) sum += (int32_t)wrow[k] * (int32_t)x[k];
        y[r] = sum;
#endif
    }
}

/* CPU GEMV: Planar Q4_128 x fp32 (NEON/+dotprod accelerated when available) */
static inline void erhai_llm_ref_gemv_q4_128(const void *W_raw, const float *x,
                                             float *y, uint32_t N, uint32_t K) {
    uint32_t nb32 = K / ERHAI_QK4_0;
    uint32_t nb128 = K / ERHAI_QK4_128;
    size_t qs_bytes = (size_t)nb128 * 64u;
    size_t row_bytes = qs_bytes + (size_t)nb128 * sizeof(uint16_t);
    const uint8_t *W = (const uint8_t *)W_raw;
    erhai_block_q8_0_t *xq = (erhai_block_q8_0_t *)malloc((size_t)nb32 * sizeof(erhai_block_q8_0_t));
    if (!xq) return;
    erhai_llm_quantize_q8_0(x, xq, K);

#if defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD)
    const int8x16_t v8 = vdupq_n_s8(8);
    const uint8x16_t vmask = vdupq_n_u8(0x0Fu);
#endif
    for (uint32_t r = 0; r < N; ++r) {
        const uint8_t *row_qs = W + (size_t)r * row_bytes;
        const uint16_t *row_d = (const uint16_t *)(row_qs + qs_bytes);
        float sum = 0.0f;
        for (uint32_t b = 0; b < nb32; ++b) {
            float dw = erhai_fp16_to_fp32(row_d[b >> 2]);
            float dx = erhai_fp16_to_fp32(xq[b].d);
            const uint8_t *q = row_qs + (size_t)b * 16u;
#if defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD)
            uint8x16_t packed = vld1q_u8(q);
            int8x16_t lo = vsubq_s8(vreinterpretq_s8_u8(vandq_u8(packed, vmask)), v8);
            int8x16_t hi = vsubq_s8(vreinterpretq_s8_u8(vshrq_n_u8(packed, 4)), v8);
            int8x16_t x0 = vld1q_s8(xq[b].qs);
            int8x16_t x1 = vld1q_s8(xq[b].qs + 16);
            int32x4_t acc = vdotq_s32(vdupq_n_s32(0), lo, x0);
            acc = vdotq_s32(acc, hi, x1);
            int32_t isum = vaddvq_s32(acc);
            sum += (float)isum * (dw * dx);
#else
            int32_t isum = 0;
            for (uint32_t i = 0; i < 16u; ++i) {
                uint8_t byte = q[i];
                int32_t q0 = (int32_t)(byte & 0x0Fu) - 8;
                int32_t q1 = (int32_t)(byte >> 4) - 8;
                isum += q0 * (int32_t)xq[b].qs[i] + q1 * (int32_t)xq[b].qs[i + 16u];
            }
            sum += (float)isum * (dw * dx);
#endif
        }
        y[r] = sum;
    }
    free(xq);
}

/*
 * N6-4 2-bit LUT Palettization (512-elem group):
 *   Planar row (ng = K / 512):
 *     [0 .. ng*128 - 1]         : uint8_t idx[ng * 128]
 *       byte b in group g packs 4 elements:
 *         bits[1:0] -> elem (g*512 + b + 0)
 *         bits[3:2] -> elem (g*512 + b + 128)
 *         bits[5:4] -> elem (g*512 + b + 256)
 *         bits[7:6] -> elem (g*512 + b + 384)
 *     [ng*128 .. ng*136 - 1]    : uint16_t lut[ng * 4] (4 fp16 centroids per group)
 *
 *   V128_4ROW super-chunk (4 rows x 1024 elem = 1152 B = 9 x 128B HVX vectors):
 *     [0..63]     : fp16 lut[4 rows][2 groups][4 entries] (16 B per row, HMX Prefill)
 *     [64..95]    : pre-quantized int8 q_lut[4 rows][2 groups][4 entries] (HVX Decode)
 *     [96..127]   : fp32 scale[4 rows][2 groups] (HVX Decode)
 *     [128..1151] : 2 groups g=0..1 of 4 rows x 128B idx
 */
static inline void erhai_llm_quantize_lut_fp16_to_i8(const uint16_t *fp16_lut,
                                                     uint32_t count,
                                                     int8_t *q_out,
                                                     float *scale_out) {
    float vals[16];
    float am = 0.0f;
    for (uint32_t e = 0u; e < count; ++e) {
        vals[e] = erhai_fp16_to_fp32(fp16_lut[e]);
        float av = (vals[e] < 0.0f) ? -vals[e] : vals[e];
        if (av > am) am = av;
    }
    float inv = (am > 1e-30f) ? (127.0f / am) : 0.0f;
    *scale_out = am * (1.0f / 127.0f);
    for (uint32_t e = 0u; e < count; ++e) {
        float s = vals[e] * inv;
        int q = (int)(s >= 0.0f ? (s + 0.5f) : (s - 0.5f));
        if (q < -127) q = -127;
        if (q > 127)  q = 127;
        q_out[e] = (int8_t)q;
    }
}
static inline void erhai_llm_fill_lut2_matrix(uint8_t *dst, uint32_t N, uint32_t K,
                                              uint32_t *seed, float scale) {
    uint32_t ng = K / ERHAI_QK_LUT2;
    size_t idx_bytes = (size_t)ng * 128u;
    size_t row_bytes = idx_bytes + (size_t)ng * 4u * sizeof(uint16_t);
    static const float c4[4] = { -1.5f, -0.5f, 0.5f, 1.5f };
    for (uint32_t r = 0; r < N; ++r) {
        uint8_t *row_idx = dst + (size_t)r * row_bytes;
        uint16_t *row_lut = (uint16_t *)(row_idx + idx_bytes);
        for (uint32_t g = 0; g < ng; ++g) {
            uint32_t h = erhai_llm_xorshift32(seed);
            float sf = scale * (0.75f + 0.5f * (float)(h & 0xFFu) * (1.0f / 255.0f));
            for (uint32_t e = 0; e < 4u; ++e) {
                row_lut[g * 4u + e] = erhai_fp32_to_fp16(c4[e] * sf);
            }
            uint8_t *q = row_idx + (size_t)g * 128u;
            for (uint32_t i = 0; i < 128u; i += 4u) {
                uint32_t w = erhai_llm_xorshift32(seed);
                q[i + 0u] = (uint8_t)(w & 0xFFu);
                q[i + 1u] = (uint8_t)((w >> 8) & 0xFFu);
                q[i + 2u] = (uint8_t)((w >> 16) & 0xFFu);
                q[i + 3u] = (uint8_t)((w >> 24) & 0xFFu);
            }
        }
    }
}

static inline void erhai_llm_repack_lut2_planar_to_v128(const uint8_t *src_planar,
                                                        uint8_t *dst_v128,
                                                        uint32_t N, uint32_t K) {
    uint32_t ng = K / ERHAI_QK_LUT2;
    size_t idx_bytes = (size_t)ng * 128u;
    size_t row_bytes = idx_bytes + (size_t)ng * 4u * sizeof(uint16_t);
    uint8_t *out = dst_v128;
    for (uint32_t r = 0; r < N; r += 4u) {
        for (uint32_t g = 0; g < ng; g += 2u) {
            uint8_t *hdr = out;
            for (uint32_t rr = 0; rr < 4u; ++rr) {
                const uint8_t *row_idx = src_planar + (size_t)(r + rr) * row_bytes;
                const uint16_t *row_lut = (const uint16_t *)(row_idx + idx_bytes);
                memcpy(hdr + (size_t)rr * 16u, row_lut + (size_t)g * 4u, 16u);
                for (uint32_t sub = 0; sub < 2u; ++sub) {
                    uint32_t k = rr * 2u + sub;
                    float sc = 0.0f;
                    erhai_llm_quantize_lut_fp16_to_i8(
                        row_lut + (size_t)(g + sub) * 4u, 4u,
                        (int8_t *)(hdr + 64u + (size_t)k * 4u), &sc);
                    memcpy(hdr + 96u + (size_t)k * 4u, &sc, 4u);
                }
            }
            out += 128u;
            for (uint32_t sub = 0; sub < 2u; ++sub) {
                size_t ioff = (size_t)(g + sub) * 128u;
                for (uint32_t rr = 0; rr < 4u; ++rr) {
                    const uint8_t *row_idx = src_planar + (size_t)(r + rr) * row_bytes;
                    memcpy(out, row_idx + ioff, 128u);
                    out += 128u;
                }
            }
        }
    }
}

/*
 * N6-4 4-bit LUT Palettization (256-elem group):
 *   Planar row (ng = K / 256):
 *     [0 .. ng*128 - 1]         : uint8_t idx[ng * 128]
 *       byte b in group g packs 2 elements:
 *         bits[3:0] -> elem (g*256 + b + 0)
 *         bits[7:4] -> elem (g*256 + b + 128)
 *     [ng*128 .. ng*160 - 1]    : uint16_t lut[ng * 16] (16 fp16 centroids per group)
 *
 *   V128_4ROW super-chunk (4 rows x 1024 elem = 2560 B = 20 x 128B HVX vectors):
 *     [0..511]    : fp16 lut[4 rows][4 groups][16 entries] (128 B per row)
 *     [512..2559] : 4 groups g=0..3 of 4 rows x 128B idx
 */
static inline void erhai_llm_fill_lut4_matrix(uint8_t *dst, uint32_t N, uint32_t K,
                                              uint32_t *seed, float scale) {
    uint32_t ng = K / ERHAI_QK_LUT4;
    size_t idx_bytes = (size_t)ng * 128u;
    size_t row_bytes = idx_bytes + (size_t)ng * 16u * sizeof(uint16_t);
    for (uint32_t r = 0; r < N; ++r) {
        uint8_t *row_idx = dst + (size_t)r * row_bytes;
        uint16_t *row_lut = (uint16_t *)(row_idx + idx_bytes);
        for (uint32_t g = 0; g < ng; ++g) {
            uint32_t h = erhai_llm_xorshift32(seed);
            float sf = scale * (0.75f + 0.5f * (float)(h & 0xFFu) * (1.0f / 255.0f));
            for (uint32_t e = 0; e < 16u; ++e) {
                float v = ((float)e - 7.5f) * (2.0f / 7.5f) * sf;
                row_lut[g * 16u + e] = erhai_fp32_to_fp16(v);
            }
            uint8_t *q = row_idx + (size_t)g * 128u;
            for (uint32_t i = 0; i < 128u; i += 4u) {
                uint32_t w = erhai_llm_xorshift32(seed);
                q[i + 0u] = (uint8_t)(w & 0xFFu);
                q[i + 1u] = (uint8_t)((w >> 8) & 0xFFu);
                q[i + 2u] = (uint8_t)((w >> 16) & 0xFFu);
                q[i + 3u] = (uint8_t)((w >> 24) & 0xFFu);
            }
        }
    }
}

static inline void erhai_llm_repack_lut4_planar_to_v128(const uint8_t *src_planar,
                                                        uint8_t *dst_v128,
                                                        uint32_t N, uint32_t K) {
    uint32_t ng = K / ERHAI_QK_LUT4;
    size_t idx_bytes = (size_t)ng * 128u;
    size_t row_bytes = idx_bytes + (size_t)ng * 16u * sizeof(uint16_t);
    uint8_t *out = dst_v128;
    for (uint32_t r = 0; r < N; r += 4u) {
        for (uint32_t g = 0; g < ng; g += 4u) {
            for (uint32_t rr = 0; rr < 4u; ++rr) {
                const uint8_t *row_idx = src_planar + (size_t)(r + rr) * row_bytes;
                const uint16_t *row_lut = (const uint16_t *)(row_idx + idx_bytes);
                memcpy(out, row_lut + (size_t)g * 16u, 128u);
                out += 128u;
            }
            for (uint32_t sub = 0; sub < 4u; ++sub) {
                size_t ioff = (size_t)(g + sub) * 128u;
                for (uint32_t rr = 0; rr < 4u; ++rr) {
                    const uint8_t *row_idx = src_planar + (size_t)(r + rr) * row_bytes;
                    memcpy(out, row_idx + ioff, 128u);
                    out += 128u;
                }
            }
        }
    }
}

static inline void erhai_llm_ref_gemv_lut2(const void *W_raw, const float *x,
                                           float *y, uint32_t N, uint32_t K) {
    uint32_t ng = K / ERHAI_QK_LUT2;
    size_t idx_bytes = (size_t)ng * 128u;
    size_t row_bytes = idx_bytes + (size_t)ng * 4u * sizeof(uint16_t);
    const uint8_t *W = (const uint8_t *)W_raw;
    for (uint32_t r = 0; r < N; ++r) {
        const uint8_t *row_idx = W + (size_t)r * row_bytes;
        const uint16_t *row_lut = (const uint16_t *)(row_idx + idx_bytes);
        float sum = 0.0f;
        for (uint32_t g = 0; g < ng; ++g) {
            float lut[4];
            for (uint32_t e = 0; e < 4u; ++e) lut[e] = erhai_fp16_to_fp32(row_lut[g * 4u + e]);
            const uint8_t *q = row_idx + (size_t)g * 128u;
            const float *xg = x + (size_t)g * 512u;
            for (uint32_t i = 0; i < 128u; ++i) {
                uint8_t byte = q[i];
                sum += lut[byte & 3u]        * xg[i + 0u];
                sum += lut[(byte >> 2) & 3u] * xg[i + 128u];
                sum += lut[(byte >> 4) & 3u] * xg[i + 256u];
                sum += lut[(byte >> 6) & 3u] * xg[i + 384u];
            }
        }
        y[r] = sum;
    }
}

static inline void erhai_llm_ref_gemv_lut4(const void *W_raw, const float *x,
                                           float *y, uint32_t N, uint32_t K) {
    uint32_t ng = K / ERHAI_QK_LUT4;
    size_t idx_bytes = (size_t)ng * 128u;
    size_t row_bytes = idx_bytes + (size_t)ng * 16u * sizeof(uint16_t);
    const uint8_t *W = (const uint8_t *)W_raw;
    for (uint32_t r = 0; r < N; ++r) {
        const uint8_t *row_idx = W + (size_t)r * row_bytes;
        const uint16_t *row_lut = (const uint16_t *)(row_idx + idx_bytes);
        float sum = 0.0f;
        for (uint32_t g = 0; g < ng; ++g) {
            float lut[16];
            for (uint32_t e = 0; e < 16u; ++e) lut[e] = erhai_fp16_to_fp32(row_lut[g * 16u + e]);
            const uint8_t *q = row_idx + (size_t)g * 128u;
            const float *xg = x + (size_t)g * 256u;
            for (uint32_t i = 0; i < 128u; ++i) {
                uint8_t byte = q[i];
                sum += lut[byte & 0x0Fu] * xg[i + 0u];
                sum += lut[byte >> 4]    * xg[i + 128u];
            }
        }
        y[r] = sum;
    }
}

static inline void erhai_llm_fill_lora_adapter(uint8_t *buf, uint32_t adapter_id,
                                               uint32_t N, uint32_t K, uint32_t rank,
                                               float scale, uint32_t *seed) {
    uint32_t off_a = 0u, off_b = 0u;
    (void)erhai_lora_buffer_bytes(N, K, rank, &off_a, &off_b);
    erhai_lora_hdr_t *hdr = (erhai_lora_hdr_t *)buf;
    hdr->magic = ERHAI_LORA_MAGIC;
    hdr->adapter_id = adapter_id;
    hdr->rank = rank;
    hdr->N = N;
    hdr->K = K;
    hdr->scale = scale;
    hdr->off_A = off_a;
    hdr->off_B = off_b;
    uint16_t *A = (uint16_t *)(buf + off_a);
    uint16_t *B = (uint16_t *)(buf + off_b);
    for (size_t i = 0; i < (size_t)rank * K; ++i) {
        A[i] = erhai_fp32_to_fp16(erhai_llm_rand_f32(seed, 0.05f));
    }
    for (size_t i = 0; i < (size_t)N * rank; ++i) {
        B[i] = erhai_fp32_to_fp16(erhai_llm_rand_f32(seed, 0.05f));
    }
}

static inline void erhai_llm_ref_gemv(const void *W, const float *x, float *y,
                                      uint32_t N, uint32_t K, uint32_t quant_type) {
    if (quant_type == ERHAI_QUANT_Q4_0) {
        erhai_llm_ref_gemv_q4_0(W, x, y, N, K);
    } else if (quant_type == ERHAI_QUANT_Q4_128) {
        erhai_llm_ref_gemv_q4_128(W, x, y, N, K);
    } else if (quant_type == ERHAI_QUANT_LUT2) {
        erhai_llm_ref_gemv_lut2(W, x, y, N, K);
    } else if (quant_type == ERHAI_QUANT_LUT4) {
        erhai_llm_ref_gemv_lut4(W, x, y, N, K);
    } else {
        erhai_llm_ref_gemv_q8_0(W, x, y, N, K);
    }
}

static inline int erhai_llm_ref_lora_gemv(const void *W_planar, const float *x,
                                          const uint8_t *lora_buf, size_t lora_len,
                                          float *y, uint32_t N, uint32_t K,
                                          uint32_t quant_type, uint32_t enable_lora) {
    erhai_llm_ref_gemv(W_planar, x, y, N, K, quant_type);
    if (!enable_lora || !lora_buf) return 0;
    if (lora_len < sizeof(erhai_lora_hdr_t)) return -22;
    const erhai_lora_hdr_t *hdr = (const erhai_lora_hdr_t *)lora_buf;
    if (hdr->magic != ERHAI_LORA_MAGIC || hdr->rank == 0u ||
        hdr->rank > ERHAI_LORA_MAX_RANK || hdr->N != N || hdr->K != K) {
        return -22;
    }
    size_t a_end = (size_t)hdr->off_A + (size_t)hdr->rank * K * sizeof(uint16_t);
    size_t b_end = (size_t)hdr->off_B + (size_t)N * hdr->rank * sizeof(uint16_t);
    if (a_end > lora_len || b_end > lora_len) return -22;

    const uint16_t *A = (const uint16_t *)(lora_buf + hdr->off_A);
    const uint16_t *B = (const uint16_t *)(lora_buf + hdr->off_B);
    float h[ERHAI_LORA_MAX_RANK];
    for (uint32_t r = 0; r < hdr->rank; ++r) {
        float acc = 0.0f;
        const uint16_t *arow = A + (size_t)r * K;
        for (uint32_t k = 0; k < K; ++k) {
            acc += erhai_fp16_to_fp32(arow[k]) * x[k];
        }
        h[r] = acc * hdr->scale;
    }
    for (uint32_t n = 0; n < N; ++n) {
        const uint16_t *brow = B + (size_t)n * hdr->rank;
        float add = 0.0f;
        for (uint32_t r = 0; r < hdr->rank; ++r) {
            add += erhai_fp16_to_fp32(brow[r]) * h[r];
        }
        y[n] += add;
    }
    return 0;
}

static inline void erhai_kv_paged_init(uint8_t *kv_buf, uint32_t n_layers,
                                       uint32_t max_seq_len, uint32_t num_phys_pages,
                                       uint32_t kv_dim, uint32_t shared_layers,
                                       uint32_t permute_stride) {
    uint32_t max_lp = (max_seq_len + ERHAI_KV_PAGE_TOKENS - 1u) / ERHAI_KV_PAGE_TOKENS;
    uint32_t pool_off = 0u;
    size_t total = erhai_kv_paged_buffer_bytes(n_layers, max_lp, num_phys_pages,
                                               kv_dim, shared_layers, &pool_off);
    memset(kv_buf, 0, total);
    erhai_kv_paged_hdr_t *hdr = (erhai_kv_paged_hdr_t *)kv_buf;
    hdr->magic = ERHAI_KV_PAGE_MAGIC;
    hdr->page_tokens = ERHAI_KV_PAGE_TOKENS;
    hdr->n_layers = n_layers;
    hdr->max_logical_pages = max_lp;
    hdr->num_phys_pages = num_phys_pages;
    hdr->kv_dim = kv_dim;
    hdr->shared_layers = shared_layers;
    hdr->pool_byte_offset = pool_off;
    int32_t *pt = (int32_t *)(kv_buf + sizeof(erhai_kv_paged_hdr_t));
    uint32_t tbl_layers = shared_layers ? 1u : n_layers;
    uint32_t total_slots = tbl_layers * max_lp;
    if (permute_stride == 0u) permute_stride = 1u;
    for (uint32_t i = 0; i < total_slots; ++i) {
        if (i < num_phys_pages) {
            pt[i] = (int32_t)((i * permute_stride) % num_phys_pages);
        } else {
            pt[i] = -1;
        }
    }
}

/* Full CPU reference Transformer step (matches erhai_llm_skel.c) */
static inline int erhai_llm_ref_transformer_step(
    const erhai_llm_step_cfg_t *cfg,
    const uint8_t *attn_w,
    const uint8_t *ffn_w,
    const float *norms_and_rope,
    float *hidden_states,
    uint16_t *kv_cache)
{
    uint32_t dim = cfg->dim;
    uint32_t hidden = cfg->hidden_dim;
    uint32_t n_heads = cfg->n_heads;
    uint32_t n_kv = cfg->n_kv_heads;
    uint32_t hd = cfg->head_dim;
    uint32_t kv_dim = n_kv * hd;
    uint32_t half_hd = hd / 2u;
    uint32_t max_seq = cfg->max_seq_len;
    uint32_t kv_group = n_heads / n_kv;

    const float *rms_att_all = norms_and_rope;
    const float *rms_ffn_all = rms_att_all + (size_t)cfg->n_layers * dim;
    const float *rope_cos = rms_ffn_all + (size_t)cfg->n_layers * dim;
    const float *rope_sin = rope_cos + (size_t)max_seq * half_hd;

    float *x_norm = (float *)malloc((size_t)dim * sizeof(float));
    float *q = (float *)malloc((size_t)dim * sizeof(float));
    float *k = (float *)malloc((size_t)kv_dim * sizeof(float));
    float *v = (float *)malloc((size_t)kv_dim * sizeof(float));
    float *att_out = (float *)malloc((size_t)dim * sizeof(float));
    float *gate = (float *)malloc((size_t)hidden * sizeof(float));
    float *up = (float *)malloc((size_t)hidden * sizeof(float));
    float *ffn_out = (float *)malloc((size_t)dim * sizeof(float));
    float *scores = (float *)malloc((size_t)max_seq * sizeof(float));
    if (!x_norm || !q || !k || !v || !att_out || !gate || !up || !ffn_out || !scores) {
        free(x_norm); free(q); free(k); free(v); free(att_out);
        free(gate); free(up); free(ffn_out); free(scores);
        return -1;
    }

    float inv_sqrt_hd = 1.0f / sqrtf((float)hd);

    for (uint32_t tok = 0; tok < cfg->n_tokens; ++tok) {
        uint32_t pos = cfg->seq_pos + tok;
        if (pos >= max_seq) break;
        float *x = hidden_states + (size_t)tok * dim;
        const float *rcos = rope_cos + (size_t)pos * half_hd;
        const float *rsin = rope_sin + (size_t)pos * half_hd;

        for (uint32_t li = 0; li < cfg->layer_count; ++li) {
            uint32_t layer = cfg->layer_start + li;
            size_t a_base = cfg->shared_layer_weights ? 0u : (size_t)li * cfg->attn_layer_stride;
            size_t f_base = cfg->shared_layer_weights ? 0u : (size_t)li * cfg->ffn_layer_stride;

            if (cfg->phase_mask & ERHAI_LLM_PHASE_ATTN) {
                const float *rw = rms_att_all + (size_t)layer * dim;
                float ss = 0.0f;
                for (uint32_t i = 0; i < dim; ++i) ss += x[i] * x[i];
                float inv_rms = 1.0f / sqrtf(ss / (float)dim + cfg->rms_eps);
                for (uint32_t i = 0; i < dim; ++i) x_norm[i] = x[i] * inv_rms * rw[i];

                erhai_llm_ref_gemv(attn_w + a_base + cfg->off_wq, x_norm, q, dim, dim, cfg->weight_quant);
                erhai_llm_ref_gemv(attn_w + a_base + cfg->off_wk, x_norm, k, kv_dim, dim, cfg->weight_quant);
                erhai_llm_ref_gemv(attn_w + a_base + cfg->off_wv, x_norm, v, kv_dim, dim, cfg->weight_quant);

                /* RoPE on Q and K */
                for (uint32_t h = 0; h < n_heads; ++h) {
                    float *qh = q + (size_t)h * hd;
                    for (uint32_t i = 0; i < half_hd; ++i) {
                        float q0 = qh[2u * i], q1 = qh[2u * i + 1u];
                        qh[2u * i]      = q0 * rcos[i] - q1 * rsin[i];
                        qh[2u * i + 1u] = q0 * rsin[i] + q1 * rcos[i];
                    }
                }
                for (uint32_t h = 0; h < n_kv; ++h) {
                    float *kh = k + (size_t)h * hd;
                    for (uint32_t i = 0; i < half_hd; ++i) {
                        float k0 = kh[2u * i], k1 = kh[2u * i + 1u];
                        kh[2u * i]      = k0 * rcos[i] - k1 * rsin[i];
                        kh[2u * i + 1u] = k0 * rsin[i] + k1 * rcos[i];
                    }
                }

                /* Store K/V into fp16 KV-cache (linear or paged) */
                int is_paged = (cfg->phase_mask & ERHAI_LLM_PHASE_PAGED_KV) != 0u;
                const erhai_kv_paged_hdr_t *phdr = NULL;
                const int32_t *ptable = NULL;
                uint16_t *ppool = NULL;
                size_t page_elems = (size_t)ERHAI_KV_PAGE_TOKENS * kv_dim;
                uint16_t *k_cache = NULL;
                uint16_t *v_cache = NULL;
                if (is_paged) {
                    phdr = (const erhai_kv_paged_hdr_t *)(const void *)kv_cache;
                    if (phdr->magic != ERHAI_KV_PAGE_MAGIC ||
                        phdr->page_tokens != ERHAI_KV_PAGE_TOKENS ||
                        phdr->kv_dim != kv_dim ||
                        phdr->num_phys_pages == 0u) {
                        free(x_norm); free(q); free(k); free(v); free(att_out);
                        free(gate); free(up); free(ffn_out); free(scores);
                        return -22;
                    }
                    uint32_t tlayer = phdr->shared_layers ? 0u : layer;
                    ptable = (const int32_t *)((const uint8_t *)kv_cache + sizeof(erhai_kv_paged_hdr_t))
                           + (size_t)tlayer * phdr->max_logical_pages;
                    ppool = (uint16_t *)((uint8_t *)kv_cache + phdr->pool_byte_offset);
                    uint32_t lp = pos / ERHAI_KV_PAGE_TOKENS;
                    uint32_t slot = pos % ERHAI_KV_PAGE_TOKENS;
                    if (lp >= phdr->max_logical_pages) {
                        free(x_norm); free(q); free(k); free(v); free(att_out);
                        free(gate); free(up); free(ffn_out); free(scores);
                        return -22;
                    }
                    int32_t pp = ptable[lp];
                    if (pp < 0 || (uint32_t)pp >= phdr->num_phys_pages) {
                        free(x_norm); free(q); free(k); free(v); free(att_out);
                        free(gate); free(up); free(ffn_out); free(scores);
                        return -22;
                    }
                    uint16_t *pk = ppool + (size_t)pp * 2u * page_elems + (size_t)slot * kv_dim;
                    uint16_t *pv = pk + page_elems;
                    for (uint32_t i = 0; i < kv_dim; ++i) {
                        pk[i] = erhai_fp32_to_fp16(k[i]);
                        pv[i] = erhai_fp32_to_fp16(v[i]);
                    }
                } else {
                    size_t kv_layer_stride = (size_t)2u * max_seq * kv_dim;
                    k_cache = kv_cache + (size_t)layer * kv_layer_stride;
                    v_cache = k_cache + (size_t)max_seq * kv_dim;
                    uint16_t *k_dst = k_cache + (size_t)pos * kv_dim;
                    uint16_t *v_dst = v_cache + (size_t)pos * kv_dim;
                    for (uint32_t i = 0; i < kv_dim; ++i) {
                        k_dst[i] = erhai_fp32_to_fp16(k[i]);
                        v_dst[i] = erhai_fp32_to_fp16(v[i]);
                    }
                }

                /* GQA Attention */
                for (uint32_t h = 0; h < n_heads; ++h) {
                    const float *qh = q + (size_t)h * hd;
                    uint32_t kvh = h / kv_group;
                    float max_s = -1e30f;
                    for (uint32_t t = 0; t <= pos; ++t) {
                        const uint16_t *kt;
                        if (is_paged) {
                            uint32_t lp = t / ERHAI_KV_PAGE_TOKENS;
                            uint32_t slot = t % ERHAI_KV_PAGE_TOKENS;
                            int32_t pp = ptable[lp];
                            if (pp < 0 || (uint32_t)pp >= phdr->num_phys_pages) {
                                free(x_norm); free(q); free(k); free(v); free(att_out);
                                free(gate); free(up); free(ffn_out); free(scores);
                                return -22;
                            }
                            kt = ppool + (size_t)pp * 2u * page_elems + (size_t)slot * kv_dim + (size_t)kvh * hd;
                        } else {
                            kt = k_cache + (size_t)t * kv_dim + (size_t)kvh * hd;
                        }
                        float dot = 0.0f;
                        for (uint32_t d = 0; d < hd; ++d) dot += qh[d] * erhai_fp16_to_fp32(kt[d]);
                        float s = dot * inv_sqrt_hd;
                        scores[t] = s;
                        if (s > max_s) max_s = s;
                    }
                    float esum = 0.0f;
                    for (uint32_t t = 0; t <= pos; ++t) {
                        float e = expf(scores[t] - max_s);
                        scores[t] = e;
                        esum += e;
                    }
                    float inv_e = 1.0f / esum;
                    float *oh = att_out + (size_t)h * hd;
                    for (uint32_t d = 0; d < hd; ++d) oh[d] = 0.0f;
                    for (uint32_t t = 0; t <= pos; ++t) {
                        float w = scores[t] * inv_e;
                        const uint16_t *vt;
                        if (is_paged) {
                            uint32_t lp = t / ERHAI_KV_PAGE_TOKENS;
                            uint32_t slot = t % ERHAI_KV_PAGE_TOKENS;
                            int32_t pp = ptable[lp];
                            vt = ppool + (size_t)pp * 2u * page_elems + page_elems + (size_t)slot * kv_dim + (size_t)kvh * hd;
                        } else {
                            vt = v_cache + (size_t)t * kv_dim + (size_t)kvh * hd;
                        }
                        for (uint32_t d = 0; d < hd; ++d) oh[d] += w * erhai_fp16_to_fp32(vt[d]);
                    }
                }

                /* O-proj + Residual */
                erhai_llm_ref_gemv(attn_w + a_base + cfg->off_wo, att_out, ffn_out, dim, dim, cfg->weight_quant);
                for (uint32_t i = 0; i < dim; ++i) x[i] += ffn_out[i];
            }

            if (cfg->phase_mask & ERHAI_LLM_PHASE_FFN_UP) {
                const float *rw = rms_ffn_all + (size_t)layer * dim;
                float ss = 0.0f;
                for (uint32_t i = 0; i < dim; ++i) ss += x[i] * x[i];
                float inv_rms = 1.0f / sqrtf(ss / (float)dim + cfg->rms_eps);
                for (uint32_t i = 0; i < dim; ++i) x_norm[i] = x[i] * inv_rms * rw[i];

                erhai_llm_ref_gemv(ffn_w + f_base + cfg->off_wgate, x_norm, gate, hidden, dim, cfg->weight_quant);
                erhai_llm_ref_gemv(ffn_w + f_base + cfg->off_wup,   x_norm, up,   hidden, dim, cfg->weight_quant);
                for (uint32_t i = 0; i < hidden; ++i) {
                    float g = gate[i];
                    float silu = g / (1.0f + expf(-g));
                    gate[i] = silu * up[i];
                }
            }

            if (cfg->phase_mask & ERHAI_LLM_PHASE_FFN_DOWN) {
                erhai_llm_ref_gemv(ffn_w + f_base + cfg->off_wdown, gate, ffn_out, dim, hidden, cfg->weight_quant);
                for (uint32_t i = 0; i < dim; ++i) x[i] += ffn_out[i];
            }
        }
    }

    free(x_norm); free(q); free(k); free(v); free(att_out);
    free(gate); free(up); free(ffn_out); free(scores);
    return 0;
}

typedef struct {
    double   max_abs_err;
    double   rmse;
    double   cosine_sim;
    uint32_t nonfinite_count;
} erhai_llm_accuracy_t;

static inline erhai_llm_accuracy_t erhai_llm_compare_f32(const float *ref, const float *got, uint32_t n) {
    erhai_llm_accuracy_t m = {0.0, 0.0, 0.0, 0u};
    double dot = 0.0, nr = 0.0, ng = 0.0, se = 0.0;
    for (uint32_t i = 0; i < n; ++i) {
        double a = (double)ref[i];
        double b = (double)got[i];
        if (!isfinite(a) || !isfinite(b)) {
            m.nonfinite_count++;
            continue;
        }
        double d = fabs(a - b);
        if (d > m.max_abs_err) m.max_abs_err = d;
        se += d * d;
        dot += a * b;
        nr += a * a;
        ng += b * b;
    }
    if (m.nonfinite_count > 0u) {
        m.cosine_sim = -1.0;
        m.rmse = (double)NAN;
        m.max_abs_err = (double)NAN;
        return m;
    }
    m.rmse = (n > 0u) ? sqrt(se / (double)n) : 0.0;
    double denom = sqrt(nr) * sqrt(ng);
    if (!isfinite(denom) || !isfinite(dot)) {
        m.nonfinite_count = 1u;
        m.cosine_sim = -1.0;
        return m;
    }
    m.cosine_sim = (denom > 1e-18) ? (dot / denom) : 1.0;
    return m;
}

#ifdef __cplusplus
}
#endif
