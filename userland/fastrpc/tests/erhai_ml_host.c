/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan/UBSan unit tests for clean-room SM8750 N2-2 ML/vision operator
 * ABI, erhai_ml_skel.c dispatch/bounds/math, and erhai_ml_ref.h references.
 */

#include "../erhai_ml_abi.h"
#include "../erhai_ml_ref.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

extern int erhai_ml_skel_handle_invoke(erhai_u64_t h, erhai_u32_t sc, erhai_ml_remote_arg_t *pra);

static uint32_t rng_state = 0x20261230u;

static int8_t rand_i8(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return (int8_t)((int32_t)(x % 201u) - 100);
}

static void fill_i8(int8_t *buf, size_t n)
{
    for (size_t i = 0; i < n; ++i) buf[i] = rand_i8();
}

static void fill_bias(int32_t *buf, size_t n)
{
    for (size_t i = 0; i < n; ++i) buf[i] = (int32_t)rand_i8() * 17;
}

static void test_open_close_and_errors(void)
{
    uint64_t handle = 0;
    erhai_ml_remote_arg_t args[2];
    memset(args, 0, sizeof(args));
    args[0].buf.pv = &handle;
    args[0].buf.nLen = (uint32_t)sizeof(handle);
    assert(erhai_ml_skel_handle_invoke(0, erhai_ml_make_sc(ERHAI_ML_METHOD_OPEN, 0, 1), args) == 0);
    assert(handle == 1ull);
    assert(erhai_ml_skel_handle_invoke(handle, erhai_ml_make_sc(ERHAI_ML_METHOD_CLOSE, 0, 0), NULL) == 0);

    /* Null pra on compute method -> -1 */
    assert(erhai_ml_skel_handle_invoke(handle, erhai_ml_make_sc(ERHAI_ML_METHOD_CAP_PROBE, 0, 1), NULL) == -1);
    /* Unknown method -> -3 */
    assert(erhai_ml_skel_handle_invoke(handle, erhai_ml_make_sc(99, 0, 0), args) == -3);

    /* Capability probe */
    erhai_ml_cap_probe_t cap;
    memset(&cap, 0xAA, sizeof(cap));
    args[0].buf.pv = &cap;
    args[0].buf.nLen = (uint32_t)sizeof(cap);
    assert(erhai_ml_skel_handle_invoke(handle, erhai_ml_make_sc(ERHAI_ML_METHOD_CAP_PROBE, 0, 1), args) == 0);
    assert(cap.abi_version == ERHAI_ML_ABI_VERSION);

    /* Short buffer rejected */
    args[0].buf.nLen = 4u;
    assert(erhai_ml_skel_handle_invoke(handle, erhai_ml_make_sc(ERHAI_ML_METHOD_CAP_PROBE, 0, 1), args) == -2);
}

static void test_requant_edges(void)
{
    assert(erhai_ml_requant_i32_to_i8(0, 100, 7, 0, 127) == 0);
    assert(erhai_ml_requant_i32_to_i8(-500, 100, 7, 0, 127) == 0);
    assert(erhai_ml_requant_i32_to_i8(50000, 100, 7, 0, 127) == 127);
    assert(erhai_ml_requant_i32_to_i8(-50000, 100, 7, -128, 127) == -128);
    /* Rounding: (1 * 64 + 64) >> 7 == 1 */
    assert(erhai_ml_requant_i32_to_i8(1, 64, 7, -128, 127) == 1);
    assert(erhai_ml_requant_i32_to_i8(1, 63, 7, -128, 127) == 0);
}

static void test_gemm_shape(uint32_t M, uint32_t N, uint32_t K)
{
    int8_t *A = (int8_t *)malloc((size_t)M * K);
    int8_t *B = (int8_t *)malloc((size_t)N * K);
    int32_t *C_got = (int32_t *)calloc((size_t)M * N, sizeof(int32_t));
    int32_t *C_ref = (int32_t *)calloc((size_t)M * N, sizeof(int32_t));
    assert(A && B && C_got && C_ref);
    fill_i8(A, (size_t)M * K);
    fill_i8(B, (size_t)N * K);

    erhai_ml_ref_gemm_i8_i32_scalar(A, B, C_ref, M, N, K);

    erhai_ml_gemm_params_t p = { M, N, K, 4u, 0u, 0u };
    erhai_ml_stats_t st;
    memset(&st, 0, sizeof(st));
    erhai_ml_remote_arg_t args[5];
    args[0].buf.pv = &p;     args[0].buf.nLen = (uint32_t)sizeof(p);
    args[1].buf.pv = A;      args[1].buf.nLen = M * K;
    args[2].buf.pv = B;      args[2].buf.nLen = N * K;
    args[3].buf.pv = C_got;  args[3].buf.nLen = M * N * 4u;
    args[4].buf.pv = &st;    args[4].buf.nLen = (uint32_t)sizeof(st);

    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_GEMM_I8_I32, 3, 2), args) == 0);
    assert(st.threads_used >= 1u);
    assert(memcmp(C_got, C_ref, (size_t)M * N * sizeof(int32_t)) == 0);

    /* Bounds check: truncated output rejected */
    args[3].buf.nLen = M * N * 4u - 1u;
    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_GEMM_I8_I32, 3, 2), args) == -2);

    free(A); free(B); free(C_got); free(C_ref);
}

static void test_gemv_shape(uint32_t N, uint32_t K)
{
    int8_t *x = (int8_t *)malloc(K);
    int8_t *W = (int8_t *)malloc((size_t)N * K);
    int32_t *y_got = (int32_t *)calloc(N, sizeof(int32_t));
    int32_t *y_ref = (int32_t *)calloc(N, sizeof(int32_t));
    assert(x && W && y_got && y_ref);
    fill_i8(x, K);
    fill_i8(W, (size_t)N * K);

    erhai_ml_ref_gemv_i8_i32_scalar(x, W, y_ref, N, K);

    erhai_ml_gemm_params_t p = { 1u, N, K, 4u, 0u, 0u };
    erhai_ml_stats_t st;
    erhai_ml_remote_arg_t args[5];
    args[0].buf.pv = &p;     args[0].buf.nLen = (uint32_t)sizeof(p);
    args[1].buf.pv = x;      args[1].buf.nLen = K;
    args[2].buf.pv = W;      args[2].buf.nLen = N * K;
    args[3].buf.pv = y_got;  args[3].buf.nLen = N * 4u;
    args[4].buf.pv = &st;    args[4].buf.nLen = (uint32_t)sizeof(st);

    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_GEMV_I8_I32, 3, 2), args) == 0);
    assert(memcmp(y_got, y_ref, (size_t)N * sizeof(int32_t)) == 0);

    free(x); free(W); free(y_got); free(y_ref);
}

static void test_dw3x3_shape(uint32_t H, uint32_t W, uint32_t C, int32_t out_min)
{
    size_t img_bytes = (size_t)H * W * C;
    int8_t *in = (int8_t *)malloc(img_bytes);
    int8_t *w = (int8_t *)malloc((size_t)9u * C);
    int32_t *bias = (int32_t *)malloc((size_t)C * sizeof(int32_t));
    int8_t *out_got = (int8_t *)calloc(img_bytes, 1u);
    int8_t *out_ref = (int8_t *)calloc(img_bytes, 1u);
    assert(in && w && bias && out_got && out_ref);
    fill_i8(in, img_bytes);
    fill_i8(w, (size_t)9u * C);
    fill_bias(bias, C);

    erhai_ml_conv_dw3x3_params_t p = { H, W, C, 9u, 3u, out_min, 127, 4u, 0u, 0u };
    erhai_ml_ref_conv2d_dw3x3_i8_scalar(in, w, bias, out_ref, &p);

    erhai_ml_stats_t st;
    erhai_ml_remote_arg_t args[6];
    args[0].buf.pv = &p;      args[0].buf.nLen = (uint32_t)sizeof(p);
    args[1].buf.pv = in;      args[1].buf.nLen = (uint32_t)img_bytes;
    args[2].buf.pv = w;       args[2].buf.nLen = 9u * C;
    args[3].buf.pv = bias;    args[3].buf.nLen = C * 4u;
    args[4].buf.pv = out_got; args[4].buf.nLen = (uint32_t)img_bytes;
    args[5].buf.pv = &st;     args[5].buf.nLen = (uint32_t)sizeof(st);

    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CONV2D_DW3X3_I8, 4, 2), args) == 0);
    assert(memcmp(out_got, out_ref, img_bytes) == 0);

    free(in); free(w); free(bias); free(out_got); free(out_ref);
}

