/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * erhai-npu-ctl: Client CLI & end-to-end verification suite for erhai-npud
 * (cold/hot latency, IOSurface zero-copy vision/GEMV, multi-client concurrency,
 * kill -9 disconnect recovery, and real GGUF 1B/3B inference loop) (N4-2).
 */
#ifndef __APPLE__
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurface.h>
#endif

#include "erhai_gguf.h"
#include "erhai_llm_abi.h"
#include "erhai_llm_ref.h"
#include "erhai_ml_abi.h"
#include "erhai_ml_ref.h"
#include "erhai_npud_proto.h"

static uint64_t ctl_now_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static uint32_t ctl_rng(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}

static void ctl_fill_i8(int8_t *buf, size_t n, uint32_t seed) {
    uint32_t st = seed;
    for (size_t i = 0; i < n; ++i) {
        buf[i] = (int8_t)((int32_t)(ctl_rng(&st) % 129u) - 64);
    }
}

static void ctl_fill_bias(int32_t *buf, size_t n, uint32_t seed) {
    uint32_t st = seed;
    for (size_t i = 0; i < n; ++i) {
        buf[i] = (int32_t)(ctl_rng(&st) % 2049u) - 1024;
    }
}

static int ctl_acc_ok(erhai_llm_accuracy_t a, double min_cos) {
    return a.nonfinite_count == 0u && isfinite(a.cosine_sim) && a.cosine_sim >= min_cos;
}

/* ---- 1. Status & Cold/Hot Startup Latency ---- */
static int cmd_status(const char *sock) {
    int fd = erhai_npud_connect(sock);
    if (fd < 0) {
        fprintf(stderr, "connect(%s) failed: %s\n", sock, strerror(errno));
        return -1;
    }

    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_STATUS, 1u, NULL, 0u) != 0 ||
        erhai_npud_recv_resp(fd, &rh, &pl) != 0 || rh.status != 0 ||
        rh.payload_len != sizeof(erhai_npud_status_t)) {
        fprintf(stderr, "STATUS failed (status=%d)\n", rh.status);
        free(pl);
        close(fd);
        return -1;
    }
    erhai_npud_status_t st;
    memcpy(&st, pl, sizeof(st));
    free(pl);

    /* Measure 10 hot PINGs over a fresh connection to compare vs cold UserPD boot. */
    uint64_t hot_sum = 0u, hot_min = ~0ull, hot_max = 0u;
    for (uint32_t i = 0; i < 10u; ++i) {
        uint64_t t0 = ctl_now_us();
        int pfd = erhai_npud_connect(sock);
        if (pfd < 0) { close(fd); return -1; }
        uint8_t *ppl = NULL;
        erhai_npud_resp_hdr_t prh;
        int ok = (erhai_npud_send_req(pfd, ERHAI_NPUD_OP_PING, 100u + i, NULL, 0u) == 0 &&
                  erhai_npud_recv_resp(pfd, &prh, &ppl) == 0 && prh.status == 0);
        free(ppl);
        close(pfd);
        if (!ok) { close(fd); return -1; }
        uint64_t dt = ctl_now_us() - t0;
        hot_sum += dt;
        if (dt < hot_min) hot_min = dt;
        if (dt > hot_max) hot_max = dt;
    }
    close(fd);

    double hot_avg_us = (double)hot_sum / 10.0;
    double speedup = (hot_avg_us > 0.0 && st.userpd_boot_us > 0u)
                         ? ((double)st.userpd_boot_us / hot_avg_us) : 0.0;

    printf("=== [STATUS] erhai-npud (%s) ===\n", sock);
    printf("  mode=%s online=%u userpd_client=0x%x cb=%u llm=%u ml=%u vtcm=%u B est_mhz=%.1f\n",
           st.mock_mode ? "mock" : "live-cdsp", st.cdsp_online, st.userpd_client_id,
           st.compute_cb, st.llm_loaded, st.ml_loaded, st.vtcm_bytes, st.est_mhz);
    printf("  power: boost=%u perf=%u idle_downclocks=%llu | clients=%u mappings=%u reqs=%llu fail=%llu disc=%llu\n",
           st.boost_active, st.perf_level, (unsigned long long)st.idle_downclock_count,
           st.active_clients, st.active_mappings,
           (unsigned long long)st.total_requests, (unsigned long long)st.failed_requests,
           (unsigned long long)st.client_disconnects);
    printf("  latency: cold_userpd_boot=%.2f ms | hot_connect+ping avg=%.1f us (min=%llu max=%llu us) -> %.1fx faster\n",
           (double)st.userpd_boot_us / 1000.0, hot_avg_us,
           (unsigned long long)hot_min, (unsigned long long)hot_max, speedup);
    return 0;
}

/* ---- 2. Vision Operators via Daemon ---- */
static int run_vision_gemm(int fd, uint32_t req_id, uint32_t M, uint32_t N, uint32_t K, int quiet) {
    size_t a_sz = (size_t)M * K;
    size_t b_sz = (size_t)N * K;
    size_t c_sz = (size_t)M * N * sizeof(int32_t);
    size_t total = sizeof(erhai_npud_vision_req_t) + a_sz + b_sz;
    uint8_t *buf = (uint8_t *)malloc(total);
    int32_t *ref = (int32_t *)malloc(c_sz);
    if (!buf || !ref) { free(buf); free(ref); return -1; }

    erhai_npud_vision_req_t req;
    memset(&req, 0, sizeof(req));
    req.ml_method = ERHAI_ML_METHOD_GEMM_I8_I32;
    req.in0_len = (uint32_t)a_sz;
    req.in1_len = (uint32_t)b_sz;
    req.out_len = (uint32_t)c_sz;
    req.params.gemm.M = M;
    req.params.gemm.N = N;
    req.params.gemm.K = K;
    req.params.gemm.num_threads = 4u;
    memcpy(buf, &req, sizeof(req));
    int8_t *A = (int8_t *)(buf + sizeof(req));
    int8_t *B = (int8_t *)(buf + sizeof(req) + a_sz);
    ctl_fill_i8(A, a_sz, 0x1111u + req_id);
    ctl_fill_i8(B, b_sz, 0x2222u + req_id);

    erhai_ml_ref_gemm_i8_i32_scalar(A, B, ref, M, N, K);

    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    int rc = -1;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_VISION_OP, req_id, buf, (uint32_t)total) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
        rh.payload_len == sizeof(erhai_npud_vision_resp_t) + c_sz) {
        erhai_npud_vision_resp_t vr;
        memcpy(&vr, pl, sizeof(vr));
        const int32_t *got = (const int32_t *)(pl + sizeof(vr));
        int32_t max_err = 0;
        for (size_t i = 0; i < (size_t)M * N; ++i) {
            int32_t e = abs(got[i] - ref[i]);
            if (e > max_err) max_err = e;
        }
        if (!quiet) {
            printf("  [VISION] gemm_i8_%ux%ux%u: wall=%llu us dsp=%.1f us hvx=%u max_err=%d\n",
                   M, N, K, (unsigned long long)vr.wall_us,
                   (double)vr.stats.dsp_hw_ticks / 19.2, vr.stats.used_hvx, max_err);
        }
        rc = (max_err == 0) ? 0 : -1;
    } else {
        fprintf(stderr, "FAIL: gemm_i8 RPC failed status=%d\n", rh.status);
    }
    free(pl);
    free(ref);
    free(buf);
    return rc;
}

static int run_vision_dw3x3(int fd, uint32_t req_id, uint32_t H, uint32_t W, uint32_t C, int quiet) {
    size_t in_sz = (size_t)H * W * C;
    size_t w_sz = (size_t)9u * C;
    size_t b_sz = (size_t)C * sizeof(int32_t);
    size_t total = sizeof(erhai_npud_vision_req_t) + in_sz + w_sz + b_sz;
    uint8_t *buf = (uint8_t *)malloc(total);
    int8_t *ref = (int8_t *)malloc(in_sz);
    if (!buf || !ref) { free(buf); free(ref); return -1; }

    erhai_npud_vision_req_t req;
    memset(&req, 0, sizeof(req));
    req.ml_method = ERHAI_ML_METHOD_CONV2D_DW3X3_I8;
    req.in0_len = (uint32_t)in_sz;
    req.in1_len = (uint32_t)w_sz;
    req.in2_len = (uint32_t)b_sz;
    req.out_len = (uint32_t)in_sz;
    req.params.dw3x3.H = H;
    req.params.dw3x3.W = W;
    req.params.dw3x3.C = C;
    req.params.dw3x3.mult = 113;
    req.params.dw3x3.shift = 12u;
    req.params.dw3x3.out_min = -128;
    req.params.dw3x3.out_max = 127;
    req.params.dw3x3.num_threads = 4u;
    memcpy(buf, &req, sizeof(req));
    int8_t *in_p = (int8_t *)(buf + sizeof(req));
    int8_t *w_p = (int8_t *)(buf + sizeof(req) + in_sz);
    int32_t *b_p = (int32_t *)(buf + sizeof(req) + in_sz + w_sz);
    ctl_fill_i8(in_p, in_sz, 0x3333u + req_id);
    ctl_fill_i8(w_p, w_sz, 0x4444u + req_id);
    ctl_fill_bias(b_p, C, 0x5555u + req_id);

    erhai_ml_ref_conv2d_dw3x3_i8_scalar(in_p, w_p, b_p, ref, &req.params.dw3x3);

    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    int rc = -1;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_VISION_OP, req_id, buf, (uint32_t)total) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
        rh.payload_len == sizeof(erhai_npud_vision_resp_t) + in_sz) {
        erhai_npud_vision_resp_t vr;
        memcpy(&vr, pl, sizeof(vr));
        const int8_t *got = (const int8_t *)(pl + sizeof(vr));
        int32_t max_err = 0;
        for (size_t i = 0; i < in_sz; ++i) {
            int32_t e = abs((int32_t)got[i] - (int32_t)ref[i]);
            if (e > max_err) max_err = e;
        }
        if (!quiet) {
            printf("  [VISION] dw3x3_%ux%ux%u: wall=%llu us dsp=%.1f us hvx=%u max_err=%d\n",
                   H, W, C, (unsigned long long)vr.wall_us,
                   (double)vr.stats.dsp_hw_ticks / 19.2, vr.stats.used_hvx, max_err);
        }
        rc = (max_err == 0) ? 0 : -1;
    } else {
        fprintf(stderr, "FAIL: dw3x3 RPC failed status=%d\n", rh.status);
    }
    free(pl);
    free(ref);
    free(buf);
    return rc;
}

