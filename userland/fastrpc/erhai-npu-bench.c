/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * SM8750 Hexagon v79 + HVX 128B N2-2 ML/Vision Operator Verification &
 * CPU vs CDSP Heterogeneous Benchmark CLI (erhai-npu-bench).
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "cdsprpc.h"
#include "erhai_ml_abi.h"
#include "erhai_ml_ref.h"

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef ERHAI_BENCH_HAS_MOCK_SKEL
extern int erhai_ml_skel_handle_invoke(erhai_u64_t h, erhai_u32_t sc, erhai_ml_remote_arg_t *pra);
#endif

static uint64_t now_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t va = *(const uint64_t *)a;
    uint64_t vb = *(const uint64_t *)b;
    return (va < vb) ? -1 : (va > vb) ? 1 : 0;
}

typedef struct {
    uint64_t cold_us;
    uint64_t min_us;
    uint64_t p50_us;
    uint64_t p95_us;
    uint64_t max_us;
} lat_summary_t;

static lat_summary_t summarize_lat(const uint64_t *samples, uint32_t count)
{
    lat_summary_t s;
    memset(&s, 0, sizeof(s));
    if (!count) return s;
    s.cold_us = samples[0];
    if (count == 1u) {
        s.min_us = s.p50_us = s.p95_us = s.max_us = s.cold_us;
        return s;
    }
    uint32_t steady = count - 1u;
    uint64_t *tmp = (uint64_t *)malloc((size_t)steady * sizeof(uint64_t));
    if (!tmp) return s;
    memcpy(tmp, samples + 1u, (size_t)steady * sizeof(uint64_t));
    qsort(tmp, steady, sizeof(uint64_t), cmp_u64);
    s.min_us = tmp[0];
    s.p50_us = tmp[steady / 2u];
    s.p95_us = tmp[(steady * 95u) / 100u];
    s.max_us = tmp[steady - 1u];
    free(tmp);
    return s;
}

static uint32_t rng_next(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void fill_deterministic_i8(int8_t *buf, size_t n, uint32_t seed)
{
    uint32_t st = seed;
    for (size_t i = 0; i < n; ++i) {
        buf[i] = (int8_t)((int32_t)(rng_next(&st) % 129u) - 64);
    }
}

static void fill_deterministic_bias(int32_t *buf, size_t n, uint32_t seed)
{
    uint32_t st = seed;
    for (size_t i = 0; i < n; ++i) {
        buf[i] = (int32_t)(rng_next(&st) % 2049u) - 1024;
    }
}

static void *alloc_page_aligned(size_t bytes)
{
    size_t sz = (bytes + 4095u) & ~(size_t)4095u;
    if (!sz) sz = 4096u;
    void *p = NULL;
    if (posix_memalign(&p, 4096u, sz) != 0) return NULL;
    memset(p, 0, sz);
    return p;
}

/* --- In-process mock transport for --mock host verification --- */

#define BENCH_MOCK_MAX_MAPS 64u

typedef struct {
    int used;
    uint32_t map_id;
    uint64_t user_va;
    uint64_t length;
    uint32_t iova32;
} bench_mock_map_t;

typedef struct {
    uint32_t next_map_id;
    uint32_t next_iova;
    uint32_t active_maps;
    bench_mock_map_t maps[BENCH_MOCK_MAX_MAPS];
} bench_mock_t;

static bench_mock_map_t *bench_mock_find(bench_mock_t *m, uint32_t id)
{
    for (uint32_t i = 0; i < BENCH_MOCK_MAX_MAPS; ++i) {
        if (m->maps[i].used && m->maps[i].map_id == id) return &m->maps[i];
    }
    return NULL;
}

static int bench_mock_call(void *ctx, uint32_t selector,
                           const void *in_buf, size_t in_len,
                           void *out_buf, size_t *out_len)
{
    bench_mock_t *m = (bench_mock_t *)ctx;
    if (!m) return EINVAL;
    switch (selector) {
    case Sm8750FastRpcMethodGetDspInfo: {
        struct Sm8750FastRpcDspInfo info;
        memset(&info, 0, sizeof(info));
        info.abiVersion = SM8750_FASTRPC_ABI_VERSION;
        info.cdspOnline = 1u;
        info.computeCb = 2u;
        info.dspArch = SM8750_FASTRPC_DSP_ARCH_V79;
        info.hvxUnits = 4u;
        info.hmxAvailable = 1u;
        info.vtcmBytes = 8u * 1024u * 1024u;
        info.maxMappings = BENCH_MOCK_MAX_MAPS;
        info.maxPending = 16u;
        memcpy(out_buf, &info, sizeof(info));
        *out_len = sizeof(info);
        return 0;
    }
    case Sm8750FastRpcMethodInitCreateUnsigned: {
        struct Sm8750FastRpcInitCreateUnsignedOut out;
        memset(&out, 0, sizeof(out));
        out.clientId = 0x1a02u;
        out.computeCb = 2u;
        out.dspRet = 0;
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    case Sm8750FastRpcMethodMemMap: {
        const struct Sm8750FastRpcMemMapIn *in = (const struct Sm8750FastRpcMemMapIn *)in_buf;
        if (!in || in_len != sizeof(*in)) return EINVAL;
        bench_mock_map_t *slot = NULL;
        for (uint32_t i = 0; i < BENCH_MOCK_MAX_MAPS; ++i) {
            if (!m->maps[i].used) { slot = &m->maps[i]; break; }
        }
        if (!slot) return ENOMEM;
        uint32_t aligned = (uint32_t)((in->length + 4095ull) & ~4095ull);
        slot->used = 1;
        slot->map_id = ++m->next_map_id;
        slot->user_va = in->userVa;
        slot->length = in->length;
        slot->iova32 = m->next_iova;
        m->next_iova += aligned;
        ++m->active_maps;
        struct Sm8750FastRpcMemMapOut out;
        memset(&out, 0, sizeof(out));
        out.mapId = slot->map_id;
        out.iova32 = slot->iova32;
        out.dspAddr64 = (2ull << 32) | slot->iova32;
        out.alignedBytes = aligned;
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    case Sm8750FastRpcMethodMemUnmap: {
        const struct Sm8750FastRpcMemUnmapIn *in = (const struct Sm8750FastRpcMemUnmapIn *)in_buf;
        if (!in || in_len != sizeof(*in)) return EINVAL;
        bench_mock_map_t *slot = bench_mock_find(m, in->mapId);
        if (!slot) return ENOENT;
        memset(slot, 0, sizeof(*slot));
        --m->active_maps;
        return 0;
    }
    case Sm8750FastRpcMethodInvoke: {
        const struct Sm8750FastRpcInvokeIn *in = (const struct Sm8750FastRpcInvokeIn *)in_buf;
        if (!in || in_len != sizeof(*in)) return EINVAL;
        struct Sm8750FastRpcInvokeOut out;
        memset(&out, 0, sizeof(out));
#ifdef ERHAI_BENCH_HAS_MOCK_SKEL
        erhai_ml_remote_arg_t rargs[SM8750_FASTRPC_MAX_ARGS];
        memset(rargs, 0, sizeof(rargs));
        for (uint32_t i = 0; i < in->argCount; ++i) {
            if (!in->args[i].length) continue;
            bench_mock_map_t *bm = bench_mock_find(m, in->args[i].mapId);
            if (!bm) return ENOENT;
            rargs[i].buf.pv = (void *)(uintptr_t)(bm->user_va + in->args[i].offset);
            rargs[i].buf.nLen = in->args[i].length;
        }
        out.dspRet = erhai_ml_skel_handle_invoke(in->handle, in->sc, rargs);
#else
        out.dspRet = -ENOSYS;
#endif
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    default:
        return ENOTSUP;
    }
}

/* --- Session helpers --- */

static int attach_unsigned_pd(cdsprpc_session_t *sess, const char *shell_path, int use_mock,
                              uint32_t *out_shell_map_id, uint8_t **out_shell_alloc)
{
    uint8_t *buf = NULL;
    size_t shell_len = 4096u;
    uint32_t init_mem = 65536u;
    if (!use_mock && shell_path) {
        FILE *fp = fopen(shell_path, "rb");
        if (!fp) {
            fprintf(stderr, "FAIL: cannot open shell %s\n", shell_path);
            return 1;
        }
        if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 1; }
        long sz = ftell(fp);
        if (sz <= 0 || sz > 8L * 1024L * 1024L || fseek(fp, 0, SEEK_SET) != 0) {
            fclose(fp);
            return 1;
        }
        buf = (uint8_t *)alloc_page_aligned((size_t)sz);
        if (!buf) { fclose(fp); return 1; }
        if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
            free(buf); fclose(fp); return 1;
        }
        fclose(fp);
        shell_len = (size_t)sz;
        init_mem = 2u * 1024u * 1024u;
    } else {
        buf = (uint8_t *)alloc_page_aligned(4096u);
        if (!buf) return 1;
        memset(buf, 0xA5, 4096u);
    }

    struct Sm8750FastRpcMemMapOut sm;
    int rc = cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)buf, (uint64_t)shell_len,
                             SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_EXEC_SHELL, &sm);
    if (rc != 0 || !sm.mapId) {
        fprintf(stderr, "FAIL: shell MEM_MAP rc=%d\n", rc);
        free(buf);
        return 1;
    }
    struct Sm8750FastRpcInitCreateUnsignedOut uout;
    uint64_t t0 = now_us();
    rc = cdsprpc_init_create_unsigned(sess, Sm8750FastRpcDomainCompute, sess->compute_cb,
                                      sm.mapId, (uint32_t)shell_len, init_mem, &uout);
    uint64_t dt = now_us() - t0;
    if (rc != 0 || !uout.clientId || uout.dspRet != 0) {
        fprintf(stderr, "FAIL: INIT_CREATE_UNSIGNED rc=%d dsp_ret=%d\n", rc, uout.dspRet);
        (void)cdsprpc_mem_unmap(sess, sm.mapId);
        free(buf);
        return 1;
    }
    printf("PASS: INIT_CREATE_UNSIGNED client_id=0x%x cb=%u shell_bytes=%zu (elapsed=%" PRIu64 " us)\n",
           uout.clientId, uout.computeCb, shell_len, dt);
    *out_shell_map_id = sm.mapId;
    *out_shell_alloc = buf;
    return 0;
}