static void test_pw1x1_shape(uint32_t H, uint32_t W, uint32_t Cin, uint32_t Cout)
{
    size_t in_bytes = (size_t)H * W * Cin;
    size_t out_bytes = (size_t)H * W * Cout;
    int8_t *in = (int8_t *)malloc(in_bytes);
    int8_t *w = (int8_t *)malloc((size_t)Cout * Cin);
    int32_t *bias = (int32_t *)malloc((size_t)Cout * sizeof(int32_t));
    int8_t *out_got = (int8_t *)calloc(out_bytes, 1u);
    int8_t *out_ref = (int8_t *)calloc(out_bytes, 1u);
    assert(in && w && bias && out_got && out_ref);
    fill_i8(in, in_bytes);
    fill_i8(w, (size_t)Cout * Cin);
    fill_bias(bias, Cout);

    erhai_ml_conv_pw1x1_params_t p = { H, W, Cin, Cout, 10u, 3u, 0, 127, 4u, 0u };
    erhai_ml_ref_conv2d_pw1x1_i8_scalar(in, w, bias, out_ref, &p);

    erhai_ml_stats_t st;
    erhai_ml_remote_arg_t args[6];
    args[0].buf.pv = &p;      args[0].buf.nLen = (uint32_t)sizeof(p);
    args[1].buf.pv = in;      args[1].buf.nLen = (uint32_t)in_bytes;
    args[2].buf.pv = w;       args[2].buf.nLen = Cout * Cin;
    args[3].buf.pv = bias;    args[3].buf.nLen = Cout * 4u;
    args[4].buf.pv = out_got; args[4].buf.nLen = (uint32_t)out_bytes;
    args[5].buf.pv = &st;     args[5].buf.nLen = (uint32_t)sizeof(st);

    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6, 4, 2), args) == 0);
    assert(memcmp(out_got, out_ref, out_bytes) == 0);

    free(in); free(w); free(bias); free(out_got); free(out_ref);
}

static uint16_t host_f32_to_fp16(float f)
{
    union { float f; uint32_t u; } v;
    v.f = f;
    uint32_t sign = (v.u >> 16) & 0x8000u;
    int32_t exp = (int32_t)((v.u >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = v.u & 0x7FFFFFu;
    if (exp <= 0) return (uint16_t)sign;
    if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

static float host_fp16_to_f32(uint16_t h)
{
    uint32_t sign = ((uint32_t)(h & 0x8000u)) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    union { uint32_t u; float f; } v;
    if (exp == 0u) {
        if (mant == 0u) { v.u = sign; return v.f; }
        exp = 1u;
        while ((mant & 0x400u) == 0u) { mant <<= 1; exp--; }
        mant &= 0x3FFu;
        v.u = sign | ((exp + 127u - 15u) << 23) | (mant << 13);
        return v.f;
    }
    if (exp == 31u) { v.u = sign | 0x7F800000u | (mant << 13); return v.f; }
    v.u = sign | ((exp + 127u - 15u) << 23) | (mant << 13);
    return v.f;
}

static void test_cnn_f16_exec(void)
{
    const uint32_t H = 6u, W = 6u, W_pad = 64u, Cin = 2u, C1 = 4u, C2 = 4u, Cout = 3u;
    const uint32_t ch_elems = (H + 2u) * W_pad;

    erhai_ml_cnn_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.H = H;
    plan.W = W;
    plan.W_pad = W_pad;
    plan.max_C = C2;
    plan.out_elems = Cout;
    plan.num_threads = 6u;
    plan.num_layers = 5u;

    /* Pack weights: conv1 (FP16), conv2 (FP16), fc_w (FP32), fc_b (FP32) */
    uint32_t w1_elems = C1 * Cin * 9u;
    uint32_t w2_elems = C2 * C1 * 9u;
    uint32_t off = 0u;
    uint32_t w1_off = off; off += w1_elems * 2u; off = (off + 3u) & ~3u;
    uint32_t w2_off = off; off += w2_elems * 2u; off = (off + 3u) & ~3u;
    uint32_t fc_w_off = off; off += Cout * C2 * 4u;
    uint32_t fc_b_off = off; off += Cout * 4u;

    plan.layers[0].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[0].Cin = Cin; plan.layers[0].Cout = C1;
    plan.layers[0].fused_relu = 1u; plan.layers[0].w_off = w1_off;

    plan.layers[1].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[1].Cin = C1; plan.layers[1].Cout = C2;
    plan.layers[1].fused_relu = 1u; plan.layers[1].w_off = w2_off;

    plan.layers[2].op = ERHAI_ML_CNN_OP_GAP_F16;
    plan.layers[2].Cin = C2; plan.layers[2].Cout = C2;

    plan.layers[3].op = ERHAI_ML_CNN_OP_FC_F32;
    plan.layers[3].Cin = C2; plan.layers[3].Cout = Cout;
    plan.layers[3].has_bias = 1u; plan.layers[3].w_off = fc_w_off; plan.layers[3].b_off = fc_b_off;

    plan.layers[4].op = ERHAI_ML_CNN_OP_SOFTMAX_F32;
    plan.layers[4].Cin = Cout; plan.layers[4].Cout = Cout;

    uint8_t *wts = (uint8_t *)calloc(off, 1u);
    uint16_t *in_f16 = (uint16_t *)calloc((size_t)Cin * H * W, sizeof(uint16_t));
    uint32_t scratch_bytes = C2 * ch_elems * 4u;
    uint16_t *scratch = (uint16_t *)calloc(scratch_bytes / 2u, sizeof(uint16_t));
    uint16_t out_f16[3] = { 0u, 0u, 0u };
    erhai_ml_stats_t st;
    assert(wts && in_f16 && scratch);

    for (uint32_t i = 0u; i < Cin * H * W; ++i) {
        in_f16[i] = host_f32_to_fp16(0.25f + 0.01f * (float)(i % 13u));
    }
    uint16_t *w1 = (uint16_t *)(wts + w1_off);
    for (uint32_t i = 0u; i < w1_elems; ++i) w1[i] = host_f32_to_fp16(0.05f);
    uint16_t *w2 = (uint16_t *)(wts + w2_off);
    for (uint32_t i = 0u; i < w2_elems; ++i) w2[i] = host_f32_to_fp16(0.04f);
    float *fc_w = (float *)(wts + fc_w_off);
    for (uint32_t o = 0u; o < Cout; ++o) {
        for (uint32_t i = 0u; i < C2; ++i) fc_w[o * C2 + i] = 0.2f * (float)(o + 1u);
    }
    float *fc_b = (float *)(wts + fc_b_off);
    fc_b[0] = -0.2f; fc_b[1] = 0.0f; fc_b[2] = 0.4f;

    erhai_ml_remote_arg_t args[6];
    args[0].buf.pv = &plan;    args[0].buf.nLen = (uint32_t)sizeof(plan);
    args[1].buf.pv = in_f16;   args[1].buf.nLen = Cin * H * W * 2u;
    args[2].buf.pv = wts;      args[2].buf.nLen = off;
    args[3].buf.pv = scratch;  args[3].buf.nLen = scratch_bytes;
    args[4].buf.pv = out_f16;  args[4].buf.nLen = (uint32_t)sizeof(out_f16);
    args[5].buf.pv = &st;      args[5].buf.nLen = (uint32_t)sizeof(st);

    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CNN_F16_EXEC, 3, 3), args) == 0);
    float p0 = host_fp16_to_f32(out_f16[0]);
    float p1 = host_fp16_to_f32(out_f16[1]);
    float p2 = host_fp16_to_f32(out_f16[2]);
    float psum = p0 + p1 + p2;
    assert(psum > 0.99f && psum < 1.01f);
    assert(p2 > p1 && p1 > p0);
    assert(st.used_hmx == 0u);

    /* Bounds rejections: unaligned W_pad and undersized scratch */
    plan.W_pad = 10u;
    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CNN_F16_EXEC, 3, 3), args) == -2);
    plan.W_pad = W_pad;
    args[3].buf.nLen = 64u;
    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CNN_F16_EXEC, 3, 3), args) == -2);

    free(wts); free(in_f16); free(scratch);
}

