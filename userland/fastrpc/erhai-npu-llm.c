/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * erhai-npu-llm: SM8750 Hexagon v79 + HVX 128B 1B-3B Quantized Transformer LLM
 * inference & CPU (ARM64 NEON) vs CDSP benchmark CLI (N2-3).
 */
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#include "cdsprpc.h"
#include "erhai_llm_abi.h"
#include "erhai_llm_ref.h"
#include "erhai_gguf.h"

#ifndef ERHAI_LLM_MOCK_BUILD
#define ERHAI_LLM_MOCK_BUILD 0
#endif

#if ERHAI_LLM_MOCK_BUILD
extern int erhai_llm_skel_handle_invoke(uint64_t handle, uint32_t sc, void *pra);
#endif

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static double peak_rss_mib(void) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0.0;
#ifdef __APPLE__
    return (double)ru.ru_maxrss / (1024.0 * 1024.0);
#else
    return (double)ru.ru_maxrss / 1024.0;
#endif
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da < db) ? -1 : (da > db) ? 1 : 0;
}

static int erhai_acc_ok(erhai_llm_accuracy_t a, double min_cos) {
    return a.nonfinite_count == 0u &&
           isfinite(a.cosine_sim) && isfinite(a.rmse) && isfinite(a.max_abs_err) &&
           a.cosine_sim >= min_cos;
}

static double pct_sorted(const double *vals, int n, double p) {
    if (n <= 0) return 0.0;
    int idx = (int)((p / 100.0) * (double)(n - 1) + 0.5);
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    return vals[idx];
}

static void *alloc_page_aligned(size_t bytes) {
    size_t aligned = (bytes + 4095u) & ~(size_t)4095u;
    if (aligned == 0) aligned = 4096u;
    void *p = NULL;
    if (posix_memalign(&p, 4096u, aligned) != 0) return NULL;
    memset(p, 0, aligned);
    return p;
}

static uint32_t make_sc(uint32_t method, uint32_t in_n, uint32_t out_n) {
    return (method << 24) | (in_n << 16) | (out_n << 8);
}

/* ---- Session wrapper (supports both live IOKit CDSP and --mock) ---- */
typedef struct {
    int mock;
    cdsprpc_session_t sess;
    cdsprpc_listener_t *listener;
    uint32_t skel_handle;
    uint64_t mock_handle;
    uint32_t shell_map_id;
    void    *shell_buf;
} llm_rpc_t;

typedef struct {
    void    *buf;
    size_t   len;
    uint32_t map_id;
    int      mapped;
} dma_buf_t;

static int dma_buf_alloc(llm_rpc_t *r, dma_buf_t *d, size_t len, uint32_t flags) {
    memset(d, 0, sizeof(*d));
    d->buf = alloc_page_aligned(len);
    if (!d->buf) return -1;
    d->len = len;
    if (!r->mock) {
        struct Sm8750FastRpcMemMapOut mo;
        int rc = cdsprpc_mem_map(&r->sess, (uint64_t)(uintptr_t)d->buf,
                                 (len + 4095u) & ~(size_t)4095u, flags, &mo);
        if (rc != 0) {
            fprintf(stderr, "cdsprpc_mem_map(%zu B) failed rc=%d\n", len, rc);
            free(d->buf);
            d->buf = NULL;
            return rc;
        }
        d->map_id = mo.mapId;
        d->mapped = 1;
    }
    return 0;
}

static void dma_buf_free(llm_rpc_t *r, dma_buf_t *d) {
    if (!d) return;
    if (d->mapped && !r->mock) {
        cdsprpc_mem_unmap(&r->sess, d->map_id);
    }
    free(d->buf);
    memset(d, 0, sizeof(*d));
}

static int llm_rpc_invoke(llm_rpc_t *r, uint32_t method,
                          dma_buf_t *ins, uint32_t in_n,
                          dma_buf_t *outs, uint32_t out_n) {
    uint32_t sc = make_sc(method, in_n, out_n);
#if ERHAI_LLM_MOCK_BUILD
    if (r->mock) {
        typedef struct { void *pv; uint32_t nLen; } rbuf_t;
        typedef union { rbuf_t buf; uint32_t h; } rarg_t;
        rarg_t args[SM8750_FASTRPC_MAX_ARGS];
        memset(args, 0, sizeof(args));
        for (uint32_t i = 0; i < in_n; ++i) {
            args[i].buf.pv = ins[i].buf;
            args[i].buf.nLen = (uint32_t)ins[i].len;
        }
        for (uint32_t i = 0; i < out_n; ++i) {
            args[in_n + i].buf.pv = outs[i].buf;
            args[in_n + i].buf.nLen = (uint32_t)outs[i].len;
        }
        return erhai_llm_skel_handle_invoke(r->mock_handle, sc, args);
    }
#endif
    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    inv.handle = r->skel_handle;
    inv.sc = sc;
    inv.argCount = in_n + out_n;
    /* 15s upper bound for multi-layer prefill/decode; matches N1-6e smoke timeout */
    inv.timeoutMs = 15000u;
    for (uint32_t i = 0; i < in_n; ++i) {
        inv.args[i].mapId = ins[i].map_id;
        inv.args[i].offset = 0u;
        inv.args[i].length = (uint32_t)ins[i].len;
        inv.args[i].flags = SM8750_FASTRPC_MAP_READ;
    }
    for (uint32_t i = 0; i < out_n; ++i) {
        inv.args[in_n + i].mapId = outs[i].map_id;
        inv.args[in_n + i].offset = 0u;
        inv.args[in_n + i].length = (uint32_t)outs[i].len;
        inv.args[in_n + i].flags = SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE;
    }
    int rc = cdsprpc_invoke(&r->sess, &inv, &out);
    if (rc != 0) {
        fprintf(stderr, "cdsprpc_invoke(method=%u) failed rc=%d\n", method, rc);
        return rc;
    }
    if (out.dspRet != 0) {
        fprintf(stderr, "cdsprpc_invoke(method=%u) dspRet=0x%x\n", method, (unsigned)out.dspRet);
        return out.dspRet;
    }
    return 0;
}

static int llm_rpc_open(llm_rpc_t *r, int mock, const char *dir, const char *shell_path) {
    memset(r, 0, sizeof(*r));
    r->mock = mock;
#if ERHAI_LLM_MOCK_BUILD
    if (mock) {
        typedef struct { void *pv; uint32_t nLen; } rbuf_t;
        typedef union { rbuf_t buf; uint32_t h; } rarg_t;
        rarg_t a[1] = { {.buf = {&r->mock_handle, sizeof(r->mock_handle)}} };
        return erhai_llm_skel_handle_invoke(0, make_sc(ERHAI_LLM_METHOD_OPEN, 0, 1), a);
    }
#endif
#ifdef __APPLE__
    int rc = cdsprpc_open_iokit(&r->sess);
    if (rc != 0) {
        fprintf(stderr, "cdsprpc_open_iokit failed rc=%d\n", rc);
        return rc;
    }
    FILE *fp = fopen(shell_path, "rb");
    if (!fp) {
        fprintf(stderr, "cannot open shell %s: %s\n", shell_path, strerror(errno));
        cdsprpc_close(&r->sess);
        return -1;
    }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz <= 0 || fsz > 16 * 1024 * 1024) {
        fclose(fp);
        cdsprpc_close(&r->sess);
        return -1;
    }
    r->shell_buf = alloc_page_aligned((size_t)fsz);
    if (!r->shell_buf || fread(r->shell_buf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fclose(fp);
        free(r->shell_buf);
        cdsprpc_close(&r->sess);
        return -1;
    }
    fclose(fp);

    struct Sm8750FastRpcMemMapOut smo;
    rc = cdsprpc_mem_map(&r->sess, (uint64_t)(uintptr_t)r->shell_buf,
                         ((size_t)fsz + 4095u) & ~(size_t)4095u,
                         SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_EXEC_SHELL, &smo);
    if (rc != 0) {
        fprintf(stderr, "shell mem_map failed rc=%d\n", rc);
        free(r->shell_buf);
        cdsprpc_close(&r->sess);
        return rc;
    }
    r->shell_map_id = smo.mapId;

    uint64_t t0 = now_us();
    struct Sm8750FastRpcInitCreateUnsignedOut uo;
    static const uint32_t init_mem_candidates[] = {
        8u * 1024u * 1024u,
        4u * 1024u * 1024u,
        3u * 1024u * 1024u,
    };
    uint32_t init_mem_used = init_mem_candidates[0];
    rc = ENOMEM;
    for (size_t i = 0; i < sizeof(init_mem_candidates) / sizeof(init_mem_candidates[0]); ++i) {
        memset(&uo, 0, sizeof(uo));
        init_mem_used = init_mem_candidates[i];
        rc = cdsprpc_init_create_unsigned(&r->sess, Sm8750FastRpcDomainCompute, 2u,
                                          r->shell_map_id, (uint32_t)fsz,
                                          init_mem_used, &uo);
        if (rc == 0 && uo.dspRet == 0) break;
        if (rc != ENOMEM) break;
    }
    if (rc != 0 || uo.dspRet != 0) {
        fprintf(stderr, "INIT_CREATE_UNSIGNED failed rc=%d dspRet=0x%x\n", rc, (unsigned)uo.dspRet);
        cdsprpc_mem_unmap(&r->sess, r->shell_map_id);
        free(r->shell_buf);
        cdsprpc_close(&r->sess);
        return rc ? rc : uo.dspRet;
    }
    printf("[SESSION] INIT_CREATE_UNSIGNED: client_id=0x%x cb=%u shell=%ld B init_mem=%u KiB (%llu us)\n",
           uo.clientId, uo.computeCb, fsz, init_mem_used / 1024u, (unsigned long long)(now_us() - t0));

    const char *dirs[1] = { dir };
    rc = cdsprpc_listener_start(&r->sess, dirs, 1u, &r->listener);
    if (rc != 0) {
        fprintf(stderr, "cdsprpc_listener_start failed rc=%d\n", rc);
        cdsprpc_mem_unmap(&r->sess, r->shell_map_id);
        free(r->shell_buf);
        cdsprpc_close(&r->sess);
        return rc;
    }

    uint64_t t1 = now_us();
    char errbuf[256] = {0};
    rc = cdsprpc_remotectl_open(&r->sess, "file:///liberhai_llm_skel.so?erhai_llm_skel_handle_invoke&_modver=1.0",
                                &r->skel_handle, errbuf, sizeof(errbuf));
    if (rc != 0) {
        fprintf(stderr, "remotectl_open(liberhai_llm_skel.so) failed rc=%d err=%s\n", rc, errbuf);
        cdsprpc_listener_stop(r->listener);
        r->listener = NULL;
        cdsprpc_mem_unmap(&r->sess, r->shell_map_id);
        free(r->shell_buf);
        cdsprpc_close(&r->sess);
        return rc;
    }
    printf("[SESSION] remotectl_open(liberhai_llm_skel.so): handle=0x%x (%llu us)\n",
           r->skel_handle, (unsigned long long)(now_us() - t1));
    return 0;
#else
    (void)dir; (void)shell_path;
    fprintf(stderr, "non-Apple host requires --mock\n");
    return -1;
#endif
}

