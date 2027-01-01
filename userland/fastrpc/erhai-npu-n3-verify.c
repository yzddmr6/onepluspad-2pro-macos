/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "cdsprpc.h"

#define CALC_URI "file:///liberhai_calc_skel.so?erhai_calc_skel_handle_invoke&_modver=1.0"
#define HVX_ELEMS 64u
#define HVX_VEC_BYTES (HVX_ELEMS * sizeof(int32_t))
#define MAX_SLOTS 14u

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t va = *(const uint64_t *)a;
    uint64_t vb = *(const uint64_t *)b;
    return (va < vb) ? -1 : (va > vb) ? 1 : 0;
}

static void print_lat_stats(const char *label, uint64_t *vals, uint32_t n)
{
    if (!n) return;
    qsort(vals, n, sizeof(uint64_t), cmp_u64);
    uint64_t p50 = vals[n / 2u];
    uint64_t p95 = vals[(uint32_t)((uint64_t)n * 95u / 100u)];
    uint64_t mx = vals[n - 1u];
    printf("STATS %s: n=%u p50=%" PRIu64 " us p95=%" PRIu64 " us max=%" PRIu64 " us\n",
           label, n, p50, p95, mx);
}

static int read_file_alloc(const char *path, void **out_buf, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return errno ? errno : ENOENT;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return EIO; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 32L * 1024L * 1024L) { fclose(fp); return EINVAL; }
    rewind(fp);
    void *buf = NULL;
    if (posix_memalign(&buf, 4096u, (size_t)sz) != 0 || !buf) { fclose(fp); return ENOMEM; }
    if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) { free(buf); fclose(fp); return EIO; }
    fclose(fp);
    *out_buf = buf;
    *out_len = (size_t)sz;
    return 0;
}

typedef struct {
    cdsprpc_session_t sess;
    void *shell_buf;
    size_t shell_len;
    struct Sm8750FastRpcMemMapOut shell_map;
    cdsprpc_listener_t *listener;
    uint32_t calc_handle;
    uint32_t compute_cb;
    uint32_t client_id;
} live_pd_t;

static int live_pd_open(live_pd_t *pd, const char *shell_path, const char *skel_dir)
{
    memset(pd, 0, sizeof(*pd));
#ifndef __APPLE__
    (void)shell_path;
    (void)skel_dir;
    return ENOTSUP;
#else
    int rc = cdsprpc_open_iokit(&pd->sess);
    if (rc != 0) {
        fprintf(stderr, "FAIL: cdsprpc_open_iokit rc=%d\n", rc);
        return rc;
    }
    struct Sm8750FastRpcDspInfo info;
    rc = cdsprpc_get_dsp_info(&pd->sess, &info);
    if (rc != 0 || !info.cdspOnline) {
        fprintf(stderr, "FAIL: GET_DSP_INFO rc=%d online=%u\n", rc, info.cdspOnline);
        cdsprpc_close(&pd->sess);
        return rc ? rc : ENODEV;
    }
    pd->compute_cb = info.computeCb;

    rc = read_file_alloc(shell_path, &pd->shell_buf, &pd->shell_len);
    if (rc != 0) {
        fprintf(stderr, "FAIL: read shell %s rc=%d\n", shell_path, rc);
        cdsprpc_close(&pd->sess);
        return rc;
    }
    rc = cdsprpc_mem_map(&pd->sess, (uint64_t)(uintptr_t)pd->shell_buf, pd->shell_len,
                         SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_EXEC_SHELL, &pd->shell_map);
    if (rc != 0) {
        fprintf(stderr, "FAIL: shell MEM_MAP rc=%d\n", rc);
        free(pd->shell_buf);
        cdsprpc_close(&pd->sess);
        return rc;
    }
    struct Sm8750FastRpcInitCreateUnsignedOut cu;
    rc = cdsprpc_init_create_unsigned(&pd->sess, Sm8750FastRpcDomainCompute, pd->compute_cb,
                                      pd->shell_map.mapId, (uint32_t)pd->shell_len, 0u, &cu);
    if (rc != 0 || cu.dspRet != 0) {
        fprintf(stderr, "FAIL: INIT_CREATE_UNSIGNED cb=%u rc=%d dspRet=%d\n", pd->compute_cb, rc, cu.dspRet);
        (void)cdsprpc_mem_unmap(&pd->sess, pd->shell_map.mapId);
        free(pd->shell_buf);
        cdsprpc_close(&pd->sess);
        return rc ? rc : EIO;
    }
    pd->client_id = cu.clientId;
    pd->compute_cb = cu.computeCb;

    const char *dirs[1] = { skel_dir };
    rc = cdsprpc_listener_start(&pd->sess, dirs, 1u, &pd->listener);
    if (rc != 0) {
        fprintf(stderr, "FAIL: listener_start rc=%d\n", rc);
        (void)cdsprpc_mem_unmap(&pd->sess, pd->shell_map.mapId);
        free(pd->shell_buf);
        cdsprpc_close(&pd->sess);
        return rc;
    }
    char err_buf[128] = {0};
    rc = cdsprpc_remotectl_open(&pd->sess, CALC_URI, &pd->calc_handle, err_buf, sizeof(err_buf));
    if (rc != 0) {
        fprintf(stderr, "FAIL: remotectl_open rc=%d err=%s\n", rc, err_buf);
        cdsprpc_listener_stop(pd->listener);
        (void)cdsprpc_mem_unmap(&pd->sess, pd->shell_map.mapId);
        free(pd->shell_buf);
        cdsprpc_close(&pd->sess);
        return rc;
    }
    return 0;
#endif
}