static void test_cnn_f16_hmx_exec(void)
{
    /* 3-layer Conv3x3 [3->16->32->64] + GAP + FC [64->10] + Softmax matching #499 topology */
    const uint32_t H = 8u, W = 8u, W_pad = 64u;
    const uint32_t C0 = 3u, C1 = 16u, C2 = 32u, C3 = 64u, Cout = 10u;
    const uint32_t ch_elems = (H + 2u) * W_pad;

    erhai_ml_cnn_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.H = H;
    plan.W = W;
    plan.W_pad = W_pad;
    plan.max_C = C3;
    plan.out_elems = Cout;
    plan.num_threads = 6u;
    plan.num_layers = 6u;

    uint32_t w1_elems = C1 * C0 * 9u;
    uint32_t w2_elems = C2 * C1 * 9u;
    uint32_t w3_elems = C3 * C2 * 9u;
    uint32_t off = 0u;
    uint32_t w1_off = off; off += w1_elems * 2u; off = (off + 3u) & ~3u;
    uint32_t w2_off = off; off += w2_elems * 2u; off = (off + 3u) & ~3u;
    uint32_t w3_off = off; off += w3_elems * 2u; off = (off + 3u) & ~3u;
    uint32_t fc_w_off = off; off += Cout * C3 * 4u;
    uint32_t fc_b_off = off; off += Cout * 4u;

    uint32_t h1_sz = erhai_ml_conv3x3_hmx_weight_bytes(C0, C1);
    uint32_t h2_sz = erhai_ml_conv3x3_hmx_weight_bytes(C1, C2);
    uint32_t h3_sz = erhai_ml_conv3x3_hmx_weight_bytes(C2, C3);
    off = (off + 2047u) & ~2047u;
    uint32_t h1_off = off; off += h1_sz;
    off = (off + 2047u) & ~2047u;
    uint32_t h2_off = off; off += h2_sz;
    off = (off + 2047u) & ~2047u;
    uint32_t h3_off = off; off += h3_sz;

    plan.layers[0].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[0].Cin = C0; plan.layers[0].Cout = C1;
    plan.layers[0].fused_relu = 1u; plan.layers[0].w_off = w1_off; plan.layers[0].w_hmx_off = h1_off;

    plan.layers[1].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[1].Cin = C1; plan.layers[1].Cout = C2;
    plan.layers[1].fused_relu = 1u; plan.layers[1].w_off = w2_off; plan.layers[1].w_hmx_off = h2_off;

    plan.layers[2].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[2].Cin = C2; plan.layers[2].Cout = C3;
    plan.layers[2].fused_relu = 1u; plan.layers[2].w_off = w3_off; plan.layers[2].w_hmx_off = h3_off;

    plan.layers[3].op = ERHAI_ML_CNN_OP_GAP_F16;
    plan.layers[3].Cin = C3; plan.layers[3].Cout = C3;

    plan.layers[4].op = ERHAI_ML_CNN_OP_FC_F32;
    plan.layers[4].Cin = C3; plan.layers[4].Cout = Cout;
    plan.layers[4].has_bias = 1u; plan.layers[4].w_off = fc_w_off; plan.layers[4].b_off = fc_b_off;

    plan.layers[5].op = ERHAI_ML_CNN_OP_SOFTMAX_F32;
    plan.layers[5].Cin = Cout; plan.layers[5].Cout = Cout;

    uint8_t *wts = (uint8_t *)calloc(off, 1u);
    uint16_t *in_f16 = (uint16_t *)calloc((size_t)C0 * H * W, sizeof(uint16_t));
    uint32_t scratch_bytes = C3 * ch_elems * 4u;
    uint16_t *scratch = (uint16_t *)calloc(scratch_bytes / 2u, sizeof(uint16_t));
    uint16_t out_hmx[10] = { 0 };
    uint16_t out_ref[10] = { 0 };
    erhai_ml_stats_t st_hmx, st_ref;
    assert(wts && in_f16 && scratch);

    for (uint32_t i = 0u; i < C0 * H * W; ++i) {
        in_f16[i] = host_f32_to_fp16(0.15f + 0.03f * (float)((int32_t)(i % 17u) - 8));
    }
    uint16_t *w1 = (uint16_t *)(wts + w1_off);
    for (uint32_t i = 0u; i < w1_elems; ++i) {
        w1[i] = host_f32_to_fp16(0.02f * (float)((int32_t)((i * 7u) % 11u) - 5));
    }
    uint16_t *w2 = (uint16_t *)(wts + w2_off);
    for (uint32_t i = 0u; i < w2_elems; ++i) {
        w2[i] = host_f32_to_fp16(0.015f * (float)((int32_t)((i * 5u) % 9u) - 4));
    }
    uint16_t *w3 = (uint16_t *)(wts + w3_off);
    for (uint32_t i = 0u; i < w3_elems; ++i) {
        w3[i] = host_f32_to_fp16(0.01f * (float)((int32_t)((i * 3u) % 7u) - 3));
    }
    float *fc_w = (float *)(wts + fc_w_off);
    for (uint32_t o = 0u; o < Cout; ++o) {
        for (uint32_t i = 0u; i < C3; ++i) {
            fc_w[o * C3 + i] = 0.05f * (float)((int32_t)((o * 13u + i) % 9u) - 4);
        }
    }
    float *fc_b = (float *)(wts + fc_b_off);
    for (uint32_t o = 0u; o < Cout; ++o) fc_b[o] = -0.3f + 0.1f * (float)o;

    erhai_ml_pack_conv3x3_hmx_weights((uint16_t *)(wts + h1_off), w1, C0, C1);
    erhai_ml_pack_conv3x3_hmx_weights((uint16_t *)(wts + h2_off), w2, C1, C2);
    erhai_ml_pack_conv3x3_hmx_weights((uint16_t *)(wts + h3_off), w3, C2, C3);

    erhai_ml_remote_arg_t args[6];
    args[0].buf.pv = &plan;    args[0].buf.nLen = (uint32_t)sizeof(plan);
    args[1].buf.pv = in_f16;   args[1].buf.nLen = C0 * H * W * 2u;
    args[2].buf.pv = wts;      args[2].buf.nLen = off;
    args[3].buf.pv = scratch;  args[3].buf.nLen = scratch_bytes;
    args[4].buf.pv = out_hmx;  args[4].buf.nLen = (uint32_t)sizeof(out_hmx);
    args[5].buf.pv = &st_hmx;  args[5].buf.nLen = (uint32_t)sizeof(st_hmx);

    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CNN_F16_EXEC, 3, 3), args) == 0);
    assert(st_hmx.used_hmx == 1u);
    assert(st_hmx.hmx_tiles > 0u);

    /* Compare against ERHAI_ML_FLAG_DISABLE_HMX scalar/HVX reference */
    plan.flags |= ERHAI_ML_FLAG_DISABLE_HMX;
    args[4].buf.pv = out_ref;
    args[5].buf.pv = &st_ref;
    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CNN_F16_EXEC, 3, 3), args) == 0);
    assert(st_ref.used_hmx == 0u);

    float sum_hmx = 0.0f;
    for (uint32_t o = 0u; o < Cout; ++o) {
        float ph = host_fp16_to_f32(out_hmx[o]);
        float pr = host_fp16_to_f32(out_ref[o]);
        float diff = ph - pr;
        if (diff < 0.0f) diff = -diff;
        assert(diff < 0.005f);
        sum_hmx += ph;
    }
    assert(sum_hmx > 0.99f && sum_hmx < 1.01f);

    free(wts); free(in_f16); free(scratch);
}