static void llm_rpc_close(llm_rpc_t *r) {
#if ERHAI_LLM_MOCK_BUILD
    if (r->mock) {
        erhai_llm_skel_handle_invoke(r->mock_handle, make_sc(ERHAI_LLM_METHOD_CLOSE, 0, 0), NULL);
        return;
    }
#endif
    if (r->skel_handle) {
        cdsprpc_remotectl_close(&r->sess, r->skel_handle);
        r->skel_handle = 0;
    }
    if (r->listener) {
        cdsprpc_listener_stop(r->listener);
        r->listener = NULL;
    }
    if (r->shell_map_id) {
        cdsprpc_mem_unmap(&r->sess, r->shell_map_id);
        r->shell_map_id = 0;
    }
    free(r->shell_buf);
    r->shell_buf = NULL;
    cdsprpc_close(&r->sess);
}

/* ---- 1. Power Boost A/B Benchmark (HAP_power_set OFF vs ON) ---- */
static int run_power_ab_bench(llm_rpc_t *r, int quick) {
    printf("\n=== [1] HAP_power_set Turbo + DDR BW Boost A/B & Persistent 4-HVX Pool ===\n");
    dma_buf_t pin_b, pout_b;
    if (dma_buf_alloc(r, &pin_b, sizeof(erhai_llm_power_in_t), SM8750_FASTRPC_MAP_READ) != 0) return -1;
    if (dma_buf_alloc(r, &pout_b, sizeof(erhai_llm_power_out_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        dma_buf_free(r, &pin_b); return -1;
    }

    const uint32_t N = quick ? 1024u : 4096u;
    const uint32_t K = quick ? 1024u : 4096u;
    size_t wi8_sz = (size_t)N * K;
    size_t wq4_sz = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_0);
    size_t wq8_sz = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q8_0);

    uint32_t q_layout = erhai_llm_can_v128_4row(N, K) ? ERHAI_LAYOUT_V128_4ROW : ERHAI_LAYOUT_PLANAR;
    size_t wq4_128_p_sz = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_128);
    size_t wq4_128_sz   = erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_Q4_128, q_layout);

    dma_buf_t gcfg_b, wi8_b, wq4_b, wq4_128_b, wq8_b, xi8_b, xf_b, yi32_b, yf_b, gst_b;
    if (dma_buf_alloc(r, &gcfg_b, sizeof(erhai_llm_gemv_cfg_t), SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &wi8_b,  wi8_sz, SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &wq4_b,  wq4_sz, SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &wq4_128_b, wq4_128_sz, SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &wq8_b,  wq8_sz, SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &xi8_b,  K, SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &xf_b,   K * sizeof(float), SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &yi32_b, N * sizeof(int32_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0 ||
        dma_buf_alloc(r, &yf_b,   N * sizeof(float), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0 ||
        dma_buf_alloc(r, &gst_b,  sizeof(erhai_llm_gemv_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        fprintf(stderr, "DMA alloc failed in power A/B bench\n");
        return -1;
    }

    uint32_t seed = 0x42421234u;
    int8_t *wi8 = (int8_t *)wi8_b.buf, *xi8 = (int8_t *)xi8_b.buf;
    float *xf = (float *)xf_b.buf;
    for (size_t i = 0; i < wi8_sz; ++i) wi8[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
    for (uint32_t i = 0; i < K; ++i) {
        xi8[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
        xf[i] = erhai_llm_rand_f32(&seed, 1.0f);
    }
    uint8_t *wq4_planar = (uint8_t *)malloc(wq4_sz);
    uint8_t *wq4_128_planar = (uint8_t *)malloc(wq4_128_p_sz);
    uint8_t *wq8_planar = (uint8_t *)malloc(wq8_sz);
    erhai_llm_fill_q4_0_matrix(wq4_planar, N, K, &seed, 0.03f);
    erhai_llm_fill_q4_128_matrix(wq4_128_planar, N, K, &seed, 0.03f);
    erhai_llm_fill_q8_0_matrix(wq8_planar, N, K, &seed, 0.005f);

    if (q_layout == ERHAI_LAYOUT_V128_4ROW) {
        erhai_llm_repack_q4_0_planar_to_v128(wq4_planar, (uint8_t *)wq4_b.buf, N, K);
        erhai_llm_repack_q4_128_planar_to_v128(wq4_128_planar, (uint8_t *)wq4_128_b.buf, N, K);
        erhai_llm_repack_q8_0_planar_to_v128(wq8_planar, (uint8_t *)wq8_b.buf, N, K);
    } else {
        memcpy(wq4_b.buf, wq4_planar, wq4_sz);
        memcpy(wq4_128_b.buf, wq4_128_planar, wq4_128_p_sz);
        memcpy(wq8_b.buf, wq8_planar, wq8_sz);
    }

    int32_t *yi32_ref = (int32_t *)malloc(N * sizeof(int32_t));
    float *yf4_ref = (float *)malloc(N * sizeof(float));
    float *yf4_128_ref = (float *)malloc(N * sizeof(float));
    float *yf8_ref = (float *)malloc(N * sizeof(float));
    erhai_llm_ref_gemv_i8(wi8, xi8, yi32_ref, N, K);
    erhai_llm_ref_gemv_q4_0(wq4_planar, xf, yf4_ref, N, K);
    erhai_llm_ref_gemv_q4_128(wq4_128_planar, xf, yf4_128_ref, N, K);
    erhai_llm_ref_gemv_q8_0(wq8_planar, xf, yf8_ref, N, K);
    free(wq4_planar); free(wq4_128_planar); free(wq8_planar);

    for (uint32_t boost = 0; boost <= 1u; ++boost) {
        erhai_llm_power_in_t *pin = (erhai_llm_power_in_t *)pin_b.buf;
        pin->enable_boost = boost;
        pin->probe_iters = 65536u;
        if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_POWER_CTRL, &pin_b, 1, &pout_b, 1) != 0) return -1;
        erhai_llm_power_out_t *po = (erhai_llm_power_out_t *)pout_b.buf;
        double est_mhz = (po->ticks_delta > 0)
                       ? ((double)po->upcycle_delta * 19.2 / (double)po->ticks_delta) : 0.0;
        printf("  [POWER boost=%u] rc(app=%d hvx=%d v3=%d v2=%d mb=%d) pool=%u(hvx=%u) vtcm=%uB udma=0x%x est_mhz=%.1f\n",
               boost, po->rc_apptype, po->rc_hvx, po->rc_dcvs_v3, po->rc_dcvs_v2, po->rc_mips_bw,
               po->pool_threads, po->pool_hvx_locked, po->vtcm_bytes, po->udma_status, est_mhz);

        /* I8 1xNxK (5 reps inside DSP for steady bandwidth) */
        erhai_llm_gemv_cfg_t *gc = (erhai_llm_gemv_cfg_t *)gcfg_b.buf;
        memset(gc, 0, sizeof(*gc));
        gc->K = K; gc->N = N; gc->quant_type = ERHAI_QUANT_I8;
        gc->weight_layout = ERHAI_LAYOUT_PLANAR;
        gc->n_threads = 4u; gc->use_vtcm = 1u; gc->iters_inside_dsp = quick ? 2u : 5u;

        dma_buf_t ins_i8[3] = { gcfg_b, wi8_b, xi8_b };
        dma_buf_t outs_i8[2] = { yi32_b, gst_b };
        uint64_t t0 = now_us();
        if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_GEMV_BENCH, ins_i8, 3, outs_i8, 2) != 0) return -1;
        double wall_us = (double)(now_us() - t0) / (double)gc->iters_inside_dsp;
        erhai_llm_gemv_stats_t *st = (erhai_llm_gemv_stats_t *)gst_b.buf;
        double dsp_us = (double)st->dsp_ticks / 19.2 / (double)gc->iters_inside_dsp;
        double bw_gbs = (dsp_us > 0.0) ? ((double)wi8_sz / (dsp_us * 1e3)) : 0.0;
        double gops   = (dsp_us > 0.0) ? ((2.0 * (double)N * (double)K) / (dsp_us * 1e3)) : 0.0;
        int32_t max_err_i = 0;
        for (uint32_t i = 0; i < N; ++i) {
            int32_t e = abs(((int32_t *)yi32_b.buf)[i] - yi32_ref[i]);
            if (e > max_err_i) max_err_i = e;
        }
        printf("    gemv_i8_%ux%u (%.2f MiB): wall=%.1f us  dsp=%.1f us  DSP=%.2f GB/s (%.2f GOPS)  hvx=%u  max_err=%d\n",
               N, K, (double)wi8_sz / (1024.0 * 1024.0), wall_us, dsp_us, bw_gbs, gops, st->hvx_used, max_err_i);
        if (max_err_i != 0) { fprintf(stderr, "FAIL: gemv_i8 mismatch!\n"); return -1; }

        /* Q4_0 1xNxK */
        gc->quant_type = ERHAI_QUANT_Q4_0;
        gc->weight_layout = q_layout;
        dma_buf_t ins_q4[3] = { gcfg_b, wq4_b, xf_b };
        dma_buf_t outs_q4[2] = { yf_b, gst_b };
        t0 = now_us();
        if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_GEMV_BENCH, ins_q4, 3, outs_q4, 2) != 0) return -1;
        wall_us = (double)(now_us() - t0) / (double)gc->iters_inside_dsp;
        dsp_us = (double)st->dsp_ticks / 19.2 / (double)gc->iters_inside_dsp;
        bw_gbs = (dsp_us > 0.0) ? ((double)wq4_sz / (dsp_us * 1e3)) : 0.0;
        gops   = (dsp_us > 0.0) ? ((2.0 * (double)N * (double)K) / (dsp_us * 1e3)) : 0.0;
        erhai_llm_accuracy_t acc4 = erhai_llm_compare_f32(yf4_ref, (const float *)yf_b.buf, N);
        printf("    gemv_q4_%ux%u (%.2f MiB, %s): wall=%.1f us  dsp=%.1f us  DSP=%.2f GB/s (%.2f GOPS)  cos=%.6f\n",
               N, K, (double)wq4_sz / (1024.0 * 1024.0),
               (q_layout == ERHAI_LAYOUT_V128_4ROW) ? "V128" : "Planar",
               wall_us, dsp_us, bw_gbs, gops, acc4.cosine_sim);
        if (!erhai_acc_ok(acc4, 0.9999)) {
            const float *yf = (const float *)yf_b.buf;
            uint32_t bad = N;
            for (uint32_t ii = 0; ii < N; ++ii) {
                if (!isfinite(yf[ii]) || fabsf(yf4_ref[ii] - yf[ii]) > 0.05f) { bad = ii; break; }
            }
            fprintf(stderr, "FAIL: gemv_q4 accuracy (nonfinite=%u cos=%.6f rmse=%.2e)! first_bad=%u ref=%.4f out=%.4f\n",
                    acc4.nonfinite_count, acc4.cosine_sim, acc4.rmse,
                    bad, (bad < N) ? yf4_ref[bad] : 0.0f, (bad < N) ? yf[bad] : 0.0f);
            return -1;
        }

        /* Q4_128 1xNxK super-block */
        gc->quant_type = ERHAI_QUANT_Q4_128;
        gc->weight_layout = q_layout;
        dma_buf_t ins_q4_128[3] = { gcfg_b, wq4_128_b, xf_b };
        dma_buf_t outs_q4_128[2] = { yf_b, gst_b };
        t0 = now_us();
        if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_GEMV_BENCH, ins_q4_128, 3, outs_q4_128, 2) != 0) return -1;
        wall_us = (double)(now_us() - t0) / (double)gc->iters_inside_dsp;
        dsp_us = (double)st->dsp_ticks / 19.2 / (double)gc->iters_inside_dsp;
        bw_gbs = (dsp_us > 0.0) ? ((double)wq4_128_sz / (dsp_us * 1e3)) : 0.0;
        gops   = (dsp_us > 0.0) ? ((2.0 * (double)N * (double)K) / (dsp_us * 1e3)) : 0.0;
        erhai_llm_accuracy_t acc4_128 = erhai_llm_compare_f32(yf4_128_ref, (const float *)yf_b.buf, N);
        printf("    gemv_q4_128_%ux%u (%.2f MiB, %s): wall=%.1f us  dsp=%.1f us  DSP=%.2f GB/s (%.2f GOPS)  cos=%.6f\n",
               N, K, (double)wq4_128_sz / (1024.0 * 1024.0),
               (q_layout == ERHAI_LAYOUT_V128_4ROW) ? "V128" : "Planar",
               wall_us, dsp_us, bw_gbs, gops, acc4_128.cosine_sim);
        if (!erhai_acc_ok(acc4_128, 0.9999)) {
            const float *yf = (const float *)yf_b.buf;
            fprintf(stderr, "FAIL: gemv_q4_128 accuracy (nonfinite=%u cos=%.6f rmse=%.2e)! ref=[%.4f,%.4f] out=[%.4f,%.4f]\n",
                    acc4_128.nonfinite_count, acc4_128.cosine_sim, acc4_128.rmse,
                    yf4_128_ref[0], yf4_128_ref[1], yf[0], yf[1]);
            return -1;
        }

        /* Q8_0 1xNxK */
        gc->quant_type = ERHAI_QUANT_Q8_0;
        gc->weight_layout = q_layout;
        dma_buf_t ins_q8[3] = { gcfg_b, wq8_b, xf_b };
        dma_buf_t outs_q8[2] = { yf_b, gst_b };
        t0 = now_us();
        if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_GEMV_BENCH, ins_q8, 3, outs_q8, 2) != 0) return -1;
        wall_us = (double)(now_us() - t0) / (double)gc->iters_inside_dsp;
        dsp_us = (double)st->dsp_ticks / 19.2 / (double)gc->iters_inside_dsp;
        bw_gbs = (dsp_us > 0.0) ? ((double)wq8_sz / (dsp_us * 1e3)) : 0.0;
        gops   = (dsp_us > 0.0) ? ((2.0 * (double)N * (double)K) / (dsp_us * 1e3)) : 0.0;
        erhai_llm_accuracy_t acc8 = erhai_llm_compare_f32(yf8_ref, (const float *)yf_b.buf, N);
        printf("    gemv_q8_%ux%u (%.2f MiB, %s): wall=%.1f us  dsp=%.1f us  DSP=%.2f GB/s (%.2f GOPS)  cos=%.6f\n",
               N, K, (double)wq8_sz / (1024.0 * 1024.0),
               (q_layout == ERHAI_LAYOUT_V128_4ROW) ? "V128" : "Planar",
               wall_us, dsp_us, bw_gbs, gops, acc8.cosine_sim);
        if (!erhai_acc_ok(acc8, 0.9999)) {
            const float *yf = (const float *)yf_b.buf;
            fprintf(stderr, "FAIL: gemv_q8 accuracy (nonfinite=%u cos=%.6f rmse=%.2e)! ref=[%.4f,%.4f,%.4f,%.4f] out=[%.4f,%.4f,%.4f,%.4f]\n",
                    acc8.nonfinite_count, acc8.cosine_sim, acc8.rmse,
                    yf8_ref[0], yf8_ref[1], yf8_ref[2], yf8_ref[3], yf[0], yf[1], yf[2], yf[3]);
            return -1;
        }
    }

    free(yi32_ref); free(yf4_ref); free(yf4_128_ref); free(yf8_ref);
    dma_buf_free(r, &pin_b); dma_buf_free(r, &pout_b);
    dma_buf_free(r, &gcfg_b); dma_buf_free(r, &wi8_b); dma_buf_free(r, &wq4_b); dma_buf_free(r, &wq4_128_b); dma_buf_free(r, &wq8_b);
    dma_buf_free(r, &xi8_b); dma_buf_free(r, &xf_b); dma_buf_free(r, &yi32_b);
    dma_buf_free(r, &yf_b); dma_buf_free(r, &gst_b);
    return 0;
}

