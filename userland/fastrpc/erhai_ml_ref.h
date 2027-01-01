/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
/*
 * Bit-exact CPU reference implementations (scalar + ARM64 NEON) for SM8750
 * N2-2 ML/vision operators. Used for bit-exact validation and CPU vs CDSP
 * benchmarking on macOS arm64e and Linux host ASan/UBSan tests.
 */

#include "erhai_ml_abi.h"
#include <stddef.h>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

static inline void erhai_ml_ref_gemm_i8_i32_scalar(const erhai_i8_t *A, const erhai_i8_t *B_T,
                                                   erhai_i32_t *C,
                                                   erhai_u32_t M, erhai_u32_t N, erhai_u32_t K)
{
    for (erhai_u32_t m = 0; m < M; ++m) {
        const erhai_i8_t *a_row = A + (size_t)m * K;
        erhai_i32_t *c_row = C + (size_t)m * N;
        for (erhai_u32_t n = 0; n < N; ++n) {
            const erhai_i8_t *b_row = B_T + (size_t)n * K;
            erhai_i32_t acc = 0;
            for (erhai_u32_t k = 0; k < K; ++k) {
                acc += (erhai_i32_t)a_row[k] * (erhai_i32_t)b_row[k];
            }
            c_row[n] = acc;
        }
    }
}

static inline void erhai_ml_ref_gemv_i8_i32_scalar(const erhai_i8_t *x, const erhai_i8_t *W,
                                                   erhai_i32_t *y,
                                                   erhai_u32_t N, erhai_u32_t K)
{
    for (erhai_u32_t n = 0; n < N; ++n) {
        const erhai_i8_t *w_row = W + (size_t)n * K;
        erhai_i32_t acc = 0;
        for (erhai_u32_t k = 0; k < K; ++k) {
            acc += (erhai_i32_t)x[k] * (erhai_i32_t)w_row[k];
        }
        y[n] = acc;
    }
}

static inline void erhai_ml_ref_conv2d_dw3x3_i8_scalar(const erhai_i8_t *in,
                                                       const erhai_i8_t *w,
                                                       const erhai_i32_t *bias,
                                                       erhai_i8_t *out,
                                                       const erhai_ml_conv_dw3x3_params_t *p)
{
    const erhai_u32_t H = p->H, W = p->W, C = p->C;
    for (erhai_u32_t y = 0; y < H; ++y) {
        for (erhai_u32_t x = 0; x < W; ++x) {
            erhai_i8_t *dst = out + ((size_t)y * W + x) * C;
            for (erhai_u32_t c = 0; c < C; ++c) {
                erhai_i32_t acc = bias ? bias[c] : 0;
                for (int ky = -1; ky <= 1; ++ky) {
                    int iy = (int)y + ky;
                    if (iy < 0 || iy >= (int)H) continue;
                    for (int kx = -1; kx <= 1; ++kx) {
                        int ix = (int)x + kx;
                        if (ix < 0 || ix >= (int)W) continue;
                        const size_t in_idx = ((size_t)iy * W + (size_t)ix) * C + c;
                        const size_t w_idx = (size_t)((ky + 1) * 3 + (kx + 1)) * C + c;
                        acc += (erhai_i32_t)in[in_idx] * (erhai_i32_t)w[w_idx];
                    }
                }
                dst[c] = erhai_ml_requant_i32_to_i8(acc, p->mult, p->shift, p->out_min, p->out_max);
            }
        }
    }
}

static inline void erhai_ml_ref_conv2d_pw1x1_i8_scalar(const erhai_i8_t *in,
                                                       const erhai_i8_t *w,
                                                       const erhai_i32_t *bias,
                                                       erhai_i8_t *out,
                                                       const erhai_ml_conv_pw1x1_params_t *p)
{
    const size_t pixels = (size_t)p->H * p->W;
    const erhai_u32_t Cin = p->Cin, Cout = p->Cout;
    for (size_t px = 0; px < pixels; ++px) {
        const erhai_i8_t *src = in + px * Cin;
        erhai_i8_t *dst = out + px * Cout;
        for (erhai_u32_t co = 0; co < Cout; ++co) {
            const erhai_i8_t *w_row = w + (size_t)co * Cin;
            erhai_i32_t acc = bias ? bias[co] : 0;
            for (erhai_u32_t ci = 0; ci < Cin; ++ci) {
                acc += (erhai_i32_t)src[ci] * (erhai_i32_t)w_row[ci];
            }
            dst[co] = erhai_ml_requant_i32_to_i8(acc, p->mult, p->shift, p->out_min, p->out_max);
        }
    }
}