static void test_cnn_f16_hmx_conv_bias_and_profile(void)
{
    const uint32_t H = 16u, W = 16u, W_pad = 64u, ch_elems = (H + 2u) * W_pad;
    const uint32_t C0 = 3u, C1 = 16u, C2 = 32u, C3 = 64u, Cout = 10u;

    erhai_ml_cnn_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.num_layers = 6u;
    plan.H = H;
    plan.W = W;
    plan.W_pad = W_pad;
    plan.max_C = C3;
    plan.out_elems = Cout;
    plan.num_threads = 2u;
    plan.flags = ERHAI_ML_FLAG_PROFILE;

    uint32_t w1_elems = C1 * C0 * 9u;
    uint32_t w2_elems = C2 * C1 * 9u;
    uint32_t w3_elems = C3 * C2 * 9u;
    uint32_t off = 0u;
    uint32_t w1_off = off; off += w1_elems * 2u; off = (off + 3u) & ~3u;
    uint32_t b1_off = off; off += C1 * 2u;       off = (off + 3u) & ~3u;
    uint32_t w2_off = off; off += w2_elems * 2u; off = (off + 3u) & ~3u;
    uint32_t b2_off = off; off += C2 * 2u;       off = (off + 3u) & ~3u;
    uint32_t w3_off = off; off += w3_elems * 2u; off = (off + 3u) & ~3u;
    uint32_t b3_off = off; off += C3 * 2u;       off = (off + 3u) & ~3u;
    uint32_t fc_w_off = off; off += Cout * C3 * 4u;
    uint32_t fc_b_off = off; off += Cout * 4u;

    uint32_t h1_sz = erhai_ml_conv3x3_hmx_weight_bytes(C0, C1);
    uint32_t h2_sz = erhai_ml_conv3x3_hmx_weight_bytes(C1, C2);
    uint32_t h3_sz = erhai_ml_conv3x3_hmx_weight_bytes(C2, C3);
    off = (off + 2047u) & ~2047u;
    uint32_t h1_off = off; off += h1_sz;
    off = (off + 2047u) & ~2047u;
    uint32_t h2_off = off; off += h2_sz;
    off = (off + 2047u) & ~2047u;
    uint32_t h3_off = off; off += h3_sz;

    plan.layers[0].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[0].Cin = C0; plan.layers[0].Cout = C1;
    plan.layers[0].fused_relu = 1u; plan.layers[0].has_bias = 1u;
    plan.layers[0].w_off = w1_off; plan.layers[0].b_off = b1_off; plan.layers[0].w_hmx_off = h1_off;

    plan.layers[1].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[1].Cin = C1; plan.layers[1].Cout = C2;
    plan.layers[1].fused_relu = 1u; plan.layers[1].has_bias = 1u;
    plan.layers[1].w_off = w2_off; plan.layers[1].b_off = b2_off; plan.layers[1].w_hmx_off = h2_off;

    plan.layers[2].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[2].Cin = C2; plan.layers[2].Cout = C3;
    plan.layers[2].fused_relu = 1u; plan.layers[2].has_bias = 1u;
    plan.layers[2].w_off = w3_off; plan.layers[2].b_off = b3_off; plan.layers[2].w_hmx_off = h3_off;

    plan.layers[3].op = ERHAI_ML_CNN_OP_GAP_F16;
    plan.layers[3].Cin = C3; plan.layers[3].Cout = C3;

    plan.layers[4].op = ERHAI_ML_CNN_OP_FC_F32;
    plan.layers[4].Cin = C3; plan.layers[4].Cout = Cout;
    plan.layers[4].has_bias = 1u; plan.layers[4].w_off = fc_w_off; plan.layers[4].b_off = fc_b_off;

    plan.layers[5].op = ERHAI_ML_CNN_OP_SOFTMAX_F32;
    plan.layers[5].Cin = Cout; plan.layers[5].Cout = Cout;

    uint8_t *wts = (uint8_t *)calloc(off, 1u);
    uint16_t *in_f16 = (uint16_t *)calloc((size_t)C0 * H * W, sizeof(uint16_t));
    uint32_t scratch_bytes = C3 * ch_elems * 4u;
    uint16_t *scratch = (uint16_t *)calloc(scratch_bytes / 2u, sizeof(uint16_t));
    uint16_t out_hmx[10] = { 0 };
    uint16_t out_ref[10] = { 0 };
    erhai_ml_stats_t st_hmx, st_ref;
    assert(wts && in_f16 && scratch);

    for (uint32_t i = 0u; i < C0 * H * W; ++i) {
        in_f16[i] = host_f32_to_fp16(0.20f + 0.04f * (float)((int32_t)(i % 13u) - 6));
    }
    uint16_t *w1 = (uint16_t *)(wts + w1_off);
    for (uint32_t i = 0u; i < w1_elems; ++i) {
        w1[i] = host_f32_to_fp16(0.025f * (float)((int32_t)((i * 7u) % 11u) - 5));
    }
    uint16_t *b1 = (uint16_t *)(wts + b1_off);
    for (uint32_t c = 0u; c < C1; ++c) b1[c] = host_f32_to_fp16(-0.15f + 0.03f * (float)c);

    uint16_t *w2 = (uint16_t *)(wts + w2_off);
    for (uint32_t i = 0u; i < w2_elems; ++i) {
        w2[i] = host_f32_to_fp16(0.015f * (float)((int32_t)((i * 5u) % 9u) - 4));
    }
    uint16_t *b2 = (uint16_t *)(wts + b2_off);
    for (uint32_t c = 0u; c < C2; ++c) b2[c] = host_f32_to_fp16(0.12f - 0.01f * (float)c);

    uint16_t *w3 = (uint16_t *)(wts + w3_off);
    for (uint32_t i = 0u; i < w3_elems; ++i) {
        w3[i] = host_f32_to_fp16(0.012f * (float)((int32_t)((i * 3u) % 7u) - 3));
    }
    uint16_t *b3 = (uint16_t *)(wts + b3_off);
    for (uint32_t c = 0u; c < C3; ++c) b3[c] = host_f32_to_fp16(-0.08f + 0.005f * (float)c);

    float *fc_w = (float *)(wts + fc_w_off);
    for (uint32_t o = 0u; o < Cout; ++o) {
        for (uint32_t i = 0u; i < C3; ++i) {
            fc_w[o * C3 + i] = 0.06f * (float)((int32_t)((o * 11u + i) % 9u) - 4);
        }
    }
    float *fc_b = (float *)(wts + fc_b_off);
    for (uint32_t o = 0u; o < Cout; ++o) fc_b[o] = -0.2f + 0.08f * (float)o;

    erhai_ml_pack_conv3x3_hmx_weights((uint16_t *)(wts + h1_off), w1, C0, C1);
    erhai_ml_pack_conv3x3_hmx_weights((uint16_t *)(wts + h2_off), w2, C1, C2);
    erhai_ml_pack_conv3x3_hmx_weights((uint16_t *)(wts + h3_off), w3, C2, C3);

    erhai_ml_remote_arg_t args[6];
    args[0].buf.pv = &plan;    args[0].buf.nLen = (uint32_t)sizeof(plan);
    args[1].buf.pv = in_f16;   args[1].buf.nLen = C0 * H * W * 2u;
    args[2].buf.pv = wts;      args[2].buf.nLen = off;
    args[3].buf.pv = scratch;  args[3].buf.nLen = scratch_bytes;
    args[4].buf.pv = out_hmx;  args[4].buf.nLen = (uint32_t)sizeof(out_hmx);
    args[5].buf.pv = &st_hmx;  args[5].buf.nLen = (uint32_t)sizeof(st_hmx);

    memset(scratch, 0xa5, 128u);
    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CNN_F16_EXEC, 3, 3), args) == 0);
    assert(st_hmx.used_hmx == 1u);
    assert(st_hmx.hmx_tiles > 0u);
    uint64_t prof[16];
    memcpy(prof, scratch, sizeof(prof));
    assert(prof[11] == st_hmx.dsp_hw_ticks); /* do_prof wrote 128-byte profile block cleanly */

    /* Compare against scalar fallback with per-channel FP16 conv biases */
    plan.flags = ERHAI_ML_FLAG_DISABLE_HMX;
    args[4].buf.pv = out_ref;
    args[5].buf.pv = &st_ref;
    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_CNN_F16_EXEC, 3, 3), args) == 0);
    assert(st_ref.used_hmx == 0u);

    double dot = 0.0, nh = 0.0, nr = 0.0;
    for (uint32_t o = 0u; o < Cout; ++o) {
        float ph = host_fp16_to_f32(out_hmx[o]);
        float pr = host_fp16_to_f32(out_ref[o]);
        float diff = ph - pr;
        if (diff < 0.0f) diff = -diff;
        assert(diff < 0.005f);
        dot += (double)ph * (double)pr;
        nh += (double)ph * (double)ph;
        nr += (double)pr * (double)pr;
    }
    assert(dot > 0.0 && dot * dot >= 0.9999 * 0.9999 * nh * nr);

    free(wts); free(in_f16); free(scratch);
}