static int cmd_vision(const char *sock) {
    printf("\n=== [VISION] erhai-npud ML/Vision Ops ===\n");
    int fd = erhai_npud_connect(sock);
    if (fd < 0) return -1;
    int rc = 0;
    if (run_vision_gemm(fd, 10u, 64u, 64u, 128u, 0) != 0) rc = -1;
    if (run_vision_dw3x3(fd, 11u, 56u, 56u, 64u, 0) != 0) rc = -1;
    close(fd);
    return rc;
}

/* ---- 3. macOS IOSurface Zero-Copy Verification ---- */
#ifdef __APPLE__
static IOSurfaceRef create_global_iosurface(size_t bytes) {
    size_t aligned = (bytes + 4095u) & ~(size_t)4095u;
    if (aligned == 0u) aligned = 4096u;
    int64_t width = (int64_t)aligned;
    int64_t height = 1;
    int64_t bpe = 1;
    int64_t bpr = width;
    int64_t alloc_sz = (int64_t)aligned;

    CFMutableDictionaryRef props = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!props) return NULL;

    CFNumberRef n_w = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &width);
    CFNumberRef n_h = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &height);
    CFNumberRef n_bpe = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &bpe);
    CFNumberRef n_bpr = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &bpr);
    CFNumberRef n_sz = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &alloc_sz);

    CFDictionarySetValue(props, kIOSurfaceWidth, n_w);
    CFDictionarySetValue(props, kIOSurfaceHeight, n_h);
    CFDictionarySetValue(props, kIOSurfaceBytesPerElement, n_bpe);
    CFDictionarySetValue(props, kIOSurfaceBytesPerRow, n_bpr);
    CFStringRef k_global = CFStringCreateWithCString(
        kCFAllocatorDefault, "IOSurfaceIsGlobal", kCFStringEncodingUTF8);
    CFDictionarySetValue(props, kIOSurfaceAllocSize, n_sz);
    CFDictionarySetValue(props, k_global, kCFBooleanTrue);

    IOSurfaceRef surf = IOSurfaceCreate(props);
    CFRelease(k_global);
    CFRelease(n_w);
    CFRelease(n_h);
    CFRelease(n_bpe);
    CFRelease(n_bpr);
    CFRelease(n_sz);
    CFRelease(props);
    return surf;
}

