/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan/UBSan unit tests for N2-3 clean-room Hexagon v79 LLM skel,
 * Q4_0/Q8_0 quantization, fused Transformer Decode/Prefill, and GGUF v3 parser.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../erhai_llm_abi.h"
#include "../erhai_llm_ref.h"
#include "../erhai_gguf.h"

/* Include skel directly as host C11 for in-process verification */
#include "../erhai_llm_skel.c"

static uint32_t make_sc(uint32_t method, uint32_t in_n, uint32_t out_n) {
    return (method << 24) | (in_n << 16) | (out_n << 8);
}

static void test_fp16_and_math(void) {
    const float vals[] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 3.140625f, -12.5f, 0.0009765625f, 65504.0f};
    for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); ++i) {
        uint16_t h = erhai_fp32_to_fp16(vals[i]);
        float r = erhai_fp16_to_fp32(h);
        assert(fabsf(r - vals[i]) <= fabsf(vals[i]) * 2e-3f + 1e-6f);
    }

    for (int i = 1; i <= 20; ++i) {
        float x = (float)i * 0.37f;
        assert(fabsf(erhai_rcpf_pos(x) - (1.0f / x)) < 1e-5f);
        assert(fabsf(erhai_rsqrtf(x) - (1.0f / sqrtf(x))) < 1e-5f);
    }
    for (int i = -20; i <= 20; ++i) {
        float x = (float)i * 0.45f;
        float e_ref = expf(x);
        float e_got = erhai_expf(x);
        assert(fabsf(e_got - e_ref) <= e_ref * 1e-5f + 1e-6f);
    }
}