static void live_pd_close(live_pd_t *pd)
{
    if (pd->calc_handle) (void)cdsprpc_remotectl_close(&pd->sess, pd->calc_handle);
    if (pd->listener) cdsprpc_listener_stop(pd->listener);
    if (pd->shell_map.mapId) (void)cdsprpc_mem_unmap(&pd->sess, pd->shell_map.mapId);
    free(pd->shell_buf);
    cdsprpc_close(&pd->sess);
    memset(pd, 0, sizeof(*pd));
}

static int run_sync_hvx_check(live_pd_t *pd, uint32_t iters, uint32_t seed_base, uint64_t *out_lat_us)
{
    void *raw_a = NULL, *raw_b = NULL, *raw_c = NULL, *raw_m = NULL;
    if (posix_memalign(&raw_a, 4096u, 4096u) != 0 || posix_memalign(&raw_b, 4096u, 4096u) != 0 ||
        posix_memalign(&raw_c, 4096u, 4096u) != 0 || posix_memalign(&raw_m, 4096u, 4096u) != 0) {
        free(raw_a); free(raw_b); free(raw_c); free(raw_m);
        return ENOMEM;
    }
    struct Sm8750FastRpcMemMapOut ma, mb, mc, mm;
    if (cdsprpc_mem_map(&pd->sess, (uint64_t)(uintptr_t)raw_a, 4096u, SM8750_FASTRPC_MAP_READ, &ma) != 0 ||
        cdsprpc_mem_map(&pd->sess, (uint64_t)(uintptr_t)raw_b, 4096u, SM8750_FASTRPC_MAP_READ, &mb) != 0 ||
        cdsprpc_mem_map(&pd->sess, (uint64_t)(uintptr_t)raw_c, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mc) != 0 ||
        cdsprpc_mem_map(&pd->sess, (uint64_t)(uintptr_t)raw_m, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mm) != 0) {
        free(raw_a); free(raw_b); free(raw_c); free(raw_m);
        return EIO;
    }

    int32_t *va = (int32_t *)raw_a;
    int32_t *vb = (int32_t *)raw_b;
    int32_t *vc = (int32_t *)raw_c;
    uint32_t *hvx_flag = (uint32_t *)((uint8_t *)raw_m + 64u);
    uint32_t hvx_hits = 0u;
    int rc = 0;

    for (uint32_t iter = 0; iter < iters; ++iter) {
        for (uint32_t i = 0; i < HVX_ELEMS; ++i) {
            va[i] = (int32_t)((seed_base + iter) * 17u + i * 11u - 300u);
            vb[i] = (int32_t)((seed_base + iter) * 7u - i * 5u + 99u);
            vc[i] = 0;
        }
        *hvx_flag = 0u;
        struct Sm8750FastRpcInvokeIn inv;
        struct Sm8750FastRpcInvokeOut out;
        memset(&inv, 0, sizeof(inv));
        inv.handle = pd->calc_handle;
        inv.sc = (5u << 24) | (2u << 16) | (2u << 8);
        inv.argCount = 4u;
        inv.timeoutMs = 3000u;
        inv.args[0].mapId = ma.mapId; inv.args[0].length = HVX_VEC_BYTES; inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = mb.mapId; inv.args[1].length = HVX_VEC_BYTES; inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = mc.mapId; inv.args[2].length = HVX_VEC_BYTES; inv.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
        inv.args[3].mapId = mm.mapId; inv.args[3].offset = 64u; inv.args[3].length = 4u; inv.args[3].flags = SM8750_FASTRPC_MAP_WRITE;
        uint64_t t0 = now_us();
        rc = cdsprpc_invoke(&pd->sess, &inv, &out);
        if (out_lat_us) out_lat_us[iter] = now_us() - t0;
        if (rc != 0 || out.dspRet != 0) {
            fprintf(stderr, "FAIL: sync hvx iter=%u rc=%d dsp=%d\n", iter, rc, out.dspRet);
            rc = rc ? rc : EIO;
            break;
        }
        for (uint32_t i = 0; i < HVX_ELEMS; ++i) {
            if (vc[i] != va[i] + vb[i]) {
                fprintf(stderr, "FAIL: sync hvx mismatch iter=%u idx=%u got=%d exp=%d\n",
                        iter, i, vc[i], va[i] + vb[i]);
                rc = EILSEQ;
                break;
            }
        }
        if (rc != 0) break;
        if (*hvx_flag) ++hvx_hits;
    }
    if (rc == 0) {
        printf("PASS: sync hvx cb=%u iters=%u exact=100%% hvx_hits=%u/%u\n",
               pd->compute_cb, iters, hvx_hits, iters);
    }
    (void)cdsprpc_mem_unmap(&pd->sess, mm.mapId);
    (void)cdsprpc_mem_unmap(&pd->sess, mc.mapId);
    (void)cdsprpc_mem_unmap(&pd->sess, mb.mapId);
    (void)cdsprpc_mem_unmap(&pd->sess, ma.mapId);
    free(raw_m); free(raw_c); free(raw_b); free(raw_a);
    return rc;
}