static int cmd_iosurface(const char *sock) {
    printf("\n=== [IOSURFACE] Zero-Copy Global IOSurfaceID -> CDSP Bit-Exact Verification ===\n");
    int fd = erhai_npud_connect(sock);
    if (fd < 0) {
        fprintf(stderr, "connect(%s) failed: %s\n", sock, strerror(errno));
        return -1;
    }

    int fail = 0;

    /* Case A: MobileNetV2 dw3x3 56x56x64 with IOSurface input + IOSurface output */
    {
        const uint32_t H = 56u, W = 56u, C = 64u;
        size_t in_sz = (size_t)H * W * C;
        size_t w_sz = (size_t)9u * C;
        size_t b_sz = (size_t)C * sizeof(int32_t);
        IOSurfaceRef s_in = create_global_iosurface(in_sz);
        IOSurfaceRef s_out = create_global_iosurface(in_sz);
        int8_t *w_buf = (int8_t *)malloc(w_sz);
        int32_t *b_buf = (int32_t *)malloc(b_sz);
        int8_t *ref = (int8_t *)malloc(in_sz);
        if (!s_in || !s_out || !w_buf || !b_buf || !ref) {
            fprintf(stderr, "FAIL: IOSurface allocation failed for dw3x3\n");
            fail = 1;
        } else {
            IOSurfaceLock(s_in, 0, NULL);
            int8_t *in_p = (int8_t *)IOSurfaceGetBaseAddress(s_in);
            ctl_fill_i8(in_p, in_sz, 0xa101u);
            ctl_fill_i8(w_buf, w_sz, 0xa102u);
            ctl_fill_bias(b_buf, C, 0xa103u);

            erhai_npud_iosurface_req_t req;
            memset(&req, 0, sizeof(req));
            req.ml_method = ERHAI_ML_METHOD_CONV2D_DW3X3_I8;
            req.in_surface_id = IOSurfaceGetID(s_in);
            req.weight_surface_id = 0u;
            req.out_surface_id = IOSurfaceGetID(s_out);
            req.in_len = (uint32_t)in_sz;
            req.weight_len = (uint32_t)w_sz;
            req.bias_len = (uint32_t)b_sz;
            req.out_len = (uint32_t)in_sz;
            req.params.dw3x3.H = H;
            req.params.dw3x3.W = W;
            req.params.dw3x3.C = C;
            req.params.dw3x3.mult = 113;
            req.params.dw3x3.shift = 12u;
            req.params.dw3x3.out_min = -128;
            req.params.dw3x3.out_max = 127;
            req.params.dw3x3.num_threads = 4u;

            erhai_ml_ref_conv2d_dw3x3_i8_scalar(in_p, w_buf, b_buf, ref, &req.params.dw3x3);
            IOSurfaceUnlock(s_in, 0, NULL);

            size_t pl_sz = sizeof(req) + w_sz + b_sz;
            uint8_t *pl = (uint8_t *)malloc(pl_sz);
            memcpy(pl, &req, sizeof(req));
            memcpy(pl + sizeof(req), w_buf, w_sz);
            memcpy(pl + sizeof(req) + w_sz, b_buf, b_sz);

            erhai_npud_resp_hdr_t rh;
            uint8_t *rpl = NULL;
            if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_IOSURFACE_OP, 201u, pl, (uint32_t)pl_sz) == 0 &&
                erhai_npud_recv_resp(fd, &rh, &rpl) == 0 && rh.status == 0 &&
                rh.payload_len == sizeof(erhai_npud_iosurface_resp_t)) {
                erhai_npud_iosurface_resp_t ir;
                memcpy(&ir, rpl, sizeof(ir));
                IOSurfaceLock(s_out, kIOSurfaceLockReadOnly, NULL);
                const int8_t *got = (const int8_t *)IOSurfaceGetBaseAddress(s_out);
                int32_t max_err = 0;
                for (size_t i = 0; i < in_sz; ++i) {
                    int32_t e = abs((int32_t)got[i] - (int32_t)ref[i]);
                    if (e > max_err) max_err = e;
                }
                IOSurfaceUnlock(s_out, kIOSurfaceLockReadOnly, NULL);
                printf("  [IOSURFACE] dw3x3_%ux%ux%u (in_id=%u out_id=%u): zc=%u wall=%llu us dsp=%.1f us hvx=%u max_err=%d\n",
                       H, W, C, req.in_surface_id, req.out_surface_id,
                       ir.zero_copy_mapped, (unsigned long long)ir.wall_us,
                       (double)ir.stats.dsp_hw_ticks / 19.2, ir.stats.used_hvx, max_err);
                if (max_err != 0 || ir.zero_copy_mapped != 1u) fail = 1;
            } else {
                fprintf(stderr, "FAIL: IOSurface dw3x3 RPC failed status=%d\n", rh.status);
                fail = 1;
            }
            free(rpl);
            free(pl);
        }
        if (s_in) CFRelease(s_in);
        if (s_out) CFRelease(s_out);
        free(w_buf);
        free(b_buf);
        free(ref);
    }

    /* Case B: 3-Surface zero-copy gemm_i8 (A, B_T, C all IOSurfaces) */
    {
        const uint32_t M = 128u, N = 128u, K = 256u;
        size_t a_sz = (size_t)M * K;
        size_t b_sz = (size_t)N * K;
        size_t c_sz = (size_t)M * N * sizeof(int32_t);
        IOSurfaceRef s_a = create_global_iosurface(a_sz);
        IOSurfaceRef s_b = create_global_iosurface(b_sz);
        IOSurfaceRef s_c = create_global_iosurface(c_sz);
        int32_t *ref = (int32_t *)malloc(c_sz);
        if (!s_a || !s_b || !s_c || !ref) {
            fail = 1;
        } else {
            IOSurfaceLock(s_a, 0, NULL);
            IOSurfaceLock(s_b, 0, NULL);
            int8_t *pa = (int8_t *)IOSurfaceGetBaseAddress(s_a);
            int8_t *pb = (int8_t *)IOSurfaceGetBaseAddress(s_b);
            ctl_fill_i8(pa, a_sz, 0xb201u);
            ctl_fill_i8(pb, b_sz, 0xb202u);
            erhai_ml_ref_gemm_i8_i32_scalar(pa, pb, ref, M, N, K);
            IOSurfaceUnlock(s_a, 0, NULL);
            IOSurfaceUnlock(s_b, 0, NULL);

            erhai_npud_iosurface_req_t req;
            memset(&req, 0, sizeof(req));
            req.ml_method = ERHAI_ML_METHOD_GEMM_I8_I32;
            req.in_surface_id = IOSurfaceGetID(s_a);
            req.weight_surface_id = IOSurfaceGetID(s_b);
            req.out_surface_id = IOSurfaceGetID(s_c);
            req.in_len = (uint32_t)a_sz;
            req.weight_len = (uint32_t)b_sz;
            req.out_len = (uint32_t)c_sz;
            req.params.gemm.M = M;
            req.params.gemm.N = N;
            req.params.gemm.K = K;
            req.params.gemm.num_threads = 4u;

            erhai_npud_resp_hdr_t rh;
            uint8_t *rpl = NULL;
            if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_IOSURFACE_OP, 202u, &req, (uint32_t)sizeof(req)) == 0 &&
                erhai_npud_recv_resp(fd, &rh, &rpl) == 0 && rh.status == 0 &&
                rh.payload_len == sizeof(erhai_npud_iosurface_resp_t)) {
                erhai_npud_iosurface_resp_t ir;
                memcpy(&ir, rpl, sizeof(ir));
                IOSurfaceLock(s_c, kIOSurfaceLockReadOnly, NULL);
                const int32_t *got = (const int32_t *)IOSurfaceGetBaseAddress(s_c);
                int32_t max_err = 0;
                for (size_t i = 0; i < (size_t)M * N; ++i) {
                    int32_t e = abs(got[i] - ref[i]);
                    if (e > max_err) max_err = e;
                }
                IOSurfaceUnlock(s_c, kIOSurfaceLockReadOnly, NULL);
                printf("  [IOSURFACE] gemm_i8_%ux%ux%u (a=%u b=%u c=%u): zc=%u wall=%llu us dsp=%.1f us hvx=%u max_err=%d\n",
                       M, N, K, req.in_surface_id, req.weight_surface_id, req.out_surface_id,
                       ir.zero_copy_mapped, (unsigned long long)ir.wall_us,
                       (double)ir.stats.dsp_hw_ticks / 19.2, ir.stats.used_hvx, max_err);
                if (max_err != 0 || ir.zero_copy_mapped != 1u) fail = 1;
            } else {
                fprintf(stderr, "FAIL: IOSurface gemm_i8 RPC failed status=%d\n", rh.status);
                fail = 1;
            }
            free(rpl);
        }
        if (s_a) CFRelease(s_a);
        if (s_b) CFRelease(s_b);
        if (s_c) CFRelease(s_c);
        free(ref);
    }

    /* Case C: 3-Surface zero-copy gemv_i8 (4 MiB weights in IOSurface) */
    {
        const uint32_t N = 2048u, K = 2048u;
        size_t x_sz = (size_t)K;
        size_t w_sz = (size_t)N * K;
        size_t y_sz = (size_t)N * sizeof(int32_t);
        IOSurfaceRef s_x = create_global_iosurface(x_sz);
        IOSurfaceRef s_w = create_global_iosurface(w_sz);
        IOSurfaceRef s_y = create_global_iosurface(y_sz);
        int32_t *ref = (int32_t *)malloc(y_sz);
        if (!s_x || !s_w || !s_y || !ref) {
            fail = 1;
        } else {
            IOSurfaceLock(s_x, 0, NULL);
            IOSurfaceLock(s_w, 0, NULL);
            int8_t *px = (int8_t *)IOSurfaceGetBaseAddress(s_x);
            int8_t *pw = (int8_t *)IOSurfaceGetBaseAddress(s_w);
            ctl_fill_i8(px, x_sz, 0xc301u);
            ctl_fill_i8(pw, w_sz, 0xc302u);
            erhai_ml_ref_gemv_i8_i32_scalar(px, pw, ref, N, K);
            IOSurfaceUnlock(s_x, 0, NULL);
            IOSurfaceUnlock(s_w, 0, NULL);

            erhai_npud_iosurface_req_t req;
            memset(&req, 0, sizeof(req));
            req.ml_method = ERHAI_ML_METHOD_GEMV_I8_I32;
            req.in_surface_id = IOSurfaceGetID(s_x);
            req.weight_surface_id = IOSurfaceGetID(s_w);
            req.out_surface_id = IOSurfaceGetID(s_y);
            req.in_len = (uint32_t)x_sz;
            req.weight_len = (uint32_t)w_sz;
            req.out_len = (uint32_t)y_sz;
            req.params.gemm.M = 1u;
            req.params.gemm.N = N;
            req.params.gemm.K = K;
            req.params.gemm.num_threads = 4u;

            erhai_npud_resp_hdr_t rh;
            uint8_t *rpl = NULL;
            if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_IOSURFACE_OP, 203u, &req, (uint32_t)sizeof(req)) == 0 &&
                erhai_npud_recv_resp(fd, &rh, &rpl) == 0 && rh.status == 0 &&
                rh.payload_len == sizeof(erhai_npud_iosurface_resp_t)) {
                erhai_npud_iosurface_resp_t ir;
                memcpy(&ir, rpl, sizeof(ir));
                IOSurfaceLock(s_y, kIOSurfaceLockReadOnly, NULL);
                const int32_t *got = (const int32_t *)IOSurfaceGetBaseAddress(s_y);
                int32_t max_err = 0;
                for (size_t i = 0; i < N; ++i) {
                    int32_t e = abs(got[i] - ref[i]);
                    if (e > max_err) max_err = e;
                }
                IOSurfaceUnlock(s_y, kIOSurfaceLockReadOnly, NULL);
                printf("  [IOSURFACE] gemv_i8_%ux%u (4.0 MiB W, x=%u w=%u y=%u): zc=%u wall=%llu us dsp=%.1f us hvx=%u max_err=%d\n",
                       N, K, req.in_surface_id, req.weight_surface_id, req.out_surface_id,
                       ir.zero_copy_mapped, (unsigned long long)ir.wall_us,
                       (double)ir.stats.dsp_hw_ticks / 19.2, ir.stats.used_hvx, max_err);
                if (max_err != 0 || ir.zero_copy_mapped != 1u) fail = 1;
            } else {
                fprintf(stderr, "FAIL: IOSurface gemv_i8 RPC failed status=%d\n", rh.status);
                fail = 1;
            }
            free(rpl);
        }
        if (s_x) CFRelease(s_x);
        if (s_w) CFRelease(s_w);
        if (s_y) CFRelease(s_y);
        free(ref);
    }

    close(fd);
    return fail ? -1 : 0;
}
#else
static int cmd_iosurface(const char *sock) {
    (void)sock;
    printf("\n=== [IOSURFACE] skipped on non-Apple host ===\n");
    return 0;
}
#endif

/* ---- 4. Multi-Client Concurrency Stress ---- */
typedef struct {
    const char *sock;
    uint32_t    tid;
    uint32_t    iters;
    int         rc;
} conc_arg_t;

static int run_llm_gemv_q4_small(int fd, uint32_t req_id, uint32_t N, uint32_t K) {
    size_t w_sz = (size_t)N * erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_0);
    size_t x_sz = (size_t)K * sizeof(float);
    size_t total = sizeof(erhai_npud_llm_gemv_req_t) + w_sz + x_sz;
    uint8_t *buf = (uint8_t *)malloc(total);
    uint8_t *w_planar = (uint8_t *)malloc(w_sz);
    float *y_ref = (float *)malloc((size_t)N * sizeof(float));
    if (!buf || !w_planar || !y_ref) { free(buf); free(w_planar); free(y_ref); return -1; }

    uint32_t seed = 0x7700u + req_id;
    erhai_llm_fill_q4_0_matrix(w_planar, N, K, &seed, 0.02f);
    float *x = (float *)(buf + sizeof(erhai_npud_llm_gemv_req_t) + w_sz);
    for (uint32_t i = 0; i < K; ++i) x[i] = erhai_llm_rand_f32(&seed, 0.5f);

    uint32_t layout = erhai_llm_can_v128_4row(N, K) ? ERHAI_LAYOUT_V128_4ROW : ERHAI_LAYOUT_PLANAR;
    uint8_t *w_dst = buf + sizeof(erhai_npud_llm_gemv_req_t);
    if (layout == ERHAI_LAYOUT_V128_4ROW) {
        erhai_llm_repack_q4_0_planar_to_v128(w_planar, w_dst, N, K);
    } else {
        memcpy(w_dst, w_planar, w_sz);
    }
    erhai_llm_ref_gemv_q4_0(w_planar, x, y_ref, N, K);

    erhai_npud_llm_gemv_req_t req;
    memset(&req, 0, sizeof(req));
    req.cfg.K = K;
    req.cfg.N = N;
    req.cfg.quant_type = ERHAI_QUANT_Q4_0;
    req.cfg.weight_layout = layout;
    req.cfg.n_threads = 4u;
    req.cfg.use_vtcm = 1u;
    req.cfg.iters_inside_dsp = 1u;
    req.w_len = (uint32_t)w_sz;
    req.x_len = (uint32_t)x_sz;
    memcpy(buf, &req, sizeof(req));

    erhai_npud_resp_hdr_t rh;
    memset(&rh, 0, sizeof(rh));
    uint8_t *pl = NULL;
    int rc = -1;
    int sr = erhai_npud_send_req(fd, ERHAI_NPUD_OP_LLM_GEMV, req_id, buf, (uint32_t)total);
    int rr = (sr == 0) ? erhai_npud_recv_resp(fd, &rh, &pl) : -1;
    if (sr == 0 && rr == 0 && rh.status == 0 &&
        rh.payload_len == sizeof(erhai_npud_llm_gemv_resp_t) + (size_t)N * sizeof(float)) {
        const float *got = (const float *)(pl + sizeof(erhai_npud_llm_gemv_resp_t));
        erhai_llm_accuracy_t acc = erhai_llm_compare_f32(y_ref, got, N);
        if (ctl_acc_ok(acc, 0.9999)) {
            rc = 0;
        } else {
            fprintf(stderr, "  [LLM_GEMV rid=%u] acc fail: cos=%.6f rmse=%.2e nonfinite=%u\n",
                    req_id, acc.cosine_sim, acc.rmse, acc.nonfinite_count);
            for (uint32_t k = 0, shown = 0; k < N && shown < 4u; ++k) {
                if (fabsf(got[k] - y_ref[k]) > 1.0f) {
                    uint32_t u = 0;
                    memcpy(&u, &got[k], 4u);
                    fprintf(stderr, "    bad[%u]: ref=%.6f got=%.6e (0x%08x)\n", k, y_ref[k], got[k], u);
                    shown++;
                }
            }
        }
    } else {
        fprintf(stderr, "  [LLM_GEMV rid=%u] rpc fail: sr=%d rr=%d status=%d plen=%u\n",
                req_id, sr, rr, rh.status, rh.payload_len);
    }
    free(pl);
    free(y_ref);
    free(w_planar);
    free(buf);
    return rc;
}