static int run_cap_probe(cdsprpc_session_t *sess, uint32_t handle, erhai_ml_cap_probe_t *out_cap)
{
    erhai_ml_cap_probe_t *cap = (erhai_ml_cap_probe_t *)alloc_page_aligned(sizeof(*cap));
    if (!cap) return 1;
    struct Sm8750FastRpcMemMapOut mcap;
    if (cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)cap, 4096u,
                        SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mcap) != 0) {
        free(cap);
        return 1;
    }
    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    inv.handle = handle;
    inv.sc = erhai_ml_make_sc(ERHAI_ML_METHOD_CAP_PROBE, 0u, 1u);
    inv.argCount = 1u;
    inv.timeoutMs = 5000u;
    inv.args[0].mapId = mcap.mapId;
    inv.args[0].length = (uint32_t)sizeof(*cap);
    inv.args[0].flags = SM8750_FASTRPC_MAP_WRITE;
    int rc = cdsprpc_invoke(sess, &inv, &out);
    if (rc != 0 || out.dspRet != 0) {
        fprintf(stderr, "FAIL: CAP_PROBE rc=%d dsp_ret=%d\n", rc, out.dspRet);
        (void)cdsprpc_mem_unmap(sess, mcap.mapId);
        free(cap);
        return 1;
    }
    *out_cap = *cap;
    double est_mhz = (cap->hw_ticks_delta > 0ull)
        ? ((double)cap->upcycle_delta * 19.2 / (double)cap->hw_ticks_delta)
        : 0.0;
    printf("PASS: CAP_PROBE abi=%u hvx_lock=%u qurt_thread=%u vtcm=%uB(rc=%u) hw_ticks=%u upcycle_d=%" PRIu64 " ticks_d=%" PRIu64 " est_mhz=%.1f\n",
           cap->abi_version, cap->hvx_lock_ok, cap->qurt_thread_ok,
           cap->vtcm_avail_bytes, cap->vtcm_probe_rc, cap->hw_ticks_ok,
           cap->upcycle_delta, cap->hw_ticks_delta, est_mhz);
    (void)cdsprpc_mem_unmap(sess, mcap.mapId);
    free(cap);
    return 0;
}