static void test_gemv_q4_q8_i8(void) {
    const uint32_t N = 64, K = 256;
    uint32_t seed = 0xCAFEBABEu;

    uint64_t h = 0;
    erhai_remote_arg_t open_args[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), open_args) == 0);
    assert(h != 0);

    /* Power probe */
    erhai_llm_power_in_t pin = {1u, 1024u, {0, 0}};
    erhai_llm_power_out_t pout;
    erhai_remote_arg_t pargs[2] = {
        {.buf = {&pin, sizeof(pin)}},
        {.buf = {&pout, sizeof(pout)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_POWER_CTRL, 1, 1), pargs) == 0);
    assert(pout.abi_version == ERHAI_LLM_ABI_VERSION);
    assert(pout.boost_active == 1u);

    /* 1. Raw I8 GEMV bit-exact */
    int8_t *Wi8 = (int8_t *)malloc((size_t)N * K);
    int8_t *xi8 = (int8_t *)malloc(K);
    int32_t *y_ref_i32 = (int32_t *)malloc(N * sizeof(int32_t));
    int32_t *y_got_i32 = (int32_t *)malloc(N * sizeof(int32_t));
    for (uint32_t i = 0; i < N * K; ++i) Wi8[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
    for (uint32_t i = 0; i < K; ++i)     xi8[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
    erhai_llm_ref_gemv_i8(Wi8, xi8, y_ref_i32, N, K);

    erhai_llm_gemv_cfg_t gcfg = {K, N, ERHAI_QUANT_I8, 4u, 1u, 1u, ERHAI_LAYOUT_PLANAR, 0u};
    erhai_llm_gemv_stats_t gst;
    erhai_remote_arg_t gargs[5] = {
        {.buf = {&gcfg, sizeof(gcfg)}},
        {.buf = {Wi8, N * K}},
        {.buf = {xi8, K}},
        {.buf = {y_got_i32, N * sizeof(int32_t)}},
        {.buf = {&gst, sizeof(gst)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
    for (uint32_t i = 0; i < N; ++i) assert(y_got_i32[i] == y_ref_i32[i]);

    /* 2. Q4_0 GEMV */
    float *xf = (float *)malloc(K * sizeof(float));
    float *yf_ref = (float *)malloc(N * sizeof(float));
    float *yf_got = (float *)malloc(N * sizeof(float));
    for (uint32_t i = 0; i < K; ++i) xf[i] = erhai_llm_rand_f32(&seed, 1.5f);

    size_t wq4_bytes = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_0);
    uint8_t *Wq4 = (uint8_t *)malloc(wq4_bytes);
    erhai_llm_fill_q4_0_matrix(Wq4, N, K, &seed, 0.05f);
    erhai_llm_ref_gemv_q4_0(Wq4, xf, yf_ref, N, K);

    gcfg.quant_type = ERHAI_QUANT_Q4_0;
    gargs[1].buf.pv = Wq4; gargs[1].buf.nLen = (uint32_t)wq4_bytes;
    gargs[2].buf.pv = xf;  gargs[2].buf.nLen = K * sizeof(float);
    gargs[3].buf.pv = yf_got; gargs[3].buf.nLen = N * sizeof(float);
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
    erhai_llm_accuracy_t acc4 = erhai_llm_compare_f32(yf_ref, yf_got, N);
    assert(acc4.cosine_sim > 0.999999);
    assert(acc4.max_abs_err < 1e-4);

    /* 3. Q8_0 GEMV */
    size_t wq8_bytes = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q8_0);
    uint8_t *Wq8 = (uint8_t *)malloc(wq8_bytes);
    erhai_llm_fill_q8_0_matrix(Wq8, N, K, &seed, 0.01f);
    erhai_llm_ref_gemv_q8_0(Wq8, xf, yf_ref, N, K);

    gcfg.quant_type = ERHAI_QUANT_Q8_0;
    gargs[1].buf.pv = Wq8; gargs[1].buf.nLen = (uint32_t)wq8_bytes;
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
    erhai_llm_accuracy_t acc8 = erhai_llm_compare_f32(yf_ref, yf_got, N);
    assert(acc8.cosine_sim > 0.999999);
    assert(acc8.max_abs_err < 1e-4);

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);

    free(Wi8); free(xi8); free(y_ref_i32); free(y_got_i32);
    free(xf); free(yf_ref); free(yf_got); free(Wq4); free(Wq8);
}

static void test_transformer_fused_prefill_and_decode(uint32_t quant_type) {
    const uint32_t dim = 128, hidden = 256, n_heads = 4, n_kv = 2, hd = 32;
    const uint32_t kv_dim = n_kv * hd, max_seq = 16, n_layers = 2;
    uint32_t seed = 0x13572468u + quant_type;

    size_t row_dim = erhai_llm_row_bytes(dim, quant_type);
    size_t row_hid = erhai_llm_row_bytes(hidden, quant_type);
    size_t sz_wq = dim * row_dim;
    size_t sz_wk = kv_dim * row_dim;
    size_t sz_wv = kv_dim * row_dim;
    size_t sz_wo = dim * row_dim;
    size_t attn_sz = sz_wq + sz_wk + sz_wv + sz_wo;

    size_t sz_wg = hidden * row_dim;
    size_t sz_wu = hidden * row_dim;
    size_t sz_wd = dim * row_hid;
    size_t ffn_sz = sz_wg + sz_wu + sz_wd;

    uint8_t *attn_w = (uint8_t *)malloc(attn_sz);
    uint8_t *ffn_w  = (uint8_t *)malloc(ffn_sz);
    if (quant_type == ERHAI_QUANT_Q4_0) {
        erhai_llm_fill_q4_0_matrix(attn_w, dim + 2u * kv_dim + dim, dim, &seed, 0.02f);
        erhai_llm_fill_q4_0_matrix(ffn_w, 2u * hidden, dim, &seed, 0.02f);
        erhai_llm_fill_q4_0_matrix(ffn_w + sz_wg + sz_wu, dim, hidden, &seed, 0.02f);
    } else {
        erhai_llm_fill_q8_0_matrix(attn_w, dim + 2u * kv_dim + dim, dim, &seed, 0.004f);
        erhai_llm_fill_q8_0_matrix(ffn_w, 2u * hidden, dim, &seed, 0.004f);
        erhai_llm_fill_q8_0_matrix(ffn_w + sz_wg + sz_wu, dim, hidden, &seed, 0.004f);
    }

    size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
    float *norms = (float *)malloc(norms_cnt * sizeof(float));
    for (uint32_t i = 0; i < 2u * n_layers * dim; ++i) {
        norms[i] = 0.8f + 0.4f * (float)(erhai_llm_xorshift32(&seed) & 0xFFu) / 255.0f;
    }
    float *rcos = norms + (size_t)2u * n_layers * dim;
    float *rsin = rcos + (size_t)max_seq * (hd / 2u);
    erhai_llm_precompute_rope(rcos, rsin, max_seq, hd, 500000.0f);

    size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;
    uint16_t *kv_ref = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    uint16_t *kv_got = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));

    /* Prefill 4 tokens */
    const uint32_t n_prefill = 4;
    float *x_ref = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    float *x_got = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    for (uint32_t i = 0; i < n_prefill * dim; ++i) x_ref[i] = erhai_llm_rand_f32(&seed, 0.5f);
    memcpy(x_got, x_ref, (size_t)n_prefill * dim * sizeof(float));

    erhai_llm_step_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.dim = dim;
    cfg.hidden_dim = hidden;
    cfg.n_heads = n_heads;
    cfg.n_kv_heads = n_kv;
    cfg.head_dim = hd;
    cfg.max_seq_len = max_seq;
    cfg.n_layers = n_layers;
    cfg.layer_start = 0;
    cfg.layer_count = n_layers;
    cfg.seq_pos = 0;
    cfg.n_tokens = n_prefill;
    cfg.weight_quant = quant_type;
    cfg.phase_mask = ERHAI_LLM_PHASE_ALL;
    cfg.shared_layer_weights = 1u;
    cfg.n_threads = 4u;
    cfg.use_vtcm = 1u;
    cfg.rms_eps = 1e-5f;
    cfg.off_wq = 0;
    cfg.off_wk = (uint32_t)sz_wq;
    cfg.off_wv = (uint32_t)(sz_wq + sz_wk);
    cfg.off_wo = (uint32_t)(sz_wq + sz_wk + sz_wv);
    cfg.off_wgate = 0;
    cfg.off_wup   = (uint32_t)sz_wg;
    cfg.off_wdown = (uint32_t)(sz_wg + sz_wu);

    assert(erhai_llm_ref_transformer_step(&cfg, attn_w, ffn_w, norms, x_ref, kv_ref) == 0);

    uint64_t h = 0;
    erhai_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), oargs) == 0);

    erhai_llm_step_stats_t st;
    erhai_remote_arg_t sargs[7] = {
        {.buf = {&cfg, sizeof(cfg)}},
        {.buf = {attn_w, (uint32_t)attn_sz}},
        {.buf = {ffn_w, (uint32_t)ffn_sz}},
        {.buf = {norms, (uint32_t)(norms_cnt * sizeof(float))}},
        {.buf = {x_got, (uint32_t)(n_prefill * dim * sizeof(float))}},
        {.buf = {kv_got, (uint32_t)(kv_cnt * sizeof(uint16_t))}},
        {.buf = {&st, sizeof(st)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
    assert(st.layers_executed == n_prefill * n_layers);
    assert(st.tokens_executed == n_prefill);

    erhai_llm_accuracy_t acc_pre = erhai_llm_compare_f32(x_ref, x_got, n_prefill * dim);
    assert(acc_pre.cosine_sim > 0.9999);
    assert(acc_pre.rmse < 5e-2);

    /* Decode 2 tokens sequentially using populated KV-cache */
    for (uint32_t t = 0; t < 2u; ++t) {
        cfg.seq_pos = n_prefill + t;
        cfg.n_tokens = 1u;
        float *dx_ref = x_ref;
        float *dx_got = x_got;
        for (uint32_t i = 0; i < dim; ++i) dx_ref[i] = erhai_llm_rand_f32(&seed, 0.5f);
        memcpy(dx_got, dx_ref, dim * sizeof(float));

        assert(erhai_llm_ref_transformer_step(&cfg, attn_w, ffn_w, norms, dx_ref, kv_ref) == 0);
        sargs[4].buf.nLen = dim * sizeof(float);
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
        erhai_llm_accuracy_t acc_dec = erhai_llm_compare_f32(dx_ref, dx_got, dim);
        assert(acc_dec.cosine_sim > 0.9999);
        assert(acc_dec.rmse < 5e-2);
    }

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(attn_w); free(ffn_w); free(norms); free(kv_ref); free(kv_got); free(x_ref); free(x_got);
}

static void append_bytes(uint8_t *buf, size_t *pos, const void *src, size_t n) {
    memcpy(buf + *pos, src, n);
    *pos += n;
}
static void append_u32(uint8_t *buf, size_t *pos, uint32_t v) { append_bytes(buf, pos, &v, 4u); }
static void append_u64(uint8_t *buf, size_t *pos, uint64_t v) { append_bytes(buf, pos, &v, 8u); }
static void append_f32(uint8_t *buf, size_t *pos, float v)    { append_bytes(buf, pos, &v, 4u); }
static void append_str(uint8_t *buf, size_t *pos, const char *s) {
    uint64_t n = (uint64_t)strlen(s);
    append_u64(buf, pos, n);
    append_bytes(buf, pos, s, (size_t)n);
}

static void test_gguf_v3_parser(void) {
    uint8_t img[1024];
    memset(img, 0, sizeof(img));
    size_t pos = 0;

    append_u32(img, &pos, ERHAI_GGUF_MAGIC);
    append_u32(img, &pos, 3u); /* version 3 */
    append_u64(img, &pos, 1u); /* 1 tensor */
    append_u64(img, &pos, 6u); /* 6 KV metadata entries */

    append_str(img, &pos, "llama.embedding_length");    append_u32(img, &pos, ERHAI_GGUF_TYPE_UINT32); append_u32(img, &pos, 2048u);
    append_str(img, &pos, "llama.feed_forward_length"); append_u32(img, &pos, 8192u);
    /* Rewind: write type before value properly */
    pos = 0;
    append_u32(img, &pos, ERHAI_GGUF_MAGIC);
    append_u32(img, &pos, 3u);
    append_u64(img, &pos, 1u);
    append_u64(img, &pos, 6u);

    append_str(img, &pos, "llama.embedding_length");    append_u32(img, &pos, ERHAI_GGUF_TYPE_UINT32);  append_u32(img, &pos, 2048u);
    append_str(img, &pos, "llama.feed_forward_length"); append_u32(img, &pos, ERHAI_GGUF_TYPE_UINT32);  append_u32(img, &pos, 8192u);
    append_str(img, &pos, "llama.block_count");         append_u32(img, &pos, ERHAI_GGUF_TYPE_UINT32);  append_u32(img, &pos, 16u);
    append_str(img, &pos, "llama.attention.head_count");append_u32(img, &pos, ERHAI_GGUF_TYPE_UINT32);  append_u32(img, &pos, 32u);
    append_str(img, &pos, "llama.attention.head_count_kv"); append_u32(img, &pos, ERHAI_GGUF_TYPE_UINT32); append_u32(img, &pos, 8u);
    append_str(img, &pos, "llama.rope.freq_base");      append_u32(img, &pos, ERHAI_GGUF_TYPE_FLOAT32); append_f32(img, &pos, 500000.0f);

    /* 1 tensor entry */
    append_str(img, &pos, "blk.0.attn_q.weight");
    append_u32(img, &pos, 2u);
    append_u64(img, &pos, 2048u);
    append_u64(img, &pos, 2048u);
    append_u32(img, &pos, ERHAI_QUANT_Q4_0);
    append_u64(img, &pos, 0u);

    erhai_gguf_t g;
    assert(erhai_gguf_parse(img, sizeof(img), &g) == 0);
    assert(g.version == 3u);
    assert(g.dim == 2048u);
    assert(g.hidden_dim == 8192u);
    assert(g.n_layers == 16u);
    assert(g.n_heads == 32u);
    assert(g.n_kv_heads == 8u);
    assert(fabsf(g.rope_theta - 500000.0f) < 1.0f);
    assert(g.tensor_count == 1u);
    const erhai_gguf_tensor_t *t = erhai_gguf_find_tensor(&g, "blk.0.attn_q.weight");
    assert(t != NULL);
    assert(t->ggml_type == ERHAI_QUANT_Q4_0);
    assert(t->dims[0] == 2048u && t->dims[1] == 2048u);
    erhai_gguf_free(&g);

    /* Truncated / bad magic must fail cleanly */
    assert(erhai_gguf_parse(img, 16u, &g) != 0);
    img[0] = 'X';
    assert(erhai_gguf_parse(img, sizeof(img), &g) != 0);
}

static void test_ggml_to_planar_repack(void) {
    const uint32_t N = 4, K = 64, nb = K / 32u;
    erhai_block_q4_0_t src4[8];
    for (uint32_t i = 0; i < N * nb; ++i) {
        src4[i].d = erhai_fp32_to_fp16(0.125f * (float)(i + 1u));
        for (uint32_t j = 0; j < 16u; ++j) src4[i].qs[j] = (uint8_t)((i * 17u + j * 3u) & 0xFFu);
    }
    uint8_t dst4[4 * 36];
    erhai_llm_repack_q4_0_ggml_to_planar(src4, dst4, N, K);
    for (uint32_t r = 0; r < N; ++r) {
        const uint8_t *row_qs = dst4 + (size_t)r * 36u;
        const uint16_t *row_d = (const uint16_t *)(row_qs + 32u);
        for (uint32_t b = 0; b < nb; ++b) {
            assert(row_d[b] == src4[r * nb + b].d);
            assert(memcmp(row_qs + b * 16u, src4[r * nb + b].qs, 16u) == 0);
        }
    }

    erhai_block_q8_0_t src8[8];
    for (uint32_t i = 0; i < N * nb; ++i) {
        src8[i].d = erhai_fp32_to_fp16(0.0625f * (float)(i + 1u));
        for (uint32_t j = 0; j < 32u; ++j) src8[i].qs[j] = (int8_t)((int32_t)((i * 13u + j * 5u) & 0x7Fu) - 64);
    }
    uint8_t dst8[4 * 68];
    erhai_llm_repack_q8_0_ggml_to_planar(src8, dst8, N, K);
    for (uint32_t r = 0; r < N; ++r) {
        const int8_t *row_qs = (const int8_t *)(dst8 + (size_t)r * 68u);
        const uint16_t *row_d = (const uint16_t *)((const uint8_t *)row_qs + 64u);
        for (uint32_t b = 0; b < nb; ++b) {
            assert(row_d[b] == src8[r * nb + b].d);
            assert(memcmp(row_qs + b * 32u, src8[r * nb + b].qs, 32u) == 0);
        }
    }
}

static void test_large_k4096_q4_q8_and_fp16_edges(void) {
    /* Verify bit-exact IEEE-754 fp16->fp32 edge patterns used by HVX qf32 */
    const uint16_t h_edges[] = {
        0x0000u, /* +0.0 */
        0x8000u, /* -0.0 */
        0x3c00u, /* +1.0 */
        0xbc00u, /* -1.0 */
        0x0400u, /* min normal 2^-14 */
        0x8400u, /* -2^-14 */
        0x7bffu, /* max normal 65504.0 */
        0xfbffu  /* -65504.0 */
    };
    const float f_expect[] = {
        0.0f, -0.0f, 1.0f, -1.0f,
        6.103515625e-5f, -6.103515625e-5f,
        65504.0f, -65504.0f
    };
    for (size_t i = 0; i < sizeof(h_edges) / sizeof(h_edges[0]); ++i) {
        float got = erhai_fp16_to_fp32(h_edges[i]);
        assert(got == f_expect[i]);
    }

    /* Verify K=4096 planar Q4_0 and Q8_0 GEMV matches reference */
    const uint32_t N = 16, K = 4096;
    uint32_t seed = 0x20261230u;
    uint64_t h = 0;
    erhai_remote_arg_t open_args[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), open_args) == 0);

    float *xf = (float *)malloc(K * sizeof(float));
    float *yf_ref = (float *)malloc(N * sizeof(float));
    float *yf_got = (float *)malloc(N * sizeof(float));
    for (uint32_t i = 0; i < K; ++i) xf[i] = erhai_llm_rand_f32(&seed, 1.0f);

    size_t wq4_bytes = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_0);
    uint8_t *Wq4 = (uint8_t *)malloc(wq4_bytes);
    erhai_llm_fill_q4_0_matrix(Wq4, N, K, &seed, 0.03f);
    erhai_llm_ref_gemv_q4_0(Wq4, xf, yf_ref, N, K);

    erhai_llm_gemv_cfg_t gcfg = {K, N, ERHAI_QUANT_Q4_0, 4u, 1u, 1u, ERHAI_LAYOUT_PLANAR, 0u};
    erhai_llm_gemv_stats_t gst;
    erhai_remote_arg_t gargs[5] = {
        {.buf = {&gcfg, sizeof(gcfg)}},
        {.buf = {Wq4, (uint32_t)wq4_bytes}},
        {.buf = {xf, K * sizeof(float)}},
        {.buf = {yf_got, N * sizeof(float)}},
        {.buf = {&gst, sizeof(gst)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
    erhai_llm_accuracy_t acc4 = erhai_llm_compare_f32(yf_ref, yf_got, N);
    assert(acc4.cosine_sim > 0.999999);
    assert(acc4.max_abs_err < 1e-3);

    size_t wq8_bytes = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q8_0);
    uint8_t *Wq8 = (uint8_t *)malloc(wq8_bytes);
    erhai_llm_fill_q8_0_matrix(Wq8, N, K, &seed, 0.01f);
    erhai_llm_ref_gemv_q8_0(Wq8, xf, yf_ref, N, K);

    gcfg.quant_type = ERHAI_QUANT_Q8_0;
    gargs[1].buf.pv = Wq8;
    gargs[1].buf.nLen = (uint32_t)wq8_bytes;
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
    erhai_llm_accuracy_t acc8 = erhai_llm_compare_f32(yf_ref, yf_got, N);
    assert(acc8.cosine_sim > 0.999999);
    assert(acc8.max_abs_err < 1e-3);

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(xf); free(yf_ref); free(yf_got); free(Wq4); free(Wq8);
}

static void test_v128_4row_gemv(void) {
    const uint32_t N = 64, K = 1024;
    uint32_t seed = 0x51525354u;

    uint64_t h = 0;
    erhai_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), oargs) == 0);

    float *xf = (float *)malloc(K * sizeof(float));
    float *yf_ref = (float *)malloc(N * sizeof(float));
    float *yf_got = (float *)malloc(N * sizeof(float));
    for (uint32_t i = 0; i < K; ++i) xf[i] = erhai_llm_rand_f32(&seed, 1.25f);

    /* Q4_0 V128_4ROW */
    size_t wq4_bytes = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_0);
    uint8_t *Wq4_planar = (uint8_t *)malloc(wq4_bytes);
    uint8_t *Wq4_v128   = (uint8_t *)malloc(wq4_bytes);
    erhai_llm_fill_q4_0_matrix(Wq4_planar, N, K, &seed, 0.04f);
    erhai_llm_repack_q4_0_planar_to_v128(Wq4_planar, Wq4_v128, N, K);
    erhai_llm_ref_gemv_q4_0(Wq4_planar, xf, yf_ref, N, K);

    erhai_llm_gemv_cfg_t gcfg = {K, N, ERHAI_QUANT_Q4_0, 4u, 1u, 1u, ERHAI_LAYOUT_V128_4ROW, 0u};
    erhai_llm_gemv_stats_t gst;
    erhai_remote_arg_t gargs[5] = {
        {.buf = {&gcfg, sizeof(gcfg)}},
        {.buf = {Wq4_v128, (uint32_t)wq4_bytes}},
        {.buf = {xf, K * sizeof(float)}},
        {.buf = {yf_got, N * sizeof(float)}},
        {.buf = {&gst, sizeof(gst)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
    erhai_llm_accuracy_t acc4 = erhai_llm_compare_f32(yf_ref, yf_got, N);
    assert(acc4.nonfinite_count == 0u);
    assert(acc4.cosine_sim > 0.999999);
    assert(acc4.max_abs_err < 1e-3);

    /* Q8_0 V128_4ROW */
    size_t wq8_bytes = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q8_0);
    uint8_t *Wq8_planar = (uint8_t *)malloc(wq8_bytes);
    uint8_t *Wq8_v128   = (uint8_t *)malloc(wq8_bytes);
    erhai_llm_fill_q8_0_matrix(Wq8_planar, N, K, &seed, 0.01f);
    erhai_llm_repack_q8_0_planar_to_v128(Wq8_planar, Wq8_v128, N, K);
    erhai_llm_ref_gemv_q8_0(Wq8_planar, xf, yf_ref, N, K);

    gcfg.quant_type = ERHAI_QUANT_Q8_0;
    gargs[1].buf.pv = Wq8_v128;
    gargs[1].buf.nLen = (uint32_t)wq8_bytes;
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
    erhai_llm_accuracy_t acc8 = erhai_llm_compare_f32(yf_ref, yf_got, N);
    assert(acc8.nonfinite_count == 0u);
    assert(acc8.cosine_sim > 0.999999);
    assert(acc8.max_abs_err < 1e-3);

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(xf); free(yf_ref); free(yf_got);
    free(Wq4_planar); free(Wq4_v128); free(Wq8_planar); free(Wq8_v128);
}

static void test_v128_4row_batched_prefill(uint32_t quant_type) {
    const uint32_t dim = 1024, hidden = 1024, n_heads = 16, n_kv = 4, hd = 64;
    const uint32_t kv_dim = n_kv * hd, max_seq = 16, n_layers = 2;
    uint32_t seed = 0x2468ACE0u + quant_type;

    size_t row_dim = erhai_llm_row_bytes(dim, quant_type);
    size_t row_hid = erhai_llm_row_bytes(hidden, quant_type);
    size_t sz_wq = dim * row_dim;
    size_t sz_wk = kv_dim * row_dim;
    size_t sz_wv = kv_dim * row_dim;
    size_t sz_wo = dim * row_dim;
    size_t attn_sz = sz_wq + sz_wk + sz_wv + sz_wo;

    size_t sz_wg = hidden * row_dim;
    size_t sz_wu = hidden * row_dim;
    size_t sz_wd = dim * row_hid;
    size_t ffn_sz = sz_wg + sz_wu + sz_wd;

    uint8_t *attn_planar = (uint8_t *)malloc(attn_sz);
    uint8_t *ffn_planar  = (uint8_t *)malloc(ffn_sz);
    uint8_t *attn_v128   = (uint8_t *)malloc(attn_sz);
    uint8_t *ffn_v128    = (uint8_t *)malloc(ffn_sz);
    if (quant_type == ERHAI_QUANT_Q4_0) {
        erhai_llm_fill_q4_0_matrix(attn_planar, dim + 2u * kv_dim + dim, dim, &seed, 0.01f);
        erhai_llm_fill_q4_0_matrix(ffn_planar, 2u * hidden, dim, &seed, 0.01f);
        erhai_llm_fill_q4_0_matrix(ffn_planar + sz_wg + sz_wu, dim, hidden, &seed, 0.01f);
        erhai_llm_repack_q4_0_planar_to_v128(attn_planar, attn_v128, dim, dim);
        erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq, attn_v128 + sz_wq, kv_dim, dim);
        erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq + sz_wk, attn_v128 + sz_wq + sz_wk, kv_dim, dim);
        erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq + sz_wk + sz_wv, attn_v128 + sz_wq + sz_wk + sz_wv, dim, dim);
        erhai_llm_repack_q4_0_planar_to_v128(ffn_planar, ffn_v128, hidden, dim);
        erhai_llm_repack_q4_0_planar_to_v128(ffn_planar + sz_wg, ffn_v128 + sz_wg, hidden, dim);
        erhai_llm_repack_q4_0_planar_to_v128(ffn_planar + sz_wg + sz_wu, ffn_v128 + sz_wg + sz_wu, dim, hidden);
    } else {
        erhai_llm_fill_q8_0_matrix(attn_planar, dim + 2u * kv_dim + dim, dim, &seed, 0.002f);
        erhai_llm_fill_q8_0_matrix(ffn_planar, 2u * hidden, dim, &seed, 0.002f);
        erhai_llm_fill_q8_0_matrix(ffn_planar + sz_wg + sz_wu, dim, hidden, &seed, 0.002f);
        erhai_llm_repack_q8_0_planar_to_v128(attn_planar, attn_v128, dim, dim);
        erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq, attn_v128 + sz_wq, kv_dim, dim);
        erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq + sz_wk, attn_v128 + sz_wq + sz_wk, kv_dim, dim);
        erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq + sz_wk + sz_wv, attn_v128 + sz_wq + sz_wk + sz_wv, dim, dim);
        erhai_llm_repack_q8_0_planar_to_v128(ffn_planar, ffn_v128, hidden, dim);
        erhai_llm_repack_q8_0_planar_to_v128(ffn_planar + sz_wg, ffn_v128 + sz_wg, hidden, dim);
        erhai_llm_repack_q8_0_planar_to_v128(ffn_planar + sz_wg + sz_wu, ffn_v128 + sz_wg + sz_wu, dim, hidden);
    }

    size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
    float *norms = (float *)malloc(norms_cnt * sizeof(float));
    for (uint32_t i = 0; i < 2u * n_layers * dim; ++i) {
        norms[i] = 0.85f + 0.3f * (float)(erhai_llm_xorshift32(&seed) & 0xFFu) / 255.0f;
    }
    float *rcos = norms + (size_t)2u * n_layers * dim;
    float *rsin = rcos + (size_t)max_seq * (hd / 2u);
    erhai_llm_precompute_rope(rcos, rsin, max_seq, hd, 500000.0f);

    size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;
    uint16_t *kv_ref = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    uint16_t *kv_got = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));

    /* Prefill 5 tokens: exercises 1 full 4-token batch + 1 remainder token */
    const uint32_t n_prefill = 5u;
    float *x_ref = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    float *x_got = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    for (uint32_t i = 0; i < n_prefill * dim; ++i) x_ref[i] = erhai_llm_rand_f32(&seed, 0.4f);
    memcpy(x_got, x_ref, (size_t)n_prefill * dim * sizeof(float));

    erhai_llm_step_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.dim = dim;
    cfg.hidden_dim = hidden;
    cfg.n_heads = n_heads;
    cfg.n_kv_heads = n_kv;
    cfg.head_dim = hd;
    cfg.max_seq_len = max_seq;
    cfg.n_layers = n_layers;
    cfg.layer_start = 0;
    cfg.layer_count = n_layers;
    cfg.seq_pos = 0;
    cfg.n_tokens = n_prefill;
    cfg.weight_quant = quant_type;
    cfg.weight_layout = ERHAI_LAYOUT_PLANAR;
    cfg.phase_mask = ERHAI_LLM_PHASE_ALL;
    cfg.shared_layer_weights = 1u;
    cfg.n_threads = 4u;
    cfg.use_vtcm = 1u;
    cfg.rms_eps = 1e-5f;
    cfg.off_wq = 0;
    cfg.off_wk = (uint32_t)sz_wq;
    cfg.off_wv = (uint32_t)(sz_wq + sz_wk);
    cfg.off_wo = (uint32_t)(sz_wq + sz_wk + sz_wv);
    cfg.off_wgate = 0;
    cfg.off_wup   = (uint32_t)sz_wg;
    cfg.off_wdown = (uint32_t)(sz_wg + sz_wu);

    assert(erhai_llm_ref_transformer_step(&cfg, attn_planar, ffn_planar, norms, x_ref, kv_ref) == 0);

    uint64_t h = 0;
    erhai_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), oargs) == 0);

    cfg.weight_layout = ERHAI_LAYOUT_V128_4ROW;
    erhai_llm_step_stats_t st;
    erhai_remote_arg_t sargs[7] = {
        {.buf = {&cfg, sizeof(cfg)}},
        {.buf = {attn_v128, (uint32_t)attn_sz}},
        {.buf = {ffn_v128, (uint32_t)ffn_sz}},
        {.buf = {norms, (uint32_t)(norms_cnt * sizeof(float))}},
        {.buf = {x_got, (uint32_t)(n_prefill * dim * sizeof(float))}},
        {.buf = {kv_got, (uint32_t)(kv_cnt * sizeof(uint16_t))}},
        {.buf = {&st, sizeof(st)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
    assert(st.layers_executed == n_prefill * n_layers);
    assert(st.tokens_executed == n_prefill);

    erhai_llm_accuracy_t acc_pre = erhai_llm_compare_f32(x_ref, x_got, n_prefill * dim);
    assert(acc_pre.nonfinite_count == 0u);
    assert(acc_pre.cosine_sim > 0.9999);
    assert(acc_pre.rmse < 5e-2);

    /* Follow-up decode token using KV-cache populated by 4-token batched prefill */
    cfg.seq_pos = n_prefill;
    cfg.n_tokens = 1u;
    for (uint32_t i = 0; i < dim; ++i) x_ref[i] = erhai_llm_rand_f32(&seed, 0.4f);
    memcpy(x_got, x_ref, dim * sizeof(float));

    cfg.weight_layout = ERHAI_LAYOUT_PLANAR;
    assert(erhai_llm_ref_transformer_step(&cfg, attn_planar, ffn_planar, norms, x_ref, kv_ref) == 0);
    cfg.weight_layout = ERHAI_LAYOUT_V128_4ROW;
    sargs[4].buf.nLen = dim * sizeof(float);
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
    erhai_llm_accuracy_t acc_dec = erhai_llm_compare_f32(x_ref, x_got, dim);
    assert(acc_dec.nonfinite_count == 0u);
    assert(acc_dec.cosine_sim > 0.9999);
    assert(acc_dec.rmse < 0.25);

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(attn_planar); free(ffn_planar); free(attn_v128); free(ffn_v128);
    free(norms); free(kv_ref); free(kv_got); free(x_ref); free(x_got);
}

static void test_compare_nonfinite_rejection(void) {
    float a[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    float b_nan[4] = {1.0f, NAN, 3.0f, 4.0f};
    float b_inf[4] = {1.0f, 2.0f, INFINITY, 4.0f};
    float b_ninf[4] = {1.0f, 2.0f, 3.0f, -INFINITY};

    erhai_llm_accuracy_t r1 = erhai_llm_compare_f32(a, b_nan, 4u);
    assert(r1.nonfinite_count == 1u);
    assert(r1.cosine_sim < 0.0);
    assert(isnan(r1.rmse));
    assert(isnan(r1.max_abs_err));

    erhai_llm_accuracy_t r2 = erhai_llm_compare_f32(a, b_inf, 4u);
    assert(r2.nonfinite_count == 1u);
    assert(r2.cosine_sim < 0.0);
    assert(isnan(r2.rmse));

    erhai_llm_accuracy_t r3 = erhai_llm_compare_f32(b_ninf, a, 4u);
    assert(r3.nonfinite_count == 1u);
    assert(r3.cosine_sim < 0.0);
    assert(isnan(r3.rmse));
}

static void test_q4_128_superblock_and_k1024(void) {
    /* 1. Single-chunk K=1024 V128_4ROW regression for Q4_0, Q4_128, Q8_0 */
    const uint32_t N = 64u, K = 1024u;
    uint32_t seed = 0x51510001u;
    float *x = (float *)malloc(K * sizeof(float));
    float *y_ref = (float *)malloc(N * sizeof(float));
    float *y_got = (float *)malloc(N * sizeof(float));
    for (uint32_t i = 0; i < K; ++i) x[i] = erhai_llm_rand_f32(&seed, 1.0f);

    uint64_t h = 0;
    erhai_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), oargs) == 0);

    /* Q4_128 quantize round-trip + Planar & V128_4ROW GEMV */
    size_t p_sz = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_128);
    size_t v_sz = erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_Q4_128, ERHAI_LAYOUT_V128_4ROW);
    uint8_t *w_planar = (uint8_t *)malloc(p_sz);
    uint8_t *w_v128   = (uint8_t *)malloc(v_sz);
    float *w_f32 = (float *)malloc((size_t)N * K * sizeof(float));
    for (size_t i = 0; i < (size_t)N * K; ++i) w_f32[i] = erhai_llm_rand_f32(&seed, 0.2f);
    for (uint32_t r = 0; r < N; ++r) {
        erhai_llm_quantize_q4_128_planar(w_f32 + (size_t)r * K,
                                         w_planar + (size_t)r * erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_128), K);
    }
    erhai_llm_repack_q4_128_planar_to_v128(w_planar, w_v128, N, K);
    erhai_llm_ref_gemv_q4_128(w_planar, x, y_ref, N, K);

    erhai_llm_gemv_cfg_t gc;
    memset(&gc, 0, sizeof(gc));
    gc.K = K; gc.N = N; gc.quant_type = ERHAI_QUANT_Q4_128;
    gc.n_threads = 4u; gc.use_vtcm = 1u; gc.iters_inside_dsp = 1u;
    erhai_llm_gemv_stats_t gst;

    /* Planar fallback check */
    gc.weight_layout = ERHAI_LAYOUT_PLANAR;
    erhai_remote_arg_t gargs_p[5] = {
        {.buf = {&gc, sizeof(gc)}}, {.buf = {w_planar, (uint32_t)p_sz}},
        {.buf = {x, K * sizeof(float)}}, {.buf = {y_got, N * sizeof(float)}},
        {.buf = {&gst, sizeof(gst)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs_p) == 0);
    erhai_llm_accuracy_t acc_p = erhai_llm_compare_f32(y_ref, y_got, N);
    assert(acc_p.nonfinite_count == 0u && acc_p.cosine_sim > 0.99999);

    /* V128_4ROW K=1024 single-chunk check */
    gc.weight_layout = ERHAI_LAYOUT_V128_4ROW;
    erhai_remote_arg_t gargs_v[5] = {
        {.buf = {&gc, sizeof(gc)}}, {.buf = {w_v128, (uint32_t)v_sz}},
        {.buf = {x, K * sizeof(float)}}, {.buf = {y_got, N * sizeof(float)}},
        {.buf = {&gst, sizeof(gst)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs_v) == 0);
    erhai_llm_accuracy_t acc_v = erhai_llm_compare_f32(y_ref, y_got, N);
    assert(acc_v.nonfinite_count == 0u && acc_v.cosine_sim > 0.99999);

    /* 2. Q4_128 V128_4ROW 4-token Prefill + Decode with head_dim=128 (3B head shape) */
    const uint32_t dim = 1024u, hidden = 1024u, n_layers = 2u, n_heads = 8u, n_kv = 2u;
    const uint32_t hd = dim / n_heads; /* 128 */
    const uint32_t kv_dim = n_kv * hd;
    const uint32_t n_prefill = 6u, max_seq = 16u;
    size_t sz_wq_p = dim * erhai_llm_row_bytes(dim, ERHAI_QUANT_Q4_128);
    size_t sz_wk_p = kv_dim * erhai_llm_row_bytes(dim, ERHAI_QUANT_Q4_128);
    size_t attn_p_sz = sz_wq_p * 2u + sz_wk_p * 2u;
    size_t sz_wg_p = hidden * erhai_llm_row_bytes(dim, ERHAI_QUANT_Q4_128);
    size_t sz_wd_p = dim * erhai_llm_row_bytes(hidden, ERHAI_QUANT_Q4_128);
    size_t ffn_p_sz = sz_wg_p * 2u + sz_wd_p;

    size_t sz_wq_v = erhai_llm_matrix_bytes(dim, dim, ERHAI_QUANT_Q4_128, ERHAI_LAYOUT_V128_4ROW);
    size_t sz_wk_v = erhai_llm_matrix_bytes(kv_dim, dim, ERHAI_QUANT_Q4_128, ERHAI_LAYOUT_V128_4ROW);
    size_t attn_v_sz = sz_wq_v * 2u + sz_wk_v * 2u;
    size_t sz_wg_v = erhai_llm_matrix_bytes(hidden, dim, ERHAI_QUANT_Q4_128, ERHAI_LAYOUT_V128_4ROW);
    size_t sz_wd_v = erhai_llm_matrix_bytes(dim, hidden, ERHAI_QUANT_Q4_128, ERHAI_LAYOUT_V128_4ROW);
    size_t ffn_v_sz = sz_wg_v * 2u + sz_wd_v;

    uint8_t *attn_p = (uint8_t *)malloc(attn_p_sz);
    uint8_t *ffn_p  = (uint8_t *)malloc(ffn_p_sz);
    uint8_t *attn_v = (uint8_t *)malloc(attn_v_sz);
    uint8_t *ffn_v  = (uint8_t *)malloc(ffn_v_sz);
    erhai_llm_fill_q4_128_matrix(attn_p, dim + 2u * kv_dim + dim, dim, &seed, 0.005f);
    erhai_llm_fill_q4_128_matrix(ffn_p, 2u * hidden, dim, &seed, 0.005f);
    erhai_llm_fill_q4_128_matrix(ffn_p + 2u * sz_wg_p, dim, hidden, &seed, 0.005f);
    erhai_llm_repack_q4_128_planar_to_v128(attn_p, attn_v, dim, dim);
    erhai_llm_repack_q4_128_planar_to_v128(attn_p + sz_wq_p, attn_v + sz_wq_v, kv_dim, dim);
    erhai_llm_repack_q4_128_planar_to_v128(attn_p + sz_wq_p + sz_wk_p, attn_v + sz_wq_v + sz_wk_v, kv_dim, dim);
    erhai_llm_repack_q4_128_planar_to_v128(attn_p + sz_wq_p + 2u * sz_wk_p, attn_v + sz_wq_v + 2u * sz_wk_v, dim, dim);
    erhai_llm_repack_q4_128_planar_to_v128(ffn_p, ffn_v, hidden, dim);
    erhai_llm_repack_q4_128_planar_to_v128(ffn_p + sz_wg_p, ffn_v + sz_wg_v, hidden, dim);
    erhai_llm_repack_q4_128_planar_to_v128(ffn_p + 2u * sz_wg_p, ffn_v + 2u * sz_wg_v, dim, hidden);

    size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
    size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;
    float *norms = (float *)malloc(norms_cnt * sizeof(float));
    for (uint32_t i = 0; i < 2u * n_layers * dim; ++i) norms[i] = 1.0f;
    erhai_llm_precompute_rope(norms + 2u * n_layers * dim,
                              norms + 2u * n_layers * dim + max_seq * (hd / 2u),
                              max_seq, hd, 500000.0f);
    uint16_t *kv_ref = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    uint16_t *kv_got = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    float *tx_ref = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    float *tx_got = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    for (uint32_t i = 0; i < n_prefill * dim; ++i) tx_ref[i] = erhai_llm_rand_f32(&seed, 0.3f);
    memcpy(tx_got, tx_ref, (size_t)n_prefill * dim * sizeof(float));

    erhai_llm_step_cfg_t cfg_v, cfg_p;
    memset(&cfg_v, 0, sizeof(cfg_v));
    cfg_v.dim = dim; cfg_v.hidden_dim = hidden;
    cfg_v.n_heads = n_heads; cfg_v.n_kv_heads = n_kv; cfg_v.head_dim = hd;
    cfg_v.max_seq_len = max_seq; cfg_v.n_layers = n_layers; cfg_v.layer_count = n_layers;
    cfg_v.n_tokens = n_prefill; cfg_v.weight_quant = ERHAI_QUANT_Q4_128;
    cfg_v.weight_layout = ERHAI_LAYOUT_V128_4ROW; cfg_v.phase_mask = ERHAI_LLM_PHASE_ALL;
    cfg_v.shared_layer_weights = 1u; cfg_v.n_threads = 4u; cfg_v.use_vtcm = 1u; cfg_v.rms_eps = 1e-5f;
    cfg_v.off_wq = 0u; cfg_v.off_wk = (uint32_t)sz_wq_v;
    cfg_v.off_wv = (uint32_t)(sz_wq_v + sz_wk_v); cfg_v.off_wo = (uint32_t)(sz_wq_v + 2u * sz_wk_v);
    cfg_v.off_wgate = 0u; cfg_v.off_wup = (uint32_t)sz_wg_v; cfg_v.off_wdown = (uint32_t)(2u * sz_wg_v);

    cfg_p = cfg_v;
    cfg_p.weight_layout = ERHAI_LAYOUT_PLANAR;
    cfg_p.off_wk = (uint32_t)sz_wq_p; cfg_p.off_wv = (uint32_t)(sz_wq_p + sz_wk_p);
    cfg_p.off_wo = (uint32_t)(sz_wq_p + 2u * sz_wk_p);
    cfg_p.off_wup = (uint32_t)sz_wg_p; cfg_p.off_wdown = (uint32_t)(2u * sz_wg_p);

    assert(erhai_llm_ref_transformer_step(&cfg_p, attn_p, ffn_p, norms, tx_ref, kv_ref) == 0);
    erhai_llm_step_stats_t st;
    erhai_remote_arg_t sargs[7] = {
        {.buf = {&cfg_v, sizeof(cfg_v)}},
        {.buf = {attn_v, (uint32_t)attn_v_sz}},
        {.buf = {ffn_v, (uint32_t)ffn_v_sz}},
        {.buf = {norms, (uint32_t)(norms_cnt * sizeof(float))}},
        {.buf = {tx_got, (uint32_t)(n_prefill * dim * sizeof(float))}},
        {.buf = {kv_got, (uint32_t)(kv_cnt * sizeof(uint16_t))}},
        {.buf = {&st, sizeof(st)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
    erhai_llm_accuracy_t acc_t = erhai_llm_compare_f32(tx_ref, tx_got, n_prefill * dim);
    assert(acc_t.nonfinite_count == 0u && acc_t.cosine_sim > 0.9999);

    /* Verify optional 5th input buffer (split ffn_down_w, off_wdown=0) matches 4-buffer output */
    float *tx_split = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    uint16_t *kv_split = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    for (uint32_t i = 0; i < n_prefill * dim; ++i) tx_split[i] = tx_got[i];
    /* Re-init tx_split from a fresh deterministic seed and compare 4-buf vs 5-buf */
    uint32_t seed2 = 0x778899AAu;
    for (uint32_t i = 0; i < n_prefill * dim; ++i) {
        tx_ref[i] = erhai_llm_rand_f32(&seed2, 0.3f);
        tx_split[i] = tx_ref[i];
    }
    memset(kv_ref, 0, kv_cnt * sizeof(uint16_t));
    assert(erhai_llm_ref_transformer_step(&cfg_p, attn_p, ffn_p, norms, tx_ref, kv_ref) == 0);
    erhai_llm_step_cfg_t cfg_split = cfg_v;
    cfg_split.off_wdown = 0u;
    erhai_remote_arg_t sargs5[8] = {
        {.buf = {&cfg_split, sizeof(cfg_split)}},
        {.buf = {attn_v, (uint32_t)attn_v_sz}},
        {.buf = {ffn_v, (uint32_t)(2u * sz_wg_v)}},
        {.buf = {norms, (uint32_t)(norms_cnt * sizeof(float))}},
        {.buf = {ffn_v + 2u * sz_wg_v, (uint32_t)sz_wd_v}},
        {.buf = {tx_split, (uint32_t)(n_prefill * dim * sizeof(float))}},
        {.buf = {kv_split, (uint32_t)(kv_cnt * sizeof(uint16_t))}},
        {.buf = {&st, sizeof(st)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 5, 3), sargs5) == 0);
    erhai_llm_accuracy_t acc_sp = erhai_llm_compare_f32(tx_ref, tx_split, n_prefill * dim);
    assert(acc_sp.nonfinite_count == 0u && acc_sp.cosine_sim > 0.9999);
    /* Also verify 1-token Decode path with 5th input buffer */
    cfg_p.seq_pos = n_prefill; cfg_p.n_tokens = 1u;
    cfg_split.seq_pos = n_prefill; cfg_split.n_tokens = 1u;
    assert(erhai_llm_ref_transformer_step(&cfg_p, attn_p, ffn_p, norms, tx_ref, kv_ref) == 0);
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 5, 3), sargs5) == 0);
    erhai_llm_accuracy_t acc_spd = erhai_llm_compare_f32(tx_ref, tx_split, dim);
    assert(acc_spd.nonfinite_count == 0u && acc_spd.cosine_sim > 0.9999);
    free(tx_split); free(kv_split);

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(x); free(y_ref); free(y_got); free(w_planar); free(w_v128); free(w_f32);
    free(attn_p); free(ffn_p); free(attn_v); free(ffn_v);
    free(norms); free(kv_ref); free(kv_got); free(tx_ref); free(tx_got);
}

static void test_hmx_bench_and_32tok_prefill_and_multistep_decode(uint32_t quant_type) {
    const uint32_t dim = 1024, hidden = 1024, n_heads = 8, n_kv = 2, hd = 128;
    const uint32_t kv_dim = n_kv * hd, n_prefill = 32, n_decode = 4;
    const uint32_t max_seq = n_prefill + n_decode + 16u, n_layers = 2;
    uint32_t seed = 0x52B00001u + quant_type;

    uint64_t h = 0;
    erhai_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), oargs) == 0);

    /* 1. HMX Turbo Bench method */
    erhai_llm_hmx_bench_in_t bin = { 100u, 0u, {0u, 0u} };
    erhai_llm_hmx_bench_out_t bout;
    erhai_remote_arg_t bargs[2] = {
        {.buf = {&bin, sizeof(bin)}},
        {.buf = {&bout, sizeof(bout)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_HMX_BENCH, 1, 1), bargs) == 0);
    assert(bout.status == 0 && bout.hmx_ready == 1u && bout.bit_mismatches == 0u);

    /* 2. 32-Token Batched HMX Prefill (V128_4ROW) */
    size_t sz_wq_p = erhai_llm_matrix_bytes(dim, dim, quant_type, ERHAI_LAYOUT_PLANAR);
    size_t sz_wk_p = erhai_llm_matrix_bytes(kv_dim, dim, quant_type, ERHAI_LAYOUT_PLANAR);
    size_t sz_wg_p = erhai_llm_matrix_bytes(hidden, dim, quant_type, ERHAI_LAYOUT_PLANAR);
    size_t sz_wd_p = erhai_llm_matrix_bytes(dim, hidden, quant_type, ERHAI_LAYOUT_PLANAR);
    size_t attn_p_sz = 2u * sz_wq_p + 2u * sz_wk_p;
    size_t ffn_p_sz  = 2u * sz_wg_p + sz_wd_p;

    size_t sz_wq_v = erhai_llm_matrix_bytes(dim, dim, quant_type, ERHAI_LAYOUT_V128_4ROW);
    size_t sz_wk_v = erhai_llm_matrix_bytes(kv_dim, dim, quant_type, ERHAI_LAYOUT_V128_4ROW);
    size_t sz_wg_v = erhai_llm_matrix_bytes(hidden, dim, quant_type, ERHAI_LAYOUT_V128_4ROW);
    size_t sz_wd_v = erhai_llm_matrix_bytes(dim, hidden, quant_type, ERHAI_LAYOUT_V128_4ROW);
    size_t attn_v_sz = 2u * sz_wq_v + 2u * sz_wk_v;
    size_t ffn_v_sz  = 2u * sz_wg_v + sz_wd_v;

    uint8_t *attn_p = (uint8_t *)malloc(attn_p_sz);
    uint8_t *ffn_p  = (uint8_t *)malloc(ffn_p_sz);
    uint8_t *attn_v = (uint8_t *)malloc(attn_v_sz);
    uint8_t *ffn_v  = (uint8_t *)malloc(ffn_v_sz);

    if (quant_type == ERHAI_QUANT_Q4_0) {
        erhai_llm_fill_q4_0_matrix(attn_p, dim + 2u * kv_dim + dim, dim, &seed, 0.01f);
        erhai_llm_fill_q4_0_matrix(ffn_p, 2u * hidden, dim, &seed, 0.01f);
        erhai_llm_fill_q4_0_matrix(ffn_p + 2u * sz_wg_p, dim, hidden, &seed, 0.01f);
        erhai_llm_repack_q4_0_planar_to_v128(attn_p, attn_v, dim, dim);
        erhai_llm_repack_q4_0_planar_to_v128(attn_p + sz_wq_p, attn_v + sz_wq_v, kv_dim, dim);
        erhai_llm_repack_q4_0_planar_to_v128(attn_p + sz_wq_p + sz_wk_p, attn_v + sz_wq_v + sz_wk_v, kv_dim, dim);
        erhai_llm_repack_q4_0_planar_to_v128(attn_p + sz_wq_p + 2u * sz_wk_p, attn_v + sz_wq_v + 2u * sz_wk_v, dim, dim);
        erhai_llm_repack_q4_0_planar_to_v128(ffn_p, ffn_v, hidden, dim);
        erhai_llm_repack_q4_0_planar_to_v128(ffn_p + sz_wg_p, ffn_v + sz_wg_v, hidden, dim);
        erhai_llm_repack_q4_0_planar_to_v128(ffn_p + 2u * sz_wg_p, ffn_v + 2u * sz_wg_v, dim, hidden);
    } else if (quant_type == ERHAI_QUANT_Q4_128) {
        erhai_llm_fill_q4_128_matrix(attn_p, dim + 2u * kv_dim + dim, dim, &seed, 0.01f);
        erhai_llm_fill_q4_128_matrix(ffn_p, 2u * hidden, dim, &seed, 0.01f);
        erhai_llm_fill_q4_128_matrix(ffn_p + 2u * sz_wg_p, dim, hidden, &seed, 0.01f);
        erhai_llm_repack_q4_128_planar_to_v128(attn_p, attn_v, dim, dim);
        erhai_llm_repack_q4_128_planar_to_v128(attn_p + sz_wq_p, attn_v + sz_wq_v, kv_dim, dim);
        erhai_llm_repack_q4_128_planar_to_v128(attn_p + sz_wq_p + sz_wk_p, attn_v + sz_wq_v + sz_wk_v, kv_dim, dim);
        erhai_llm_repack_q4_128_planar_to_v128(attn_p + sz_wq_p + 2u * sz_wk_p, attn_v + sz_wq_v + 2u * sz_wk_v, dim, dim);
        erhai_llm_repack_q4_128_planar_to_v128(ffn_p, ffn_v, hidden, dim);
        erhai_llm_repack_q4_128_planar_to_v128(ffn_p + sz_wg_p, ffn_v + sz_wg_v, hidden, dim);
        erhai_llm_repack_q4_128_planar_to_v128(ffn_p + 2u * sz_wg_p, ffn_v + 2u * sz_wg_v, dim, hidden);
    } else if (quant_type == ERHAI_QUANT_LUT2) {
        erhai_llm_fill_lut2_matrix(attn_p, dim + 2u * kv_dim + dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut2_matrix(ffn_p, 2u * hidden, dim, &seed, 0.012f);
        erhai_llm_fill_lut2_matrix(ffn_p + 2u * sz_wg_p, dim, hidden, &seed, 0.012f);
        erhai_llm_repack_lut2_planar_to_v128(attn_p, attn_v, dim, dim);
        erhai_llm_repack_lut2_planar_to_v128(attn_p + sz_wq_p, attn_v + sz_wq_v, kv_dim, dim);
        erhai_llm_repack_lut2_planar_to_v128(attn_p + sz_wq_p + sz_wk_p, attn_v + sz_wq_v + sz_wk_v, kv_dim, dim);
        erhai_llm_repack_lut2_planar_to_v128(attn_p + sz_wq_p + 2u * sz_wk_p, attn_v + sz_wq_v + 2u * sz_wk_v, dim, dim);
        erhai_llm_repack_lut2_planar_to_v128(ffn_p, ffn_v, hidden, dim);
        erhai_llm_repack_lut2_planar_to_v128(ffn_p + sz_wg_p, ffn_v + sz_wg_v, hidden, dim);
        erhai_llm_repack_lut2_planar_to_v128(ffn_p + 2u * sz_wg_p, ffn_v + 2u * sz_wg_v, dim, hidden);
    } else if (quant_type == ERHAI_QUANT_LUT4) {
        erhai_llm_fill_lut4_matrix(attn_p, dim + 2u * kv_dim + dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut4_matrix(ffn_p, 2u * hidden, dim, &seed, 0.012f);
        erhai_llm_fill_lut4_matrix(ffn_p + 2u * sz_wg_p, dim, hidden, &seed, 0.012f);
        erhai_llm_repack_lut4_planar_to_v128(attn_p, attn_v, dim, dim);
        erhai_llm_repack_lut4_planar_to_v128(attn_p + sz_wq_p, attn_v + sz_wq_v, kv_dim, dim);
        erhai_llm_repack_lut4_planar_to_v128(attn_p + sz_wq_p + sz_wk_p, attn_v + sz_wq_v + sz_wk_v, kv_dim, dim);
        erhai_llm_repack_lut4_planar_to_v128(attn_p + sz_wq_p + 2u * sz_wk_p, attn_v + sz_wq_v + 2u * sz_wk_v, dim, dim);
        erhai_llm_repack_lut4_planar_to_v128(ffn_p, ffn_v, hidden, dim);
        erhai_llm_repack_lut4_planar_to_v128(ffn_p + sz_wg_p, ffn_v + sz_wg_v, hidden, dim);
        erhai_llm_repack_lut4_planar_to_v128(ffn_p + 2u * sz_wg_p, ffn_v + 2u * sz_wg_v, dim, hidden);
    } else {
        erhai_llm_fill_q8_0_matrix(attn_p, dim + 2u * kv_dim + dim, dim, &seed, 0.00025f);
        erhai_llm_fill_q8_0_matrix(ffn_p, 2u * hidden, dim, &seed, 0.00025f);
        erhai_llm_fill_q8_0_matrix(ffn_p + 2u * sz_wg_p, dim, hidden, &seed, 0.00025f);
        erhai_llm_repack_q8_0_planar_to_v128(attn_p, attn_v, dim, dim);
        erhai_llm_repack_q8_0_planar_to_v128(attn_p + sz_wq_p, attn_v + sz_wq_v, kv_dim, dim);
        erhai_llm_repack_q8_0_planar_to_v128(attn_p + sz_wq_p + sz_wk_p, attn_v + sz_wq_v + sz_wk_v, kv_dim, dim);
        erhai_llm_repack_q8_0_planar_to_v128(attn_p + sz_wq_p + 2u * sz_wk_p, attn_v + sz_wq_v + 2u * sz_wk_v, dim, dim);
        erhai_llm_repack_q8_0_planar_to_v128(ffn_p, ffn_v, hidden, dim);
        erhai_llm_repack_q8_0_planar_to_v128(ffn_p + sz_wg_p, ffn_v + sz_wg_v, hidden, dim);
        erhai_llm_repack_q8_0_planar_to_v128(ffn_p + 2u * sz_wg_p, ffn_v + 2u * sz_wg_v, dim, hidden);
    }

    size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
    float *norms = (float *)malloc(norms_cnt * sizeof(float));
    for (uint32_t i = 0; i < 2u * n_layers * dim; ++i) norms[i] = 0.9f + 0.2f * (float)(i & 15u) / 15.0f;
    float *rcos = norms + (size_t)2u * n_layers * dim;
    float *rsin = rcos + (size_t)max_seq * (hd / 2u);
    erhai_llm_precompute_rope(rcos, rsin, max_seq, hd, 500000.0f);

    size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;
    uint16_t *kv_ref = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    uint16_t *kv_got = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    float *x_ref = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    float *x_got = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    for (uint32_t i = 0; i < n_prefill * dim; ++i) x_ref[i] = erhai_llm_rand_f32(&seed, 0.25f);
    memcpy(x_got, x_ref, (size_t)n_prefill * dim * sizeof(float));

    erhai_llm_step_cfg_t cfg_v, cfg_p;
    memset(&cfg_v, 0, sizeof(cfg_v));
    cfg_v.dim = dim; cfg_v.hidden_dim = hidden;
    cfg_v.n_heads = n_heads; cfg_v.n_kv_heads = n_kv; cfg_v.head_dim = hd;
    cfg_v.max_seq_len = max_seq; cfg_v.n_layers = n_layers; cfg_v.layer_count = n_layers;
    cfg_v.n_tokens = n_prefill; cfg_v.weight_quant = quant_type;
    cfg_v.weight_layout = ERHAI_LAYOUT_V128_4ROW; cfg_v.phase_mask = ERHAI_LLM_PHASE_ALL;
    cfg_v.shared_layer_weights = 1u; cfg_v.n_threads = 4u; cfg_v.use_vtcm = 1u; cfg_v.rms_eps = 1e-5f;
    cfg_v.off_wq = 0u; cfg_v.off_wk = (uint32_t)sz_wq_v;
    cfg_v.off_wv = (uint32_t)(sz_wq_v + sz_wk_v); cfg_v.off_wo = (uint32_t)(sz_wq_v + 2u * sz_wk_v);
    cfg_v.off_wgate = 0u; cfg_v.off_wup = (uint32_t)sz_wg_v; cfg_v.off_wdown = (uint32_t)(2u * sz_wg_v);
    cfg_v.decode_steps = 1u;

    cfg_p = cfg_v;
    cfg_p.weight_layout = ERHAI_LAYOUT_PLANAR;
    cfg_p.off_wk = (uint32_t)sz_wq_p; cfg_p.off_wv = (uint32_t)(sz_wq_p + sz_wk_p);
    cfg_p.off_wo = (uint32_t)(sz_wq_p + 2u * sz_wk_p);
    cfg_p.off_wup = (uint32_t)sz_wg_p; cfg_p.off_wdown = (uint32_t)(2u * sz_wg_p);

    assert(erhai_llm_ref_transformer_step(&cfg_p, attn_p, ffn_p, norms, x_ref, kv_ref) == 0);

    erhai_llm_step_stats_t st;
    erhai_remote_arg_t sargs[7] = {
        {.buf = {&cfg_v, sizeof(cfg_v)}},
        {.buf = {attn_v, (uint32_t)attn_v_sz}},
        {.buf = {ffn_v, (uint32_t)ffn_v_sz}},
        {.buf = {norms, (uint32_t)(norms_cnt * sizeof(float))}},
        {.buf = {x_got, (uint32_t)(n_prefill * dim * sizeof(float))}},
        {.buf = {kv_got, (uint32_t)(kv_cnt * sizeof(uint16_t))}},
        {.buf = {&st, sizeof(st)}}
    };
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
    assert(st.tokens_executed == n_prefill);
    erhai_llm_accuracy_t acc_hmx = erhai_llm_compare_f32(x_ref, x_got, n_prefill * dim);
    assert(acc_hmx.nonfinite_count == 0u && acc_hmx.cosine_sim > 0.999);

    /* 3. Multi-Step Autoregressive Decode (decode_steps = 4 in 1 INVOKE) */
    float *dx_ref = (float *)malloc(dim * sizeof(float));
    float *dx_got = (float *)malloc(dim * sizeof(float));
    for (uint32_t i = 0; i < dim; ++i) dx_ref[i] = erhai_llm_rand_f32(&seed, 0.25f);
    memcpy(dx_got, dx_ref, dim * sizeof(float));

    for (uint32_t d = 0; d < n_decode; ++d) {
        cfg_p.seq_pos = n_prefill + d;
        cfg_p.n_tokens = 1u;
        assert(erhai_llm_ref_transformer_step(&cfg_p, attn_p, ffn_p, norms, dx_ref, kv_ref) == 0);
    }

    cfg_v.seq_pos = n_prefill;
    cfg_v.n_tokens = 1u;
    cfg_v.decode_steps = n_decode;
    sargs[4].buf.pv = dx_got;
    sargs[4].buf.nLen = dim * sizeof(float);
    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
    assert(st.tokens_executed == n_decode);
    assert(st.layers_executed == n_decode * n_layers);
    erhai_llm_accuracy_t acc_m = erhai_llm_compare_f32(dx_ref, dx_got, dim);
    assert(acc_m.nonfinite_count == 0u && acc_m.cosine_sim > 0.999);

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(attn_p); free(ffn_p); free(attn_v); free(ffn_v);
    free(norms); free(kv_ref); free(kv_got); free(x_ref); free(x_got); free(dx_ref); free(dx_got);
}

static void test_n6_4_lut2_lut4_gemv_and_prefill(void) {
    const uint32_t N = 64u, K = 1024u;
    uint32_t seed = 0x64012345u;

    uint64_t h = 0;
    erhai_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), oargs) == 0);

    float *xf = (float *)malloc(K * sizeof(float));
    float *yf_ref = (float *)malloc(N * sizeof(float));
    float *yf_got = (float *)malloc(N * sizeof(float));
    for (uint32_t i = 0; i < K; ++i) xf[i] = erhai_llm_rand_f32(&seed, 1.0f);

    const uint32_t quants[2] = { ERHAI_QUANT_LUT2, ERHAI_QUANT_LUT4 };
    for (int qi = 0; qi < 2; ++qi) {
        uint32_t qt = quants[qi];
        size_t p_sz = erhai_llm_matrix_bytes(N, K, qt, ERHAI_LAYOUT_PLANAR);
        size_t v_sz = erhai_llm_matrix_bytes(N, K, qt, ERHAI_LAYOUT_V128_4ROW);
        uint8_t *Wp = (uint8_t *)malloc(p_sz);
        uint8_t *Wv = (uint8_t *)malloc(v_sz);
        if (qt == ERHAI_QUANT_LUT2) {
            erhai_llm_fill_lut2_matrix(Wp, N, K, &seed, 0.04f);
            erhai_llm_repack_lut2_planar_to_v128(Wp, Wv, N, K);
            erhai_llm_ref_gemv_lut2(Wp, xf, yf_ref, N, K);
        } else {
            erhai_llm_fill_lut4_matrix(Wp, N, K, &seed, 0.04f);
            erhai_llm_repack_lut4_planar_to_v128(Wp, Wv, N, K);
            erhai_llm_ref_gemv_lut4(Wp, xf, yf_ref, N, K);
        }

        /* Planar GEMV */
        erhai_llm_gemv_cfg_t gcfg = {K, N, qt, 4u, 1u, 1u, ERHAI_LAYOUT_PLANAR, 0u};
        erhai_llm_gemv_stats_t gst;
        erhai_remote_arg_t gargs[5] = {
            {.buf = {&gcfg, sizeof(gcfg)}},
            {.buf = {Wp, (uint32_t)p_sz}},
            {.buf = {xf, K * sizeof(float)}},
            {.buf = {yf_got, N * sizeof(float)}},
            {.buf = {&gst, sizeof(gst)}}
        };
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
        erhai_llm_accuracy_t acc_p = erhai_llm_compare_f32(yf_ref, yf_got, N);
        assert(acc_p.nonfinite_count == 0u && acc_p.cosine_sim > 0.99999);

        /* V128_4ROW GEMV */
        gcfg.weight_layout = ERHAI_LAYOUT_V128_4ROW;
        gargs[1].buf.pv = Wv;
        gargs[1].buf.nLen = (uint32_t)v_sz;
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_GEMV_BENCH, 3, 2), gargs) == 0);
        erhai_llm_accuracy_t acc_v = erhai_llm_compare_f32(yf_ref, yf_got, N);
        assert(acc_v.nonfinite_count == 0u && acc_v.cosine_sim > 0.99999);

        free(Wp);
        free(Wv);
    }

    /* LUT2 & LUT4 8-token HMX Prefill + 1-token Decode Transformer step */
    for (int qi = 0; qi < 2; ++qi) {
        uint32_t qt = quants[qi];
        const uint32_t dim = 1024u, hidden = 1024u, n_heads = 16u, n_kv = 4u, hd = 64u;
        const uint32_t kv_dim = n_kv * hd, max_seq = 32u, n_layers = 2u, n_pre = 8u;

        size_t p_wq = erhai_llm_matrix_bytes(dim, dim, qt, ERHAI_LAYOUT_PLANAR);
        size_t p_wk = erhai_llm_matrix_bytes(kv_dim, dim, qt, ERHAI_LAYOUT_PLANAR);
        size_t p_wg = erhai_llm_matrix_bytes(hidden, dim, qt, ERHAI_LAYOUT_PLANAR);
        size_t p_wd = erhai_llm_matrix_bytes(dim, hidden, qt, ERHAI_LAYOUT_PLANAR);
        size_t v_wq = erhai_llm_matrix_bytes(dim, dim, qt, ERHAI_LAYOUT_V128_4ROW);
        size_t v_wk = erhai_llm_matrix_bytes(kv_dim, dim, qt, ERHAI_LAYOUT_V128_4ROW);
        size_t v_wg = erhai_llm_matrix_bytes(hidden, dim, qt, ERHAI_LAYOUT_V128_4ROW);
        size_t v_wd = erhai_llm_matrix_bytes(dim, hidden, qt, ERHAI_LAYOUT_V128_4ROW);

        uint8_t *ap = (uint8_t *)malloc(2u * p_wq + 2u * p_wk);
        uint8_t *fp = (uint8_t *)malloc(2u * p_wg + p_wd);
        uint8_t *av = (uint8_t *)malloc(2u * v_wq + 2u * v_wk);
        uint8_t *fv = (uint8_t *)malloc(2u * v_wg + v_wd);

        if (qt == ERHAI_QUANT_LUT2) {
            erhai_llm_fill_lut2_matrix(ap, dim, dim, &seed, 0.015f);
            erhai_llm_fill_lut2_matrix(ap + p_wq, kv_dim, dim, &seed, 0.015f);
            erhai_llm_fill_lut2_matrix(ap + p_wq + p_wk, kv_dim, dim, &seed, 0.015f);
            erhai_llm_fill_lut2_matrix(ap + p_wq + 2u * p_wk, dim, dim, &seed, 0.015f);
            erhai_llm_fill_lut2_matrix(fp, hidden, dim, &seed, 0.015f);
            erhai_llm_fill_lut2_matrix(fp + p_wg, hidden, dim, &seed, 0.015f);
            erhai_llm_fill_lut2_matrix(fp + 2u * p_wg, dim, hidden, &seed, 0.015f);

            erhai_llm_repack_lut2_planar_to_v128(ap, av, dim, dim);
            erhai_llm_repack_lut2_planar_to_v128(ap + p_wq, av + v_wq, kv_dim, dim);
            erhai_llm_repack_lut2_planar_to_v128(ap + p_wq + p_wk, av + v_wq + v_wk, kv_dim, dim);
            erhai_llm_repack_lut2_planar_to_v128(ap + p_wq + 2u * p_wk, av + v_wq + 2u * v_wk, dim, dim);
            erhai_llm_repack_lut2_planar_to_v128(fp, fv, hidden, dim);
            erhai_llm_repack_lut2_planar_to_v128(fp + p_wg, fv + v_wg, hidden, dim);
            erhai_llm_repack_lut2_planar_to_v128(fp + 2u * p_wg, fv + 2u * v_wg, dim, hidden);
        } else {
            erhai_llm_fill_lut4_matrix(ap, dim, dim, &seed, 0.015f);
            erhai_llm_fill_lut4_matrix(ap + p_wq, kv_dim, dim, &seed, 0.015f);
            erhai_llm_fill_lut4_matrix(ap + p_wq + p_wk, kv_dim, dim, &seed, 0.015f);
            erhai_llm_fill_lut4_matrix(ap + p_wq + 2u * p_wk, dim, dim, &seed, 0.015f);
            erhai_llm_fill_lut4_matrix(fp, hidden, dim, &seed, 0.015f);
            erhai_llm_fill_lut4_matrix(fp + p_wg, hidden, dim, &seed, 0.015f);
            erhai_llm_fill_lut4_matrix(fp + 2u * p_wg, dim, hidden, &seed, 0.015f);

            erhai_llm_repack_lut4_planar_to_v128(ap, av, dim, dim);
            erhai_llm_repack_lut4_planar_to_v128(ap + p_wq, av + v_wq, kv_dim, dim);
            erhai_llm_repack_lut4_planar_to_v128(ap + p_wq + p_wk, av + v_wq + v_wk, kv_dim, dim);
            erhai_llm_repack_lut4_planar_to_v128(ap + p_wq + 2u * p_wk, av + v_wq + 2u * v_wk, dim, dim);
            erhai_llm_repack_lut4_planar_to_v128(fp, fv, hidden, dim);
            erhai_llm_repack_lut4_planar_to_v128(fp + p_wg, fv + v_wg, hidden, dim);
            erhai_llm_repack_lut4_planar_to_v128(fp + 2u * p_wg, fv + 2u * v_wg, dim, hidden);
        }

        size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
        float *norms = (float *)malloc(norms_cnt * sizeof(float));
        for (uint32_t i = 0; i < 2u * n_layers * dim; ++i) norms[i] = 1.0f;
        erhai_llm_precompute_rope(norms + (size_t)2u * n_layers * dim,
                                  norms + (size_t)2u * n_layers * dim + (size_t)max_seq * (hd / 2u),
                                  max_seq, hd, 500000.0f);

        size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;
        uint16_t *kv_ref = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
        uint16_t *kv_got = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
        float *xr = (float *)malloc((size_t)n_pre * dim * sizeof(float));
        float *xg = (float *)malloc((size_t)n_pre * dim * sizeof(float));
        for (uint32_t i = 0; i < n_pre * dim; ++i) xr[i] = erhai_llm_rand_f32(&seed, 0.25f);
        memcpy(xg, xr, (size_t)n_pre * dim * sizeof(float));

        erhai_llm_step_cfg_t cp, cv;
        memset(&cp, 0, sizeof(cp));
        cp.dim = dim; cp.hidden_dim = hidden; cp.n_heads = n_heads; cp.n_kv_heads = n_kv;
        cp.head_dim = hd; cp.max_seq_len = max_seq; cp.n_layers = n_layers;
        cp.layer_count = n_layers; cp.seq_pos = 0u; cp.n_tokens = n_pre;
        cp.weight_quant = qt; cp.weight_layout = ERHAI_LAYOUT_PLANAR;
        cp.phase_mask = ERHAI_LLM_PHASE_ALL; cp.shared_layer_weights = 1u;
        cp.n_threads = 4u; cp.use_vtcm = 1u; cp.rms_eps = 1e-5f;
        cp.off_wq = 0u; cp.off_wk = (uint32_t)p_wq;
        cp.off_wv = (uint32_t)(p_wq + p_wk); cp.off_wo = (uint32_t)(p_wq + 2u * p_wk);
        cp.off_wgate = 0u; cp.off_wup = (uint32_t)p_wg; cp.off_wdown = (uint32_t)(2u * p_wg);

        cv = cp;
        cv.weight_layout = ERHAI_LAYOUT_V128_4ROW;
        cv.off_wq = 0u; cv.off_wk = (uint32_t)v_wq;
        cv.off_wv = (uint32_t)(v_wq + v_wk); cv.off_wo = (uint32_t)(v_wq + 2u * v_wk);
        cv.off_wgate = 0u; cv.off_wup = (uint32_t)v_wg; cv.off_wdown = (uint32_t)(2u * v_wg);

        assert(erhai_llm_ref_transformer_step(&cp, ap, fp, norms, xr, kv_ref) == 0);
        erhai_llm_step_stats_t st;
        erhai_remote_arg_t sargs[7] = {
            {.buf = {&cv, sizeof(cv)}},
            {.buf = {av, (uint32_t)(2u * v_wq + 2u * v_wk)}},
            {.buf = {fv, (uint32_t)(2u * v_wg + v_wd)}},
            {.buf = {norms, (uint32_t)(norms_cnt * sizeof(float))}},
            {.buf = {xg, (uint32_t)(n_pre * dim * sizeof(float))}},
            {.buf = {kv_got, (uint32_t)(kv_cnt * sizeof(uint16_t))}},
            {.buf = {&st, sizeof(st)}}
        };
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
        erhai_llm_accuracy_t acc_pre = erhai_llm_compare_f32(xr, xg, n_pre * dim);
        assert(acc_pre.nonfinite_count == 0u && acc_pre.cosine_sim > 0.9999);

        /* Follow-up decode token */
        cp.seq_pos = n_pre; cp.n_tokens = 1u;
        cv.seq_pos = n_pre; cv.n_tokens = 1u;
        assert(erhai_llm_ref_transformer_step(&cp, ap, fp, norms, xr, kv_ref) == 0);
        sargs[4].buf.nLen = dim * sizeof(float);
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
        erhai_llm_accuracy_t acc_dec = erhai_llm_compare_f32(xr, xg, dim);
        assert(acc_dec.nonfinite_count == 0u && acc_dec.cosine_sim > 0.9999);

        free(ap); free(fp); free(av); free(fv);
        free(norms); free(kv_ref); free(kv_got); free(xr); free(xg);
    }

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(xf); free(yf_ref); free(yf_got);
}