/* ---- 1b. Turbo HMX 32x32 FP16 Peak Probe ---- */
static int run_hmx_turbo_probe(llm_rpc_t *r, int quick) {
    dma_buf_t in_b, out_b;
    if (dma_buf_alloc(r, &in_b, sizeof(erhai_llm_hmx_bench_in_t), SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &out_b, sizeof(erhai_llm_hmx_bench_out_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        fprintf(stderr, "DMA alloc failed for HMX probe\n");
        return -1;
    }

    erhai_llm_hmx_bench_in_t *bin = (erhai_llm_hmx_bench_in_t *)in_b.buf;
    erhai_llm_hmx_bench_out_t *bout = (erhai_llm_hmx_bench_out_t *)out_b.buf;

    uint32_t mac_iters = quick ? 2000u : 100000u;
    memset(bin, 0, sizeof(*bin));
    bin->iters = mac_iters;
    bin->mode = 0u;
    if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_HMX_BENCH, &in_b, 1, &out_b, 1) != 0) {
        dma_buf_free(r, &in_b); dma_buf_free(r, &out_b);
        return -1;
    }
    erhai_llm_hmx_bench_out_t mac_out = *bout;

    uint32_t e2e_iters = quick ? 200u : 10000u;
    bin->iters = e2e_iters;
    bin->mode = 1u;
    if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_HMX_BENCH, &in_b, 1, &out_b, 1) != 0) {
        dma_buf_free(r, &in_b); dma_buf_free(r, &out_b);
        return -1;
    }
    erhai_llm_hmx_bench_out_t e2e_out = *bout;

    double mac_sec = (double)mac_out.hmx_ticks / 19.2e6;
    double mac_ns  = (mac_iters > 0u) ? (mac_sec * 1e9 / (double)mac_iters) : 0.0;
    double mac_tflops = (mac_sec > 0.0) ? ((65536.0 * (double)mac_iters) / mac_sec / 1e12) : 0.0;
    double mac_cyc = (mac_iters > 0u) ? ((double)mac_out.hmx_upcycles / (double)mac_iters) : 0.0;

    double e2e_sec = (double)e2e_out.hmx_ticks / 19.2e6;
    double e2e_ns  = (e2e_iters > 0u) ? (e2e_sec * 1e9 / (double)e2e_iters) : 0.0;
    double e2e_tflops = (e2e_sec > 0.0) ? ((65536.0 * (double)e2e_iters) / e2e_sec / 1e12) : 0.0;

    printf("\n=== [1b: Turbo HMX 32x32 FP16 Peak Probe] ===\n");
    printf("  hmx_ready=%u rc_pwr=%d cr_ctx=0x%x vtcm=%uB status=%d bit_mism=%u/1024\n",
           mac_out.hmx_ready, mac_out.rc_hmx_power, mac_out.cr_ctx_id,
           mac_out.vtcm_bytes, mac_out.status, mac_out.bit_mismatches);
    printf("  sustained MAC (%u tiles): %.2f ns/tile (%.3f TFLOPS, %.2f cyc/tile)\n",
           mac_iters, mac_ns, mac_tflops, mac_cyc);
    printf("  end-to-end    (%u tiles): %.2f ns/tile (%.3f TFLOPS)\n",
           e2e_iters, e2e_ns, e2e_tflops);

    dma_buf_free(r, &in_b); dma_buf_free(r, &out_b);
    if (mac_out.hmx_ready && mac_out.status == 0 && mac_out.bit_mismatches != 0u) {
        fprintf(stderr, "FAIL: HMX bit_mismatches=%u!\n", mac_out.bit_mismatches);
        return -1;
    }
    return 0;
}