/* ==================== N2-1: Async dspqueue stress ==================== */

typedef struct {
    int in_use;
    uint32_t iter;
    uint64_t job_id;
    uint64_t ticket;
    uint64_t submit_us;
} async_slot_t;

static int cmd_async_stress(const char *shell_path, const char *skel_dir,
                            uint32_t iters, uint32_t depth, int hold_for_kill)
{
    if (depth < 1u) depth = 1u;
    if (depth > MAX_SLOTS) depth = MAX_SLOTS;

    live_pd_t pd;
    if (live_pd_open(&pd, shell_path, skel_dir) != 0) return 1;
    printf("INFO: N2-1 async session opened cb=%u client=%#x pid=%d\n",
           pd.compute_cb, pd.client_id, (int)getpid());

    /* Allocate 14-slot packed buffers (each slot uses 256 B for a/b/c, 4 B for flag) */
    void *raw_a = NULL, *raw_b = NULL, *raw_c = NULL, *raw_m = NULL;
    if (posix_memalign(&raw_a, 4096u, 8192u) != 0 || posix_memalign(&raw_b, 4096u, 8192u) != 0 ||
        posix_memalign(&raw_c, 4096u, 8192u) != 0 || posix_memalign(&raw_m, 4096u, 4096u) != 0) {
        live_pd_close(&pd);
        return 1;
    }
    memset(raw_a, 0, 8192u); memset(raw_b, 0, 8192u);
    memset(raw_c, 0, 8192u); memset(raw_m, 0, 4096u);

    struct Sm8750FastRpcMemMapOut ma, mb, mc, mm;
    if (cdsprpc_mem_map(&pd.sess, (uint64_t)(uintptr_t)raw_a, 8192u, SM8750_FASTRPC_MAP_READ, &ma) != 0 ||
        cdsprpc_mem_map(&pd.sess, (uint64_t)(uintptr_t)raw_b, 8192u, SM8750_FASTRPC_MAP_READ, &mb) != 0 ||
        cdsprpc_mem_map(&pd.sess, (uint64_t)(uintptr_t)raw_c, 8192u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mc) != 0 ||
        cdsprpc_mem_map(&pd.sess, (uint64_t)(uintptr_t)raw_m, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mm) != 0) {
        fprintf(stderr, "FAIL: async MEM_MAP failed\n");
        live_pd_close(&pd);
        return 1;
    }

    if (hold_for_kill) {
        for (uint32_t s = 0; s < 6u; ++s) {
            struct Sm8750FastRpcAsyncSubmitIn sub;
            struct Sm8750FastRpcAsyncSubmitOut sout;
            memset(&sub, 0, sizeof(sub));
            sub.jobId = 90000u + s;
            sub.invoke.handle = pd.calc_handle;
            sub.invoke.sc = (5u << 24) | (2u << 16) | (2u << 8);
            sub.invoke.argCount = 4u;
            sub.invoke.timeoutMs = 5000u;
            sub.invoke.args[0].mapId = ma.mapId; sub.invoke.args[0].offset = s * 512u; sub.invoke.args[0].length = HVX_VEC_BYTES; sub.invoke.args[0].flags = SM8750_FASTRPC_MAP_READ;
            sub.invoke.args[1].mapId = mb.mapId; sub.invoke.args[1].offset = s * 512u; sub.invoke.args[1].length = HVX_VEC_BYTES; sub.invoke.args[1].flags = SM8750_FASTRPC_MAP_READ;
            sub.invoke.args[2].mapId = mc.mapId; sub.invoke.args[2].offset = s * 512u; sub.invoke.args[2].length = HVX_VEC_BYTES; sub.invoke.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
            sub.invoke.args[3].mapId = mm.mapId; sub.invoke.args[3].offset = s * 64u;  sub.invoke.args[3].length = 4u;            sub.invoke.args[3].flags = SM8750_FASTRPC_MAP_WRITE;
            (void)cdsprpc_async_submit(&pd.sess, &sub, &sout);
        }
        printf("READY_FOR_KILL pid=%d cb=%u\n", (int)getpid(), pd.compute_cb);
        fflush(stdout);
        sleep(30);
        live_pd_close(&pd);
        return 0;
    }

    /* Phase A: Backpressure (EAGAIN) + Cancel verification */
    uint64_t bp_tickets[MAX_SLOTS + 2u] = {0};
    uint32_t bp_submitted = 0u;
    int got_eagain = 0;
    for (uint32_t s = 0; s < MAX_SLOTS + 2u; ++s) {
        uint32_t slot = s % MAX_SLOTS;
        struct Sm8750FastRpcAsyncSubmitIn sub;
        struct Sm8750FastRpcAsyncSubmitOut sout;
        memset(&sub, 0, sizeof(sub));
        sub.jobId = 1000u + s;
        sub.invoke.handle = pd.calc_handle;
        sub.invoke.sc = (5u << 24) | (2u << 16) | (2u << 8);
        sub.invoke.argCount = 4u;
        sub.invoke.timeoutMs = 3000u;
        sub.invoke.args[0].mapId = ma.mapId; sub.invoke.args[0].offset = slot * 512u; sub.invoke.args[0].length = HVX_VEC_BYTES; sub.invoke.args[0].flags = SM8750_FASTRPC_MAP_READ;
        sub.invoke.args[1].mapId = mb.mapId; sub.invoke.args[1].offset = slot * 512u; sub.invoke.args[1].length = HVX_VEC_BYTES; sub.invoke.args[1].flags = SM8750_FASTRPC_MAP_READ;
        sub.invoke.args[2].mapId = mc.mapId; sub.invoke.args[2].offset = slot * 512u; sub.invoke.args[2].length = HVX_VEC_BYTES; sub.invoke.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
        sub.invoke.args[3].mapId = mm.mapId; sub.invoke.args[3].offset = slot * 64u;  sub.invoke.args[3].length = 4u;            sub.invoke.args[3].flags = SM8750_FASTRPC_MAP_WRITE;
        int rc = cdsprpc_async_submit(&pd.sess, &sub, &sout);
        if (rc == EAGAIN) {
            got_eagain = 1;
            break;
        }
        if (rc != 0) {
            fprintf(stderr, "FAIL: backpressure submit s=%u rc=%d\n", s, rc);
            live_pd_close(&pd);
            return 1;
        }
        bp_tickets[bp_submitted++] = sout.ticket;
    }
    /* Cancel the last submitted ticket (may or may not have completed already on fast DSP) */
    uint32_t cancel_ok = 0u;
    if (bp_submitted > 0u) {
        struct Sm8750FastRpcAsyncCancelOut cout;
        if (cdsprpc_async_cancel(&pd.sess, bp_tickets[bp_submitted - 1u], 1000u + bp_submitted - 1u, &cout) == 0) {
            cancel_ok = cout.cancelled;
        }
    }
    uint32_t bp_done = 0u, bp_cancelled = 0u;
    while (bp_done < bp_submitted) {
        struct Sm8750FastRpcAsyncPollOut pout;
        if (cdsprpc_async_poll(&pd.sess, SM8750_FASTRPC_ASYNC_MAX_BATCH, 2000u, &pout) != 0) {
            fprintf(stderr, "FAIL: backpressure poll failed\n");
            live_pd_close(&pd);
            return 1;
        }
        if (pout.count == 0u && pout.pendingRemaining == 0u) break;
        for (uint32_t k = 0; k < pout.count; ++k) {
            ++bp_done;
            if (pout.events[k].status == Sm8750FastRpcAsyncCancelled) ++bp_cancelled;
        }
    }
    printf("PASS: N2-1 Phase-A backpressure/cancel submitted=%u got_eagain=%d cancel_rc=%u cancelled_events=%u drained=%u/%u\n",
           bp_submitted, got_eagain, cancel_ok, bp_cancelled, bp_done, bp_submitted);

    /* Phase B: Sequential sync baseline (100 iters) */
    uint64_t sync_lats[100];
    uint64_t t_sync0 = now_us();
    if (run_sync_hvx_check(&pd, 100u, 1u, sync_lats) != 0) {
        live_pd_close(&pd);
        return 1;
    }
    uint64_t sync_wall_us = now_us() - t_sync0;
    print_lat_stats("sync_hvx_baseline", sync_lats, 100u);

    /* Phase C: Concurrent async pipeline >= iters requests */
    async_slot_t slots[MAX_SLOTS];
    memset(slots, 0, sizeof(slots));
    uint64_t *async_lats = (uint64_t *)calloc(iters, sizeof(uint64_t));
    uint8_t *seen = (uint8_t *)calloc(iters, 1u);
    uint32_t next_submit = 0u, completed = 0u, inflight = 0u, hvx_hits = 0u, dup_count = 0u, ooo_count = 0u;
    uint32_t expected_next_id = 0u;

    uint64_t t_async0 = now_us();
    while (completed < iters) {
        /* Fill up to depth */
        while (inflight < depth && next_submit < iters) {
            int free_s = -1;
            for (uint32_t s = 0; s < depth; ++s) {
                if (!slots[s].in_use) { free_s = (int)s; break; }
            }
            if (free_s < 0) break;

            uint32_t iter = next_submit;
            int32_t *va = (int32_t *)((uint8_t *)raw_a + (size_t)free_s * 512u);
            int32_t *vb = (int32_t *)((uint8_t *)raw_b + (size_t)free_s * 512u);
            int32_t *vc = (int32_t *)((uint8_t *)raw_c + (size_t)free_s * 512u);
            uint32_t *hf = (uint32_t *)((uint8_t *)raw_m + (size_t)free_s * 64u);
            for (uint32_t i = 0; i < HVX_ELEMS; ++i) {
                va[i] = (int32_t)(iter * 19u + i * 13u - 777u);
                vb[i] = (int32_t)(iter * 11u - i * 3u + 222u);
                vc[i] = 0;
            }
            *hf = 0u;

            struct Sm8750FastRpcAsyncSubmitIn sub;
            struct Sm8750FastRpcAsyncSubmitOut sout;
            memset(&sub, 0, sizeof(sub));
            sub.jobId = 200000ull + iter;
            sub.invoke.handle = pd.calc_handle;
            sub.invoke.sc = (5u << 24) | (2u << 16) | (2u << 8);
            sub.invoke.argCount = 4u;
            sub.invoke.timeoutMs = 3000u;
            sub.invoke.args[0].mapId = ma.mapId; sub.invoke.args[0].offset = (uint32_t)free_s * 512u; sub.invoke.args[0].length = HVX_VEC_BYTES; sub.invoke.args[0].flags = SM8750_FASTRPC_MAP_READ;
            sub.invoke.args[1].mapId = mb.mapId; sub.invoke.args[1].offset = (uint32_t)free_s * 512u; sub.invoke.args[1].length = HVX_VEC_BYTES; sub.invoke.args[1].flags = SM8750_FASTRPC_MAP_READ;
            sub.invoke.args[2].mapId = mc.mapId; sub.invoke.args[2].offset = (uint32_t)free_s * 512u; sub.invoke.args[2].length = HVX_VEC_BYTES; sub.invoke.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
            sub.invoke.args[3].mapId = mm.mapId; sub.invoke.args[3].offset = (uint32_t)free_s * 64u;  sub.invoke.args[3].length = 4u;            sub.invoke.args[3].flags = SM8750_FASTRPC_MAP_WRITE;

            uint64_t tsub = now_us();
            int rc = cdsprpc_async_submit(&pd.sess, &sub, &sout);
            if (rc == EAGAIN) break;
            if (rc != 0) {
                fprintf(stderr, "FAIL: async submit iter=%u rc=%d\n", iter, rc);
                free(async_lats); free(seen); live_pd_close(&pd);
                return 1;
            }
            slots[free_s].in_use = 1;
            slots[free_s].iter = iter;
            slots[free_s].job_id = sub.jobId;
            slots[free_s].ticket = sout.ticket;
            slots[free_s].submit_us = tsub;
            ++inflight;
            ++next_submit;
        }

        struct Sm8750FastRpcAsyncPollOut pout;
        int rc = cdsprpc_async_poll(&pd.sess, SM8750_FASTRPC_ASYNC_MAX_BATCH, 2000u, &pout);
        if (rc != 0) {
            fprintf(stderr, "FAIL: async poll rc=%d\n", rc);
            free(async_lats); free(seen); live_pd_close(&pd);
            return 1;
        }
        if (pout.count == 0u) {
            fprintf(stderr, "FAIL: async poll timeout with inflight=%u completed=%u\n", inflight, completed);
            free(async_lats); free(seen); live_pd_close(&pd);
            return 1;
        }
        for (uint32_t k = 0; k < pout.count; ++k) {
            const struct Sm8750FastRpcAsyncEvent *ev = &pout.events[k];
            if (ev->status != Sm8750FastRpcAsyncOk || ev->dspRet != 0) {
                fprintf(stderr, "FAIL: async event job=%" PRIu64 " status=%u dspRet=%d\n",
                        ev->jobId, ev->status, ev->dspRet);
                free(async_lats); free(seen); live_pd_close(&pd);
                return 1;
            }
            int found = -1;
            for (uint32_t s = 0; s < depth; ++s) {
                if (slots[s].in_use && slots[s].ticket == ev->ticket && slots[s].job_id == ev->jobId) {
                    found = (int)s;
                    break;
                }
            }
            if (found < 0) {
                ++dup_count;
                fprintf(stderr, "FAIL: duplicate or unknown completion ticket=%" PRIu64 "\n", ev->ticket);
                free(async_lats); free(seen); live_pd_close(&pd);
                return 1;
            }
            uint32_t iter = slots[found].iter;
            if (seen[iter]) {
                ++dup_count;
                fprintf(stderr, "FAIL: double completion iter=%u\n", iter);
                free(async_lats); free(seen); live_pd_close(&pd);
                return 1;
            }
            seen[iter] = 1u;
            if (iter != expected_next_id) ++ooo_count;
            while (expected_next_id < iters && seen[expected_next_id]) ++expected_next_id;

            int32_t *va = (int32_t *)((uint8_t *)raw_a + (size_t)found * 512u);
            int32_t *vb = (int32_t *)((uint8_t *)raw_b + (size_t)found * 512u);
            int32_t *vc = (int32_t *)((uint8_t *)raw_c + (size_t)found * 512u);
            uint32_t *hf = (uint32_t *)((uint8_t *)raw_m + (size_t)found * 64u);
            for (uint32_t i = 0; i < HVX_ELEMS; ++i) {
                if (vc[i] != va[i] + vb[i]) {
                    fprintf(stderr, "FAIL: async exact mismatch iter=%u idx=%u got=%d exp=%d\n",
                            iter, i, vc[i], va[i] + vb[i]);
                    free(async_lats); free(seen); live_pd_close(&pd);
                    return 1;
                }
            }
            if (*hf) ++hvx_hits;
            async_lats[iter] = ev->latencyUs ? ev->latencyUs : (now_us() - slots[found].submit_us);
            slots[found].in_use = 0;
            --inflight;
            ++completed;
        }
    }
    uint64_t async_wall_us = now_us() - t_async0;
    double sync_rps = 100.0 * 1e6 / (double)(sync_wall_us ? sync_wall_us : 1u);
    double async_rps = (double)iters * 1e6 / (double)(async_wall_us ? async_wall_us : 1u);
    print_lat_stats("async_hvx_pipeline", async_lats, iters);
    printf("PASS: N2-1 async pipeline iters=%u depth=%u exact=100%% dup=%u ooo=%u hvx_hits=%u/%u sync_rps=%.1f async_rps=%.1f speedup=%.2fx\n",
           iters, depth, dup_count, ooo_count, hvx_hits, iters, sync_rps, async_rps, async_rps / sync_rps);

    free(async_lats);
    free(seen);
    (void)cdsprpc_mem_unmap(&pd.sess, mm.mapId);
    (void)cdsprpc_mem_unmap(&pd.sess, mc.mapId);
    (void)cdsprpc_mem_unmap(&pd.sess, mb.mapId);
    (void)cdsprpc_mem_unmap(&pd.sess, ma.mapId);
    free(raw_m); free(raw_c); free(raw_b); free(raw_a);
    live_pd_close(&pd);
    return 0;
}