static void test_n6_4_lora_hot_switch_and_bounds(void) {
    const uint32_t N = 128u, K = 1024u;
    uint32_t seed = 0x77112233u;

    uint64_t h = 0;
    erhai_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), oargs) == 0);

    size_t p_sz = erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_LUT4, ERHAI_LAYOUT_PLANAR);
    size_t v_sz = erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_LUT4, ERHAI_LAYOUT_V128_4ROW);
    uint8_t *Wp = (uint8_t *)malloc(p_sz);
    uint8_t *Wv = (uint8_t *)malloc(v_sz);
    erhai_llm_fill_lut4_matrix(Wp, N, K, &seed, 0.03f);
    erhai_llm_repack_lut4_planar_to_v128(Wp, Wv, N, K);

    float *xf = (float *)malloc(K * sizeof(float));
    float *y_ref = (float *)malloc(N * sizeof(float));
    float *y_got = (float *)malloc(N * sizeof(float));
    float *y_prev = (float *)calloc(N, sizeof(float));
    for (uint32_t i = 0; i < K; ++i) xf[i] = erhai_llm_rand_f32(&seed, 0.8f);

    const uint32_t ranks[3] = { 8u, 16u, 32u };
    for (uint32_t ai = 0u; ai < 3u; ++ai) {
        uint32_t rank = ranks[ai];
        size_t lbytes = erhai_lora_buffer_bytes(N, K, rank, NULL, NULL);
        uint8_t *lbuf = (uint8_t *)calloc(1u, lbytes);
        erhai_llm_fill_lora_adapter(lbuf, ai + 1u, N, K, rank, 2.0f / (float)rank, &seed);

        assert(erhai_llm_ref_lora_gemv(Wp, xf, lbuf, lbytes, y_ref, N, K, ERHAI_QUANT_LUT4, 1u) == 0);

        erhai_llm_lora_gemv_cfg_t lcfg = {K, N, ERHAI_QUANT_LUT4, ERHAI_LAYOUT_V128_4ROW, 4u, 1u, 1u, 1u};
        erhai_llm_gemv_stats_t gst;
        erhai_remote_arg_t largs[6] = {
            {.buf = {&lcfg, sizeof(lcfg)}},
            {.buf = {Wv, (uint32_t)v_sz}},
            {.buf = {xf, K * sizeof(float)}},
            {.buf = {lbuf, (uint32_t)lbytes}},
            {.buf = {y_got, N * sizeof(float)}},
            {.buf = {&gst, sizeof(gst)}}
        };
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_LORA_GEMV, 4, 2), largs) == 0);
        erhai_llm_accuracy_t acc = erhai_llm_compare_f32(y_ref, y_got, N);
        assert(acc.nonfinite_count == 0u && acc.cosine_sim > 0.99999);
        if (ai > 0u) {
            erhai_llm_accuracy_t diff = erhai_llm_compare_f32(y_prev, y_got, N);
            assert(diff.max_abs_err > 1e-2);
        }
        memcpy(y_prev, y_got, N * sizeof(float));

        /* Invalid LoRA header / bounds rejection checks */
        if (ai == 1u) {
            erhai_lora_hdr_t *bad = (erhai_lora_hdr_t *)lbuf;
            bad->magic = 0xDEADBEEFu;
            assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_LORA_GEMV, 4, 2), largs) == -22);
            bad->magic = ERHAI_LORA_MAGIC;
            bad->rank = ERHAI_LORA_MAX_RANK + 1u;
            assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_LORA_GEMV, 4, 2), largs) == -22);
            bad->rank = rank;
            largs[3].buf.nLen = (uint32_t)(lbytes - 16u);
            assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_LORA_GEMV, 4, 2), largs) == -22);
        }
        free(lbuf);
    }

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(Wp); free(Wv); free(xf); free(y_ref); free(y_got); free(y_prev);
}