static void print_bench_line(const char *op, const char *backend,
                             const lat_summary_t *wall, double dsp_p50_us,
                             double total_ops, double total_bytes,
                             uint32_t hvx_hits, uint32_t iters, uint32_t threads)
{
    double wall_s = wall->p50_us > 0u ? (double)wall->p50_us * 1e-6 : 1e-9;
    double gops_wall = (total_ops / wall_s) * 1e-9;
    double bw_wall = (total_bytes / wall_s) * 1e-9;
    if (dsp_p50_us > 0.0) {
        double dsp_s = dsp_p50_us * 1e-6;
        double gops_dsp = (total_ops / dsp_s) * 1e-9;
        double bw_dsp = (total_bytes / dsp_s) * 1e-9;
        double ovh_us = (double)wall->p50_us - dsp_p50_us;
        printf("BENCH | %-24s | %-14s | cold=%7" PRIu64 " min=%7" PRIu64 " p50=%7" PRIu64 " p95=%7" PRIu64 " max=%7" PRIu64 " us | dsp=%7.1f ovh=%6.1f us | wall=%6.2f GOPS %5.2f GB/s | dsp=%6.2f GOPS %5.2f GB/s | hvx=%u/%u T=%u\n",
               op, backend, wall->cold_us, wall->min_us, wall->p50_us, wall->p95_us, wall->max_us,
               dsp_p50_us, ovh_us, gops_wall, bw_wall, gops_dsp, bw_dsp, hvx_hits, iters, threads);
    } else {
        printf("BENCH | %-24s | %-14s | cold=%7" PRIu64 " min=%7" PRIu64 " p50=%7" PRIu64 " p95=%7" PRIu64 " max=%7" PRIu64 " us | wall=%6.2f GOPS %5.2f GB/s\n",
               op, backend, wall->cold_us, wall->min_us, wall->p50_us, wall->p95_us, wall->max_us,
               gops_wall, bw_wall);
    }
}

/* --- Workload 1: GEMM_I8_I32 --- */

static int bench_gemm(cdsprpc_session_t *sess, uint32_t handle,
                      uint32_t M, uint32_t N, uint32_t K, uint32_t iters)
{
    char label[48];
    snprintf(label, sizeof(label), "gemm_i8_%ux%ux%u", M, N, K);
    const size_t a_bytes = (size_t)M * K;
    const size_t b_bytes = (size_t)N * K;
    const size_t c_bytes = (size_t)M * N * sizeof(int32_t);
    const double total_ops = 2.0 * (double)M * (double)N * (double)K;
    const double total_bytes = (double)(a_bytes + b_bytes + c_bytes);

    int8_t *A = (int8_t *)alloc_page_aligned(a_bytes);
    int8_t *B = (int8_t *)alloc_page_aligned(b_bytes);
    int32_t *C = (int32_t *)alloc_page_aligned(c_bytes);
    int32_t *C_ref = (int32_t *)calloc((size_t)M * N, sizeof(int32_t));
    erhai_ml_gemm_params_t *p = (erhai_ml_gemm_params_t *)alloc_page_aligned(sizeof(*p));
    erhai_ml_stats_t *st = (erhai_ml_stats_t *)alloc_page_aligned(sizeof(*st));
    uint64_t *lat = (uint64_t *)calloc(iters, sizeof(uint64_t));
    uint64_t *dsp_ticks = (uint64_t *)calloc(iters, sizeof(uint64_t));
    if (!A || !B || !C || !C_ref || !p || !st || !lat || !dsp_ticks) return 1;

    fill_deterministic_i8(A, a_bytes, 0x1111u);
    fill_deterministic_i8(B, b_bytes, 0x2222u);

    /* CPU Scalar */
    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = now_us();
        erhai_ml_ref_gemm_i8_i32_scalar(A, B, C_ref, M, N, K);
        lat[i] = now_us() - t0;
    }
    lat_summary_t s_cpu = summarize_lat(lat, iters);
    print_bench_line(label, "CPU-scalar", &s_cpu, 0.0, total_ops, total_bytes, 0, iters, 1);

#if defined(__aarch64__) && defined(__ARM_NEON)
    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = now_us();
        erhai_ml_ref_gemm_i8_i32_neon(A, B, C, M, N, K);
        lat[i] = now_us() - t0;
    }
    if (memcmp(C, C_ref, c_bytes) != 0) {
        fprintf(stderr, "FAIL: %s CPU-NEON mismatch!\n", label);
        return 1;
    }
    lat_summary_t s_neon = summarize_lat(lat, iters);
    print_bench_line(label, "CPU-NEON", &s_neon, 0.0, total_ops, total_bytes, 0, iters, 1);