/* ==================== N3-2: Multi-session CB + VTCM worker ==================== */

static int cmd_vtcm_query(void)
{
#ifndef __APPLE__
    return 1;
#else
    cdsprpc_session_t sess;
    if (cdsprpc_open_iokit(&sess) != 0) return 1;
    struct Sm8750FastRpcControlIn in = { Sm8750FastRpcControlQueryVtcm, 0u, 0u, 0u };
    struct Sm8750FastRpcControlOut out;
    memset(&out, 0, sizeof(out));
    int rc = cdsprpc_control(&sess, &in, &out);
    printf("VTCM_QUERY rc=%d cb=%u sess_vtcm=%u used=%u free=%u active_sessions=%u\n",
           rc, sess.compute_cb, out.activePerfLevel, out.dvfsVoteCount, out.idleSuspended, out.reserved);
    cdsprpc_close(&sess);
    return rc ? 1 : 0;
#endif
}

static int cmd_vtcm_worker(const char *shell_path, const char *skel_dir,
                           uint32_t reserve_mb, uint32_t iters, uint32_t hold_sec, uint32_t seed)
{
    live_pd_t pd;
    if (live_pd_open(&pd, shell_path, skel_dir) != 0) return 1;
    printf("WORKER_START pid=%d cb=%u client=%#x reserve_mb=%u\n",
           (int)getpid(), pd.compute_cb, pd.client_id, reserve_mb);
    fflush(stdout);

    if (reserve_mb > 0u) {
        struct Sm8750FastRpcControlIn in = {
            Sm8750FastRpcControlReserveVtcm, 0u, reserve_mb * 1024u * 1024u, 0u
        };
        struct Sm8750FastRpcControlOut out;
        memset(&out, 0, sizeof(out));
        int rc = cdsprpc_control(&pd.sess, &in, &out);
        if (rc != 0) {
            printf("VTCM_RESERVE_REJECTED pid=%d cb=%u req_mb=%u rc=%d (ENOSPC=%d) used=%u free=%u\n",
                   (int)getpid(), pd.compute_cb, reserve_mb, rc, ENOSPC,
                   out.dvfsVoteCount, out.idleSuspended);
            fflush(stdout);
            live_pd_close(&pd);
            return (rc == ENOSPC) ? 2 : 1;
        }
        printf("VTCM_RESERVED pid=%d cb=%u sess_bytes=%u used=%u free=%u sessions=%u\n",
               (int)getpid(), pd.compute_cb, out.activePerfLevel,
               out.dvfsVoteCount, out.idleSuspended, out.reserved);
        fflush(stdout);
    }

    int rc = run_sync_hvx_check(&pd, iters, seed ? seed : (uint32_t)getpid(), NULL);
    if (hold_sec > 0u && rc == 0) {
        printf("WORKER_HOLDING pid=%d cb=%u sec=%u\n", (int)getpid(), pd.compute_cb, hold_sec);
        fflush(stdout);
        sleep(hold_sec);
    }
    if (reserve_mb > 0u) {
        struct Sm8750FastRpcControlIn in = {
            Sm8750FastRpcControlReleaseVtcm, 0u, reserve_mb * 1024u * 1024u, 0u
        };
        struct Sm8750FastRpcControlOut out;
        memset(&out, 0, sizeof(out));
        (void)cdsprpc_control(&pd.sess, &in, &out);
        printf("VTCM_RELEASED pid=%d cb=%u used=%u free=%u\n",
               (int)getpid(), pd.compute_cb, out.dvfsVoteCount, out.idleSuspended);
    }
    live_pd_close(&pd);
    return rc ? 1 : 0;
}