static void test_n6_4_paged_kv_2k_4k_and_bounds(void) {
    const uint32_t dim = 1024u, hidden = 1024u, n_heads = 16u, n_kv = 4u, hd = 64u;
    const uint32_t kv_dim = n_kv * hd, n_layers = 2u;
    uint32_t seed = 0x99887766u;

    uint64_t h = 0;
    erhai_remote_arg_t oargs[1] = { {.buf = {&h, sizeof(h)}} };
    assert(erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), oargs) == 0);

    size_t p_wq = erhai_llm_matrix_bytes(dim, dim, ERHAI_QUANT_LUT2, ERHAI_LAYOUT_PLANAR);
    size_t p_wk = erhai_llm_matrix_bytes(kv_dim, dim, ERHAI_QUANT_LUT2, ERHAI_LAYOUT_PLANAR);
    size_t p_wg = erhai_llm_matrix_bytes(hidden, dim, ERHAI_QUANT_LUT2, ERHAI_LAYOUT_PLANAR);
    size_t p_wd = erhai_llm_matrix_bytes(dim, hidden, ERHAI_QUANT_LUT2, ERHAI_LAYOUT_PLANAR);
    size_t v_wq = erhai_llm_matrix_bytes(dim, dim, ERHAI_QUANT_LUT2, ERHAI_LAYOUT_V128_4ROW);
    size_t v_wk = erhai_llm_matrix_bytes(kv_dim, dim, ERHAI_QUANT_LUT2, ERHAI_LAYOUT_V128_4ROW);
    size_t v_wg = erhai_llm_matrix_bytes(hidden, dim, ERHAI_QUANT_LUT2, ERHAI_LAYOUT_V128_4ROW);
    size_t v_wd = erhai_llm_matrix_bytes(dim, hidden, ERHAI_QUANT_LUT2, ERHAI_LAYOUT_V128_4ROW);

    uint8_t *ap = (uint8_t *)malloc(2u * p_wq + 2u * p_wk);
    uint8_t *fp = (uint8_t *)malloc(2u * p_wg + p_wd);
    uint8_t *av = (uint8_t *)malloc(2u * v_wq + 2u * v_wk);
    uint8_t *fv = (uint8_t *)malloc(2u * v_wg + v_wd);

    erhai_llm_fill_lut2_matrix(ap, dim, dim, &seed, 0.015f);
    erhai_llm_fill_lut2_matrix(ap + p_wq, kv_dim, dim, &seed, 0.015f);
    erhai_llm_fill_lut2_matrix(ap + p_wq + p_wk, kv_dim, dim, &seed, 0.015f);
    erhai_llm_fill_lut2_matrix(ap + p_wq + 2u * p_wk, dim, dim, &seed, 0.015f);
    erhai_llm_fill_lut2_matrix(fp, hidden, dim, &seed, 0.015f);
    erhai_llm_fill_lut2_matrix(fp + p_wg, hidden, dim, &seed, 0.015f);
    erhai_llm_fill_lut2_matrix(fp + 2u * p_wg, dim, hidden, &seed, 0.015f);
    erhai_llm_repack_lut2_planar_to_v128(ap, av, dim, dim);
    erhai_llm_repack_lut2_planar_to_v128(ap + p_wq, av + v_wq, kv_dim, dim);
    erhai_llm_repack_lut2_planar_to_v128(ap + p_wq + p_wk, av + v_wq + v_wk, kv_dim, dim);
    erhai_llm_repack_lut2_planar_to_v128(ap + p_wq + 2u * p_wk, av + v_wq + 2u * v_wk, dim, dim);
    erhai_llm_repack_lut2_planar_to_v128(fp, fv, hidden, dim);
    erhai_llm_repack_lut2_planar_to_v128(fp + p_wg, fv + v_wg, hidden, dim);
    erhai_llm_repack_lut2_planar_to_v128(fp + 2u * p_wg, fv + 2u * v_wg, dim, hidden);

    const uint32_t seq_lens[2] = { 2048u, 4096u };
    for (int si = 0; si < 2; ++si) {
        uint32_t max_seq = seq_lens[si];
        uint32_t max_lp = max_seq / ERHAI_KV_PAGE_TOKENS;
        uint32_t num_pp = max_lp;
        size_t kv_bytes = erhai_kv_paged_buffer_bytes(n_layers, max_lp, num_pp, kv_dim, 1u, NULL);
        uint8_t *kv_ref = (uint8_t *)calloc(1u, kv_bytes);
        uint8_t *kv_got = (uint8_t *)calloc(1u, kv_bytes);
        erhai_kv_paged_init(kv_ref, n_layers, max_seq, num_pp, kv_dim, 1u, 37u);
        /* Permute physical page table (reverse mapping) to prove true indirect lookup */
        int32_t *pt_ref = (int32_t *)(kv_ref + sizeof(erhai_kv_paged_hdr_t));
        for (uint32_t lp = 0u; lp < max_lp; ++lp) pt_ref[lp] = (int32_t)(num_pp - 1u - lp);
        memcpy(kv_got, kv_ref, kv_bytes);

        size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
        float *norms = (float *)malloc(norms_cnt * sizeof(float));
        for (uint32_t i = 0; i < 2u * n_layers * dim; ++i) norms[i] = 1.0f;
        erhai_llm_precompute_rope(norms + (size_t)2u * n_layers * dim,
                                  norms + (size_t)2u * n_layers * dim + (size_t)max_seq * (hd / 2u),
                                  max_seq, hd, 500000.0f);

        float *xr = (float *)malloc(dim * sizeof(float));
        float *xg = (float *)malloc(dim * sizeof(float));
        for (uint32_t i = 0; i < dim; ++i) xr[i] = erhai_llm_rand_f32(&seed, 0.25f);
        memcpy(xg, xr, dim * sizeof(float));

        erhai_llm_step_cfg_t cp, cv;
        memset(&cp, 0, sizeof(cp));
        cp.dim = dim; cp.hidden_dim = hidden; cp.n_heads = n_heads; cp.n_kv_heads = n_kv;
        cp.head_dim = hd; cp.max_seq_len = max_seq; cp.n_layers = n_layers;
        cp.layer_count = n_layers; cp.seq_pos = max_seq - 4u; cp.n_tokens = 1u;
        cp.weight_quant = ERHAI_QUANT_LUT2; cp.weight_layout = ERHAI_LAYOUT_PLANAR;
        cp.phase_mask = ERHAI_LLM_PHASE_ALL | ERHAI_LLM_PHASE_PAGED_KV;
        cp.shared_layer_weights = 1u; cp.n_threads = 4u; cp.use_vtcm = 1u; cp.rms_eps = 1e-5f;
        cp.off_wq = 0u; cp.off_wk = (uint32_t)p_wq;
        cp.off_wv = (uint32_t)(p_wq + p_wk); cp.off_wo = (uint32_t)(p_wq + 2u * p_wk);
        cp.off_wgate = 0u; cp.off_wup = (uint32_t)p_wg; cp.off_wdown = (uint32_t)(2u * p_wg);

        cv = cp;
        cv.weight_layout = ERHAI_LAYOUT_V128_4ROW;
        cv.off_wq = 0u; cv.off_wk = (uint32_t)v_wq;
        cv.off_wv = (uint32_t)(v_wq + v_wk); cv.off_wo = (uint32_t)(v_wq + 2u * v_wk);
        cv.off_wgate = 0u; cv.off_wup = (uint32_t)v_wg; cv.off_wdown = (uint32_t)(2u * v_wg);

        assert(erhai_llm_ref_transformer_step(&cp, ap, fp, norms, xr, (uint16_t *)kv_ref) == 0);
        erhai_llm_step_stats_t st;
        erhai_remote_arg_t sargs[7] = {
            {.buf = {&cv, sizeof(cv)}},
            {.buf = {av, (uint32_t)(2u * v_wq + 2u * v_wk)}},
            {.buf = {fv, (uint32_t)(2u * v_wg + v_wd)}},
            {.buf = {norms, (uint32_t)(norms_cnt * sizeof(float))}},
            {.buf = {xg, (uint32_t)(dim * sizeof(float))}},
            {.buf = {kv_got, (uint32_t)kv_bytes}},
            {.buf = {&st, sizeof(st)}}
        };
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == 0);
        erhai_llm_accuracy_t acc = erhai_llm_compare_f32(xr, xg, dim);
        assert(acc.nonfinite_count == 0u && acc.cosine_sim > 0.9999);

        /* Boundary checks: unmapped page (-1) and out-of-range physical page must return -22 */
        int32_t *pt_got = (int32_t *)(kv_got + sizeof(erhai_kv_paged_hdr_t));
        pt_got[max_lp - 1u] = -1;
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == -22);
        pt_got[max_lp - 1u] = (int32_t)num_pp;
        assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_TRANSFORMER_STEP, 4, 3), sargs) == -22);

        free(kv_ref); free(kv_got); free(norms); free(xr); free(xg);
    }

    assert(erhai_llm_skel_handle_invoke(h, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL) == 0);
    free(ap); free(fp); free(av); free(fv);
}