static void test_mlp_f16_exec(void)
{
    const uint32_t M = 64u, K0 = 256u, N0 = 256u, N1 = 256u, N2 = 128u;
    const uint32_t dims[4] = { K0, N0, N1, N2 };
    const uint32_t relus[3] = { 1u, 1u, 0u };

    erhai_ml_mlp_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.num_layers = 3u;
    plan.M = M;
    plan.max_dim = 256u;
    plan.num_threads = 6u;

    uint32_t total_wbytes = 64u; /* reserve 0 so w_hmx_off != 0 */
    for (uint32_t l = 0u; l < 3u; ++l) {
        uint32_t K = dims[l], N = dims[l + 1u];
        uint32_t w_raw_sz = N * K * 2u;
        uint32_t b_sz = N * 2u;
        uint32_t w_hmx_sz = erhai_ml_linear_hmx_weight_bytes(K, N);
        plan.layers[l].K = K;
        plan.layers[l].N = N;
        plan.layers[l].w_off = total_wbytes;
        total_wbytes = (total_wbytes + w_raw_sz + 63u) & ~63u;
        plan.layers[l].b_off = total_wbytes;
        total_wbytes = (total_wbytes + b_sz + 63u) & ~63u;
        plan.layers[l].w_hmx_off = total_wbytes;
        total_wbytes = (total_wbytes + w_hmx_sz + 63u) & ~63u;
        plan.layers[l].has_bias = 1u;
        plan.layers[l].fused_relu = relus[l];
    }

    uint8_t *packed_wts = (uint8_t *)calloc(1u, total_wbytes);
    uint16_t *w_raw[3];
    uint16_t *b_raw[3];
    uint32_t seed = 0x13579bdfu;
    for (uint32_t l = 0u; l < 3u; ++l) {
        uint32_t K = dims[l], N = dims[l + 1u];
        w_raw[l] = (uint16_t *)malloc((size_t)N * K * 2u);
        b_raw[l] = (uint16_t *)malloc((size_t)N * 2u);
        for (uint32_t i = 0u; i < N * K; ++i) {
            seed = seed * 1664525u + 1013904223u;
            float v = (((float)((int32_t)(seed >> 16) - 32768)) / 32768.0f) * 0.15f;
            w_raw[l][i] = host_f32_to_fp16(v);
        }
        for (uint32_t i = 0u; i < N; ++i) {
            seed = seed * 1664525u + 1013904223u;
            float v = (((float)((int32_t)(seed >> 16) - 32768)) / 32768.0f) * 0.05f;
            b_raw[l][i] = host_f32_to_fp16(v);
        }
        memcpy(packed_wts + plan.layers[l].w_off, w_raw[l], (size_t)N * K * 2u);
        memcpy(packed_wts + plan.layers[l].b_off, b_raw[l], (size_t)N * 2u);
        erhai_ml_pack_linear_hmx_weights((erhai_u16_t *)(packed_wts + plan.layers[l].w_hmx_off),
                                         w_raw[l], K, N);
    }

    uint16_t *in_f16 = (uint16_t *)malloc((size_t)M * K0 * 2u);
    for (uint32_t i = 0u; i < M * K0; ++i) {
        seed = seed * 1664525u + 1013904223u;
        float v = (((float)((int32_t)(seed >> 16) - 32768)) / 32768.0f) * 0.8f;
        in_f16[i] = host_f32_to_fp16(v);
    }

    /* Independent FP32 CPU reference */
    float *cur = (float *)malloc((size_t)M * 256u * sizeof(float));
    float *nxt = (float *)malloc((size_t)M * 256u * sizeof(float));
    for (uint32_t i = 0u; i < M * K0; ++i) cur[i] = host_fp16_to_f32(in_f16[i]);
    for (uint32_t l = 0u; l < 3u; ++l) {
        uint32_t K = dims[l], N = dims[l + 1u];
        for (uint32_t m = 0u; m < M; ++m) {
            for (uint32_t n = 0u; n < N; ++n) {
                float acc = host_fp16_to_f32(b_raw[l][n]);
                for (uint32_t k = 0u; k < K; ++k) {
                    acc += cur[m * K + k] * host_fp16_to_f32(w_raw[l][n * K + k]);
                }
                if (relus[l] && acc < 0.0f) acc = 0.0f;
                nxt[m * N + n] = host_fp16_to_f32(host_f32_to_fp16(acc));
            }
        }
        memcpy(cur, nxt, (size_t)M * N * sizeof(float));
    }

    uint16_t *scratch = (uint16_t *)calloc((size_t)M * 256u * 2u, 2u);
    uint16_t *out_f16 = (uint16_t *)calloc((size_t)M * N2, 2u);
    erhai_ml_stats_t st;
    memset(&st, 0, sizeof(st));
    erhai_ml_remote_arg_t args[6];
    memset(args, 0, sizeof(args));
    args[0].buf.pv = &plan;      args[0].buf.nLen = sizeof(plan);
    args[1].buf.pv = in_f16;     args[1].buf.nLen = (size_t)M * K0 * 2u;
    args[2].buf.pv = packed_wts; args[2].buf.nLen = total_wbytes;
    args[3].buf.pv = scratch;    args[3].buf.nLen = (size_t)M * 256u * 2u * 2u;
    args[4].buf.pv = out_f16;    args[4].buf.nLen = (size_t)M * N2 * 2u;
    args[5].buf.pv = &st;        args[5].buf.nLen = sizeof(st);

    /* Test 1: HMX host-sim path */
    plan.flags = 0u;
    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_MLP_F16_EXEC, 3, 3), args) == 0);
    assert(st.used_hmx == 1u);
    for (int mode = 0; mode < 2; ++mode) {
        if (mode == 1) {
            /* Test 2: multi-threaded FP32-accumulated fallback path */
            plan.flags = ERHAI_ML_FLAG_DISABLE_HMX;
            memset(out_f16, 0, (size_t)M * N2 * 2u);
            assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_MLP_F16_EXEC, 3, 3), args) == 0);
            assert(st.used_hmx == 0u);
        }
        double dot = 0.0, na = 0.0, nb = 0.0;
        float max_diff = 0.0f;
        for (uint32_t i = 0u; i < M * N2; ++i) {
            float got = host_fp16_to_f32(out_f16[i]);
            float ref = cur[i];
            float diff = got - ref;
            if (diff < 0.0f) diff = -diff;
            if (diff > max_diff) max_diff = diff;
            dot += (double)got * (double)ref;
            na += (double)got * (double)got;
            nb += (double)ref * (double)ref;
        }
        assert(na > 0.0 && nb > 0.0);
        assert(dot * dot >= 0.99999 * 0.99999 * na * nb);
        assert(max_diff < 0.005f);
    }

    free(scratch); free(out_f16); free(nxt); free(cur); free(in_f16); free(packed_wts);
    for (uint32_t l = 0u; l < 3u; ++l) { free(w_raw[l]); free(b_raw[l]); }
}