static void *conc_worker(void *arg) {
    conc_arg_t *a = (conc_arg_t *)arg;
    a->rc = 0;
    int fd = erhai_npud_connect(a->sock);
    if (fd < 0) {
        fprintf(stderr, "  [CONC tid=%u] connect failed: %s\n", a->tid, strerror(errno));
        a->rc = -1;
        return NULL;
    }
    for (uint32_t i = 0; i < a->iters; ++i) {
        uint32_t rid = a->tid * 1000u + i;
        if ((i & 1u) == 0u) {
            if (run_vision_gemm(fd, rid, 32u, 32u, 128u, 1) != 0) {
                fprintf(stderr, "  [CONC tid=%u iter=%u] vision failed\n", a->tid, i);
                a->rc = -1;
                break;
            }
        } else {
            if (run_llm_gemv_q4_small(fd, rid, 256u, 2048u) != 0) {
                fprintf(stderr, "  [CONC tid=%u iter=%u] llm_gemv failed\n", a->tid, i);
                a->rc = -1;
                break;
            }
        }
    }
    close(fd);
    return NULL;
}

static int cmd_concurrency(const char *sock, uint32_t n_clients, uint32_t iters) {
    printf("\n=== [CONCURRENCY] %u clients x %u mixed Vision+LLM ops ===\n", n_clients, iters);
    if (n_clients == 0u || n_clients > 16u) n_clients = 4u;
    pthread_t thrs[16];
    conc_arg_t args[16];
    uint64_t t0 = ctl_now_us();
    for (uint32_t i = 0; i < n_clients; ++i) {
        args[i].sock = sock;
        args[i].tid = i + 1u;
        args[i].iters = iters;
        args[i].rc = -1;
        if (pthread_create(&thrs[i], NULL, conc_worker, &args[i]) != 0) return -1;
    }
    int fail = 0;
    for (uint32_t i = 0; i < n_clients; ++i) {
        pthread_join(thrs[i], NULL);
        if (args[i].rc != 0) fail = 1;
    }
    double ms = (double)(ctl_now_us() - t0) / 1000.0;
    printf("  [CONCURRENCY] %u total mixed ops in %.2f ms -> %s\n",
           n_clients * iters, ms, fail ? "FAIL" : "PASS");
    return fail ? -1 : 0;
}

/* ---- 5. Client kill -9 Disconnect & Leak Recovery Test ---- */
static int query_status_struct(const char *sock, erhai_npud_status_t *out) {
    int fd = erhai_npud_connect(sock);
    if (fd < 0) return -1;
    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    int rc = -1;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_STATUS, 900u, NULL, 0u) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
        rh.payload_len == sizeof(*out)) {
        memcpy(out, pl, sizeof(*out));
        rc = 0;
    }
    free(pl);
    close(fd);
    return rc;
}

static int cmd_kill_test(const char *sock) {
    printf("\n=== [KILL-9 RECOVERY] Client SIGKILL with active DMA model mappings ===\n");
    erhai_npud_status_t before;
    if (query_status_struct(sock, &before) != 0) return -1;

    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (pid == 0) {
        close(pfd[0]);
        int fd = erhai_npud_connect(sock);
        if (fd < 0) _exit(2);
        erhai_npud_llm_load_req_t lreq;
        memset(&lreq, 0, sizeof(lreq));
        lreq.attn_len = 8192u;
        lreq.ffn_len = 8192u;
        lreq.norms_len = 4096u;
        lreq.kv_bytes = 8192u;
        lreq.max_hidden_bytes = 4096u;
        size_t sz = sizeof(lreq) + lreq.attn_len + lreq.ffn_len + lreq.norms_len;
        uint8_t *buf = (uint8_t *)calloc(1u, sz);
        memcpy(buf, &lreq, sizeof(lreq));
        erhai_npud_resp_hdr_t rh;
        uint8_t *pl = NULL;
        if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_LLM_LOAD_MODEL, 901u, buf, (uint32_t)sz) != 0 ||
            erhai_npud_recv_resp(fd, &rh, &pl) != 0 || rh.status != 0) {
            _exit(3);
        }
        char ok = 'R';
        if (write(pfd[1], &ok, 1) != 1) _exit(4);
        /* Hold connection open until parent sends SIGKILL. */
        for (;;) {
            struct timespec ts = { 1, 0 }; /* 1 s wait for parent SIGKILL */
            nanosleep(&ts, NULL);
        }
    }
    close(pfd[1]);
    char sig_byte = 0;
    ssize_t rn = read(pfd[0], &sig_byte, 1);
    close(pfd[0]);
    if (rn != 1 || sig_byte != 'R') {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        fprintf(stderr, "FAIL: child did not reach mapped state\n");
        return -1;
    }

    erhai_npud_status_t during;
    if (query_status_struct(sock, &during) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }

    kill(pid, SIGKILL);
    int wstatus = 0;
    waitpid(pid, &wstatus, 0);

    erhai_npud_status_t after;
    memset(&after, 0, sizeof(after));
    int reclaimed = 0;
    for (int i = 0; i < 40; ++i) {
        struct timespec ts = { 0, 50000000L }; /* 50 ms poll for daemon cleanup */
        nanosleep(&ts, NULL);
        if (query_status_struct(sock, &after) == 0 &&
            after.active_mappings == before.active_mappings &&
            after.client_disconnects > before.client_disconnects) {
            reclaimed = 1;
            break;
        }
    }

    int post_ok = 0;
    int fd = erhai_npud_connect(sock);
    if (fd >= 0) {
        if (run_vision_gemm(fd, 902u, 32u, 32u, 128u, 1) == 0 &&
            run_llm_gemv_q4_small(fd, 903u, 256u, 2048u) == 0) {
            post_ok = 1;
        }
        close(fd);
    }

    printf("  [KILL-9] mappings: before=%u during=%u after=%u | disconnects: %llu -> %llu | post_ops=%s\n",
           before.active_mappings, during.active_mappings, after.active_mappings,
           (unsigned long long)before.client_disconnects, (unsigned long long)after.client_disconnects,
           post_ok ? "PASS" : "FAIL");
    return (during.active_mappings > before.active_mappings && reclaimed && post_ok) ? 0 : -1;
}

/* ---- 6. Spec-Compliant GGUF v3 Writer + Real File Load -> Daemon Inference ---- */
static void gguf_write_u32(FILE *fp, uint32_t v) { fwrite(&v, 4, 1, fp); }
static void gguf_write_u64(FILE *fp, uint64_t v) { fwrite(&v, 8, 1, fp); }
static void gguf_write_f32(FILE *fp, float v)    { fwrite(&v, 4, 1, fp); }
static void gguf_write_str(FILE *fp, const char *s) {
    uint64_t len = (uint64_t)strlen(s);
    gguf_write_u64(fp, len);
    fwrite(s, 1, (size_t)len, fp);
}
static void gguf_write_kv_u32(FILE *fp, const char *k, uint32_t v) {
    gguf_write_str(fp, k);
    gguf_write_u32(fp, ERHAI_GGUF_TYPE_UINT32);
    gguf_write_u32(fp, v);
}
static void gguf_write_kv_f32(FILE *fp, const char *k, float v) {
    gguf_write_str(fp, k);
    gguf_write_u32(fp, ERHAI_GGUF_TYPE_FLOAT32);
    gguf_write_f32(fp, v);
}
static void gguf_write_kv_str(FILE *fp, const char *k, const char *v) {
    gguf_write_str(fp, k);
    gguf_write_u32(fp, ERHAI_GGUF_TYPE_STRING);
    gguf_write_str(fp, v);
}