static void reassert_turbo_boost(llm_rpc_t *r) {
    dma_buf_t pin_b, pout_b;
    if (dma_buf_alloc(r, &pin_b, sizeof(erhai_llm_power_in_t), SM8750_FASTRPC_MAP_READ) != 0) return;
    if (dma_buf_alloc(r, &pout_b, sizeof(erhai_llm_power_out_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        dma_buf_free(r, &pin_b);
        return;
    }
    erhai_llm_power_in_t *pin = (erhai_llm_power_in_t *)pin_b.buf;
    memset(pin, 0, sizeof(*pin));
    pin->enable_boost = 1u;
    pin->probe_iters = 8192u;
    (void)llm_rpc_invoke(r, ERHAI_LLM_METHOD_POWER_CTRL, &pin_b, 1, &pout_b, 1);
    dma_buf_free(r, &pin_b);
    dma_buf_free(r, &pout_b);
}

/* ---- 2. Fused Multi-Layer Transformer Benchmark (CPU NEON vs CDSP HMX+HVX) ---- */
static int run_transformer_1b_bench(llm_rpc_t *r, const char *label,
                                    uint32_t dim, uint32_t hidden,
                                    uint32_t n_layers, uint32_t n_heads, uint32_t n_kv,
                                    uint32_t quant_type, uint32_t n_prefill,
                                    uint32_t n_decode, int rounds, int disable_hmx) {
    uint32_t hd = dim / n_heads;
    uint32_t kv_dim = n_kv * hd;
    uint32_t max_seq = n_prefill + n_decode + 16u;
    if (max_seq < 64u) max_seq = 64u;

    uint32_t use_v128 = erhai_llm_can_v128_4row(dim, dim) &&
                        erhai_llm_can_v128_4row(kv_dim, dim) &&
                        erhai_llm_can_v128_4row(hidden, dim) &&
                        erhai_llm_can_v128_4row(dim, hidden);
    uint32_t w_layout = use_v128 ? ERHAI_LAYOUT_V128_4ROW : ERHAI_LAYOUT_PLANAR;

    /* Planar sizes (for CPU reference) */
    size_t row_dim_p = erhai_llm_row_bytes(dim, quant_type);
    size_t row_hid_p = erhai_llm_row_bytes(hidden, quant_type);
    size_t sz_wq_p = dim * row_dim_p;
    size_t sz_wk_p = kv_dim * row_dim_p;
    size_t sz_wv_p = kv_dim * row_dim_p;
    size_t sz_wo_p = dim * row_dim_p;
    size_t attn_sz_p = sz_wq_p + sz_wk_p + sz_wv_p + sz_wo_p;

    size_t sz_wg_p = hidden * row_dim_p;
    size_t sz_wu_p = hidden * row_dim_p;
    size_t sz_wd_p = dim * row_hid_p;
    size_t ffn_sz_p = sz_wg_p + sz_wu_p + sz_wd_p;

    /* Device sizes (for V128_4ROW or Planar DMA buffers) */
    size_t sz_wq = erhai_llm_matrix_bytes(dim, dim, quant_type, w_layout);
    size_t sz_wk = erhai_llm_matrix_bytes(kv_dim, dim, quant_type, w_layout);
    size_t sz_wv = erhai_llm_matrix_bytes(kv_dim, dim, quant_type, w_layout);
    size_t sz_wo = erhai_llm_matrix_bytes(dim, dim, quant_type, w_layout);
    size_t attn_sz = sz_wq + sz_wk + sz_wv + sz_wo;

    size_t sz_wg = erhai_llm_matrix_bytes(hidden, dim, quant_type, w_layout);
    size_t sz_wu = erhai_llm_matrix_bytes(hidden, dim, quant_type, w_layout);
    size_t sz_wd = erhai_llm_matrix_bytes(dim, hidden, quant_type, w_layout);
    size_t ffn_sz = sz_wg + sz_wu + sz_wd;
    double layer_mib = (double)(attn_sz + ffn_sz) / (1024.0 * 1024.0);
    double model_mib = layer_mib * (double)n_layers;
    const char *qname = (quant_type == ERHAI_QUANT_Q4_0) ? "Q4_0"
                      : (quant_type == ERHAI_QUANT_Q4_128) ? "Q4_128" : "Q8_0";

    printf("\n=== [%s] dim=%u hidden=%u layers=%u heads=%u/%u quant=%s (%.2f MiB/layer, %.1f MiB total) ===\n",
           label, dim, hidden, n_layers, n_heads, n_kv, qname, layer_mib, model_mib);

    size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
    size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;

    int split_ffn = (ffn_sz > 28u * 1024u * 1024u);
    /* Keep total mapped buffers comfortably within the 64 MiB CdspStage1 IOVA window:
     * for 3B Q4_0 (54 MiB/layer), alias wup to wgate (13.5 MiB >> L2 cache, full DDR traffic). */
    int alias_wup = (split_ffn && (attn_sz + ffn_sz + kv_cnt * sizeof(uint16_t) > 48u * 1024u * 1024u));
    size_t ffn_up_sz = alias_wup ? sz_wg : (split_ffn ? (sz_wg + sz_wu) : ffn_sz);
    dma_buf_t cfg_b, attn_b, ffn_b, ffn_down_b, norms_b, hidden_b, kv_b, st_b;
    memset(&ffn_down_b, 0, sizeof(ffn_down_b));
    if (dma_buf_alloc(r, &cfg_b,    sizeof(erhai_llm_step_cfg_t), SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &attn_b,   attn_sz, SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &ffn_b,    ffn_up_sz, SM8750_FASTRPC_MAP_READ) != 0 ||
        (split_ffn && dma_buf_alloc(r, &ffn_down_b, sz_wd, SM8750_FASTRPC_MAP_READ) != 0) ||
        dma_buf_alloc(r, &norms_b,  norms_cnt * sizeof(float), SM8750_FASTRPC_MAP_READ) != 0 ||
        dma_buf_alloc(r, &hidden_b, (size_t)n_prefill * dim * sizeof(float), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0 ||
        dma_buf_alloc(r, &kv_b,     kv_cnt * sizeof(uint16_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0 ||
        dma_buf_alloc(r, &st_b,     sizeof(erhai_llm_step_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        fprintf(stderr, "DMA alloc failed for %s\n", label);
        return -1;
    }

    uint8_t *attn_planar = (uint8_t *)malloc(attn_sz_p);
    uint8_t *ffn_planar  = (uint8_t *)malloc(ffn_sz_p);
    uint32_t seed = 0x20261230u + quant_type + n_layers;
    float q4_scale = (n_layers >= 24u) ? 0.003f : 0.005f;
    /* Xavier-matched weight scales (~1/sqrt(dim)) keep deep activations O(1) without fp16 KV saturation */
    if (quant_type == ERHAI_QUANT_Q4_0) {
        erhai_llm_fill_q4_0_matrix(attn_planar, dim + 2u * kv_dim + dim, dim, &seed, q4_scale);
        erhai_llm_fill_q4_0_matrix(ffn_planar, 2u * hidden, dim, &seed, q4_scale);
        erhai_llm_fill_q4_0_matrix(ffn_planar + sz_wg_p + sz_wu_p, dim, hidden, &seed, q4_scale);
    } else if (quant_type == ERHAI_QUANT_Q4_128) {
        erhai_llm_fill_q4_128_matrix(attn_planar, dim + 2u * kv_dim + dim, dim, &seed, q4_scale);
        erhai_llm_fill_q4_128_matrix(ffn_planar, 2u * hidden, dim, &seed, q4_scale);
        erhai_llm_fill_q4_128_matrix(ffn_planar + sz_wg_p + sz_wu_p, dim, hidden, &seed, q4_scale);
    } else {
        erhai_llm_fill_q8_0_matrix(attn_planar, dim + 2u * kv_dim + dim, dim, &seed, 0.00018f);
        erhai_llm_fill_q8_0_matrix(ffn_planar, 2u * hidden, dim, &seed, 0.00018f);
        erhai_llm_fill_q8_0_matrix(ffn_planar + sz_wg_p + sz_wu_p, dim, hidden, &seed, 0.00018f);
    }

    uint8_t *wdown_dst = split_ffn ? (uint8_t *)ffn_down_b.buf : ((uint8_t *)ffn_b.buf + sz_wg + sz_wu);
    if (use_v128) {
        if (quant_type == ERHAI_QUANT_Q4_0) {
            erhai_llm_repack_q4_0_planar_to_v128(attn_planar, (uint8_t *)attn_b.buf, dim, dim);
            erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq_p, (uint8_t *)attn_b.buf + sz_wq, kv_dim, dim);
            erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq_p + sz_wk_p, (uint8_t *)attn_b.buf + sz_wq + sz_wk, kv_dim, dim);
            erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq_p + sz_wk_p + sz_wv_p, (uint8_t *)attn_b.buf + sz_wq + sz_wk + sz_wv, dim, dim);
            erhai_llm_repack_q4_0_planar_to_v128(ffn_planar, (uint8_t *)ffn_b.buf, hidden, dim);
            if (!alias_wup) erhai_llm_repack_q4_0_planar_to_v128(ffn_planar + sz_wg_p, (uint8_t *)ffn_b.buf + sz_wg, hidden, dim);
            erhai_llm_repack_q4_0_planar_to_v128(ffn_planar + sz_wg_p + sz_wu_p, wdown_dst, dim, hidden);
        } else if (quant_type == ERHAI_QUANT_Q4_128) {
            erhai_llm_repack_q4_128_planar_to_v128(attn_planar, (uint8_t *)attn_b.buf, dim, dim);
            erhai_llm_repack_q4_128_planar_to_v128(attn_planar + sz_wq_p, (uint8_t *)attn_b.buf + sz_wq, kv_dim, dim);
            erhai_llm_repack_q4_128_planar_to_v128(attn_planar + sz_wq_p + sz_wk_p, (uint8_t *)attn_b.buf + sz_wq + sz_wk, kv_dim, dim);
            erhai_llm_repack_q4_128_planar_to_v128(attn_planar + sz_wq_p + sz_wk_p + sz_wv_p, (uint8_t *)attn_b.buf + sz_wq + sz_wk + sz_wv, dim, dim);
            erhai_llm_repack_q4_128_planar_to_v128(ffn_planar, (uint8_t *)ffn_b.buf, hidden, dim);
            if (!alias_wup) erhai_llm_repack_q4_128_planar_to_v128(ffn_planar + sz_wg_p, (uint8_t *)ffn_b.buf + sz_wg, hidden, dim);
            erhai_llm_repack_q4_128_planar_to_v128(ffn_planar + sz_wg_p + sz_wu_p, wdown_dst, dim, hidden);
        } else {
            erhai_llm_repack_q8_0_planar_to_v128(attn_planar, (uint8_t *)attn_b.buf, dim, dim);
            erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq_p, (uint8_t *)attn_b.buf + sz_wq, kv_dim, dim);
            erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq_p + sz_wk_p, (uint8_t *)attn_b.buf + sz_wq + sz_wk, kv_dim, dim);
            erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq_p + sz_wk_p + sz_wv_p, (uint8_t *)attn_b.buf + sz_wq + sz_wk + sz_wv, dim, dim);
            erhai_llm_repack_q8_0_planar_to_v128(ffn_planar, (uint8_t *)ffn_b.buf, hidden, dim);
            if (!alias_wup) erhai_llm_repack_q8_0_planar_to_v128(ffn_planar + sz_wg_p, (uint8_t *)ffn_b.buf + sz_wg, hidden, dim);
            erhai_llm_repack_q8_0_planar_to_v128(ffn_planar + sz_wg_p + sz_wu_p, wdown_dst, dim, hidden);
        }
    } else {
        memcpy(attn_b.buf, attn_planar, attn_sz_p);
        if (split_ffn) {
            memcpy(ffn_b.buf, ffn_planar, alias_wup ? sz_wg_p : (sz_wg_p + sz_wu_p));
            memcpy(ffn_down_b.buf, ffn_planar + sz_wg_p + sz_wu_p, sz_wd_p);
        } else {
            memcpy(ffn_b.buf, ffn_planar, ffn_sz_p);
        }
    }

    float *norms = (float *)norms_b.buf;
    for (uint32_t i = 0; i < 2u * n_layers * dim; ++i) {
        norms[i] = 0.9f + 0.2f * (float)(erhai_llm_xorshift32(&seed) & 0xFFu) / 255.0f;
    }
    float *rcos = norms + (size_t)2u * n_layers * dim;
    float *rsin = rcos + (size_t)max_seq * (hd / 2u);
    erhai_llm_precompute_rope(rcos, rsin, max_seq, hd, 500000.0f);

    float *prompt_in = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    float *x_cpu = (float *)malloc((size_t)n_prefill * dim * sizeof(float));
    uint16_t *kv_cpu = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    for (uint32_t i = 0; i < n_prefill * dim; ++i) prompt_in[i] = erhai_llm_rand_f32(&seed, 0.25f);

    erhai_llm_step_cfg_t *cfg = (erhai_llm_step_cfg_t *)cfg_b.buf;
    memset(cfg, 0, sizeof(*cfg));
    cfg->dim = dim; cfg->hidden_dim = hidden;
    cfg->n_heads = n_heads; cfg->n_kv_heads = n_kv; cfg->head_dim = hd;
    cfg->max_seq_len = max_seq;
    cfg->n_layers = n_layers; cfg->layer_start = 0; cfg->layer_count = n_layers;
    cfg->weight_quant = quant_type; cfg->weight_layout = w_layout;
    cfg->phase_mask = ERHAI_LLM_PHASE_ALL | (disable_hmx ? ERHAI_LLM_PHASE_DISABLE_HMX : 0u);
    cfg->shared_layer_weights = 1u; cfg->n_threads = 4u; cfg->use_vtcm = 1u;
    cfg->rms_eps = 1e-5f;
    cfg->off_wq = 0u;
    cfg->off_wk = (uint32_t)sz_wq;
    cfg->off_wv = (uint32_t)(sz_wq + sz_wk);
    cfg->off_wo = (uint32_t)(sz_wq + sz_wk + sz_wv);
    cfg->off_wgate = 0u;
    cfg->off_wup   = alias_wup ? 0u : (uint32_t)sz_wg;
    cfg->off_wdown = split_ffn ? 0u : (uint32_t)(sz_wg + sz_wu);
    cfg->decode_steps = 1u;

    erhai_llm_step_cfg_t cfg_ref = *cfg;
    cfg_ref.weight_layout = ERHAI_LAYOUT_PLANAR;
    cfg_ref.off_wq = 0u;
    cfg_ref.off_wk = (uint32_t)sz_wq_p;
    cfg_ref.off_wv = (uint32_t)(sz_wq_p + sz_wk_p);
    cfg_ref.off_wo = (uint32_t)(sz_wq_p + sz_wk_p + sz_wv_p);
    cfg_ref.off_wgate = 0u;
    cfg_ref.off_wup   = alias_wup ? 0u : (uint32_t)sz_wg_p;
    cfg_ref.off_wdown = (uint32_t)(sz_wg_p + sz_wu_p);

    /* ---- Prefill CPU Reference ---- */
    cfg->seq_pos = 0u;
    cfg->n_tokens = n_prefill;
    cfg->decode_steps = 1u;
    cfg_ref.seq_pos = 0u;
    cfg_ref.n_tokens = n_prefill;
    memcpy(x_cpu, prompt_in, (size_t)n_prefill * dim * sizeof(float));
    uint64_t t0 = now_us();
    erhai_llm_ref_transformer_step(&cfg_ref, attn_planar, ffn_planar, norms, x_cpu, kv_cpu);
    double cpu_prefill_ms = (double)(now_us() - t0) / 1000.0;

    /* ---- CPU Decode Reference (computed BEFORE CDSP rounds to avoid >2.5s idle downclock) ---- */
    float *dec_in = (float *)malloc(dim * sizeof(float));
    for (uint32_t i = 0; i < dim; ++i) dec_in[i] = erhai_llm_rand_f32(&seed, 0.25f);
    float *x_cpu_dec = (float *)malloc(dim * sizeof(float));
    memcpy(x_cpu_dec, dec_in, dim * sizeof(float));
    t0 = now_us();
    for (uint32_t d = 0; d < n_decode; ++d) {
        cfg_ref.seq_pos = n_prefill + d;
        cfg_ref.n_tokens = 1u;
        erhai_llm_ref_transformer_step(&cfg_ref, attn_planar, ffn_planar, norms, x_cpu_dec, kv_cpu);
    }
    double cpu_dec_p50 = (double)(now_us() - t0) / 1000.0 / (double)n_decode;

    /* Re-assert DCVS_v3 Turbo boost right before CDSP timing */
    reassert_turbo_boost(r);

    /* ---- Prefill CDSP (steady-state over rounds, 1st run verified against CPU) ---- */
    dma_buf_t ins[5] = { cfg_b, attn_b, ffn_b, norms_b, ffn_down_b };
    uint32_t n_in = split_ffn ? 5u : 4u;
    dma_buf_t outs[3] = { hidden_b, kv_b, st_b };
    erhai_llm_step_stats_t *st = (erhai_llm_step_stats_t *)st_b.buf;

    double *pre_wall_ms = (double *)malloc((size_t)rounds * sizeof(double));
    double *pre_pure_ms = (double *)malloc((size_t)rounds * sizeof(double));
    erhai_llm_accuracy_t acc_pre;
    memset(&acc_pre, 0, sizeof(acc_pre));
    uint32_t pre_vtcm = 0u;
    uint64_t pre_prof[ERHAI_PROF_COUNT];
    memset(pre_prof, 0, sizeof(pre_prof));
    for (int rd = 0; rd < rounds; ++rd) {
        cfg->seq_pos = 0u;
        cfg->n_tokens = n_prefill;
        cfg->decode_steps = 1u;
        memcpy(hidden_b.buf, prompt_in, (size_t)n_prefill * dim * sizeof(float));
        memset(kv_b.buf, 0, kv_cnt * sizeof(uint16_t));
        t0 = now_us();
        if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, n_in, outs, 3) != 0) return -1;
        pre_wall_ms[rd] = (double)(now_us() - t0) / 1000.0;
        pre_pure_ms[rd] = (double)st->dsp_ticks / 19200.0;
        pre_vtcm = st->vtcm_used_bytes;
        if (rd == rounds - 1) {
            memcpy(pre_prof, st->prof_ticks, sizeof(pre_prof));
        }
        if (rd == 0) {
            acc_pre = erhai_llm_compare_f32(
                x_cpu + (size_t)(n_prefill - 1u) * dim,
                (const float *)hidden_b.buf + (size_t)(n_prefill - 1u) * dim, dim);
        }
    }
    qsort(pre_wall_ms, (size_t)rounds, sizeof(double), cmp_double);
    qsort(pre_pure_ms, (size_t)rounds, sizeof(double), cmp_double);
    double pre_wall_p50 = pct_sorted(pre_wall_ms, rounds, 50.0);
    double pre_pure_p50 = pct_sorted(pre_pure_ms, rounds, 50.0);

    printf("  [PREFILL %u tok, %s, %s] CPU-NEON: TTFT=%.2f ms (%.2f tok/s) | CDSP-4T: TTFT=%.2f ms (%.2f tok/s, pure=%.2f ms / %.2f tok/s) | cos=%.6f rmse=%.2e max_err=%.2e vtcm=%uB\n",
           n_prefill, use_v128 ? "V128" : "Planar", disable_hmx ? "HVX" : "HMX",
           cpu_prefill_ms, (double)n_prefill * 1000.0 / cpu_prefill_ms,
           pre_wall_p50, (double)n_prefill * 1000.0 / pre_wall_p50,
           pre_pure_p50, (pre_pure_p50 > 0.0) ? ((double)n_prefill * 1000.0 / pre_pure_p50) : 0.0,
           acc_pre.cosine_sim, acc_pre.rmse, acc_pre.max_abs_err, pre_vtcm);
    {
        double pl_div = 19200.0 * (double)n_layers; /* ticks -> ms per layer */
        double p_qkv = (double)pre_prof[ERHAI_PROF_QKV] / pl_div;
        double p_o   = (double)pre_prof[ERHAI_PROF_OPROJ] / pl_div;
        double p_gu  = (double)pre_prof[ERHAI_PROF_GATE_UP] / pl_div;
        double p_dn  = (double)pre_prof[ERHAI_PROF_DOWN] / pl_div;
        double p_rms = (double)pre_prof[ERHAI_PROF_RMSNORM] / pl_div;
        double p_rk  = (double)pre_prof[ERHAI_PROF_ROPE_KV] / pl_div;
        double p_att = (double)pre_prof[ERHAI_PROF_ATTN] / pl_div;
        double p_swi = (double)pre_prof[ERHAI_PROF_SWIGLU] / pl_div;
        double p_res = (double)pre_prof[ERHAI_PROF_RESIDUAL] / pl_div;
        double p_syn = (double)pre_prof[ERHAI_PROF_SYNC] / pl_div;
        printf("    Prefill Prof/layer (ms): GEMM=%.2f (QKV=%.2f O=%.2f GateUp=%.2f Down=%.2f) | NonGEMM=%.2f (RMS=%.2f RoPE+KV=%.2f Attn=%.2f SwiGLU=%.2f Res=%.2f) | Sync=%.2f\n",
               p_qkv + p_o + p_gu + p_dn, p_qkv, p_o, p_gu, p_dn,
               p_rms + p_rk + p_att + p_swi + p_res, p_rms, p_rk, p_att, p_swi, p_res, p_syn);
    }
    if (!erhai_acc_ok(acc_pre, 0.999)) {
        fprintf(stderr, "FAIL: Prefill accuracy (nonfinite=%u cos=%.6f rmse=%.2e)!\n",
                acc_pre.nonfinite_count, acc_pre.cosine_sim, acc_pre.rmse);
        return -1;
    }

    /* ---- Decode A: Single-Step (1 INVOKE per token) ---- */
    double *dsp_wall_ms = (double *)malloc((size_t)rounds * sizeof(double));
    double *dsp_pure_ms = (double *)malloc((size_t)rounds * sizeof(double));
    double *multi_wall_ms = (double *)malloc((size_t)rounds * sizeof(double));
    double *multi_pure_ms = (double *)malloc((size_t)rounds * sizeof(double));
    double last_cos = 1.0, last_rmse = 0.0, last_max = 0.0;
    double multi_cos = 1.0, multi_rmse = 0.0;
    uint64_t total_wbytes = 0;
    uint64_t prof_sum[ERHAI_PROF_COUNT];
    memset(prof_sum, 0, sizeof(prof_sum));

    /* Save post-prefill KV cache snapshot so multi-step Decode starts from identical state */
    uint16_t *kv_post_pre = (uint16_t *)malloc(kv_cnt * sizeof(uint16_t));
    memcpy(kv_post_pre, kv_b.buf, kv_cnt * sizeof(uint16_t));

    hidden_b.len = dim * sizeof(float);
    for (int rd = 0; rd < rounds; ++rd) {
        memcpy(hidden_b.buf, dec_in, dim * sizeof(float));
        memcpy(kv_b.buf, kv_post_pre, kv_cnt * sizeof(uint16_t));
        uint64_t rd_wall_us = 0;
        uint64_t rd_ticks = 0;
        for (uint32_t d = 0; d < n_decode; ++d) {
            cfg->seq_pos = n_prefill + d;
            cfg->n_tokens = 1u;
            cfg->decode_steps = 1u;
            t0 = now_us();
            if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, n_in, outs, 3) != 0) return -1;
            rd_wall_us += (now_us() - t0);
            rd_ticks += st->dsp_ticks;
            total_wbytes = st->weight_bytes_read;
            for (uint32_t pi = 0; pi < ERHAI_PROF_COUNT; ++pi) {
                prof_sum[pi] += st->prof_ticks[pi];
            }
        }
        dsp_wall_ms[rd] = (double)rd_wall_us / 1000.0 / (double)n_decode;
        dsp_pure_ms[rd] = (double)rd_ticks / 19200.0 / (double)n_decode;

        erhai_llm_accuracy_t acc_dec = erhai_llm_compare_f32(x_cpu_dec, (const float *)hidden_b.buf, dim);
        last_cos = acc_dec.cosine_sim; last_rmse = acc_dec.rmse; last_max = acc_dec.max_abs_err;
        if (!erhai_acc_ok(acc_dec, 0.999)) {
            fprintf(stderr, "FAIL: Decode round %d accuracy (nonfinite=%u cos=%.6f rmse=%.2e)!\n",
                    rd, acc_dec.nonfinite_count, acc_dec.cosine_sim, acc_dec.rmse);
            return -1;
        }
    }

    /* ---- Decode B: Multi-Step Autoregressive (1 INVOKE for n_decode tokens) ---- */
    for (int rd = 0; rd < rounds; ++rd) {
        memcpy(hidden_b.buf, dec_in, dim * sizeof(float));
        memcpy(kv_b.buf, kv_post_pre, kv_cnt * sizeof(uint16_t));
        cfg->seq_pos = n_prefill;
        cfg->n_tokens = 1u;
        cfg->decode_steps = n_decode;
        t0 = now_us();
        if (llm_rpc_invoke(r, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, n_in, outs, 3) != 0) return -1;
        multi_wall_ms[rd] = (double)(now_us() - t0) / 1000.0 / (double)n_decode;
        multi_pure_ms[rd] = (double)st->dsp_ticks / 19200.0 / (double)n_decode;
        if (rd == 0) {
            erhai_llm_accuracy_t acc_m = erhai_llm_compare_f32(x_cpu_dec, (const float *)hidden_b.buf, dim);
            multi_cos = acc_m.cosine_sim;
            multi_rmse = acc_m.rmse;
            if (!erhai_acc_ok(acc_m, 0.999)) {
                fprintf(stderr, "FAIL: Multi-step Decode accuracy (nonfinite=%u cos=%.6f rmse=%.2e)!\n",
                        acc_m.nonfinite_count, acc_m.cosine_sim, acc_m.rmse);
                return -1;
            }
        }
    }

    qsort(dsp_wall_ms, (size_t)rounds, sizeof(double), cmp_double);
    qsort(dsp_pure_ms, (size_t)rounds, sizeof(double), cmp_double);
    qsort(multi_wall_ms, (size_t)rounds, sizeof(double), cmp_double);
    qsort(multi_pure_ms, (size_t)rounds, sizeof(double), cmp_double);

    double wall_p50 = pct_sorted(dsp_wall_ms, rounds, 50.0);
    double wall_min = dsp_wall_ms[0], wall_p95 = pct_sorted(dsp_wall_ms, rounds, 95.0);
    double pure_p50 = pct_sorted(dsp_pure_ms, rounds, 50.0);
    double mwall_p50 = pct_sorted(multi_wall_ms, rounds, 50.0);
    double mwall_min = multi_wall_ms[0], mwall_p95 = pct_sorted(multi_wall_ms, rounds, 95.0);
    double mpure_p50 = pct_sorted(multi_pure_ms, rounds, 50.0);
    double layer_wall_us = wall_p50 * 1000.0 / (double)n_layers;
    double layer_pure_us = pure_p50 * 1000.0 / (double)n_layers;
    double eff_bw_gbs = (pure_p50 > 0.0) ? ((double)total_wbytes / (pure_p50 * 1e6)) : 0.0;
    double meff_bw_gbs = (mpure_p50 > 0.0) ? ((double)total_wbytes / (mpure_p50 * 1e6)) : 0.0;

    printf("  [DECODE %d rounds x %u tok]\n", rounds, n_decode);
    printf("    CPU-NEON        : P50=%.2f ms/tok (%.2f tok/s)\n", cpu_dec_p50, 1000.0 / cpu_dec_p50);
    printf("    CDSP-1step      : Min=%.2f  P50=%.2f  P95=%.2f ms/tok (%.2f tok/s) | pureDSP=%.2f ms/tok (%.2f tok/s)\n",
           wall_min, wall_p50, wall_p95, 1000.0 / wall_p50,
           pure_p50, (pure_p50 > 0.0) ? (1000.0 / pure_p50) : 0.0);
    printf("    CDSP-Multi(%2ust): Min=%.2f  P50=%.2f  P95=%.2f ms/tok (%.2f tok/s) | pureDSP=%.2f ms/tok (%.2f tok/s) | eff_BW=%.2f GB/s cos=%.6f rmse=%.2e\n",
           n_decode, mwall_min, mwall_p50, mwall_p95, 1000.0 / mwall_p50,
           mpure_p50, (mpure_p50 > 0.0) ? (1000.0 / mpure_p50) : 0.0,
           meff_bw_gbs, multi_cos, multi_rmse);
    printf("    Per-layer(1step): wall=%.1f us  pureDSP=%.1f us  eff_BW=%.2f GB/s  cos=%.6f rmse=%.2e max_err=%.2e  peak_RSS=%.1f MiB\n",
           layer_wall_us, layer_pure_us, eff_bw_gbs, last_cos, last_rmse, last_max, peak_rss_mib());
    double total_layers_run = (double)rounds * (double)n_decode * (double)n_layers;
    if (total_layers_run > 0.0 && prof_sum[ERHAI_PROF_QKV] > 0u) {
        double u_rms  = (double)prof_sum[ERHAI_PROF_RMSNORM]  / 19.2 / total_layers_run;
        double u_qnt  = (double)prof_sum[ERHAI_PROF_QUANT]    / 19.2 / total_layers_run;
        double u_qkv  = (double)prof_sum[ERHAI_PROF_QKV]      / 19.2 / total_layers_run;
        double u_rope = (double)prof_sum[ERHAI_PROF_ROPE_KV]  / 19.2 / total_layers_run;
        double u_attn = (double)prof_sum[ERHAI_PROF_ATTN]     / 19.2 / total_layers_run;
        double u_opro = (double)prof_sum[ERHAI_PROF_OPROJ]    / 19.2 / total_layers_run;
        double u_gup  = (double)prof_sum[ERHAI_PROF_GATE_UP]  / 19.2 / total_layers_run;
        double u_swig = (double)prof_sum[ERHAI_PROF_SWIGLU]   / 19.2 / total_layers_run;
        double u_down = (double)prof_sum[ERHAI_PROF_DOWN]     / 19.2 / total_layers_run;
        double u_res  = (double)prof_sum[ERHAI_PROF_RESIDUAL] / 19.2 / total_layers_run;
        double u_sync = (double)prof_sum[ERHAI_PROF_SYNC]     / 19.2 / total_layers_run;
        double u_gemv = u_qkv + u_opro + u_gup + u_down;
        double u_non  = u_rms + u_qnt + u_rope + u_attn + u_swig + u_res;
        printf("    Prof/layer (us): GEMV=%.1f (QKV=%.1f O=%.1f GateUp=%.1f Down=%.1f) | NonGEMV=%.1f (RMS=%.1f Quant=%.1f RoPE+KV=%.1f Attn=%.1f SwiGLU=%.1f Res=%.1f) | Sync=%.1f\n",
               u_gemv, u_qkv, u_opro, u_gup, u_down,
               u_non, u_rms, u_qnt, u_rope, u_attn, u_swig, u_res, u_sync);
    }

    free(attn_planar); free(ffn_planar);
    free(pre_wall_ms); free(pre_pure_ms);
    free(dsp_wall_ms); free(dsp_pure_ms);
    free(multi_wall_ms); free(multi_pure_ms);
    free(prompt_in); free(x_cpu); free(x_cpu_dec); free(kv_cpu); free(kv_post_pre); free(dec_in);
    dma_buf_free(r, &cfg_b); dma_buf_free(r, &attn_b); dma_buf_free(r, &ffn_b);
    if (split_ffn) dma_buf_free(r, &ffn_down_b);
    dma_buf_free(r, &norms_b); dma_buf_free(r, &hidden_b); dma_buf_free(r, &kv_b); dma_buf_free(r, &st_b);
    return 0;
}