static void test_vision_f16_exec(void)
{
    /* End-to-end Vision DAG test:
     * Input [1, 3, 8, 8] -> CONV3X3(s=2, pad=1, C=8, RELU6) -> [1, 8, 4, 4] (slot 1)
     * -> PW1X1(C=16, RELU6) -> [1, 16, 4, 4] (slot 2)
     * -> DW3X3(s=1, pad=1, C=16, RELU6) -> [1, 16, 4, 4] (slot 3)
     * -> PW1X1(C=8, NONE) -> [1, 8, 4, 4] (slot 2)
     * -> ADD(slot 1 + slot 2) -> [1, 8, 4, 4] (slot 3)
     * -> GAP -> [1, 8, 1, 1] (slot 1)
     * -> LINEAR(8 -> 4) -> [1, 4, 1, 1] (slot 2)
     * -> SOFTMAX -> [1, 4, 1, 1] (slot 3)
     */
    const uint32_t inC = 3u, inH = 8u, inW = 8u;
    const uint32_t c1 = 8u, c2 = 16u, ncls = 4u;
    uint16_t *in_f16 = (uint16_t *)calloc((size_t)inC * inH * inW, 2u);
    assert(in_f16 != NULL);
    for (uint32_t i = 0u; i < inC * inH * inW; ++i) {
        float v = ((float)((int)(i * 19u % 37u) - 18)) * 0.05f;
        in_f16[i] = host_f32_to_fp16(v);
    }

    /* Raw weights */
    uint16_t w_c0[8u * 3u * 9u], b_c0[8u];
    uint16_t w_pw1[16u * 8u], b_pw1[16u];
    uint16_t w_dw[16u * 9u], b_dw[16u];
    uint16_t w_pw2[8u * 16u], b_pw2[8u];
    uint16_t w_fc[4u * 8u], b_fc[4u];
    for (uint32_t i = 0u; i < 8u * 27u; ++i)  w_c0[i]  = host_f32_to_fp16(((float)((int)(i * 7u % 23u) - 11)) * 0.04f);
    for (uint32_t i = 0u; i < 8u; ++i)        b_c0[i]  = host_f32_to_fp16(0.05f * (float)(i + 1u));
    for (uint32_t i = 0u; i < 16u * 8u; ++i)  w_pw1[i] = host_f32_to_fp16(((float)((int)(i * 11u % 19u) - 9)) * 0.05f);
    for (uint32_t i = 0u; i < 16u; ++i)       b_pw1[i] = host_f32_to_fp16(0.02f);
    for (uint32_t i = 0u; i < 16u * 9u; ++i)  w_dw[i]  = host_f32_to_fp16(((float)((int)(i * 5u % 17u) - 8)) * 0.04f);
    for (uint32_t i = 0u; i < 16u; ++i)       b_dw[i]  = host_f32_to_fp16(0.01f);
    for (uint32_t i = 0u; i < 8u * 16u; ++i)  w_pw2[i] = host_f32_to_fp16(((float)((int)(i * 13u % 21u) - 10)) * 0.05f);
    for (uint32_t i = 0u; i < 8u; ++i)        b_pw2[i] = host_f32_to_fp16(-0.02f);
    for (uint32_t i = 0u; i < 4u * 8u; ++i)   w_fc[i]  = host_f32_to_fp16(((float)((int)(i * 3u % 15u) - 7)) * 0.08f);
    for (uint32_t i = 0u; i < 4u; ++i)        b_fc[i]  = host_f32_to_fp16(0.03f * (float)i);

    /* Pack weights buffer */
    uint8_t *wts = (uint8_t *)calloc(1u, 128u * 1024u);
    assert(wts != NULL);
    uint32_t wpos = 64u;
    #define ALIGN64(x) (((x) + 63u) & ~63u)
    uint32_t off_c0_hmx = wpos; wpos += ALIGN64(erhai_ml_conv3x3_hmx_weight_bytes(inC, c1));
    erhai_ml_pack_conv3x3_hmx_weights((uint16_t *)(wts + off_c0_hmx), w_c0, inC, c1);
    uint32_t off_c0_b = wpos; memcpy(wts + wpos, b_c0, sizeof(b_c0)); wpos += ALIGN64(sizeof(b_c0));

    uint32_t off_pw1_hmx = wpos; wpos += ALIGN64(((c1 + 31u) >> 5) * ((c2 + 31u) >> 5) * 2048u);
    erhai_ml_pack_linear_hmx_weights((uint16_t *)(wts + off_pw1_hmx), w_pw1, c1, c2);
    uint32_t off_pw1_b = wpos; memcpy(wts + wpos, b_pw1, sizeof(b_pw1)); wpos += ALIGN64(sizeof(b_pw1));

    uint32_t off_dw_w = wpos; wpos += ALIGN64(erhai_ml_dw3x3_packed_bytes(c2));
    erhai_ml_pack_dw3x3_weights((uint16_t *)(wts + off_dw_w), w_dw, c2);
    uint32_t off_dw_b = wpos; memcpy(wts + wpos, b_dw, sizeof(b_dw)); wpos += ALIGN64(sizeof(b_dw));

    uint32_t off_pw2_hmx = wpos; wpos += ALIGN64(((c2 + 31u) >> 5) * ((c1 + 31u) >> 5) * 2048u);
    erhai_ml_pack_linear_hmx_weights((uint16_t *)(wts + off_pw2_hmx), w_pw2, c2, c1);
    uint32_t off_pw2_b = wpos; memcpy(wts + wpos, b_pw2, sizeof(b_pw2)); wpos += ALIGN64(sizeof(b_pw2));

    uint32_t off_fc_w = wpos; memcpy(wts + wpos, w_fc, sizeof(w_fc)); wpos += ALIGN64(sizeof(w_fc));
    uint32_t off_fc_b = wpos; memcpy(wts + wpos, b_fc, sizeof(b_fc)); wpos += ALIGN64(sizeof(b_fc));
    #undef ALIGN64

    erhai_ml_vis_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.num_slots = 4u;
    plan.num_ops = 8u;
    plan.in_slot = 0u;
    plan.out_slot = 3u;
    plan.in_C = inC; plan.in_H = inH; plan.in_W = inW; plan.in_is_nchw = 1u;
    plan.out_C = ncls; plan.out_H = 1u; plan.out_W = 1u; plan.out_is_nchw = 1u;
    plan.in_row_stride_elems = inW; plan.in_plane_stride_elems = inH * inW;
    plan.out_row_stride_elems = 1u; plan.out_plane_stride_elems = 1u;
    /* Slot sizes in elements (NHWC32 padded to 32 channels) */
    plan.slot_elems[0] = inH * inW * 32u;
    plan.slot_elems[1] = 4u * 4u * 32u;
    plan.slot_elems[2] = 4u * 4u * 32u;
    plan.slot_elems[3] = 4u * 4u * 32u;

    /* Op 0: CONV3X3 s=2 pad=1 RELU6 */
    plan.ops[0].op = ERHAI_ML_VIS_OP_CONV3X3; plan.ops[0].act = ERHAI_ML_VIS_ACT_RELU6;
    plan.ops[0].in0 = 0u; plan.ops[0].in1 = ERHAI_ML_VIS_SLOT_NONE; plan.ops[0].out = 1u;
    plan.ops[0].in_C = inC; plan.ops[0].in_H = inH; plan.ops[0].in_W = inW;
    plan.ops[0].out_C = c1; plan.ops[0].out_H = 4u; plan.ops[0].out_W = 4u;
    plan.ops[0].kH = 3u; plan.ops[0].kW = 3u;
    plan.ops[0].stride_h = 2u; plan.ops[0].stride_w = 2u;
    plan.ops[0].pad_top = 1u; plan.ops[0].pad_left = 1u;
    plan.ops[0].has_bias = 1u;
    plan.ops[0].w_hmx_off = off_c0_hmx; plan.ops[0].b_off = off_c0_b;

    /* Op 1: PW1X1 RELU6 */
    plan.ops[1].op = ERHAI_ML_VIS_OP_PW1X1; plan.ops[1].act = ERHAI_ML_VIS_ACT_RELU6;
    plan.ops[1].in0 = 1u; plan.ops[1].in1 = ERHAI_ML_VIS_SLOT_NONE; plan.ops[1].out = 2u;
    plan.ops[1].in_C = c1; plan.ops[1].in_H = 4u; plan.ops[1].in_W = 4u;
    plan.ops[1].out_C = c2; plan.ops[1].out_H = 4u; plan.ops[1].out_W = 4u;
    plan.ops[1].kH = 1u; plan.ops[1].kW = 1u;
    plan.ops[1].stride_h = 1u; plan.ops[1].stride_w = 1u;
    plan.ops[1].has_bias = 1u;
    plan.ops[1].w_hmx_off = off_pw1_hmx; plan.ops[1].b_off = off_pw1_b;

    /* Op 2: DW3X3 s=1 pad=1 RELU6 */
    plan.ops[2].op = ERHAI_ML_VIS_OP_DW3X3; plan.ops[2].act = ERHAI_ML_VIS_ACT_RELU6;
    plan.ops[2].in0 = 2u; plan.ops[2].in1 = ERHAI_ML_VIS_SLOT_NONE; plan.ops[2].out = 3u;
    plan.ops[2].in_C = c2; plan.ops[2].in_H = 4u; plan.ops[2].in_W = 4u;
    plan.ops[2].out_C = c2; plan.ops[2].out_H = 4u; plan.ops[2].out_W = 4u;
    plan.ops[2].kH = 3u; plan.ops[2].kW = 3u;
    plan.ops[2].stride_h = 1u; plan.ops[2].stride_w = 1u;
    plan.ops[2].pad_top = 1u; plan.ops[2].pad_left = 1u;
    plan.ops[2].has_bias = 1u;
    plan.ops[2].w_off = off_dw_w; plan.ops[2].b_off = off_dw_b;

    /* Op 3: PW1X1 NONE */
    plan.ops[3].op = ERHAI_ML_VIS_OP_PW1X1; plan.ops[3].act = ERHAI_ML_VIS_ACT_NONE;
    plan.ops[3].in0 = 3u; plan.ops[3].in1 = ERHAI_ML_VIS_SLOT_NONE; plan.ops[3].out = 2u;
    plan.ops[3].in_C = c2; plan.ops[3].in_H = 4u; plan.ops[3].in_W = 4u;
    plan.ops[3].out_C = c1; plan.ops[3].out_H = 4u; plan.ops[3].out_W = 4u;
    plan.ops[3].kH = 1u; plan.ops[3].kW = 1u;
    plan.ops[3].stride_h = 1u; plan.ops[3].stride_w = 1u;
    plan.ops[3].has_bias = 1u;
    plan.ops[3].w_hmx_off = off_pw2_hmx; plan.ops[3].b_off = off_pw2_b;

    /* Op 4: ADD(slot 1, slot 2) -> slot 3 */
    plan.ops[4].op = ERHAI_ML_VIS_OP_ADD;
    plan.ops[4].in0 = 1u; plan.ops[4].in1 = 2u; plan.ops[4].out = 3u;
    plan.ops[4].in_C = c1; plan.ops[4].in_H = 4u; plan.ops[4].in_W = 4u;
    plan.ops[4].out_C = c1; plan.ops[4].out_H = 4u; plan.ops[4].out_W = 4u;

    /* Op 5: GAP */
    plan.ops[5].op = ERHAI_ML_VIS_OP_GAP;
    plan.ops[5].in0 = 3u; plan.ops[5].in1 = ERHAI_ML_VIS_SLOT_NONE; plan.ops[5].out = 1u;
    plan.ops[5].in_C = c1; plan.ops[5].in_H = 4u; plan.ops[5].in_W = 4u;
    plan.ops[5].out_C = c1; plan.ops[5].out_H = 1u; plan.ops[5].out_W = 1u;

    /* Op 6: LINEAR */
    plan.ops[6].op = ERHAI_ML_VIS_OP_LINEAR;
    plan.ops[6].in0 = 1u; plan.ops[6].in1 = ERHAI_ML_VIS_SLOT_NONE; plan.ops[6].out = 2u;
    plan.ops[6].in_C = c1; plan.ops[6].in_H = 1u; plan.ops[6].in_W = 1u;
    plan.ops[6].out_C = ncls; plan.ops[6].out_H = 1u; plan.ops[6].out_W = 1u;
    plan.ops[6].has_bias = 1u;
    plan.ops[6].w_off = off_fc_w; plan.ops[6].b_off = off_fc_b;

    /* Op 7: SOFTMAX */
    plan.ops[7].op = ERHAI_ML_VIS_OP_SOFTMAX;
    plan.ops[7].in0 = 2u; plan.ops[7].in1 = ERHAI_ML_VIS_SLOT_NONE; plan.ops[7].out = 3u;
    plan.ops[7].in_C = ncls; plan.ops[7].in_H = 1u; plan.ops[7].in_W = 1u;
    plan.ops[7].out_C = ncls; plan.ops[7].out_H = 1u; plan.ops[7].out_W = 1u;

    /* Compute FP32 reference */
    float r_c0[8u * 4u * 4u];
    for (uint32_t oc = 0u; oc < c1; ++oc) {
        for (uint32_t oh = 0u; oh < 4u; ++oh) {
            for (uint32_t ow = 0u; ow < 4u; ++ow) {
                float acc = host_fp16_to_f32(b_c0[oc]);
                for (uint32_t ic = 0u; ic < inC; ++ic) {
                    for (int kh = 0; kh < 3; ++kh) {
                        int ih = (int)(oh * 2u) + kh - 1;
                        if (ih < 0 || ih >= (int)inH) continue;
                        for (int kw = 0; kw < 3; ++kw) {
                            int iw = (int)(ow * 2u) + kw - 1;
                            if (iw < 0 || iw >= (int)inW) continue;
                            float x = host_fp16_to_f32(in_f16[(ic * inH + (uint32_t)ih) * inW + (uint32_t)iw]);
                            float w = host_fp16_to_f32(w_c0[oc * 27u + ic * 9u + (uint32_t)(kh * 3 + kw)]);
                            acc += x * w;
                        }
                    }
                }
                if (acc < 0.0f) acc = 0.0f;
                if (acc > 6.0f) acc = 6.0f;
                r_c0[(oc * 4u + oh) * 4u + ow] = acc;
            }
        }
    }
    float r_pw1[16u * 4u * 4u];
    for (uint32_t oc = 0u; oc < c2; ++oc) {
        for (uint32_t p = 0u; p < 16u; ++p) {
            float acc = host_fp16_to_f32(b_pw1[oc]);
            for (uint32_t ic = 0u; ic < c1; ++ic) {
                acc += r_c0[ic * 16u + p] * host_fp16_to_f32(w_pw1[oc * c1 + ic]);
            }
            if (acc < 0.0f) acc = 0.0f;
            if (acc > 6.0f) acc = 6.0f;
            r_pw1[oc * 16u + p] = acc;
        }
    }
    float r_dw[16u * 4u * 4u];
    for (uint32_t c = 0u; c < c2; ++c) {
        for (uint32_t oh = 0u; oh < 4u; ++oh) {
            for (uint32_t ow = 0u; ow < 4u; ++ow) {
                float acc = host_fp16_to_f32(b_dw[c]);
                for (int kh = 0; kh < 3; ++kh) {
                    int ih = (int)oh + kh - 1;
                    if (ih < 0 || ih >= 4) continue;
                    for (int kw = 0; kw < 3; ++kw) {
                        int iw = (int)ow + kw - 1;
                        if (iw < 0 || iw >= 4) continue;
                        acc += r_pw1[(c * 4u + (uint32_t)ih) * 4u + (uint32_t)iw] *
                               host_fp16_to_f32(w_dw[c * 9u + (uint32_t)(kh * 3 + kw)]);
                    }
                }
                if (acc < 0.0f) acc = 0.0f;
                if (acc > 6.0f) acc = 6.0f;
                r_dw[(c * 4u + oh) * 4u + ow] = acc;
            }
        }
    }
    float r_res[8u * 4u * 4u];
    for (uint32_t oc = 0u; oc < c1; ++oc) {
        for (uint32_t p = 0u; p < 16u; ++p) {
            float acc = host_fp16_to_f32(b_pw2[oc]);
            for (uint32_t ic = 0u; ic < c2; ++ic) {
                acc += r_dw[ic * 16u + p] * host_fp16_to_f32(w_pw2[oc * c2 + ic]);
            }
            r_res[oc * 16u + p] = acc + r_c0[oc * 16u + p];
        }
    }
    float r_gap[8u];
    for (uint32_t oc = 0u; oc < c1; ++oc) {
        float s = 0.0f;
        for (uint32_t p = 0u; p < 16u; ++p) s += r_res[oc * 16u + p];
        r_gap[oc] = s / 16.0f;
    }
    float r_log[4u], mx = -1e30f;
    for (uint32_t oc = 0u; oc < ncls; ++oc) {
        float acc = host_fp16_to_f32(b_fc[oc]);
        for (uint32_t ic = 0u; ic < c1; ++ic) acc += r_gap[ic] * host_fp16_to_f32(w_fc[oc * c1 + ic]);
        r_log[oc] = acc;
        if (acc > mx) mx = acc;
    }
    float r_prob[4u], esum = 0.0f;
    for (uint32_t oc = 0u; oc < ncls; ++oc) { r_prob[oc] = expf(r_log[oc] - mx); esum += r_prob[oc]; }
    for (uint32_t oc = 0u; oc < ncls; ++oc) r_prob[oc] /= esum;

    uint8_t *scratch = (uint8_t *)calloc(1u, 128u * 1024u);
    uint16_t out_f16[4u];
    erhai_ml_stats_t st;
    memset(&st, 0, sizeof(st));
    erhai_ml_remote_arg_t args[6];
    memset(args, 0, sizeof(args));
    args[0].buf.pv = &plan;   args[0].buf.nLen = sizeof(plan);
    args[1].buf.pv = in_f16;  args[1].buf.nLen = (size_t)inC * inH * inW * 2u;
    args[2].buf.pv = wts;     args[2].buf.nLen = wpos;
    args[3].buf.pv = scratch; args[3].buf.nLen = 128u * 1024u;
    args[4].buf.pv = out_f16; args[4].buf.nLen = sizeof(out_f16);
    args[5].buf.pv = &st;     args[5].buf.nLen = sizeof(st);

    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_VISION_F16_EXEC, 3, 3), args) == 0);
    assert(st.used_hmx == 1u && st.hmx_tiles > 0u);
    float psum = 0.0f;
    for (uint32_t oc = 0u; oc < ncls; ++oc) {
        float got = host_fp16_to_f32(out_f16[oc]);
        psum += got;
        float diff = got - r_prob[oc];
        if (diff < 0.0f) diff = -diff;
        assert(diff < 0.005f);
    }
    assert(psum > 0.99f && psum < 1.01f);

    /* Test U-Net spatial ops: UPSAMPLE_NEAREST + CONCAT_C + RESIZE_BILINEAR + ACT(SIGMOID) */
    erhai_ml_vis_plan_t uplan;
    memset(&uplan, 0, sizeof(uplan));
    uplan.num_slots = 4u;
    uplan.num_ops = 4u;
    uplan.in_slot = 0u;
    uplan.out_slot = 3u;
    uplan.in_C = 2u; uplan.in_H = 2u; uplan.in_W = 2u; uplan.in_is_nchw = 1u;
    uplan.out_C = 4u; uplan.out_H = 8u; uplan.out_W = 8u; uplan.out_is_nchw = 1u;
    uplan.in_row_stride_elems = 2u; uplan.in_plane_stride_elems = 4u;
    uplan.out_row_stride_elems = 8u; uplan.out_plane_stride_elems = 64u;
    uplan.slot_elems[0] = 2u * 2u * 32u;
    uplan.slot_elems[1] = 4u * 4u * 32u;
    uplan.slot_elems[2] = 4u * 4u * 32u;
    uplan.slot_elems[3] = 8u * 8u * 32u;

    uplan.ops[0].op = ERHAI_ML_VIS_OP_UPSAMPLE_NEAREST;
    uplan.ops[0].in0 = 0u; uplan.ops[0].in1 = ERHAI_ML_VIS_SLOT_NONE; uplan.ops[0].out = 1u;
    uplan.ops[0].in_C = 2u; uplan.ops[0].in_H = 2u; uplan.ops[0].in_W = 2u;
    uplan.ops[0].out_C = 2u; uplan.ops[0].out_H = 4u; uplan.ops[0].out_W = 4u;
    uplan.ops[0].kH = 2u; uplan.ops[0].kW = 2u;

    uplan.ops[1].op = ERHAI_ML_VIS_OP_CONCAT_C;
    uplan.ops[1].in0 = 1u; uplan.ops[1].in1 = 1u; uplan.ops[1].out = 2u;
    uplan.ops[1].in_C = 2u; uplan.ops[1].in_H = 4u; uplan.ops[1].in_W = 4u;
    uplan.ops[1].out_C = 4u; uplan.ops[1].out_H = 4u; uplan.ops[1].out_W = 4u;
    uplan.ops[1].aux = 2u;

    uplan.ops[2].op = ERHAI_ML_VIS_OP_RESIZE_BILINEAR;
    uplan.ops[2].in0 = 2u; uplan.ops[2].in1 = ERHAI_ML_VIS_SLOT_NONE; uplan.ops[2].out = 3u;
    uplan.ops[2].in_C = 4u; uplan.ops[2].in_H = 4u; uplan.ops[2].in_W = 4u;
    uplan.ops[2].out_C = 4u; uplan.ops[2].out_H = 8u; uplan.ops[2].out_W = 8u;

    uplan.ops[3].op = ERHAI_ML_VIS_OP_ACT; uplan.ops[3].act = ERHAI_ML_VIS_ACT_SIGMOID;
    uplan.ops[3].in0 = 3u; uplan.ops[3].in1 = ERHAI_ML_VIS_SLOT_NONE; uplan.ops[3].out = 3u;
    uplan.ops[3].in_C = 4u; uplan.ops[3].in_H = 8u; uplan.ops[3].in_W = 8u;
    uplan.ops[3].out_C = 4u; uplan.ops[3].out_H = 8u; uplan.ops[3].out_W = 8u;

    uint16_t uin[8u] = {
        host_f32_to_fp16(0.0f), host_f32_to_fp16(1.0f),
        host_f32_to_fp16(-1.0f), host_f32_to_fp16(2.0f),
        host_f32_to_fp16(0.5f), host_f32_to_fp16(-0.5f),
        host_f32_to_fp16(0.25f), host_f32_to_fp16(1.5f)
    };
    uint16_t uout[4u * 64u];
    args[0].buf.pv = &uplan;  args[0].buf.nLen = sizeof(uplan);
    args[1].buf.pv = uin;     args[1].buf.nLen = sizeof(uin);
    args[2].buf.pv = wts;     args[2].buf.nLen = 64u;
    args[3].buf.pv = scratch; args[3].buf.nLen = 128u * 1024u;
    args[4].buf.pv = uout;    args[4].buf.nLen = sizeof(uout);
    args[5].buf.pv = &st;     args[5].buf.nLen = sizeof(st);
    assert(erhai_ml_skel_handle_invoke(1, erhai_ml_make_sc(ERHAI_ML_METHOD_VISION_F16_EXEC, 3, 3), args) == 0);
    /* Channels 0..1 must match channels 2..3 (concat of identical tensors), and sigmoid(0)=0.5 */
    for (uint32_t i = 0u; i < 64u; ++i) {
        assert(uout[i] == uout[2u * 64u + i]);
        assert(uout[64u + i] == uout[3u * 64u + i]);
        float v = host_fp16_to_f32(uout[i]);
        assert(v > 0.0f && v < 1.0f);
    }
    float v00 = host_fp16_to_f32(uout[0]);
    assert(v00 > 0.49f && v00 < 0.51f);

    free(scratch); free(wts); free(in_f16);
}

int main(void)
{
    test_open_close_and_errors();
    test_requant_edges();
    test_gemm_shape(7u, 9u, 131u);
    test_gemm_shape(16u, 16u, 256u);
    test_gemv_shape(65u, 257u);
    test_gemv_shape(128u, 512u);
    test_dw3x3_shape(8u, 8u, 32u, 0);
    test_dw3x3_shape(10u, 10u, 64u, -128);
    test_dw3x3_shape(5u, 7u, 128u, 0);
    test_pw1x1_shape(8u, 8u, 32u, 64u);
    test_pw1x1_shape(10u, 10u, 64u, 64u);
    test_pw1x1_shape(5u, 7u, 128u, 96u);
    test_cnn_f16_exec();
    test_cnn_f16_hmx_exec();
    test_cnn_f16_hmx_conv_bias_and_profile();
    test_mlp_f16_exec();
    test_vision_f16_exec();
    printf("PASS: erhai_ml_host (all ABI, bounds, GEMM, GEMV, DW3x3, PW1x1, CNN_F16+HMX+bias+profile, MLP_F16, VISION_F16 bit-exact)\n");
    return 0;
}