#endif

    struct Sm8750FastRpcMemMapOut mp, ma, mb, mc, ms;
    if (cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)p, 4096u, SM8750_FASTRPC_MAP_READ, &mp) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)A, a_bytes, SM8750_FASTRPC_MAP_READ, &ma) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)B, b_bytes, SM8750_FASTRPC_MAP_READ, &mb) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)C, c_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mc) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)st, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &ms) != 0) {
        fprintf(stderr, "FAIL: %s MEM_MAP failed\n", label);
        return 1;
    }

    static const uint32_t t_configs[3] = { 1u, 2u, 4u };
    int fail = 0;
    for (uint32_t tc = 0; tc < 3u && !fail; ++tc) {
        uint32_t nt = t_configs[tc];
        uint32_t hvx_hits = 0u, actual_t = 1u;
        p->M = M; p->N = N; p->K = K; p->num_threads = nt; p->flags = 0u; p->reserved = 0u;

        struct Sm8750FastRpcInvokeIn inv;
        struct Sm8750FastRpcInvokeOut out;
        memset(&inv, 0, sizeof(inv));
        inv.handle = handle;
        inv.sc = erhai_ml_make_sc(ERHAI_ML_METHOD_GEMM_I8_I32, 3u, 2u);
        inv.argCount = 5u;
        inv.timeoutMs = 10000u;
        inv.args[0].mapId = mp.mapId; inv.args[0].length = (uint32_t)sizeof(*p); inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = ma.mapId; inv.args[1].length = (uint32_t)a_bytes;    inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = mb.mapId; inv.args[2].length = (uint32_t)b_bytes;    inv.args[2].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[3].mapId = mc.mapId; inv.args[3].length = (uint32_t)c_bytes;    inv.args[3].flags = SM8750_FASTRPC_MAP_WRITE;
        inv.args[4].mapId = ms.mapId; inv.args[4].length = (uint32_t)sizeof(*st); inv.args[4].flags = SM8750_FASTRPC_MAP_WRITE;

        for (uint32_t i = 0; i < iters; ++i) {
            memset(C, 0, c_bytes);
            uint64_t t0 = now_us();
            int rc = cdsprpc_invoke(sess, &inv, &out);
            lat[i] = now_us() - t0;
            if (rc != 0 || out.dspRet != 0) {
                fprintf(stderr, "FAIL: %s CDSP-%uT iter=%u rc=%d dsp=%d\n", label, nt, i, rc, out.dspRet);
                fail = 1;
                break;
            }
            if (i == 0u || i == iters - 1u) {
                int32_t max_err = 0;
                for (size_t idx = 0; idx < (size_t)M * N; ++idx) {
                    int32_t d = C[idx] - C_ref[idx];
                    if (d < 0) d = -d;
                    if (d > max_err) max_err = d;
                }
                if (max_err != 0) {
                    fprintf(stderr, "FAIL: %s CDSP-%uT iter=%u max_abs_err=%d (got[0]=%d exp[0]=%d)\n",
                            label, nt, i, max_err, C[0], C_ref[0]);
                    fail = 1;
                    break;
                }
            }
            if (st->used_hvx) ++hvx_hits;
            actual_t = st->threads_used;
            dsp_ticks[i] = st->dsp_hw_ticks;
        }
        if (!fail) {
            lat_summary_t sw = summarize_lat(lat, iters);
            lat_summary_t sd = summarize_lat(dsp_ticks, iters);
            double dsp_p50_us = (double)sd.p50_us / 19.2;
            char bname[24];
            snprintf(bname, sizeof(bname), "CDSP-HVX-%uT", nt);
            print_bench_line(label, bname, &sw, dsp_p50_us, total_ops, total_bytes, hvx_hits, iters, actual_t);
        }
    }

    (void)cdsprpc_mem_unmap(sess, ms.mapId);
    (void)cdsprpc_mem_unmap(sess, mc.mapId);
    (void)cdsprpc_mem_unmap(sess, mb.mapId);
    (void)cdsprpc_mem_unmap(sess, ma.mapId);
    (void)cdsprpc_mem_unmap(sess, mp.mapId);
    free(dsp_ticks); free(lat); free(st); free(p); free(C_ref); free(C); free(B); free(A);
    return fail;
}

/* --- Workload 2: GEMV_I8_I32 (LLM decode shape) --- */

static int bench_gemv(cdsprpc_session_t *sess, uint32_t handle,
                      uint32_t N, uint32_t K, uint32_t iters)
{
    char label[48];
    snprintf(label, sizeof(label), "gemv_i8_1x%ux%u", K, N);
    const size_t x_bytes = (size_t)K;
    const size_t w_bytes = (size_t)N * K;
    const size_t y_bytes = (size_t)N * sizeof(int32_t);
    const double total_ops = 2.0 * (double)N * (double)K;
    const double total_bytes = (double)(x_bytes + w_bytes + y_bytes);

    int8_t *x = (int8_t *)alloc_page_aligned(x_bytes);
    int8_t *W = (int8_t *)alloc_page_aligned(w_bytes);
    int32_t *y = (int32_t *)alloc_page_aligned(y_bytes);
    int32_t *y_ref = (int32_t *)calloc(N, sizeof(int32_t));
    erhai_ml_gemm_params_t *p = (erhai_ml_gemm_params_t *)alloc_page_aligned(sizeof(*p));
    erhai_ml_stats_t *st = (erhai_ml_stats_t *)alloc_page_aligned(sizeof(*st));
    uint64_t *lat = (uint64_t *)calloc(iters, sizeof(uint64_t));
    uint64_t *dsp_ticks = (uint64_t *)calloc(iters, sizeof(uint64_t));
    if (!x || !W || !y || !y_ref || !p || !st || !lat || !dsp_ticks) return 1;

    fill_deterministic_i8(x, x_bytes, 0x3333u);
    fill_deterministic_i8(W, w_bytes, 0x4444u);

    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = now_us();
        erhai_ml_ref_gemv_i8_i32_scalar(x, W, y_ref, N, K);
        lat[i] = now_us() - t0;
    }
    lat_summary_t s_cpu = summarize_lat(lat, iters);
    print_bench_line(label, "CPU-scalar", &s_cpu, 0.0, total_ops, total_bytes, 0, iters, 1);

#if defined(__aarch64__) && defined(__ARM_NEON)
    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = now_us();
        erhai_ml_ref_gemv_i8_i32_neon(x, W, y, N, K);
        lat[i] = now_us() - t0;
    }
    if (memcmp(y, y_ref, y_bytes) != 0) {
        fprintf(stderr, "FAIL: %s CPU-NEON mismatch!\n", label);
        return 1;
    }
    lat_summary_t s_neon = summarize_lat(lat, iters);
    print_bench_line(label, "CPU-NEON", &s_neon, 0.0, total_ops, total_bytes, 0, iters, 1);