static void fill_ggml_q4_0_blocks(erhai_block_q4_0_t *dst, uint32_t rows, uint32_t cols,
                                  uint32_t *seed, float scale) {
    uint32_t nb = cols / ERHAI_QK4_0;
    for (uint32_t r = 0; r < rows; ++r) {
        for (uint32_t b = 0; b < nb; ++b) {
            erhai_block_q4_0_t *blk = &dst[(size_t)r * nb + b];
            uint32_t h = erhai_llm_xorshift32(seed);
            float sf = scale * (0.75f + 0.5f * (float)(h & 0xFFu) * (1.0f / 255.0f));
            blk->d = erhai_fp32_to_fp16(sf);
            for (uint32_t i = 0; i < 16u; i += 4u) {
                uint32_t w = erhai_llm_xorshift32(seed);
                blk->qs[i + 0u] = (uint8_t)(w & 0xFFu);
                blk->qs[i + 1u] = (uint8_t)((w >> 8) & 0xFFu);
                blk->qs[i + 2u] = (uint8_t)((w >> 16) & 0xFFu);
                blk->qs[i + 3u] = (uint8_t)((w >> 24) & 0xFFu);
            }
        }
    }
}

static void fill_ggml_q8_0_blocks(erhai_block_q8_0_t *dst, uint32_t rows, uint32_t cols,
                                  uint32_t *seed, float scale) {
    uint32_t nb = cols / ERHAI_QK8_0;
    for (uint32_t r = 0; r < rows; ++r) {
        for (uint32_t b = 0; b < nb; ++b) {
            erhai_block_q8_0_t *blk = &dst[(size_t)r * nb + b];
            uint32_t h = erhai_llm_xorshift32(seed);
            float sf = scale * (0.75f + 0.5f * (float)(h & 0xFFu) * (1.0f / 255.0f));
            blk->d = erhai_fp32_to_fp16(sf);
            for (uint32_t i = 0; i < 32u; i += 4u) {
                uint32_t w = erhai_llm_xorshift32(seed);
                blk->qs[i + 0u] = (int8_t)(w & 0xFFu);
                blk->qs[i + 1u] = (int8_t)((w >> 8) & 0xFFu);
                blk->qs[i + 2u] = (int8_t)((w >> 16) & 0xFFu);
                blk->qs[i + 3u] = (int8_t)((w >> 24) & 0xFFu);
            }
        }
    }
}

static int write_synth_gguf(const char *path, uint32_t dim, uint32_t hidden,
                            uint32_t n_layers, uint32_t n_heads, uint32_t n_kv,
                            uint32_t quant_type) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;

    uint32_t hd = dim / n_heads;
    uint32_t kv_dim = n_kv * hd;
    size_t row_dim = erhai_llm_row_bytes(dim, quant_type);
    size_t row_hid = erhai_llm_row_bytes(hidden, quant_type);

    struct {
        const char *name;
        uint32_t    n_dims;
        uint64_t    dims[2];
        uint32_t    ggml_type;
        size_t      bytes;
        uint64_t    offset;
    } tdefs[9] = {
        { "blk.0.attn_q.weight",      2u, { dim, dim },       quant_type, dim * row_dim, 0u },
        { "blk.0.attn_k.weight",      2u, { dim, kv_dim },    quant_type, kv_dim * row_dim, 0u },
        { "blk.0.attn_v.weight",      2u, { dim, kv_dim },    quant_type, kv_dim * row_dim, 0u },
        { "blk.0.attn_output.weight", 2u, { dim, dim },       quant_type, dim * row_dim, 0u },
        { "blk.0.ffn_gate.weight",    2u, { dim, hidden },    quant_type, hidden * row_dim, 0u },
        { "blk.0.ffn_up.weight",      2u, { dim, hidden },    quant_type, hidden * row_dim, 0u },
        { "blk.0.ffn_down.weight",    2u, { hidden, dim },    quant_type, dim * row_hid, 0u },
        { "blk.0.attn_norm.weight",   1u, { dim, 0 },         ERHAI_QUANT_F32, dim * sizeof(float), 0u },
        { "blk.0.ffn_norm.weight",    1u, { dim, 0 },         ERHAI_QUANT_F32, dim * sizeof(float), 0u },
    };

    uint64_t data_off = 0u;
    for (int i = 0; i < 9; ++i) {
        tdefs[i].offset = data_off;
        data_off += (tdefs[i].bytes + 31u) & ~(size_t)31u;
    }

    gguf_write_u32(fp, ERHAI_GGUF_MAGIC);
    gguf_write_u32(fp, 3u); /* GGUF v3 */
    gguf_write_u64(fp, 9u); /* tensor_count */
    gguf_write_u64(fp, 10u); /* kv_count */

    gguf_write_kv_str(fp, "general.architecture", "llama");
    gguf_write_kv_u32(fp, "general.alignment", 32u);
    gguf_write_kv_u32(fp, "llama.embedding_length", dim);
    gguf_write_kv_u32(fp, "llama.feed_forward_length", hidden);
    gguf_write_kv_u32(fp, "llama.block_count", n_layers);
    gguf_write_kv_u32(fp, "llama.attention.head_count", n_heads);
    gguf_write_kv_u32(fp, "llama.attention.head_count_kv", n_kv);
    gguf_write_kv_u32(fp, "llama.context_length", 2048u);
    gguf_write_kv_f32(fp, "llama.rope.freq_base", 500000.0f);
    gguf_write_kv_f32(fp, "llama.attention.layer_norm_rms_epsilon", 1e-5f);

    for (int i = 0; i < 9; ++i) {
        gguf_write_str(fp, tdefs[i].name);
        gguf_write_u32(fp, tdefs[i].n_dims);
        for (uint32_t d = 0; d < tdefs[i].n_dims; ++d) gguf_write_u64(fp, tdefs[i].dims[d]);
        gguf_write_u32(fp, tdefs[i].ggml_type);
        gguf_write_u64(fp, tdefs[i].offset);
    }

    long cur = ftell(fp);
    size_t pad = (size_t)(((cur + 31L) & ~31L) - cur);
    uint8_t zeros[32] = {0};
    if (pad > 0u) fwrite(zeros, 1, pad, fp);

    uint32_t seed = 0x20261231u + dim + quant_type;
    float w_scale = (quant_type == ERHAI_QUANT_Q4_0) ? 0.004f : 0.0002f;
    for (int i = 0; i < 9; ++i) {
        size_t padded = (tdefs[i].bytes + 31u) & ~(size_t)31u;
        uint8_t *tbuf = (uint8_t *)calloc(1u, padded);
        if (!tbuf) { fclose(fp); return -1; }
        if (tdefs[i].ggml_type == ERHAI_QUANT_Q4_0) {
            fill_ggml_q4_0_blocks((erhai_block_q4_0_t *)tbuf,
                                  (uint32_t)tdefs[i].dims[1], (uint32_t)tdefs[i].dims[0],
                                  &seed, w_scale);
        } else if (tdefs[i].ggml_type == ERHAI_QUANT_Q8_0) {
            fill_ggml_q8_0_blocks((erhai_block_q8_0_t *)tbuf,
                                  (uint32_t)tdefs[i].dims[1], (uint32_t)tdefs[i].dims[0],
                                  &seed, w_scale);
        } else {
            float *nf = (float *)tbuf;
            for (uint32_t j = 0; j < dim; ++j) {
                nf[j] = 0.9f + 0.2f * (float)(erhai_llm_xorshift32(&seed) & 0xFFu) / 255.0f;
            }
        }
        fwrite(tbuf, 1, padded, fp);
        free(tbuf);
    }

    fclose(fp);
    return 0;
}