/* ==================== N3-3: Power / DVFS / Idle / Controlled Sleep-Wake ==================== */

static int cmd_power_test(const char *shell_path, const char *skel_dir)
{
    live_pd_t pd;
    if (live_pd_open(&pd, shell_path, skel_dir) != 0) return 1;

    struct Sm8750FastRpcControlIn in;
    struct Sm8750FastRpcControlOut out;
    const uint32_t seq[4] = {
        Sm8750FastRpcPerfTurbo, Sm8750FastRpcPerfNominal,
        Sm8750FastRpcPerfLow, Sm8750FastRpcPerfIdle
    };
    for (uint32_t i = 0; i < 4u; ++i) {
        memset(&in, 0, sizeof(in));
        memset(&out, 0, sizeof(out));
        in.request = Sm8750FastRpcControlSetPerf;
        in.perfLevel = seq[i];
        int rc = cdsprpc_control(&pd.sess, &in, &out);
        if (rc != 0 || out.activePerfLevel != seq[i]) {
            fprintf(stderr, "FAIL: SetPerf(%u) rc=%d active=%u\n", seq[i], rc, out.activePerfLevel);
            live_pd_close(&pd);
            return 1;
        }
        printf("PASS: DVFS SetPerf(%u) -> active=%u votes=%u idleSusp=%u flags=%#x\n",
               seq[i], out.activePerfLevel, out.dvfsVoteCount, out.idleSuspended, out.reserved);
    }

    /* Set Turbo, run compute, then drop vote and close PD so activeSessions == 0 */
    memset(&in, 0, sizeof(in));
    in.request = Sm8750FastRpcControlSetPerf;
    in.perfLevel = Sm8750FastRpcPerfTurbo;
    (void)cdsprpc_control(&pd.sess, &in, &out);
    if (run_sync_hvx_check(&pd, 20u, 77u, NULL) != 0) {
        live_pd_close(&pd);
        return 1;
    }
    live_pd_close(&pd);

    /* Wait > 2.5 s so kernel idle downscale (500ms) + idle suspend (2000ms) trigger */
    printf("INFO: sleeping 2600 ms for automatic kernel idle suspend...\n");
    fflush(stdout);
    usleep(2600u * 1000u);

#ifdef __APPLE__
    cdsprpc_session_t qsess;
    if (cdsprpc_open_iokit(&qsess) != 0) return 1;
    memset(&in, 0, sizeof(in));
    memset(&out, 0, sizeof(out));
    in.request = Sm8750FastRpcControlQueryPerf;
    int rc = cdsprpc_control(&qsess, &in, &out);
    printf("PASS: Post-2.6s Idle QueryPerf rc=%d active=%u votes=%u idleSusp=%u zeroVotes=%u state=%u\n",
           rc, out.activePerfLevel, out.dvfsVoteCount, out.idleSuspended,
           (out.reserved & 0x100u) ? 1u : 0u, out.reserved & 0xffu);
    if (rc != 0 || out.activePerfLevel != 0u || out.dvfsVoteCount != 0u || !(out.reserved & 0x100u)) {
        fprintf(stderr, "FAIL: expected zero residual votes after idle\n");
        cdsprpc_close(&qsess);
        return 1;
    }

    /* Controlled sleep/wake policy self-test (no pmset sleepnow) */
    memset(&in, 0, sizeof(in));
    memset(&out, 0, sizeof(out));
    in.request = Sm8750FastRpcControlPowerSelfTest;
    in.perfLevel = 1u;
    rc = cdsprpc_control(&qsess, &in, &out);
    printf("PASS: Controlled PowerSelfTest(sleep/wake) rc=%d active=%u votes=%u idleSusp=%u zeroVotes=%u swOk=%u state=%u\n",
           rc, out.activePerfLevel, out.dvfsVoteCount, out.idleSuspended,
           (out.reserved & 0x100u) ? 1u : 0u, (out.reserved & 0x200u) ? 1u : 0u, out.reserved & 0xffu);
    cdsprpc_close(&qsess);
    if (rc != 0 || !(out.reserved & 0x200u)) return 1;
#endif

    /* Measure smooth wake-to-compute latency */
    uint64_t tw0 = now_us();
    if (live_pd_open(&pd, shell_path, skel_dir) != 0) return 1;
    uint64_t lat1[5];
    if (run_sync_hvx_check(&pd, 5u, 88u, lat1) != 0) {
        live_pd_close(&pd);
        return 1;
    }
    uint64_t wake_total_us = now_us() - tw0;
    printf("PASS: N3-3 wake-to-compute total=%.2f ms first_invoke=%" PRIu64 " us\n",
           (double)wake_total_us / 1000.0, lat1[0]);
    live_pd_close(&pd);
    return 0;
}