#endif

    struct Sm8750FastRpcMemMapOut mp, mx, mw, my, ms;
    if (cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)p, 4096u, SM8750_FASTRPC_MAP_READ, &mp) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)x, x_bytes, SM8750_FASTRPC_MAP_READ, &mx) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)W, w_bytes, SM8750_FASTRPC_MAP_READ, &mw) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)y, y_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &my) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)st, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &ms) != 0) {
        fprintf(stderr, "FAIL: %s MEM_MAP failed (w_bytes=%zu)\n", label, w_bytes);
        return 1;
    }

    static const uint32_t t_configs[3] = { 1u, 2u, 4u };
    int fail = 0;
    for (uint32_t tc = 0; tc < 3u && !fail; ++tc) {
        uint32_t nt = t_configs[tc];
        uint32_t hvx_hits = 0u, actual_t = 1u;
        p->M = 1u; p->N = N; p->K = K; p->num_threads = nt; p->flags = 0u; p->reserved = 0u;

        struct Sm8750FastRpcInvokeIn inv;
        struct Sm8750FastRpcInvokeOut out;
        memset(&inv, 0, sizeof(inv));
        inv.handle = handle;
        inv.sc = erhai_ml_make_sc(ERHAI_ML_METHOD_GEMV_I8_I32, 3u, 2u);
        inv.argCount = 5u;
        inv.timeoutMs = 10000u;
        inv.args[0].mapId = mp.mapId; inv.args[0].length = (uint32_t)sizeof(*p); inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = mx.mapId; inv.args[1].length = (uint32_t)x_bytes;    inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = mw.mapId; inv.args[2].length = (uint32_t)w_bytes;    inv.args[2].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[3].mapId = my.mapId; inv.args[3].length = (uint32_t)y_bytes;    inv.args[3].flags = SM8750_FASTRPC_MAP_WRITE;
        inv.args[4].mapId = ms.mapId; inv.args[4].length = (uint32_t)sizeof(*st); inv.args[4].flags = SM8750_FASTRPC_MAP_WRITE;

        for (uint32_t i = 0; i < iters; ++i) {
            memset(y, 0, y_bytes);
            uint64_t t0 = now_us();
            int rc = cdsprpc_invoke(sess, &inv, &out);
            lat[i] = now_us() - t0;
            if (rc != 0 || out.dspRet != 0) {
                fprintf(stderr, "FAIL: %s CDSP-%uT iter=%u rc=%d dsp=%d\n", label, nt, i, rc, out.dspRet);
                fail = 1;
                break;
            }
            if (i == 0u || i == iters - 1u) {
                int32_t max_err = 0;
                for (uint32_t idx = 0; idx < N; ++idx) {
                    int32_t d = y[idx] - y_ref[idx];
                    if (d < 0) d = -d;
                    if (d > max_err) max_err = d;
                }
                if (max_err != 0) {
                    fprintf(stderr, "FAIL: %s CDSP-%uT iter=%u max_abs_err=%d (got[0]=%d exp[0]=%d)\n",
                            label, nt, i, max_err, y[0], y_ref[0]);
                    fail = 1;
                    break;
                }
            }
            if (st->used_hvx) ++hvx_hits;
            actual_t = st->threads_used;
            dsp_ticks[i] = st->dsp_hw_ticks;
        }
        if (!fail) {
            lat_summary_t sw = summarize_lat(lat, iters);
            lat_summary_t sd = summarize_lat(dsp_ticks, iters);
            double dsp_p50_us = (double)sd.p50_us / 19.2;
            char bname[24];
            snprintf(bname, sizeof(bname), "CDSP-HVX-%uT", nt);
            print_bench_line(label, bname, &sw, dsp_p50_us, total_ops, total_bytes, hvx_hits, iters, actual_t);
        }
    }

    (void)cdsprpc_mem_unmap(sess, ms.mapId);
    (void)cdsprpc_mem_unmap(sess, my.mapId);
    (void)cdsprpc_mem_unmap(sess, mw.mapId);
    (void)cdsprpc_mem_unmap(sess, mx.mapId);
    (void)cdsprpc_mem_unmap(sess, mp.mapId);
    free(dsp_ticks); free(lat); free(st); free(p); free(y_ref); free(y); free(W); free(x);
    return fail;
}

/* --- Workload 3: CONV2D_DW3X3_I8 (MobileNetV2 vision block) --- */