#if defined(__aarch64__) && defined(__ARM_NEON)
static inline erhai_i32_t erhai_neon_dot_i8(const erhai_i8_t *a, const erhai_i8_t *b, erhai_u32_t K)
{
    erhai_u32_t k = 0;
    int32x4_t acc0 = vdupq_n_s32(0);
    int32x4_t acc1 = vdupq_n_s32(0);
#if defined(__ARM_FEATURE_DOTPROD)
    for (; k + 32u <= K; k += 32u) {
        int8x16_t va0 = vld1q_s8(a + k);
        int8x16_t vb0 = vld1q_s8(b + k);
        int8x16_t va1 = vld1q_s8(a + k + 16u);
        int8x16_t vb1 = vld1q_s8(b + k + 16u);
        acc0 = vdotq_s32(acc0, va0, vb0);
        acc1 = vdotq_s32(acc1, va1, vb1);
    }
    for (; k + 16u <= K; k += 16u) {
        acc0 = vdotq_s32(acc0, vld1q_s8(a + k), vld1q_s8(b + k));
    }
#else
    for (; k + 16u <= K; k += 16u) {
        int8x16_t va = vld1q_s8(a + k);
        int8x16_t vb = vld1q_s8(b + k);
        int16x8_t p0 = vmull_s8(vget_low_s8(va), vget_low_s8(vb));
        int16x8_t p1 = vmull_high_s8(va, vb);
        acc0 = vpadalq_s16(acc0, p0);
        acc1 = vpadalq_s16(acc1, p1);
    }
#endif
    erhai_i32_t sum = vaddvq_s32(vaddq_s32(acc0, acc1));
    for (; k < K; ++k) sum += (erhai_i32_t)a[k] * (erhai_i32_t)b[k];
    return sum;
}

static inline void erhai_ml_ref_gemm_i8_i32_neon(const erhai_i8_t *A, const erhai_i8_t *B_T,
                                                 erhai_i32_t *C,
                                                 erhai_u32_t M, erhai_u32_t N, erhai_u32_t K)
{
    for (erhai_u32_t m = 0; m < M; ++m) {
        const erhai_i8_t *a_row = A + (size_t)m * K;
        erhai_i32_t *c_row = C + (size_t)m * N;
        for (erhai_u32_t n = 0; n < N; ++n) {
            c_row[n] = erhai_neon_dot_i8(a_row, B_T + (size_t)n * K, K);
        }
    }
}

static inline void erhai_ml_ref_gemv_i8_i32_neon(const erhai_i8_t *x, const erhai_i8_t *W,
                                                 erhai_i32_t *y,
                                                 erhai_u32_t N, erhai_u32_t K)
{
    for (erhai_u32_t n = 0; n < N; ++n) {
        y[n] = erhai_neon_dot_i8(x, W + (size_t)n * K, K);
    }
}

static inline void erhai_ml_ref_conv2d_pw1x1_i8_neon(const erhai_i8_t *in,
                                                     const erhai_i8_t *w,
                                                     const erhai_i32_t *bias,
                                                     erhai_i8_t *out,
                                                     const erhai_ml_conv_pw1x1_params_t *p)
{
    const size_t pixels = (size_t)p->H * p->W;
    const erhai_u32_t Cin = p->Cin, Cout = p->Cout;
    for (size_t px = 0; px < pixels; ++px) {
        const erhai_i8_t *src = in + px * Cin;
        erhai_i8_t *dst = out + px * Cout;
        for (erhai_u32_t co = 0; co < Cout; ++co) {
            erhai_i32_t acc = (bias ? bias[co] : 0) + erhai_neon_dot_i8(src, w + (size_t)co * Cin, Cin);
            dst[co] = erhai_ml_requant_i32_to_i8(acc, p->mult, p->shift, p->out_min, p->out_max);
        }
    }
}
#endif