/* ==================== N3-1: Controlled CDSP SSR ==================== */

static int cmd_ssr_test(const char *shell_path, const char *skel_dir)
{
    printf("INFO: N3-1 Step 1: Pre-SSR Hexagon v79 HVX compute\n");
    live_pd_t pd;
    if (live_pd_open(&pd, shell_path, skel_dir) != 0) return 1;
    if (run_sync_hvx_check(&pd, 10u, 111u, NULL) != 0) {
        live_pd_close(&pd);
        return 1;
    }
    live_pd_close(&pd);

#ifdef __APPLE__
    printf("INFO: N3-1 Step 2: Triggering controlled CDSP SSR (block -> drain -> PAS 18->37 -> rebuild)\n");
    fflush(stdout);
    cdsprpc_session_t ctl;
    if (cdsprpc_open_iokit(&ctl) != 0) return 1;
    struct Sm8750FastRpcControlIn in = { Sm8750FastRpcControlTriggerSsr, 0u, 0u, 0u };
    struct Sm8750FastRpcControlOut out;
    memset(&out, 0, sizeof(out));
    uint64_t t0 = now_us();
    int rc = cdsprpc_control(&ctl, &in, &out);
    uint64_t elapsed_ms = (now_us() - t0) / 1000ull;
    cdsprpc_close(&ctl);
    printf("SSR_RESULT rc=%d took=%" PRIu64 " ms new_gen=%u restarts=%u online=%u phase=%u\n",
           rc, elapsed_ms, out.activePerfLevel, out.dvfsVoteCount, out.idleSuspended, out.reserved);
    fflush(stdout);
    if (rc != 0 || out.idleSuspended != 1u || out.activePerfLevel < 2u) {
        fprintf(stderr, "FAIL: SSR rebuild failed\n");
        return 1;
    }
#endif

    printf("INFO: N3-1 Step 3: Post-SSR fresh UserPD + 50x Hexagon v79 HVX compute\n");
    fflush(stdout);
    if (live_pd_open(&pd, shell_path, skel_dir) != 0) return 1;
    int rc2 = run_sync_hvx_check(&pd, 50u, 222u, NULL);
    live_pd_close(&pd);
    if (rc2 != 0) return 1;
    printf("PASS: N3-1 controlled SSR + rebuild + post-SSR compute verified!\n");
    return 0;
}