int main(void) {
    test_fp16_and_math();
    test_gemv_q4_q8_i8();
    test_large_k4096_q4_q8_and_fp16_edges();
    test_v128_4row_gemv();
    test_transformer_fused_prefill_and_decode(ERHAI_QUANT_Q4_0);
    test_transformer_fused_prefill_and_decode(ERHAI_QUANT_Q8_0);
    test_v128_4row_batched_prefill(ERHAI_QUANT_Q4_0);
    test_v128_4row_batched_prefill(ERHAI_QUANT_Q8_0);
    test_q4_128_superblock_and_k1024();
    test_hmx_bench_and_32tok_prefill_and_multistep_decode(ERHAI_QUANT_Q4_0);
    test_hmx_bench_and_32tok_prefill_and_multistep_decode(ERHAI_QUANT_Q4_128);
    test_hmx_bench_and_32tok_prefill_and_multistep_decode(ERHAI_QUANT_Q8_0);
    test_hmx_bench_and_32tok_prefill_and_multistep_decode(ERHAI_QUANT_LUT2);
    test_hmx_bench_and_32tok_prefill_and_multistep_decode(ERHAI_QUANT_LUT4);
    test_n6_4_lut2_lut4_gemv_and_prefill();
    test_n6_4_lora_hot_switch_and_bounds();
    test_n6_4_paged_kv_2k_4k_and_bounds();
    test_compare_nonfinite_rejection();
    test_gguf_v3_parser();
    test_ggml_to_planar_repack();
    printf("erhai_llm_host: ALL PASS\n");
    return 0;
}