static int bench_dw3x3(cdsprpc_session_t *sess, uint32_t handle,
                       uint32_t H, uint32_t W, uint32_t C, uint32_t iters)
{
    char label[48];
    snprintf(label, sizeof(label), "dw3x3_i8_%ux%ux%u", H, W, C);
    const size_t img_bytes = (size_t)H * W * C;
    const size_t w_bytes = (size_t)9u * C;
    const size_t b_bytes = (size_t)C * sizeof(int32_t);
    const double total_ops = 2.0 * 9.0 * (double)H * (double)W * (double)C;
    const double total_bytes = (double)(2u * img_bytes + w_bytes + b_bytes);

    int8_t *in = (int8_t *)alloc_page_aligned(img_bytes);
    int8_t *w = (int8_t *)alloc_page_aligned(w_bytes);
    int32_t *bias = (int32_t *)alloc_page_aligned(b_bytes);
    int8_t *out_buf = (int8_t *)alloc_page_aligned(img_bytes);
    int8_t *out_ref = (int8_t *)calloc(img_bytes, 1u);
    erhai_ml_conv_dw3x3_params_t *p = (erhai_ml_conv_dw3x3_params_t *)alloc_page_aligned(sizeof(*p));
    erhai_ml_stats_t *st = (erhai_ml_stats_t *)alloc_page_aligned(sizeof(*st));
    uint64_t *lat = (uint64_t *)calloc(iters, sizeof(uint64_t));
    uint64_t *dsp_ticks = (uint64_t *)calloc(iters, sizeof(uint64_t));
    if (!in || !w || !bias || !out_buf || !out_ref || !p || !st || !lat || !dsp_ticks) return 1;

    fill_deterministic_i8(in, img_bytes, 0x5555u);
    fill_deterministic_i8(w, w_bytes, 0x6666u);
    fill_deterministic_bias(bias, C, 0x7777u);
    p->H = H; p->W = W; p->C = C; p->shift = 9u; p->mult = 3; p->out_min = 0; p->out_max = 127;

    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = now_us();
        erhai_ml_ref_conv2d_dw3x3_i8_scalar(in, w, bias, out_ref, p);
        lat[i] = now_us() - t0;
    }
    lat_summary_t s_cpu = summarize_lat(lat, iters);
    print_bench_line(label, "CPU-scalar", &s_cpu, 0.0, total_ops, total_bytes, 0, iters, 1);

    struct Sm8750FastRpcMemMapOut mp, min, mw, mb, mout, ms;
    if (cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)p, 4096u, SM8750_FASTRPC_MAP_READ, &mp) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)in, img_bytes, SM8750_FASTRPC_MAP_READ, &min) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)w, w_bytes, SM8750_FASTRPC_MAP_READ, &mw) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)bias, b_bytes, SM8750_FASTRPC_MAP_READ, &mb) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)out_buf, img_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mout) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)st, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &ms) != 0) {
        fprintf(stderr, "FAIL: %s MEM_MAP failed\n", label);
        return 1;
    }

    static const uint32_t t_configs[2] = { 1u, 4u };
    int fail = 0;
    for (uint32_t tc = 0; tc < 2u && !fail; ++tc) {
        uint32_t nt = t_configs[tc];
        uint32_t hvx_hits = 0u, actual_t = 1u;
        p->num_threads = nt; p->flags = 0u;

        struct Sm8750FastRpcInvokeIn inv;
        struct Sm8750FastRpcInvokeOut out;
        memset(&inv, 0, sizeof(inv));
        inv.handle = handle;
        inv.sc = erhai_ml_make_sc(ERHAI_ML_METHOD_CONV2D_DW3X3_I8, 4u, 2u);
        inv.argCount = 6u;
        inv.timeoutMs = 10000u;
        inv.args[0].mapId = mp.mapId;   inv.args[0].length = (uint32_t)sizeof(*p);  inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = min.mapId;  inv.args[1].length = (uint32_t)img_bytes;   inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = mw.mapId;   inv.args[2].length = (uint32_t)w_bytes;     inv.args[2].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[3].mapId = mb.mapId;   inv.args[3].length = (uint32_t)b_bytes;     inv.args[3].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[4].mapId = mout.mapId; inv.args[4].length = (uint32_t)img_bytes;   inv.args[4].flags = SM8750_FASTRPC_MAP_WRITE;
        inv.args[5].mapId = ms.mapId;   inv.args[5].length = (uint32_t)sizeof(*st); inv.args[5].flags = SM8750_FASTRPC_MAP_WRITE;

        for (uint32_t i = 0; i < iters; ++i) {
            memset(out_buf, 0, img_bytes);
            uint64_t t0 = now_us();
            int rc = cdsprpc_invoke(sess, &inv, &out);
            lat[i] = now_us() - t0;
            if (rc != 0 || out.dspRet != 0) {
                fprintf(stderr, "FAIL: %s CDSP-%uT iter=%u rc=%d dsp=%d\n", label, nt, i, rc, out.dspRet);
                fail = 1;
                break;
            }
            if (i == 0u || i == iters - 1u) {
                int32_t max_err = 0;
                size_t first_bad = 0;
                for (size_t idx = 0; idx < img_bytes; ++idx) {
                    int32_t d = (int32_t)out_buf[idx] - (int32_t)out_ref[idx];
                    if (d < 0) d = -d;
                    if (d > max_err) { max_err = d; first_bad = idx; }
                }
                if (max_err != 0) {
                    fprintf(stderr, "FAIL: %s CDSP-%uT iter=%u max_abs_err=%d at idx=%zu (got=%d exp=%d)\n",
                            label, nt, i, max_err, first_bad, (int)out_buf[first_bad], (int)out_ref[first_bad]);
                    fail = 1;
                    break;
                }
            }
            if (st->used_hvx) ++hvx_hits;
            actual_t = st->threads_used;
            dsp_ticks[i] = st->dsp_hw_ticks;
        }
        if (!fail) {
            lat_summary_t sw = summarize_lat(lat, iters);
            lat_summary_t sd = summarize_lat(dsp_ticks, iters);
            double dsp_p50_us = (double)sd.p50_us / 19.2;
            char bname[24];
            snprintf(bname, sizeof(bname), "CDSP-HVX-%uT", nt);
            print_bench_line(label, bname, &sw, dsp_p50_us, total_ops, total_bytes, hvx_hits, iters, actual_t);
        }
    }

    (void)cdsprpc_mem_unmap(sess, ms.mapId);
    (void)cdsprpc_mem_unmap(sess, mout.mapId);
    (void)cdsprpc_mem_unmap(sess, mb.mapId);
    (void)cdsprpc_mem_unmap(sess, mw.mapId);
    (void)cdsprpc_mem_unmap(sess, min.mapId);
    (void)cdsprpc_mem_unmap(sess, mp.mapId);
    free(dsp_ticks); free(lat); free(st); free(p); free(out_ref); free(out_buf); free(bias); free(w); free(in);
    return fail;
}

/* --- Workload 4: CONV2D_PW1X1_I8_RELU6 (MobileNetV2 vision block) --- */

static int bench_pw1x1(cdsprpc_session_t *sess, uint32_t handle,
                       uint32_t H, uint32_t W, uint32_t Cin, uint32_t Cout, uint32_t iters)
{
    char label[48];
    snprintf(label, sizeof(label), "pw1x1_%ux%ux%u->%u", H, W, Cin, Cout);
    const size_t in_bytes = (size_t)H * W * Cin;
    const size_t w_bytes = (size_t)Cout * Cin;
    const size_t b_bytes = (size_t)Cout * sizeof(int32_t);
    const size_t out_bytes = (size_t)H * W * Cout;
    const double total_ops = 2.0 * (double)H * (double)W * (double)Cin * (double)Cout;
    const double total_bytes = (double)(in_bytes + w_bytes + b_bytes + out_bytes);

    int8_t *in = (int8_t *)alloc_page_aligned(in_bytes);
    int8_t *w = (int8_t *)alloc_page_aligned(w_bytes);
    int32_t *bias = (int32_t *)alloc_page_aligned(b_bytes);
    int8_t *out_buf = (int8_t *)alloc_page_aligned(out_bytes);
    int8_t *out_ref = (int8_t *)calloc(out_bytes, 1u);
    erhai_ml_conv_pw1x1_params_t *p = (erhai_ml_conv_pw1x1_params_t *)alloc_page_aligned(sizeof(*p));
    erhai_ml_stats_t *st = (erhai_ml_stats_t *)alloc_page_aligned(sizeof(*st));
    uint64_t *lat = (uint64_t *)calloc(iters, sizeof(uint64_t));
    uint64_t *dsp_ticks = (uint64_t *)calloc(iters, sizeof(uint64_t));
    if (!in || !w || !bias || !out_buf || !out_ref || !p || !st || !lat || !dsp_ticks) return 1;

    fill_deterministic_i8(in, in_bytes, 0x8888u);
    fill_deterministic_i8(w, w_bytes, 0x9999u);
    fill_deterministic_bias(bias, Cout, 0xAAAAu);
    p->H = H; p->W = W; p->Cin = Cin; p->Cout = Cout;
    p->shift = 10u; p->mult = 3; p->out_min = 0; p->out_max = 127;

    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = now_us();
        erhai_ml_ref_conv2d_pw1x1_i8_scalar(in, w, bias, out_ref, p);
        lat[i] = now_us() - t0;
    }
    lat_summary_t s_cpu = summarize_lat(lat, iters);
    print_bench_line(label, "CPU-scalar", &s_cpu, 0.0, total_ops, total_bytes, 0, iters, 1);