static int inspect_gguf_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "cannot open GGUF %s: %s\n", path, strerror(errno));
        return -1;
    }
    /* Read header + metadata + tensor table (up to 16 MiB) */
    size_t cap = 16u * 1024u * 1024u;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) { fclose(fp); return -1; }
    size_t n = fread(buf, 1, cap, fp);
    fclose(fp);

    erhai_gguf_t g;
    if (erhai_gguf_parse(buf, n, &g) != 0) {
        fprintf(stderr, "GGUF parse failed for %s\n", path);
        free(buf);
        return -1;
    }
    printf("[GGUF] %s: v%u tensors=%llu kv=%llu dim=%u hidden=%u layers=%u heads=%u/%u theta=%.1f data_off=%llu\n",
           path, g.version, (unsigned long long)g.tensor_count, (unsigned long long)g.kv_count,
           g.dim, g.hidden_dim, g.n_layers, g.n_heads, g.n_kv_heads,
           g.rope_theta, (unsigned long long)g.data_offset);
    erhai_gguf_free(&g);
    free(buf);
    return 0;
}

int main(int argc, char **argv) {
    const char *dir = "/var/tmp/npu-n2-3";
    const char *shell_path = "/var/tmp/npu-n2-3/fastrpc_shell_unsigned_3";
    const char *gguf_path = NULL;
    const char *only_model = NULL;
    int mock = 0;
    int quick = 0;
    int disable_hmx = 0;
    int rounds = 5;
    uint32_t n_prefill = 32u;
    uint32_t n_decode = 8u;
    int lifecycle_rounds = 1;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mock") == 0) mock = 1;
        else if (strcmp(argv[i], "--quick") == 0) quick = 1;
        else if (strcmp(argv[i], "--no-hmx") == 0) disable_hmx = 1;
        else if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) dir = argv[++i];
        else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) shell_path = argv[++i];
        else if (strcmp(argv[i], "--gguf") == 0 && i + 1 < argc) gguf_path = argv[++i];
        else if (strcmp(argv[i], "--only") == 0 && i + 1 < argc) only_model = argv[++i];
        else if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) rounds = atoi(argv[++i]);
        else if (strcmp(argv[i], "--prefill") == 0 && i + 1 < argc) n_prefill = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--decode") == 0 && i + 1 < argc) n_decode = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--lifecycle") == 0 && i + 1 < argc) lifecycle_rounds = atoi(argv[++i]);
    }
    if (rounds < 1) rounds = 1;
    if (quick) {
        if (rounds > 2) rounds = 2;
        n_prefill = 4u;
        n_decode = 4u;
    }

    if (gguf_path) {
        if (inspect_gguf_file(gguf_path) != 0) return 1;
    }

    for (int lc = 0; lc < lifecycle_rounds; ++lc) {
        if (lifecycle_rounds > 1) {
            printf("\n================ LIFECYCLE ROUND %d / %d ================\n", lc + 1, lifecycle_rounds);
        }
        llm_rpc_t rpc;
        if (llm_rpc_open(&rpc, mock, dir, shell_path) != 0) return 1;

        if (!only_model) {
            if (run_power_ab_bench(&rpc, quick) != 0) {
                llm_rpc_close(&rpc);
                return 1;
            }
            if (run_hmx_turbo_probe(&rpc, quick) != 0) {
                llm_rpc_close(&rpc);
                return 1;
            }
        } else {
            reassert_turbo_boost(&rpc);
        }

        /* Benchmark 1: Llama-3.2-1B Q4_0 (dim=2048, hidden=8192, layers=16, 32.63 MiB/layer) */
        uint32_t dim1 = quick ? 256u : 2048u;
        uint32_t hid1 = quick ? 512u : 8192u;
        uint32_t lay1 = quick ? 4u   : 16u;
        uint32_t nh1  = quick ? 8u   : 32u;
        uint32_t nkv1 = quick ? 2u   : 8u;
        if (!only_model || strcmp(only_model, "1b-q4") == 0) {
            if (run_transformer_1b_bench(&rpc, "2: Llama-3.2-1B Q4_0", dim1, hid1, lay1, nh1, nkv1,
                                         ERHAI_QUANT_Q4_0, n_prefill, n_decode, rounds, disable_hmx) != 0) {
                llm_rpc_close(&rpc);
                return 1;
            }
        }

        /* Benchmark 2: 1B-class Q8_0 (dim=2048, hidden=5120, layers=16, 42.50 MiB/layer) */
        uint32_t hid2 = quick ? 512u : 5120u;
        if (!only_model || strcmp(only_model, "1b-q8") == 0) {
            if (run_transformer_1b_bench(&rpc, "3: Llama-1B Q8_0", dim1, hid2, lay1, nh1, nkv1,
                                         ERHAI_QUANT_Q8_0, n_prefill, n_decode, rounds, disable_hmx) != 0) {
                llm_rpc_close(&rpc);
                return 1;
            }
        }

        /* Benchmark 3: Llama-3.2-1B Q4_128 super-block (dim=2048, hidden=8192, layers=16) */
        if (!only_model || strcmp(only_model, "1b-q4-128") == 0) {
            if (run_transformer_1b_bench(&rpc, "4: Llama-3.2-1B Q4_128", dim1, hid1, lay1, nh1, nkv1,
                                         ERHAI_QUANT_Q4_128, n_prefill, n_decode, rounds, disable_hmx) != 0) {
                llm_rpc_close(&rpc);
                return 1;
            }
        }

        /* Benchmark 4: Llama-3.2-3B Q4_0 (dim=3072, hidden=8192, layers=28, heads=24/8, 54.0 MiB/layer) */
        uint32_t dim3 = quick ? 256u : 3072u;
        uint32_t hid3 = quick ? 512u : 8192u;
        uint32_t lay3 = quick ? 4u   : 28u;
        uint32_t nh3  = quick ? 4u   : 24u;
        uint32_t nkv3 = quick ? 2u   : 8u;
        if (!only_model || strcmp(only_model, "3b-q4") == 0) {
            if (run_transformer_1b_bench(&rpc, "5: Llama-3.2-3B Q4_0", dim3, hid3, lay3, nh3, nkv3,
                                         ERHAI_QUANT_Q4_0, n_prefill, n_decode, rounds, disable_hmx) != 0) {
                llm_rpc_close(&rpc);
                return 1;
            }
        }

        llm_rpc_close(&rpc);
    }

    printf("\nerhai-npu-llm: ALL PASS (peak_RSS=%.1f MiB)\n", peak_rss_mib());
    return 0;
}