static int run_gguf_file(const char *sock, const char *gguf_path, const char *label,
                         uint32_t n_prefill, uint32_t n_decode, int delete_after) {
    FILE *fp = fopen(gguf_path, "rb");
    if (!fp) {
        fprintf(stderr, "cannot open GGUF %s: %s\n", gguf_path, strerror(errno));
        return -1;
    }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz <= 0 || fsz > 256L * 1024L * 1024L) {
        fclose(fp);
        if (delete_after) unlink(gguf_path);
        return -1;
    }
    uint8_t *file_buf = (uint8_t *)malloc((size_t)fsz);
    if (!file_buf || fread(file_buf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fclose(fp);
        free(file_buf);
        if (delete_after) unlink(gguf_path);
        return -1;
    }
    fclose(fp);

    erhai_gguf_t g;
    if (erhai_gguf_parse(file_buf, (size_t)fsz, &g) != 0) {
        fprintf(stderr, "FAIL: erhai_gguf_parse(%s) failed\n", gguf_path);
        free(file_buf);
        if (delete_after) unlink(gguf_path);
        return -1;
    }

    const erhai_gguf_tensor_t *tq = erhai_gguf_find_tensor(&g, "blk.0.attn_q.weight");
    const erhai_gguf_tensor_t *tk = erhai_gguf_find_tensor(&g, "blk.0.attn_k.weight");
    const erhai_gguf_tensor_t *tv = erhai_gguf_find_tensor(&g, "blk.0.attn_v.weight");
    const erhai_gguf_tensor_t *to = erhai_gguf_find_tensor(&g, "blk.0.attn_output.weight");
    const erhai_gguf_tensor_t *tg = erhai_gguf_find_tensor(&g, "blk.0.ffn_gate.weight");
    const erhai_gguf_tensor_t *tu = erhai_gguf_find_tensor(&g, "blk.0.ffn_up.weight");
    const erhai_gguf_tensor_t *td = erhai_gguf_find_tensor(&g, "blk.0.ffn_down.weight");
    const erhai_gguf_tensor_t *tan = erhai_gguf_find_tensor(&g, "blk.0.attn_norm.weight");
    const erhai_gguf_tensor_t *tfn = erhai_gguf_find_tensor(&g, "blk.0.ffn_norm.weight");
    if (!tq || !tk || !tv || !to || !tg || !tu || !td || !tan || !tfn) {
        fprintf(stderr, "FAIL: GGUF missing required blk.0 tensors\n");
        erhai_gguf_free(&g);
        free(file_buf);
        if (delete_after) unlink(gguf_path);
        return -1;
    }

    uint32_t dim = g.dim;
    uint32_t hidden = g.hidden_dim;
    uint32_t n_layers = g.n_layers;
    uint32_t n_heads = g.n_heads;
    uint32_t n_kv = g.n_kv_heads ? g.n_kv_heads : g.n_heads;
    uint32_t hd = dim / n_heads;
    uint32_t kv_dim = n_kv * hd;
    uint32_t qtype = tq->ggml_type;
    uint32_t max_seq = n_prefill + n_decode + 16u;
    if (max_seq < 64u) max_seq = 64u;

    size_t row_dim = erhai_llm_row_bytes(dim, qtype);
    size_t row_hid = erhai_llm_row_bytes(hidden, qtype);
    size_t sz_wq = dim * row_dim, sz_wk = kv_dim * row_dim, sz_wv = kv_dim * row_dim, sz_wo = dim * row_dim;
    size_t sz_wg = hidden * row_dim, sz_wu = hidden * row_dim, sz_wd = dim * row_hid;
    size_t attn_sz = sz_wq + sz_wk + sz_wv + sz_wo;
    size_t ffn_sz = sz_wg + sz_wu + sz_wd;
    size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
    size_t norms_sz = norms_cnt * sizeof(float);
    size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;
    size_t kv_sz = kv_cnt * sizeof(uint16_t);

    printf("\n=== [GGUF %s] file=%s (%.2f MiB, v%u) dim=%u hidden=%u layers=%u heads=%u/%u quant=%s ===\n",
           label, gguf_path, (double)fsz / (1024.0 * 1024.0), g.version,
           dim, hidden, n_layers, n_heads, n_kv,
           (qtype == ERHAI_QUANT_Q4_0) ? "Q4_0" : "Q8_0");

    uint8_t *attn_planar = (uint8_t *)malloc(attn_sz);
    uint8_t *ffn_planar = (uint8_t *)malloc(ffn_sz);
    uint8_t *attn_dsp = (uint8_t *)malloc(attn_sz);
    uint8_t *ffn_dsp = (uint8_t *)malloc(ffn_sz);
    float *norms = (float *)malloc(norms_sz);
    if (!attn_planar || !ffn_planar || !attn_dsp || !ffn_dsp || !norms) {
        free(attn_planar); free(ffn_planar); free(attn_dsp); free(ffn_dsp); free(norms);
        erhai_gguf_free(&g); free(file_buf);
        if (delete_after) unlink(gguf_path);
        return -1;
    }

    const uint8_t *base = file_buf + g.data_offset;
    if (qtype == ERHAI_QUANT_Q4_0) {
        erhai_llm_repack_q4_0_ggml_to_planar(base + tq->offset, attn_planar, dim, dim);
        erhai_llm_repack_q4_0_ggml_to_planar(base + tk->offset, attn_planar + sz_wq, kv_dim, dim);
        erhai_llm_repack_q4_0_ggml_to_planar(base + tv->offset, attn_planar + sz_wq + sz_wk, kv_dim, dim);
        erhai_llm_repack_q4_0_ggml_to_planar(base + to->offset, attn_planar + sz_wq + sz_wk + sz_wv, dim, dim);
        erhai_llm_repack_q4_0_ggml_to_planar(base + tg->offset, ffn_planar, hidden, dim);
        erhai_llm_repack_q4_0_ggml_to_planar(base + tu->offset, ffn_planar + sz_wg, hidden, dim);
        erhai_llm_repack_q4_0_ggml_to_planar(base + td->offset, ffn_planar + sz_wg + sz_wu, dim, hidden);
    } else {
        erhai_llm_repack_q8_0_ggml_to_planar(base + tq->offset, attn_planar, dim, dim);
        erhai_llm_repack_q8_0_ggml_to_planar(base + tk->offset, attn_planar + sz_wq, kv_dim, dim);
        erhai_llm_repack_q8_0_ggml_to_planar(base + tv->offset, attn_planar + sz_wq + sz_wk, kv_dim, dim);
        erhai_llm_repack_q8_0_ggml_to_planar(base + to->offset, attn_planar + sz_wq + sz_wk + sz_wv, dim, dim);
        erhai_llm_repack_q8_0_ggml_to_planar(base + tg->offset, ffn_planar, hidden, dim);
        erhai_llm_repack_q8_0_ggml_to_planar(base + tu->offset, ffn_planar + sz_wg, hidden, dim);
        erhai_llm_repack_q8_0_ggml_to_planar(base + td->offset, ffn_planar + sz_wg + sz_wu, dim, hidden);
    }

    uint32_t use_v128 = erhai_llm_can_v128_4row(dim, dim) &&
                        erhai_llm_can_v128_4row(kv_dim, dim) &&
                        erhai_llm_can_v128_4row(hidden, dim) &&
                        erhai_llm_can_v128_4row(dim, hidden);
    uint32_t w_layout = use_v128 ? ERHAI_LAYOUT_V128_4ROW : ERHAI_LAYOUT_PLANAR;
    if (use_v128) {
        if (qtype == ERHAI_QUANT_Q4_0) {
            erhai_llm_repack_q4_0_planar_to_v128(attn_planar, attn_dsp, dim, dim);
            erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq, attn_dsp + sz_wq, kv_dim, dim);
            erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq + sz_wk, attn_dsp + sz_wq + sz_wk, kv_dim, dim);
            erhai_llm_repack_q4_0_planar_to_v128(attn_planar + sz_wq + sz_wk + sz_wv, attn_dsp + sz_wq + sz_wk + sz_wv, dim, dim);
            erhai_llm_repack_q4_0_planar_to_v128(ffn_planar, ffn_dsp, hidden, dim);
            erhai_llm_repack_q4_0_planar_to_v128(ffn_planar + sz_wg, ffn_dsp + sz_wg, hidden, dim);
            erhai_llm_repack_q4_0_planar_to_v128(ffn_planar + sz_wg + sz_wu, ffn_dsp + sz_wg + sz_wu, dim, hidden);
        } else {
            erhai_llm_repack_q8_0_planar_to_v128(attn_planar, attn_dsp, dim, dim);
            erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq, attn_dsp + sz_wq, kv_dim, dim);
            erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq + sz_wk, attn_dsp + sz_wq + sz_wk, kv_dim, dim);
            erhai_llm_repack_q8_0_planar_to_v128(attn_planar + sz_wq + sz_wk + sz_wv, attn_dsp + sz_wq + sz_wk + sz_wv, dim, dim);
            erhai_llm_repack_q8_0_planar_to_v128(ffn_planar, ffn_dsp, hidden, dim);
            erhai_llm_repack_q8_0_planar_to_v128(ffn_planar + sz_wg, ffn_dsp + sz_wg, hidden, dim);
            erhai_llm_repack_q8_0_planar_to_v128(ffn_planar + sz_wg + sz_wu, ffn_dsp + sz_wg + sz_wu, dim, hidden);
        }
    } else {
        memcpy(attn_dsp, attn_planar, attn_sz);
        memcpy(ffn_dsp, ffn_planar, ffn_sz);
    }

    const float *an0 = (const float *)(base + tan->offset);
    const float *fn0 = (const float *)(base + tfn->offset);
    for (uint32_t l = 0; l < n_layers; ++l) {
        memcpy(norms + (size_t)l * 2u * dim, an0, dim * sizeof(float));
        memcpy(norms + ((size_t)l * 2u + 1u) * dim, fn0, dim * sizeof(float));
    }
    float *rcos = norms + (size_t)2u * n_layers * dim;
    float *rsin = rcos + (size_t)max_seq * (hd / 2u);
    erhai_llm_precompute_rope(rcos, rsin, max_seq, hd, g.rope_theta);

    erhai_gguf_free(&g);
    free(file_buf);
    if (delete_after) unlink(gguf_path);

    int fd = erhai_npud_connect(sock);
    if (fd < 0) {
        free(attn_planar); free(ffn_planar); free(attn_dsp); free(ffn_dsp); free(norms);
        return -1;
    }

    /* If FFN slab exceeds per-mapping 30 MiB FastRPC window (e.g. 3B = 40.5 MiB),
     * run in split-slab mode: all-layer PHASE_ATTN via cached model, then each FFN
     * weight matrix (Wgate/Wup/Wdown) via LLM_GEMV without any kernel changes. */
    int split_slab = (ffn_sz > 30u * 1024u * 1024u);
    size_t load_ffn_sz = split_slab ? 4096u : ffn_sz;

    /* Load model once into persistent daemon UserPD */
    erhai_npud_llm_load_req_t lreq;
    memset(&lreq, 0, sizeof(lreq));
    lreq.attn_len = (uint32_t)attn_sz;
    lreq.ffn_len = (uint32_t)load_ffn_sz;
    lreq.norms_len = (uint32_t)norms_sz;
    lreq.kv_bytes = (uint32_t)kv_sz;
    lreq.max_hidden_bytes = (uint32_t)((size_t)n_prefill * dim * sizeof(float));
    size_t load_total = sizeof(lreq) + attn_sz + load_ffn_sz + norms_sz;
    uint8_t *load_buf = (uint8_t *)calloc(1u, load_total);
    memcpy(load_buf, &lreq, sizeof(lreq));
    memcpy(load_buf + sizeof(lreq), attn_dsp, attn_sz);
    if (!split_slab) memcpy(load_buf + sizeof(lreq) + attn_sz, ffn_dsp, ffn_sz);
    memcpy(load_buf + sizeof(lreq) + attn_sz + load_ffn_sz, norms, norms_sz);

    uint64_t t_load = ctl_now_us();
    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_LLM_LOAD_MODEL, 500u, load_buf, (uint32_t)load_total) != 0 ||
        erhai_npud_recv_resp(fd, &rh, &pl) != 0 || rh.status != 0 ||
        rh.payload_len != sizeof(erhai_npud_llm_load_resp_t)) {
        fprintf(stderr, "FAIL: LLM_LOAD_MODEL status=%d\n", rh.status);
        free(pl); free(load_buf); close(fd);
        free(attn_planar); free(ffn_planar); free(attn_dsp); free(ffn_dsp); free(norms);
        return -1;
    }
    erhai_npud_llm_load_resp_t lresp;
    memcpy(&lresp, pl, sizeof(lresp));
    free(pl);
    free(load_buf);
    printf("  [LOAD] model_id=%u mapped=%u bufs (%.2f MiB) in %.2f ms (layout=%s%s)\n",
           lresp.model_id, lresp.mapped_buffers, (double)lresp.mapped_bytes / (1024.0 * 1024.0),
           (double)(ctl_now_us() - t_load) / 1000.0, use_v128 ? "V128_4ROW" : "PLANAR",
           split_slab ? ", split-slab" : "");

    /* Prepare CPU reference + prompt */
    uint32_t seed = 0x55aa1234u;
    size_t pre_bytes = (size_t)n_prefill * dim * sizeof(float);
    float *prompt_in = (float *)malloc(pre_bytes);
    float *x_cpu = (float *)malloc(pre_bytes);
    uint16_t *kv_cpu = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    for (uint32_t i = 0; i < n_prefill * dim; ++i) prompt_in[i] = erhai_llm_rand_f32(&seed, 0.25f);

    erhai_llm_step_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.dim = dim;
    cfg.hidden_dim = hidden;
    cfg.n_heads = n_heads;
    cfg.n_kv_heads = n_kv;
    cfg.head_dim = hd;
    cfg.max_seq_len = max_seq;
    cfg.n_layers = n_layers;
    cfg.layer_start = 0u;
    cfg.layer_count = n_layers;
    cfg.weight_quant = qtype;
    cfg.weight_layout = w_layout;
    cfg.phase_mask = split_slab ? ERHAI_LLM_PHASE_ATTN : ERHAI_LLM_PHASE_ALL;
    cfg.shared_layer_weights = 1u;
    cfg.n_threads = 4u;
    cfg.use_vtcm = 1u;
    cfg.rms_eps = 1e-5f;
    cfg.off_wq = 0u;
    cfg.off_wk = (uint32_t)sz_wq;
    cfg.off_wv = (uint32_t)(sz_wq + sz_wk);
    cfg.off_wo = (uint32_t)(sz_wq + sz_wk + sz_wv);
    cfg.off_wgate = 0u;
    cfg.off_wup = (uint32_t)sz_wg;
    cfg.off_wdown = (uint32_t)(sz_wg + sz_wu);

    /* Prefill */
    cfg.seq_pos = 0u;
    cfg.n_tokens = n_prefill;
    memcpy(x_cpu, prompt_in, pre_bytes);
    erhai_llm_ref_transformer_step(&cfg, attn_planar, ffn_planar, norms, x_cpu, kv_cpu);

    erhai_npud_llm_step_req_t sreq;
    memset(&sreq, 0, sizeof(sreq));
    sreq.model_id = lresp.model_id;
    sreq.reset_kv = 1u;
    sreq.cfg = cfg;
    sreq.hidden_len = (uint32_t)pre_bytes;
    uint8_t *sbuf = (uint8_t *)malloc(sizeof(sreq) + pre_bytes);
    memcpy(sbuf, &sreq, sizeof(sreq));
    memcpy(sbuf + sizeof(sreq), prompt_in, pre_bytes);

    int fail = 0;
    uint64_t t0 = ctl_now_us();
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, 501u,
                            sbuf, (uint32_t)(sizeof(sreq) + pre_bytes)) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
        rh.payload_len == sizeof(erhai_npud_llm_step_resp_t) + pre_bytes) {
        double wall_ms = (double)(ctl_now_us() - t0) / 1000.0;
        erhai_npud_llm_step_resp_t sr;
        memcpy(&sr, pl, sizeof(sr));
        double pure_ms = (double)sr.stats.dsp_ticks / 19200.0;
        const float *got = (const float *)(pl + sizeof(sr));
        erhai_llm_accuracy_t acc = erhai_llm_compare_f32(
            x_cpu + (size_t)(n_prefill - 1u) * dim,
            got + (size_t)(n_prefill - 1u) * dim, dim);
        printf("  [PREFILL %u tok] wall=%.2f ms (%.2f tok/s) pure=%.2f ms | cos=%.6f rmse=%.2e\n",
               n_prefill, wall_ms, (double)n_prefill * 1000.0 / wall_ms, pure_ms,
               acc.cosine_sim, acc.rmse);
        if (!ctl_acc_ok(acc, 0.9999)) fail = 1;
    } else {
        fprintf(stderr, "FAIL: Prefill RPC status=%d\n", rh.status);
        fail = 1;
    }
    free(pl);
    free(sbuf);

    /* Multi-token Decode */
    size_t tok_bytes = (size_t)dim * sizeof(float);
    float *dec_in = (float *)malloc(tok_bytes);
    for (uint32_t i = 0; i < dim; ++i) dec_in[i] = erhai_llm_rand_f32(&seed, 0.25f);
    memcpy(x_cpu, dec_in, tok_bytes);
    for (uint32_t d = 0; d < n_decode; ++d) {
        cfg.seq_pos = n_prefill + d;
        cfg.n_tokens = 1u;
        erhai_llm_ref_transformer_step(&cfg, attn_planar, ffn_planar, norms, x_cpu, kv_cpu);
    }

    float *dec_cur = (float *)malloc(tok_bytes);
    memcpy(dec_cur, dec_in, tok_bytes);
    uint8_t *dbuf = (uint8_t *)malloc(sizeof(sreq) + tok_bytes);
    double dec_wall_sum = 0.0, dec_pure_sum = 0.0;
    for (uint32_t d = 0; d < n_decode && !fail; ++d) {
        memset(&sreq, 0, sizeof(sreq));
        sreq.model_id = lresp.model_id;
        sreq.reset_kv = 0u;
        cfg.seq_pos = n_prefill + d;
        cfg.n_tokens = 1u;
        sreq.cfg = cfg;
        sreq.hidden_len = (uint32_t)tok_bytes;
        memcpy(dbuf, &sreq, sizeof(sreq));
        memcpy(dbuf + sizeof(sreq), dec_cur, tok_bytes);
        t0 = ctl_now_us();
        pl = NULL;
        if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, 510u + d,
                                dbuf, (uint32_t)(sizeof(sreq) + tok_bytes)) == 0 &&
            erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
            rh.payload_len == sizeof(erhai_npud_llm_step_resp_t) + tok_bytes) {
            dec_wall_sum += (double)(ctl_now_us() - t0) / 1000.0;
            erhai_npud_llm_step_resp_t sr;
            memcpy(&sr, pl, sizeof(sr));
            dec_pure_sum += (double)sr.stats.dsp_ticks / 19200.0;
            memcpy(dec_cur, pl + sizeof(sr), tok_bytes);
        } else {
            fprintf(stderr, "FAIL: Decode step %u RPC status=%d\n", d, rh.status);
            fail = 1;
        }
        free(pl);
    }
    if (!fail) {
        erhai_llm_accuracy_t acc_d = erhai_llm_compare_f32(x_cpu, dec_cur, dim);
        double wall_ms = dec_wall_sum / (double)n_decode;
        double pure_ms = dec_pure_sum / (double)n_decode;
        printf("  [DECODE %u tok] wall=%.2f ms/tok (%.2f tok/s) | pure=%.2f ms/tok (%.2f tok/s) | cos=%.6f rmse=%.2e\n",
               n_decode, wall_ms, 1000.0 / wall_ms,
               pure_ms, (pure_ms > 0.0) ? (1000.0 / pure_ms) : 0.0,
               acc_d.cosine_sim, acc_d.rmse);
        if (!ctl_acc_ok(acc_d, 0.9999)) fail = 1;
    }

    /* Unload model cleanly */
    erhai_npud_llm_unload_req_t ureq;
    ureq.model_id = lresp.model_id;
    ureq.reserved = 0u;
    pl = NULL;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_LLM_UNLOAD_MODEL, 599u, &ureq, (uint32_t)sizeof(ureq)) != 0 ||
        erhai_npud_recv_resp(fd, &rh, &pl) != 0 || rh.status != 0) {
        fail = 1;
    }
    free(pl);

    /* In split-slab mode, verify each parsed GGUF FFN matrix (Wgate/Wup/Wdown) via LLM_GEMV */
    if (split_slab && !fail) {
        struct {
            const char *name;
            uint32_t    N;
            uint32_t    K;
            size_t      off;
            size_t      sz;
        } ffn_ops[3] = {
            { "Wgate", hidden, dim, 0u, sz_wg },
            { "Wup",   hidden, dim, sz_wg, sz_wu },
            { "Wdown", dim, hidden, sz_wg + sz_wu, sz_wd },
        };
        for (int f = 0; f < 3 && !fail; ++f) {
            uint32_t N = ffn_ops[f].N;
            uint32_t K = ffn_ops[f].K;
            size_t w_sz = ffn_ops[f].sz;
            size_t x_sz = (size_t)K * sizeof(float);
            size_t gtotal = sizeof(erhai_npud_llm_gemv_req_t) + w_sz + x_sz;
            uint8_t *gbuf = (uint8_t *)malloc(gtotal);
            float *y_ref = (float *)malloc((size_t)N * sizeof(float));
            if (!gbuf || !y_ref) { free(gbuf); free(y_ref); fail = 1; break; }
            erhai_npud_llm_gemv_req_t greq;
            memset(&greq, 0, sizeof(greq));
            greq.cfg.K = K;
            greq.cfg.N = N;
            greq.cfg.quant_type = qtype;
            greq.cfg.weight_layout = w_layout;
            greq.cfg.n_threads = 4u;
            greq.cfg.use_vtcm = 1u;
            greq.cfg.iters_inside_dsp = 1u;
            greq.w_len = (uint32_t)w_sz;
            greq.x_len = (uint32_t)x_sz;
            memcpy(gbuf, &greq, sizeof(greq));
            memcpy(gbuf + sizeof(greq), ffn_dsp + ffn_ops[f].off, w_sz);
            float *gx = (float *)(gbuf + sizeof(greq) + w_sz);
            for (uint32_t i = 0; i < K; ++i) gx[i] = erhai_llm_rand_f32(&seed, 0.25f);
            if (qtype == ERHAI_QUANT_Q4_0) {
                erhai_llm_ref_gemv_q4_0(ffn_planar + ffn_ops[f].off, gx, y_ref, N, K);
            } else {
                erhai_llm_ref_gemv_q8_0(ffn_planar + ffn_ops[f].off, gx, y_ref, N, K);
            }
            uint64_t gt0 = ctl_now_us();
            pl = NULL;
            if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_LLM_GEMV, 610u + (uint32_t)f, gbuf, (uint32_t)gtotal) == 0 &&
                erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
                rh.payload_len == sizeof(erhai_npud_llm_gemv_resp_t) + (size_t)N * sizeof(float)) {
                double gwall_ms = (double)(ctl_now_us() - gt0) / 1000.0;
                erhai_npud_llm_gemv_resp_t gr;
                memcpy(&gr, pl, sizeof(gr));
                double gpure_ms = (double)gr.stats.dsp_ticks / 19200.0;
                const float *got = (const float *)(pl + sizeof(gr));
                erhai_llm_accuracy_t gacc = erhai_llm_compare_f32(y_ref, got, N);
                printf("  [FFN-SLAB %s %ux%u %.2f MiB] wall=%.2f ms pure=%.2f ms | cos=%.6f rmse=%.2e\n",
                       ffn_ops[f].name, N, K, (double)w_sz / (1024.0 * 1024.0),
                       gwall_ms, gpure_ms, gacc.cosine_sim, gacc.rmse);
                if (!ctl_acc_ok(gacc, 0.9999)) fail = 1;
            } else {
                fprintf(stderr, "FAIL: FFN-SLAB %s RPC status=%d\n", ffn_ops[f].name, rh.status);
                fail = 1;
            }
            free(pl);
            free(y_ref);
            free(gbuf);
        }
    }

    close(fd);
    free(dbuf); free(dec_cur); free(dec_in);
    free(prompt_in); free(x_cpu); free(kv_cpu);
    free(attn_planar); free(ffn_planar); free(attn_dsp); free(ffn_dsp); free(norms);
    return fail ? -1 : 0;
}