#if defined(__aarch64__) && defined(__ARM_NEON)
    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = now_us();
        erhai_ml_ref_conv2d_pw1x1_i8_neon(in, w, bias, out_buf, p);
        lat[i] = now_us() - t0;
    }
    if (memcmp(out_buf, out_ref, out_bytes) != 0) {
        fprintf(stderr, "FAIL: %s CPU-NEON mismatch!\n", label);
        return 1;
    }
    lat_summary_t s_neon = summarize_lat(lat, iters);
    print_bench_line(label, "CPU-NEON", &s_neon, 0.0, total_ops, total_bytes, 0, iters, 1);
#endif

    struct Sm8750FastRpcMemMapOut mp, min, mw, mb, mout, ms;
    if (cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)p, 4096u, SM8750_FASTRPC_MAP_READ, &mp) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)in, in_bytes, SM8750_FASTRPC_MAP_READ, &min) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)w, w_bytes, SM8750_FASTRPC_MAP_READ, &mw) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)bias, b_bytes, SM8750_FASTRPC_MAP_READ, &mb) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)out_buf, out_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mout) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)st, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &ms) != 0) {
        fprintf(stderr, "FAIL: %s MEM_MAP failed\n", label);
        return 1;
    }

    static const uint32_t t_configs[2] = { 1u, 4u };
    int fail = 0;
    for (uint32_t tc = 0; tc < 2u && !fail; ++tc) {
        uint32_t nt = t_configs[tc];
        uint32_t hvx_hits = 0u, actual_t = 1u;
        p->num_threads = nt; p->flags = 0u;

        struct Sm8750FastRpcInvokeIn inv;
        struct Sm8750FastRpcInvokeOut out;
        memset(&inv, 0, sizeof(inv));
        inv.handle = handle;
        inv.sc = erhai_ml_make_sc(ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6, 4u, 2u);
        inv.argCount = 6u;
        inv.timeoutMs = 10000u;
        inv.args[0].mapId = mp.mapId;   inv.args[0].length = (uint32_t)sizeof(*p);  inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = min.mapId;  inv.args[1].length = (uint32_t)in_bytes;    inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = mw.mapId;   inv.args[2].length = (uint32_t)w_bytes;     inv.args[2].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[3].mapId = mb.mapId;   inv.args[3].length = (uint32_t)b_bytes;     inv.args[3].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[4].mapId = mout.mapId; inv.args[4].length = (uint32_t)out_bytes;   inv.args[4].flags = SM8750_FASTRPC_MAP_WRITE;
        inv.args[5].mapId = ms.mapId;   inv.args[5].length = (uint32_t)sizeof(*st); inv.args[5].flags = SM8750_FASTRPC_MAP_WRITE;

        for (uint32_t i = 0; i < iters; ++i) {
            memset(out_buf, 0, out_bytes);
            uint64_t t0 = now_us();
            int rc = cdsprpc_invoke(sess, &inv, &out);
            lat[i] = now_us() - t0;
            if (rc != 0 || out.dspRet != 0) {
                fprintf(stderr, "FAIL: %s CDSP-%uT iter=%u rc=%d dsp=%d\n", label, nt, i, rc, out.dspRet);
                fail = 1;
                break;
            }
            if (i == 0u || i == iters - 1u) {
                int32_t max_err = 0;
                size_t first_bad = 0;
                for (size_t idx = 0; idx < out_bytes; ++idx) {
                    int32_t d = (int32_t)out_buf[idx] - (int32_t)out_ref[idx];
                    if (d < 0) d = -d;
                    if (d > max_err) { max_err = d; first_bad = idx; }
                }
                if (max_err != 0) {
                    fprintf(stderr, "FAIL: %s CDSP-%uT iter=%u max_abs_err=%d at idx=%zu (got=%d exp=%d)\n",
                            label, nt, i, max_err, first_bad, (int)out_buf[first_bad], (int)out_ref[first_bad]);
                    fail = 1;
                    break;
                }
            }
            if (st->used_hvx) ++hvx_hits;
            actual_t = st->threads_used;
            dsp_ticks[i] = st->dsp_hw_ticks;
        }
        if (!fail) {
            lat_summary_t sw = summarize_lat(lat, iters);
            lat_summary_t sd = summarize_lat(dsp_ticks, iters);
            double dsp_p50_us = (double)sd.p50_us / 19.2;
            char bname[24];
            snprintf(bname, sizeof(bname), "CDSP-HVX-%uT", nt);
            print_bench_line(label, bname, &sw, dsp_p50_us, total_ops, total_bytes, hvx_hits, iters, actual_t);
        }
    }

    (void)cdsprpc_mem_unmap(sess, ms.mapId);
    (void)cdsprpc_mem_unmap(sess, mout.mapId);
    (void)cdsprpc_mem_unmap(sess, mb.mapId);
    (void)cdsprpc_mem_unmap(sess, mw.mapId);
    (void)cdsprpc_mem_unmap(sess, min.mapId);
    (void)cdsprpc_mem_unmap(sess, mp.mapId);
    free(dsp_ticks); free(lat); free(st); free(p); free(out_ref); free(out_buf); free(bias); free(w); free(in);
    return fail;
}

static int parse_u32(const char *s, uint32_t *out)
{
    if (!s || !s[0] || s[0] == '-') return -1;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || *end != '\0' || v == 0ul || v > 100000ul) return -1;
    *out = (uint32_t)v;
    return 0;
}