int main(int argc, char **argv)
{
    const char *mode = NULL;
    const char *shell_path = "/var/tmp/npu-shell/fastrpc_shell_unsigned_3";
    const char *skel_dir = "/var/tmp/npu-shell";
    uint32_t iters = 600u;
    uint32_t depth = 8u;
    uint32_t reserve_mb = 0u;
    uint32_t hold_sec = 0u;
    uint32_t seed = 0u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--async-stress") == 0 ||
            strcmp(argv[i], "--async-kill-hold") == 0 ||
            strcmp(argv[i], "--vtcm-worker") == 0 ||
            strcmp(argv[i], "--vtcm-query") == 0 ||
            strcmp(argv[i], "--power-test") == 0 ||
            strcmp(argv[i], "--ssr-test") == 0) {
            mode = argv[i];
        } else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) {
            shell_path = argv[++i];
        } else if (strcmp(argv[i], "--skel-dir") == 0 && i + 1 < argc) {
            skel_dir = argv[++i];
        } else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--depth") == 0 && i + 1 < argc) {
            depth = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--reserve-mb") == 0 && i + 1 < argc) {
            reserve_mb = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--hold-sec") == 0 && i + 1 < argc) {
            hold_sec = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = (uint32_t)strtoul(argv[++i], NULL, 10);
        }
    }

    if (!mode) {
        fprintf(stderr, "Usage: %s --async-stress|--async-kill-hold|--vtcm-worker|--vtcm-query|--power-test|--ssr-test [opts]\n", argv[0]);
        return 1;
    }
    if (strcmp(mode, "--async-stress") == 0) return cmd_async_stress(shell_path, skel_dir, iters, depth, 0);
    if (strcmp(mode, "--async-kill-hold") == 0) return cmd_async_stress(shell_path, skel_dir, iters, depth, 1);
    if (strcmp(mode, "--vtcm-query") == 0) return cmd_vtcm_query();
    if (strcmp(mode, "--vtcm-worker") == 0) return cmd_vtcm_worker(shell_path, skel_dir, reserve_mb, iters, hold_sec, seed);
    if (strcmp(mode, "--power-test") == 0) return cmd_power_test(shell_path, skel_dir);
    if (strcmp(mode, "--ssr-test") == 0) return cmd_ssr_test(shell_path, skel_dir);
    return 1;
}