static void ctl_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [--socket <path>] [--status] [--vision] [--iosurface]\n"
            "          [--concurrency <N>] [--iters <M>] [--kill-test]\n"
            "          [--gguf <file.gguf>] [--gguf-synth <1b|3b|tiny>] [--quant <q4|q8>]\n"
            "          [--prefill <N>] [--decode <N>] [--all]\n",
            prog);
}

int main(int argc, char **argv) {
    const char *sock = ERHAI_NPUD_DEFAULT_SOCK;
    const char *gguf_file = NULL;
    const char *gguf_synth = NULL;
    uint32_t quant = ERHAI_QUANT_Q4_0;
    uint32_t n_prefill = 16u;
    uint32_t n_decode = 8u;
    uint32_t conc_clients = 4u;
    uint32_t conc_iters = 4u;
    int do_status = 0, do_vision = 0, do_iosurf = 0, do_conc = 0, do_kill = 0, do_all = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) sock = argv[++i];
        else if (strcmp(argv[i], "--status") == 0 || strcmp(argv[i], "--ping") == 0) do_status = 1;
        else if (strcmp(argv[i], "--vision") == 0) do_vision = 1;
        else if (strcmp(argv[i], "--iosurface") == 0) do_iosurf = 1;
        else if (strcmp(argv[i], "--concurrency") == 0 && i + 1 < argc) {
            do_conc = 1;
            conc_clients = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            conc_iters = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--kill-test") == 0) do_kill = 1;
        else if (strcmp(argv[i], "--gguf") == 0 && i + 1 < argc) gguf_file = argv[++i];
        else if (strcmp(argv[i], "--gguf-synth") == 0 && i + 1 < argc) gguf_synth = argv[++i];
        else if (strcmp(argv[i], "--quant") == 0 && i + 1 < argc) {
            const char *q = argv[++i];
            quant = (strcmp(q, "q8") == 0) ? ERHAI_QUANT_Q8_0 : ERHAI_QUANT_Q4_0;
        } else if (strcmp(argv[i], "--prefill") == 0 && i + 1 < argc) {
            n_prefill = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--decode") == 0 && i + 1 < argc) {
            n_decode = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--all") == 0) do_all = 1;
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            ctl_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            ctl_usage(argv[0]);
            return 2;
        }
    }

    if (!do_status && !do_vision && !do_iosurf && !do_conc && !do_kill &&
        !gguf_file && !gguf_synth && !do_all) {
        do_status = 1;
    }

    if (do_all) {
        do_status = 1;
        do_vision = 1;
        do_iosurf = 1;
        do_conc = 1;
        do_kill = 1;
    }

    int fail = 0;
    if (do_status && cmd_status(sock) != 0) fail = 1;
    if (do_vision && cmd_vision(sock) != 0) fail = 1;
    if (do_iosurf && cmd_iosurface(sock) != 0) fail = 1;
    if (do_conc && cmd_concurrency(sock, conc_clients, conc_iters) != 0) fail = 1;
    if (do_kill && cmd_kill_test(sock) != 0) fail = 1;

    if (gguf_file) {
        if (run_gguf_file(sock, gguf_file, "EXTERNAL", n_prefill, n_decode, 0) != 0) fail = 1;
    }
    if (gguf_synth) {
        char tmp_path[256];
        snprintf(tmp_path, sizeof(tmp_path), "/var/tmp/erhai-synth-%s-%d.gguf",
                 gguf_synth, (int)getpid());
        uint32_t dim = 2048u, hid = 8192u, layers = 16u, heads = 32u, kv = 8u;
        if (strcmp(gguf_synth, "3b") == 0) {
            dim = 3072u; hid = 8192u; layers = 28u; heads = 24u; kv = 8u;
        } else if (strcmp(gguf_synth, "tiny") == 0) {
            dim = 128u; hid = 256u; layers = 2u; heads = 4u; kv = 2u;
        }
        if (write_synth_gguf(tmp_path, dim, hid, layers, heads, kv, quant) != 0 ||
            run_gguf_file(sock, tmp_path, gguf_synth, n_prefill, n_decode, 1) != 0) {
            unlink(tmp_path);
            fail = 1;
        }
    }
    if (do_all && !gguf_file && !gguf_synth) {
        char p1[256], p3[256];
        snprintf(p1, sizeof(p1), "/var/tmp/erhai-synth-1b-%d.gguf", (int)getpid());
        snprintf(p3, sizeof(p3), "/var/tmp/erhai-synth-3b-%d.gguf", (int)getpid());
        if (write_synth_gguf(p1, 2048u, 8192u, 16u, 32u, 8u, ERHAI_QUANT_Q4_0) != 0 ||
            run_gguf_file(sock, p1, "Llama-1B-Q4_0", n_prefill, n_decode, 1) != 0) {
            unlink(p1);
            fail = 1;
        }
        if (write_synth_gguf(p3, 3072u, 8192u, 28u, 24u, 8u, ERHAI_QUANT_Q4_0) != 0 ||
            run_gguf_file(sock, p3, "Llama-3B-Q4_0", 4u, 4u, 1) != 0) {
            unlink(p3);
            fail = 1;
        }
    }

    printf("\n=== erhai-npu-ctl: %s ===\n", fail ? "FAIL" : "ALL PASS");
    return fail ? 1 : 0;
}