static int run_session_round(int use_mock, const char *shell_path, const char *skel_dir,
                             uint32_t iters, int quick_mode, uint32_t round_idx)
{
    cdsprpc_session_t sess;
    bench_mock_t mock;
    memset(&mock, 0, sizeof(mock));
    mock.next_iova = 0x20000000u;

    int rc = 0;
    if (use_mock) {
        cdsprpc_transport_t tr = { &mock, bench_mock_call, NULL };
        rc = cdsprpc_open_with_transport(&sess, &tr);
    } else {
#ifdef __APPLE__
        rc = cdsprpc_open_iokit(&sess);
#else
        fprintf(stderr, "Live IOKit transport requires macOS; pass --mock for host check.\n");
        return 1;
#endif
    }
    if (rc != 0) {
        fprintf(stderr, "FAIL: open FastRPC session rc=%d\n", rc);
        return 1;
    }

    printf("=== Round %u ===\n", round_idx);
    uint32_t shell_map_id = 0u;
    uint8_t *shell_alloc = NULL;
    cdsprpc_listener_t *listener = NULL;
    uint32_t ml_handle = 1u;
    int fail = attach_unsigned_pd(&sess, shell_path, use_mock, &shell_map_id, &shell_alloc);

    if (!fail && !use_mock) {
        const char *dirs[1] = { skel_dir };
        rc = cdsprpc_listener_start(&sess, dirs, 1u, &listener);
        if (rc != 0) {
            fprintf(stderr, "FAIL: cdsprpc_listener_start(%s) rc=%d\n", skel_dir, rc);
            fail = 1;
        } else {
            char errbuf[256];
            memset(errbuf, 0, sizeof(errbuf));
            uint64_t t0 = now_us();
            rc = cdsprpc_remotectl_open(&sess, ERHAI_ML_SKEL_URI, &ml_handle, errbuf, sizeof(errbuf));
            uint64_t dt = now_us() - t0;
            uint64_t lc = 0, lo = 0, lr = 0, lb = 0;
            cdsprpc_listener_stats(listener, &lc, &lo, &lr, &lb);
            if (rc != 0 || !ml_handle) {
                fprintf(stderr, "FAIL: remotectl_open(%s) rc=%d handle=%#x err='%s' (calls=%" PRIu64 " opens=%" PRIu64 " reads=%" PRIu64 " bytes=%" PRIu64 ")\n",
                        ERHAI_ML_SKEL_URI, rc, ml_handle, errbuf, lc, lo, lr, lb);
                fail = 1;
            } else {
                printf("PASS: remotectl_open handle=%#x (elapsed=%" PRIu64 " us, apps_std calls=%" PRIu64 " opens=%" PRIu64 " reads=%" PRIu64 " bytes=%" PRIu64 ")\n",
                       ml_handle, dt, lc, lo, lr, lb);
            }
        }
    }

    erhai_ml_cap_probe_t cap;
    memset(&cap, 0, sizeof(cap));
    if (!fail) fail |= run_cap_probe(&sess, ml_handle, &cap);

    if (quick_mode) {
        if (!fail) fail |= bench_gemm(&sess, ml_handle, 16u, 16u, 128u, iters);
        if (!fail) fail |= bench_dw3x3(&sess, ml_handle, 12u, 12u, 64u, iters);
        if (!fail) fail |= bench_pw1x1(&sess, ml_handle, 12u, 12u, 64u, 64u, iters);
        if (!fail) fail |= bench_gemv(&sess, ml_handle, 64u, 256u, iters);
    } else {
        if (!fail) fail |= bench_gemm(&sess, ml_handle, 256u, 256u, 512u, iters);
        if (!fail) fail |= bench_dw3x3(&sess, ml_handle, 56u, 56u, 64u, iters);
        if (!fail) fail |= bench_dw3x3(&sess, ml_handle, 112u, 112u, 32u, iters);
        if (!fail) fail |= bench_pw1x1(&sess, ml_handle, 56u, 56u, 64u, 64u, iters);
        if (!fail) fail |= bench_pw1x1(&sess, ml_handle, 56u, 56u, 128u, 128u, iters);
        if (!fail) fail |= bench_gemv(&sess, ml_handle, 2048u, 2048u, iters);
        if (!fail) fail |= bench_gemv(&sess, ml_handle, 4096u, 4096u, iters);
    }

    if (!use_mock && ml_handle) (void)cdsprpc_remotectl_close(&sess, ml_handle);
    if (shell_map_id) (void)cdsprpc_mem_unmap(&sess, shell_map_id);
    free(shell_alloc);
    cdsprpc_close(&sess);
    if (listener) cdsprpc_listener_stop(listener);

    if (use_mock && !fail && mock.active_maps != 0u) {
        fprintf(stderr, "FAIL: mock leaked %u active maps\n", mock.active_maps);
        return 1;
    }
    return fail;
}

int main(int argc, char **argv)
{
    int use_mock = 0;
    int quick_mode = 0;
    const char *shell_path = "/var/tmp/npu-shell/fastrpc_shell_unsigned_3";
    const char *skel_dir = "/var/tmp/npu-n2-2";
    uint32_t iters = 10u;
    uint32_t rounds = 1u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mock") == 0) {
            use_mock = 1;
            quick_mode = 1;
        } else if (strcmp(argv[i], "--quick") == 0) {
            quick_mode = 1;
        } else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) {
            shell_path = argv[++i];
        } else if (strcmp(argv[i], "--skel-dir") == 0 && i + 1 < argc) {
            skel_dir = argv[++i];
        } else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            if (parse_u32(argv[++i], &iters) != 0) return 2;
        } else if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            if (parse_u32(argv[++i], &rounds) != 0) return 2;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: %s [--mock] [--quick] [--shell PATH] [--skel-dir DIR] [--iters N] [--rounds N]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    int fail = 0;
    for (uint32_t r = 1u; r <= rounds && !fail; ++r) {
        fail |= run_session_round(use_mock, shell_path, skel_dir, iters, quick_mode, r);
    }
    if (!fail) printf("ALL PASS: erhai-npu-bench (%u rounds, %u iters/op, 100%% bit-exact)\n", rounds, iters);
    return fail ? 1 : 0;
}
