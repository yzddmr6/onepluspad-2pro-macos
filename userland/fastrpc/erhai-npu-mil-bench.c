/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * erhai-npu-mil-bench: End-to-end CoreML / Espresso / MIL graph verification
 * and benchmark CLI for erhai-npud + IOSurface zero-copy on SM8750 CDSP (N6-2).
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
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurface.h>
#endif

#include "erhai_llm_ref.h"
#include "erhai_mil_graph.h"
#include "erhai_npud_proto.h"

static uint64_t bench_now_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void bench_sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t va = *(const uint64_t *)a;
    uint64_t vb = *(const uint64_t *)b;
    return (va < vb) ? -1 : (va > vb) ? 1 : 0;
}

static uint64_t median_u64(uint64_t *arr, uint32_t n) {
    if (n == 0u) return 0u;
    qsort(arr, n, sizeof(uint64_t), cmp_u64);
    return arr[n / 2u];
}

static void fill_i8(int8_t *dst, size_t n, uint32_t seed) {
    uint32_t s = seed ? seed : 1u;
    for (size_t i = 0; i < n; ++i) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        dst[i] = (int8_t)((int32_t)(s & 0x3Fu) - 32);
    }
}

static void fill_bias_i32(int32_t *dst, size_t n, uint32_t seed) {
    uint32_t s = seed ? seed : 7u;
    for (size_t i = 0; i < n; ++i) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        dst[i] = (int32_t)(s & 0xFFu) - 128;
    }
}

static void compare_vec(uint32_t dtype, const void *got, const void *ref, size_t n,
                        double *out_cos, double *out_max_err) {
    double dot = 0.0, ng = 0.0, nr = 0.0, mx = 0.0;
    for (size_t i = 0; i < n; ++i) {
        double g = 0.0, r = 0.0;
        if (dtype == ERHAI_MIL_DTYPE_F32) {
            g = (double)((const float *)got)[i];
            r = (double)((const float *)ref)[i];
        } else if (dtype == ERHAI_MIL_DTYPE_I8) {
            g = (double)((const int8_t *)got)[i];
            r = (double)((const int8_t *)ref)[i];
        } else if (dtype == ERHAI_MIL_DTYPE_I32) {
            g = (double)((const int32_t *)got)[i];
            r = (double)((const int32_t *)ref)[i];
        }
        double e = fabs(g - r);
        if (e > mx) mx = e;
        dot += g * r;
        ng += g * g;
        nr += r * r;
    }
    *out_cos = (ng > 0.0 && nr > 0.0) ? (dot / (sqrt(ng) * sqrt(nr))) : ((mx == 0.0) ? 1.0 : 0.0);
    *out_max_err = mx;
}

#ifdef __APPLE__
static IOSurfaceRef bench_create_surface(size_t bytes) {
    size_t aligned = (bytes + 4095u) & ~(size_t)4095u;
    if (aligned == 0u) aligned = 4096u;
    int64_t width = (int64_t)aligned;
    int64_t height = 1, bpe = 1, bpr = width, alloc_sz = (int64_t)aligned;

    CFMutableDictionaryRef props = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!props) return NULL;
    CFNumberRef nw = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &width);
    CFNumberRef nh = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &height);
    CFNumberRef nbpe = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &bpe);
    CFNumberRef nbpr = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &bpr);
    CFNumberRef nsz = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &alloc_sz);
    CFStringRef kglob = CFStringCreateWithCString(
        kCFAllocatorDefault, "IOSurfaceIsGlobal", kCFStringEncodingUTF8);

    CFDictionarySetValue(props, kIOSurfaceWidth, nw);
    CFDictionarySetValue(props, kIOSurfaceHeight, nh);
    CFDictionarySetValue(props, kIOSurfaceBytesPerElement, nbpe);
    CFDictionarySetValue(props, kIOSurfaceBytesPerRow, nbpr);
    CFDictionarySetValue(props, kIOSurfaceAllocSize, nsz);
    CFDictionarySetValue(props, kglob, kCFBooleanTrue);

    IOSurfaceRef sf = IOSurfaceCreate(props);
    CFRelease(kglob);
    CFRelease(nw); CFRelease(nh); CFRelease(nbpe); CFRelease(nbpr); CFRelease(nsz);
    CFRelease(props);
    return sf;
}
#endif

static int rpc_status(const char *sock, erhai_npud_status_t *out) {
    int fd = erhai_npud_connect(sock);
    if (fd < 0) return -1;
    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    int rc = -1;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_STATUS, 1u, NULL, 0u) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
        rh.payload_len == sizeof(*out)) {
        memcpy(out, pl, sizeof(*out));
        rc = 0;
    }
    free(pl);
    close(fd);
    return rc;
}

static int rpc_graph_compile(int fd, uint32_t req_id, uint32_t fmt,
                             const void *ir, uint32_t ir_len,
                             const void *weights, uint32_t w_len,
                             erhai_mil_gate_cfg_t gate,
                             erhai_npud_graph_compile_resp_t *out_resp) {
    size_t total = sizeof(erhai_npud_graph_compile_req_t) + ir_len + w_len;
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) return -1;
    erhai_npud_graph_compile_req_t req;
    memset(&req, 0, sizeof(req));
    req.ir_format = fmt;
    req.ir_len = ir_len;
    req.weights_len = w_len;
    req.gate = gate;
    memcpy(buf, &req, sizeof(req));
    memcpy(buf + sizeof(req), ir, ir_len);
    if (w_len > 0u && weights) memcpy(buf + sizeof(req) + ir_len, weights, w_len);

    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    int rc = -1;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_GRAPH_COMPILE, req_id, buf, (uint32_t)total) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
        rh.payload_len == sizeof(*out_resp)) {
        memcpy(out_resp, pl, sizeof(*out_resp));
        rc = 0;
    }
    free(pl);
    free(buf);
    return rc;
}

static int rpc_graph_unload(int fd, uint32_t req_id, uint32_t graph_id) {
    erhai_npud_graph_unload_req_t req = { graph_id, 0u };
    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    int rc = -1;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_GRAPH_UNLOAD, req_id, &req, (uint32_t)sizeof(req)) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0) {
        rc = 0;
    }
    free(pl);
    return rc;
}

/* Evaluate single-input/single-output graph via IOSurface (macOS) or inline (--mock). */
static int rpc_graph_eval_1to1(int fd, uint32_t req_id, uint32_t graph_id, uint32_t flags,
                               int use_iosurface,
                               const void *in_host, uint32_t in_len,
                               void *out_host, uint32_t out_len,
                               erhai_npud_graph_eval_resp_t *out_resp) {
    erhai_npud_graph_eval_req_t req;
    memset(&req, 0, sizeof(req));
    req.graph_id = graph_id;
    req.flags = flags;
    req.num_inputs = 1u;
    req.num_outputs = 1u;
    req.in_lens[0] = in_len;
    req.out_lens[0] = out_len;

#ifdef __APPLE__
    IOSurfaceRef s_in = NULL, s_out = NULL;
    if (use_iosurface) {
        s_in = bench_create_surface(in_len);
        s_out = bench_create_surface(out_len);
        if (!s_in || !s_out) {
            if (s_in) CFRelease(s_in);
            if (s_out) CFRelease(s_out);
            return -1;
        }
        IOSurfaceLock(s_in, 0, NULL);
        memcpy(IOSurfaceGetBaseAddress(s_in), in_host, in_len);
        IOSurfaceUnlock(s_in, 0, NULL);
        req.in_surface_ids[0] = IOSurfaceGetID(s_in);
        req.out_surface_ids[0] = IOSurfaceGetID(s_out);
    }
#else
    (void)use_iosurface;
    use_iosurface = 0;
#endif

    size_t send_len = sizeof(req) + (use_iosurface ? 0u : (size_t)in_len);
    uint8_t *send_buf = (uint8_t *)malloc(send_len);
    if (!send_buf) {
#ifdef __APPLE__
        if (s_in) CFRelease(s_in);
        if (s_out) CFRelease(s_out);
#endif
        return -1;
    }
    memcpy(send_buf, &req, sizeof(req));
    if (!use_iosurface) memcpy(send_buf + sizeof(req), in_host, in_len);

    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    int rc = -1;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id,
                            send_buf, (uint32_t)send_len) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
        rh.payload_len >= sizeof(*out_resp)) {
        memcpy(out_resp, pl, sizeof(*out_resp));
        if (use_iosurface) {
#ifdef __APPLE__
            IOSurfaceLock(s_out, kIOSurfaceLockReadOnly, NULL);
            memcpy(out_host, IOSurfaceGetBaseAddress(s_out), out_len);
            IOSurfaceUnlock(s_out, kIOSurfaceLockReadOnly, NULL);
#endif
            rc = 0;
        } else if (rh.payload_len == sizeof(*out_resp) + out_len) {
            memcpy(out_host, pl + sizeof(*out_resp), out_len);
            rc = 0;
        }
    }
    free(pl);
    free(send_buf);
#ifdef __APPLE__
    if (s_in) CFRelease(s_in);
    if (s_out) CFRelease(s_out);
#endif
    return rc;
}

/* Reusable IOSurface-backed hot loop helper (avoids per-iter IOSurfaceCreate overhead). */
static int run_vision_workload(const char *sock, int use_iosurface, uint32_t iters,
                               double *out_cdsp_p50_ms, double *out_cpu_p50_ms,
                               double *out_cos, double *out_max_err,
                               uint32_t *out_zc) {
    /* MobileNetV2-style Espresso JSON chain:
     * x(56x56x64 i8) -> dw3x3 -> pw1x1+relu6(64->128) -> dw3x3 -> pw1x1+relu6(128->64) -> add(x) */
    const uint32_t H = 56u, W = 56u, C1 = 64u, C2 = 128u;
    const size_t x_sz = (size_t)H * W * C1;
    const uint32_t w0_len = 9u * C1, b0_len = C1 * 4u;
    const uint32_t w1_len = C2 * C1, b1_len = C2 * 4u;
    const uint32_t w2_len = 9u * C2, b2_len = C2 * 4u;
    const uint32_t w3_len = C1 * C2, b3_len = C1 * 4u;

    uint32_t off = 0u;
    uint32_t w0_off = off; off += (w0_len + 63u) & ~63u;
    uint32_t b0_off = off; off += (b0_len + 63u) & ~63u;
    uint32_t w1_off = off; off += (w1_len + 63u) & ~63u;
    uint32_t b1_off = off; off += (b1_len + 63u) & ~63u;
    uint32_t w2_off = off; off += (w2_len + 63u) & ~63u;
    uint32_t b2_off = off; off += (b2_len + 63u) & ~63u;
    uint32_t w3_off = off; off += (w3_len + 63u) & ~63u;
    uint32_t b3_off = off; off += (b3_len + 63u) & ~63u;

    uint8_t *weights = (uint8_t *)calloc(1u, off);
    int8_t *x = (int8_t *)malloc(x_sz);
    int8_t *y_cdsp = (int8_t *)calloc(1u, x_sz);
    int8_t *y_cpu = (int8_t *)calloc(1u, x_sz);
    uint64_t *cdsp_t = (uint64_t *)calloc(iters, sizeof(uint64_t));
    uint64_t *cpu_t = (uint64_t *)calloc(iters, sizeof(uint64_t));
    if (!weights || !x || !y_cdsp || !y_cpu || !cdsp_t || !cpu_t) {
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }

    fill_i8(x, x_sz, 0x101u);
    fill_i8((int8_t *)(weights + w0_off), w0_len, 0x102u);
    fill_bias_i32((int32_t *)(weights + b0_off), C1, 0x103u);
    fill_i8((int8_t *)(weights + w1_off), w1_len, 0x104u);
    fill_bias_i32((int32_t *)(weights + b1_off), C2, 0x105u);
    fill_i8((int8_t *)(weights + w2_off), w2_len, 0x106u);
    fill_bias_i32((int32_t *)(weights + b2_off), C2, 0x107u);
    fill_i8((int8_t *)(weights + w3_off), w3_len, 0x108u);
    fill_bias_i32((int32_t *)(weights + b3_off), C1, 0x109u);

    char ir[2048];
    int ir_len = snprintf(
        ir, sizeof(ir),
        "{\"inputs\":[{\"name\":\"x\",\"dtype\":\"i8\",\"shape\":[56,56,64]}],"
        "\"layers\":["
        "{\"name\":\"dw1\",\"type\":\"depthwise_conv\",\"bottom\":\"x\",\"top\":\"h1\","
        "\"H\":56,\"W\":56,\"C\":64,\"w_off\":%u,\"b_off\":%u,\"mult\":113,\"shift\":12,\"out_min\":-128,\"out_max\":127},"
        "{\"name\":\"pw1\",\"type\":\"conv\",\"bottom\":\"h1\",\"top\":\"h2\","
        "\"H\":56,\"W\":56,\"Cin\":64,\"Cout\":128,\"w_off\":%u,\"b_off\":%u,\"mult\":97,\"shift\":13,\"has_relu6\":1,\"out_min\":0,\"out_max\":127},"
        "{\"name\":\"dw2\",\"type\":\"depthwise_conv\",\"bottom\":\"h2\",\"top\":\"h3\","
        "\"H\":56,\"W\":56,\"C\":128,\"w_off\":%u,\"b_off\":%u,\"mult\":113,\"shift\":12,\"out_min\":-128,\"out_max\":127},"
        "{\"name\":\"pw2\",\"type\":\"conv\",\"bottom\":\"h3\",\"top\":\"h4\","
        "\"H\":56,\"W\":56,\"Cin\":128,\"Cout\":64,\"w_off\":%u,\"b_off\":%u,\"mult\":89,\"shift\":13,\"has_relu6\":1,\"out_min\":0,\"out_max\":127},"
        "{\"name\":\"res\",\"type\":\"add\",\"bottom\":\"h4\",\"bottom2\":\"x\",\"top\":\"y\"}"
        "],\"outputs\":[\"y\"]}",
        w0_off, b0_off, w1_off, b1_off, w2_off, b2_off, w3_off, b3_off);

    /* Local CPU reference graph */
    erhai_mil_compile_desc_t cdesc;
    memset(&cdesc, 0, sizeof(cdesc));
    cdesc.ir_data = ir;
    cdesc.ir_len = (uint32_t)ir_len;
    cdesc.ir_format = ERHAI_MIL_FMT_ESPRESSO_JSON;
    cdesc.weights_data = weights;
    cdesc.weights_len = off;
    cdesc.gate = erhai_mil_gate_default();

    erhai_mil_graph_t *cpu_g = NULL;
    erhai_mil_compile_report_t crep;
    int rc = erhai_mil_compile(&cdesc, &cpu_g, &crep);
    if (rc != 0 || crep.cdsp_ml_nodes != 4u || crep.cpu_nodes != 1u) {
        fprintf(stderr, "FAIL: vision local compile rc=%d ml=%u cpu=%u\n",
                rc, crep.cdsp_ml_nodes, crep.cpu_nodes);
        erhai_mil_destroy(cpu_g);
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }

    erhai_mil_eval_desc_t edesc;
    memset(&edesc, 0, sizeof(edesc));
    edesc.num_inputs = 1u;
    edesc.num_outputs = 1u;
    edesc.inputs[0].host_ptr = x;
    edesc.inputs[0].len = x_sz;
    edesc.outputs[0].host_ptr = y_cpu;
    edesc.outputs[0].len = x_sz;
    edesc.flags = ERHAI_MIL_EVAL_FLAG_FORCE_CPU;

    /* Warmup + measure CPU */
    erhai_mil_eval(cpu_g, &edesc, NULL, NULL);
    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = bench_now_us();
        erhai_mil_eval(cpu_g, &edesc, NULL, NULL);
        cpu_t[i] = bench_now_us() - t0;
    }

    /* Compile & run via erhai-npud */
    int fd = erhai_npud_connect(sock);
    if (fd < 0) {
        erhai_mil_destroy(cpu_g);
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }

    erhai_npud_graph_compile_resp_t gcomp;
    if (rpc_graph_compile(fd, 100u, ERHAI_MIL_FMT_ESPRESSO_JSON, ir, (uint32_t)ir_len,
                          weights, off, erhai_mil_gate_default(), &gcomp) != 0) {
        fprintf(stderr, "FAIL: vision daemon GRAPH_COMPILE failed\n");
        close(fd);
        erhai_mil_destroy(cpu_g);
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }

    /* First eval (runs accuracy gate verify_first_run=1) */
    erhai_npud_graph_eval_resp_t ev;
    if (rpc_graph_eval_1to1(fd, 101u, gcomp.graph_id, 0u, use_iosurface,
                            x, (uint32_t)x_sz, y_cdsp, (uint32_t)x_sz, &ev) != 0) {
        fprintf(stderr, "FAIL: vision daemon first eval failed\n");
        rpc_graph_unload(fd, 102u, gcomp.graph_id);
        close(fd);
        erhai_mil_destroy(cpu_g);
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }
    *out_zc = ev.zero_copy_surfaces;

    /* Hot timed loop (reusing persistent IOSurfaces on macOS) */
#ifdef __APPLE__
    IOSurfaceRef s_in = use_iosurface ? bench_create_surface(x_sz) : NULL;
    IOSurfaceRef s_out = use_iosurface ? bench_create_surface(x_sz) : NULL;
    if (use_iosurface && s_in && s_out) {
        IOSurfaceLock(s_in, 0, NULL);
        memcpy(IOSurfaceGetBaseAddress(s_in), x, x_sz);
        IOSurfaceUnlock(s_in, 0, NULL);
    }
#endif
    int eval_ok = (ev.stats.cdsp_nodes_run == 4u && ev.stats.gate_fallbacks == 0u);
    for (uint32_t i = 0; i < iters && eval_ok; ++i) {
        uint64_t t0 = bench_now_us();
#ifdef __APPLE__
        if (use_iosurface && s_in && s_out) {
            erhai_npud_graph_eval_req_t req;
            memset(&req, 0, sizeof(req));
            req.graph_id = gcomp.graph_id;
            req.num_inputs = 1u;
            req.num_outputs = 1u;
            req.in_surface_ids[0] = IOSurfaceGetID(s_in);
            req.out_surface_ids[0] = IOSurfaceGetID(s_out);
            req.in_lens[0] = (uint32_t)x_sz;
            req.out_lens[0] = (uint32_t)x_sz;
            erhai_npud_resp_hdr_t rh;
            uint8_t *pl = NULL;
            if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, 110u + i,
                                    &req, (uint32_t)sizeof(req)) != 0 ||
                erhai_npud_recv_resp(fd, &rh, &pl) != 0 || rh.status != 0) {
                eval_ok = 0;
            }
            free(pl);
        } else
#endif
        {
            if (rpc_graph_eval_1to1(fd, 110u + i, gcomp.graph_id, 0u, 0,
                                    x, (uint32_t)x_sz, y_cdsp, (uint32_t)x_sz, &ev) != 0) {
                eval_ok = 0;
            }
        }
        cdsp_t[i] = bench_now_us() - t0;
    }
#ifdef __APPLE__
    if (use_iosurface && s_in && s_out) {
        IOSurfaceLock(s_out, kIOSurfaceLockReadOnly, NULL);
        memcpy(y_cdsp, IOSurfaceGetBaseAddress(s_out), x_sz);
        IOSurfaceUnlock(s_out, kIOSurfaceLockReadOnly, NULL);
    }
    if (s_in) CFRelease(s_in);
    if (s_out) CFRelease(s_out);
#endif

    rpc_graph_unload(fd, 199u, gcomp.graph_id);
    close(fd);

    compare_vec(ERHAI_MIL_DTYPE_I8, y_cdsp, y_cpu, x_sz, out_cos, out_max_err);
    *out_cdsp_p50_ms = (double)median_u64(cdsp_t, iters) / 1000.0;
    *out_cpu_p50_ms = (double)median_u64(cpu_t, iters) / 1000.0;

    erhai_mil_destroy(cpu_g);
    free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
    return (eval_ok && *out_max_err == 0.0) ? 0 : -1;
}

static int run_transformer_workload(const char *sock, int use_iosurface, uint32_t iters,
                                    uint32_t D,
                                    double *out_cdsp_p50_ms, double *out_cpu_p50_ms,
                                    double *out_cos, double *out_max_err,
                                    uint32_t *out_zc) {
    /* Transformer FFN block in MIL Text IR:
     * x(1xD f32) -> rms_norm -> linear(gate, Q4_0) -> silu
     *                        -> linear(up, Q4_0) -> mul -> linear(down, Q4_0) -> add(x) */
    uint32_t layout = erhai_llm_can_v128_4row(D, D) ? ERHAI_LAYOUT_V128_4ROW : ERHAI_LAYOUT_PLANAR;
    size_t wmat_sz = erhai_llm_matrix_bytes(D, D, ERHAI_QUANT_Q4_0, layout);
    size_t norm_sz = (size_t)D * sizeof(float);
    uint32_t off = 0u;
    uint32_t norm_off = off; off += (uint32_t)((norm_sz + 127u) & ~127u);
    uint32_t wg_off = off; off += (uint32_t)((wmat_sz + 127u) & ~127u);
    uint32_t wu_off = off; off += (uint32_t)((wmat_sz + 127u) & ~127u);
    uint32_t wd_off = off; off += (uint32_t)((wmat_sz + 127u) & ~127u);

    uint8_t *weights = (uint8_t *)calloc(1u, off);
    uint8_t *tmp_planar = (uint8_t *)malloc(erhai_llm_matrix_bytes(D, D, ERHAI_QUANT_Q4_0, ERHAI_LAYOUT_PLANAR));
    float *x = (float *)malloc(norm_sz);
    float *y_cdsp = (float *)calloc(D, sizeof(float));
    float *y_cpu = (float *)calloc(D, sizeof(float));
    uint64_t *cdsp_t = (uint64_t *)calloc(iters, sizeof(uint64_t));
    uint64_t *cpu_t = (uint64_t *)calloc(iters, sizeof(uint64_t));
    if (!weights || !tmp_planar || !x || !y_cdsp || !y_cpu || !cdsp_t || !cpu_t) {
        free(weights); free(tmp_planar); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }

    uint32_t seed = 0x2026u;
    for (uint32_t i = 0; i < D; ++i) {
        x[i] = erhai_llm_rand_f32(&seed, 0.5f);
        ((float *)(weights + norm_off))[i] = 0.8f + 0.4f * fabsf(erhai_llm_rand_f32(&seed, 1.0f));
    }
    uint32_t offs[3] = { wg_off, wu_off, wd_off };
    for (int m = 0; m < 3; ++m) {
        erhai_llm_fill_q4_0_matrix(tmp_planar, D, D, &seed, 0.02f);
        if (layout == ERHAI_LAYOUT_V128_4ROW) {
            erhai_llm_repack_q4_0_planar_to_v128(tmp_planar, weights + offs[m], D, D);
        } else {
            memcpy(weights + offs[m], tmp_planar, wmat_sz);
        }
    }
    free(tmp_planar);

    const char *lay_s = (layout == ERHAI_LAYOUT_V128_4ROW) ? "v128_4row" : "planar";
    char ir[2048];
    int ir_len = snprintf(
        ir, sizeof(ir),
        "input %%x : f32[1,%u]\n"
        "%%n = rms_norm(%%x, w_off=%u, w_len=%zu, eps=1e-5)\n"
        "%%g = linear(%%n, M=1, N=%u, K=%u, quant=q4_0, layout=%s, w_off=%u, w_len=%zu)\n"
        "%%s = silu(%%g)\n"
        "%%u = linear(%%n, M=1, N=%u, K=%u, quant=q4_0, layout=%s, w_off=%u, w_len=%zu)\n"
        "%%m = mul(%%s, %%u)\n"
        "%%d = linear(%%m, M=1, N=%u, K=%u, quant=q4_0, layout=%s, w_off=%u, w_len=%zu)\n"
        "%%y = add(%%d, %%x)\n"
        "output %%y\n",
        D, norm_off, norm_sz,
        D, D, lay_s, wg_off, wmat_sz,
        D, D, lay_s, wu_off, wmat_sz,
        D, D, lay_s, wd_off, wmat_sz);

    erhai_mil_compile_desc_t cdesc;
    memset(&cdesc, 0, sizeof(cdesc));
    cdesc.ir_data = ir;
    cdesc.ir_len = (uint32_t)ir_len;
    cdesc.ir_format = ERHAI_MIL_FMT_MIL_TEXT;
    cdesc.weights_data = weights;
    cdesc.weights_len = off;
    cdesc.gate = erhai_mil_gate_default();

    erhai_mil_graph_t *cpu_g = NULL;
    erhai_mil_compile_report_t crep;
    if (erhai_mil_compile(&cdesc, &cpu_g, &crep) != 0 || crep.cdsp_llm_nodes != 3u) {
        fprintf(stderr, "FAIL: transformer local compile failed (llm=%u)\n", crep.cdsp_llm_nodes);
        erhai_mil_destroy(cpu_g);
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }

    erhai_mil_eval_desc_t edesc;
    memset(&edesc, 0, sizeof(edesc));
    edesc.num_inputs = 1u;
    edesc.num_outputs = 1u;
    edesc.inputs[0].host_ptr = x;
    edesc.inputs[0].len = norm_sz;
    edesc.outputs[0].host_ptr = y_cpu;
    edesc.outputs[0].len = norm_sz;
    edesc.flags = ERHAI_MIL_EVAL_FLAG_FORCE_CPU;

    erhai_mil_eval(cpu_g, &edesc, NULL, NULL);
    for (uint32_t i = 0; i < iters; ++i) {
        uint64_t t0 = bench_now_us();
        erhai_mil_eval(cpu_g, &edesc, NULL, NULL);
        cpu_t[i] = bench_now_us() - t0;
    }

    int fd = erhai_npud_connect(sock);
    if (fd < 0) {
        erhai_mil_destroy(cpu_g);
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }

    erhai_npud_graph_compile_resp_t gcomp;
    if (rpc_graph_compile(fd, 200u, ERHAI_MIL_FMT_MIL_TEXT, ir, (uint32_t)ir_len,
                          weights, off, erhai_mil_gate_default(), &gcomp) != 0) {
        fprintf(stderr, "FAIL: transformer daemon GRAPH_COMPILE failed\n");
        close(fd);
        erhai_mil_destroy(cpu_g);
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }

    erhai_npud_graph_eval_resp_t ev;
    if (rpc_graph_eval_1to1(fd, 201u, gcomp.graph_id, 0u, use_iosurface,
                            x, (uint32_t)norm_sz, y_cdsp, (uint32_t)norm_sz, &ev) != 0) {
        fprintf(stderr, "FAIL: transformer daemon first eval failed\n");
        rpc_graph_unload(fd, 202u, gcomp.graph_id);
        close(fd);
        erhai_mil_destroy(cpu_g);
        free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
        return -1;
    }
    *out_zc = ev.zero_copy_surfaces;

#ifdef __APPLE__
    IOSurfaceRef s_in = use_iosurface ? bench_create_surface(norm_sz) : NULL;
    IOSurfaceRef s_out = use_iosurface ? bench_create_surface(norm_sz) : NULL;
    if (use_iosurface && s_in && s_out) {
        IOSurfaceLock(s_in, 0, NULL);
        memcpy(IOSurfaceGetBaseAddress(s_in), x, norm_sz);
        IOSurfaceUnlock(s_in, 0, NULL);
    }
#endif
    int eval_ok = (ev.stats.cdsp_nodes_run == 3u && ev.stats.gate_fallbacks == 0u);
    for (uint32_t i = 0; i < iters && eval_ok; ++i) {
        uint64_t t0 = bench_now_us();
#ifdef __APPLE__
        if (use_iosurface && s_in && s_out) {
            erhai_npud_graph_eval_req_t req;
            memset(&req, 0, sizeof(req));
            req.graph_id = gcomp.graph_id;
            req.num_inputs = 1u;
            req.num_outputs = 1u;
            req.in_surface_ids[0] = IOSurfaceGetID(s_in);
            req.out_surface_ids[0] = IOSurfaceGetID(s_out);
            req.in_lens[0] = (uint32_t)norm_sz;
            req.out_lens[0] = (uint32_t)norm_sz;
            erhai_npud_resp_hdr_t rh;
            uint8_t *pl = NULL;
            if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, 210u + i,
                                    &req, (uint32_t)sizeof(req)) != 0 ||
                erhai_npud_recv_resp(fd, &rh, &pl) != 0 || rh.status != 0) {
                eval_ok = 0;
            }
            free(pl);
        } else
#endif
        {
            if (rpc_graph_eval_1to1(fd, 210u + i, gcomp.graph_id, 0u, 0,
                                    x, (uint32_t)norm_sz, y_cdsp, (uint32_t)norm_sz, &ev) != 0) {
                eval_ok = 0;
            }
        }
        cdsp_t[i] = bench_now_us() - t0;
    }
#ifdef __APPLE__
    if (use_iosurface && s_in && s_out) {
        IOSurfaceLock(s_out, kIOSurfaceLockReadOnly, NULL);
        memcpy(y_cdsp, IOSurfaceGetBaseAddress(s_out), norm_sz);
        IOSurfaceUnlock(s_out, kIOSurfaceLockReadOnly, NULL);
    }
    if (s_in) CFRelease(s_in);
    if (s_out) CFRelease(s_out);
#endif

    rpc_graph_unload(fd, 299u, gcomp.graph_id);
    close(fd);

    compare_vec(ERHAI_MIL_DTYPE_F32, y_cdsp, y_cpu, D, out_cos, out_max_err);
    *out_cdsp_p50_ms = (double)median_u64(cdsp_t, iters) / 1000.0;
    *out_cpu_p50_ms = (double)median_u64(cpu_t, iters) / 1000.0;

    erhai_mil_destroy(cpu_g);
    free(weights); free(x); free(y_cdsp); free(y_cpu); free(cdsp_t); free(cpu_t);
    return (eval_ok && *out_cos > 0.999) ? 0 : -1;
}

static int run_fallback_and_gate_tests(const char *sock, int use_iosurface) {
    printf("\n=== [FALLBACK] Unsupported Op + Accuracy-Gated NaN/Error Auto-Fallback ===\n");
    int fd = erhai_npud_connect(sock);
    if (fd < 0) return -1;
    int fail = 0;

    /* 1. Unsupported op sandwiched between two CDSP ops */
    {
        const uint32_t H = 16u, W = 16u, C = 16u;
        const size_t x_sz = (size_t)H * W * C;
        uint32_t w0_len = 9u * C, b0_len = C * 4u;
        uint32_t w1_len = C * C, b1_len = C * 4u;
        uint32_t off = 0u;
        uint32_t w0_off = off; off += (w0_len + 63u) & ~63u;
        uint32_t b0_off = off; off += (b0_len + 63u) & ~63u;
        uint32_t w1_off = off; off += (w1_len + 63u) & ~63u;
        uint32_t b1_off = off; off += (b1_len + 63u) & ~63u;

        uint8_t *w = (uint8_t *)calloc(1u, off);
        int8_t *x = (int8_t *)malloc(x_sz);
        int8_t *y_got = (int8_t *)calloc(1u, x_sz);
        int8_t *y_ref = (int8_t *)calloc(1u, x_sz);
        fill_i8(x, x_sz, 0x301u);
        fill_i8((int8_t *)(w + w0_off), w0_len, 0x302u);
        fill_bias_i32((int32_t *)(w + b0_off), C, 0x303u);
        fill_i8((int8_t *)(w + w1_off), w1_len, 0x304u);
        fill_bias_i32((int32_t *)(w + b1_off), C, 0x305u);

        char ir[1024];
        int ir_len = snprintf(
            ir, sizeof(ir),
            "{\"inputs\":[{\"name\":\"x\",\"dtype\":\"i8\",\"shape\":[16,16,16]}],"
            "\"layers\":["
            "{\"name\":\"dw\",\"type\":\"depthwise_conv\",\"bottom\":\"x\",\"top\":\"h1\","
            "\"H\":16,\"W\":16,\"C\":16,\"w_off\":%u,\"b_off\":%u,\"mult\":113,\"shift\":12},"
            "{\"name\":\"unk\",\"type\":\"custom_nms_v2\",\"bottom\":\"h1\",\"top\":\"h2\"},"
            "{\"name\":\"pw\",\"type\":\"conv\",\"bottom\":\"h2\",\"top\":\"y\","
            "\"H\":16,\"W\":16,\"Cin\":16,\"Cout\":16,\"w_off\":%u,\"b_off\":%u,\"mult\":97,\"shift\":12,\"has_relu6\":1}"
            "],\"outputs\":[\"y\"]}",
            w0_off, b0_off, w1_off, b1_off);

        erhai_mil_compile_desc_t cd = { ir, (uint32_t)ir_len, ERHAI_MIL_FMT_ESPRESSO_JSON,
                                        w, off, 0u, erhai_mil_gate_default() };
        erhai_mil_graph_t *cg = NULL;
        erhai_mil_compile(&cd, &cg, NULL);
        erhai_mil_eval_desc_t ed;
        memset(&ed, 0, sizeof(ed));
        ed.num_inputs = 1u; ed.num_outputs = 1u;
        ed.inputs[0].host_ptr = x; ed.inputs[0].len = x_sz;
        ed.outputs[0].host_ptr = y_ref; ed.outputs[0].len = x_sz;
        ed.flags = ERHAI_MIL_EVAL_FLAG_FORCE_CPU;
        erhai_mil_eval(cg, &ed, NULL, NULL);

        erhai_npud_graph_compile_resp_t gc;
        erhai_npud_graph_eval_resp_t ev;
        if (rpc_graph_compile(fd, 300u, ERHAI_MIL_FMT_ESPRESSO_JSON, ir, (uint32_t)ir_len,
                              w, off, erhai_mil_gate_default(), &gc) != 0 ||
            rpc_graph_eval_1to1(fd, 301u, gc.graph_id, 0u, use_iosurface,
                                x, (uint32_t)x_sz, y_got, (uint32_t)x_sz, &ev) != 0) {
            fprintf(stderr, "FAIL: unsupported-op fallback RPC failed\n");
            fail = 1;
        } else {
            double cos_v = 0.0, mx = 0.0;
            compare_vec(ERHAI_MIL_DTYPE_I8, y_got, y_ref, x_sz, &cos_v, &mx);
            printf("  [UNSUPPORTED_OP] cdsp_nodes=%u cpu_nodes=%u unsupported_fb=%u max_err=%.0f zc=%u\n",
                   ev.stats.cdsp_nodes_run, ev.stats.cpu_nodes_run,
                   ev.stats.unsupported_fallbacks, mx, ev.zero_copy_surfaces);
            if (ev.stats.cdsp_nodes_run != 2u || ev.stats.unsupported_fallbacks != 1u || mx != 0.0) {
                fail = 1;
            }
            /* Also test accuracy-gate error injection on same vision graph */
            erhai_npud_graph_eval_resp_t ev_err;
            if (rpc_graph_eval_1to1(fd, 302u, gc.graph_id, ERHAI_MIL_EVAL_FLAG_INJECT_ERR,
                                    use_iosurface, x, (uint32_t)x_sz, y_got, (uint32_t)x_sz, &ev_err) != 0) {
                fail = 1;
            } else {
                compare_vec(ERHAI_MIL_DTYPE_I8, y_got, y_ref, x_sz, &cos_v, &mx);
                printf("  [ERR_GATE_FB]    gate_fb=%u reason=%u max_err=%.0f (auto-recovered)\n",
                       ev_err.stats.gate_fallbacks, ev_err.stats.last_fallback_reason, mx);
                if (ev_err.stats.gate_fallbacks < 2u || mx != 0.0) fail = 1;
            }
            rpc_graph_unload(fd, 303u, gc.graph_id);
        }
        erhai_mil_destroy(cg);
        free(w); free(x); free(y_got); free(y_ref);
    }

    /* 2. NaN injection on Q4_0 Linear -> accuracy gate catches NaN & falls back to CPU */
    {
        const uint32_t D = 256u;
        size_t w_sz = erhai_llm_matrix_bytes(D, D, ERHAI_QUANT_Q4_0, ERHAI_LAYOUT_PLANAR);
        size_t v_sz = (size_t)D * sizeof(float);
        uint8_t *w = (uint8_t *)calloc(1u, w_sz);
        float *x = (float *)malloc(v_sz);
        float *y_got = (float *)calloc(D, sizeof(float));
        float *y_ref = (float *)calloc(D, sizeof(float));
        uint32_t seed = 0x404u;
        for (uint32_t i = 0; i < D; ++i) x[i] = erhai_llm_rand_f32(&seed, 0.5f);
        erhai_llm_fill_q4_0_matrix(w, D, D, &seed, 0.05f);

        char ir[512];
        int ir_len = snprintf(
            ir, sizeof(ir),
            "input %%x : f32[1,%u]\n"
            "%%y = linear(%%x, M=1, N=%u, K=%u, quant=q4_0, layout=planar, w_off=0, w_len=%zu)\n"
            "output %%y\n", D, D, D, w_sz);

        erhai_mil_compile_desc_t cd = { ir, (uint32_t)ir_len, ERHAI_MIL_FMT_MIL_TEXT,
                                        w, (uint32_t)w_sz, 0u, erhai_mil_gate_default() };
        erhai_mil_graph_t *cg = NULL;
        erhai_mil_compile(&cd, &cg, NULL);
        erhai_mil_eval_desc_t ed;
        memset(&ed, 0, sizeof(ed));
        ed.num_inputs = 1u; ed.num_outputs = 1u;
        ed.inputs[0].host_ptr = x; ed.inputs[0].len = v_sz;
        ed.outputs[0].host_ptr = y_ref; ed.outputs[0].len = v_sz;
        ed.flags = ERHAI_MIL_EVAL_FLAG_FORCE_CPU;
        erhai_mil_eval(cg, &ed, NULL, NULL);

        erhai_npud_graph_compile_resp_t gc;
        erhai_npud_graph_eval_resp_t ev;
        if (rpc_graph_compile(fd, 310u, ERHAI_MIL_FMT_MIL_TEXT, ir, (uint32_t)ir_len,
                              w, (uint32_t)w_sz, erhai_mil_gate_default(), &gc) != 0 ||
            rpc_graph_eval_1to1(fd, 311u, gc.graph_id, ERHAI_MIL_EVAL_FLAG_INJECT_NAN,
                                use_iosurface, x, (uint32_t)v_sz, y_got, (uint32_t)v_sz, &ev) != 0) {
            fprintf(stderr, "FAIL: NaN-gate fallback RPC failed\n");
            fail = 1;
        } else {
            double cos_v = 0.0, mx = 0.0;
            compare_vec(ERHAI_MIL_DTYPE_F32, y_got, y_ref, D, &cos_v, &mx);
            printf("  [NAN_GATE_FB]    gate_fb=%u reason=%u cos=%.6f max_err=%.6f (auto-recovered)\n",
                   ev.stats.gate_fallbacks, ev.stats.last_fallback_reason, cos_v, mx);
            if (ev.stats.gate_fallbacks != 1u ||
                ev.stats.last_fallback_reason != ERHAI_MIL_FALLBACK_NAN_INF ||
                mx > 1e-6) {
                fail = 1;
            }
            rpc_graph_unload(fd, 312u, gc.graph_id);
        }
        erhai_mil_destroy(cg);
        free(w); free(x); free(y_got); free(y_ref);
    }

    close(fd);
    return fail ? -1 : 0;
}

typedef struct {
    const char *sock;
    int         use_iosurface;
    uint32_t    idx;
    int         rc;
} conc_worker_arg_t;

static void *conc_worker_thread(void *arg) {
    conc_worker_arg_t *w = (conc_worker_arg_t *)arg;
    double cdsp_ms = 0.0, cpu_ms = 0.0, cos_v = 0.0, mx = 0.0;
    uint32_t zc = 0u;
    w->rc = (w->idx % 2u == 0u)
                ? run_vision_workload(w->sock, w->use_iosurface, 3u, &cdsp_ms, &cpu_ms, &cos_v, &mx, &zc)
                : run_transformer_workload(w->sock, w->use_iosurface, 3u, 512u, &cdsp_ms, &cpu_ms, &cos_v, &mx, &zc);
    return NULL;
}

static int run_concurrency_and_kill_test(const char *sock, int use_iosurface, uint32_t n_clients) {
    printf("\n=== [CONCURRENCY & KILL-9] %u Clients + SIGKILL Graph Handle Reclaim ===\n", n_clients);
    pthread_t tids[16];
    conc_worker_arg_t args[16];
    if (n_clients > 16u) n_clients = 16u;

    for (uint32_t i = 0; i < n_clients; ++i) {
        args[i].sock = sock;
        args[i].use_iosurface = use_iosurface;
        args[i].idx = i;
        args[i].rc = -1;
        if (pthread_create(&tids[i], NULL, conc_worker_thread, &args[i]) != 0) return -1;
    }
    int conc_fail = 0;
    for (uint32_t i = 0; i < n_clients; ++i) {
        if (pthread_join(tids[i], NULL) != 0 || args[i].rc != 0) {
            conc_fail = 1;
        }
    }
    printf("  [CONCURRENCY] %u mixed clients: %s\n", n_clients, conc_fail ? "FAIL" : "PASS");

    /* SIGKILL reclaim test */
    erhai_npud_status_t st_before, st_during, st_after;
    if (rpc_status(sock, &st_before) != 0) return -1;

    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t victim = fork();
    if (victim < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (victim == 0) {
        close(pfd[0]);
        int fd = erhai_npud_connect(sock);
        if (fd >= 0) {
            const uint32_t D = 512u;
            size_t w_sz = erhai_llm_matrix_bytes(D, D, ERHAI_QUANT_Q4_0, ERHAI_LAYOUT_PLANAR);
            uint8_t *w = (uint8_t *)calloc(1u, w_sz);
            char ir[256];
            int ir_len = snprintf(ir, sizeof(ir),
                                  "input %%x : f32[1,%u]\n"
                                  "%%y = linear(%%x, M=1, N=%u, K=%u, quant=q4_0, w_off=0, w_len=%zu)\n"
                                  "output %%y\n", D, D, D, w_sz);
            erhai_npud_graph_compile_resp_t gc;
            if (rpc_graph_compile(fd, 400u, ERHAI_MIL_FMT_MIL_TEXT, ir, (uint32_t)ir_len,
                                  w, (uint32_t)w_sz, erhai_mil_gate_default(), &gc) == 0) {
                char ok = '1';
                if (write(pfd[1], &ok, 1) == 1) {
                    for (;;) pause();
                }
            }
            free(w);
            close(fd);
        }
        _exit(1);
    }
    close(pfd[1]);
    char sig = 0;
    ssize_t rn = read(pfd[0], &sig, 1);
    close(pfd[0]);
    if (rn != 1) {
        kill(victim, SIGKILL);
        waitpid(victim, NULL, 0);
        return -1;
    }

    rpc_status(sock, &st_during);
    kill(victim, SIGKILL);
    waitpid(victim, NULL, 0);

    int reclaimed = 0;
    for (int k = 0; k < 30; ++k) {
        bench_sleep_ms(50u);
        if (rpc_status(sock, &st_after) == 0 &&
            st_after.active_graphs == st_before.active_graphs &&
            st_after.active_mappings == st_before.active_mappings) {
            reclaimed = 1;
            break;
        }
    }
    printf("  [KILL-9] graphs: %u -> %u -> %u, mappings: %u -> %u -> %u (%s)\n",
           st_before.active_graphs, st_during.active_graphs, st_after.active_graphs,
           st_before.active_mappings, st_during.active_mappings, st_after.active_mappings,
           reclaimed ? "PASS" : "FAIL");
    return (!conc_fail && reclaimed && st_during.active_graphs > st_before.active_graphs) ? 0 : -1;
}

int main(int argc, char **argv) {
    const char *sock = ERHAI_NPUD_DEFAULT_SOCK;
    uint32_t rounds = 5u;
    uint32_t iters = 10u;
    uint32_t dim = 2048u;
    uint32_t n_clients = 4u;
    int use_iosurface = 1;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) sock = argv[++i];
        else if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) rounds = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) iters = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--dim") == 0 && i + 1 < argc) dim = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--clients") == 0 && i + 1 < argc) n_clients = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--inline") == 0 || strcmp(argv[i], "--mock") == 0) use_iosurface = 0;
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: %s [--socket <path>] [--rounds <N>] [--iters <N>] [--dim <D>] [--clients <N>] [--inline]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

#ifndef __APPLE__
    use_iosurface = 0;
#endif

    printf("=== erhai-npu-mil-bench (N6-2 CoreML/Espresso/MIL Zero-Copy Verification) ===\n");
    printf("socket=%s rounds=%u iters=%u dim=%u iosurface=%d\n",
           sock, rounds, iters, dim, use_iosurface);

    int fail = 0;
    double vis_cdsp_sum = 0.0, vis_cpu_sum = 0.0;
    double tf_cdsp_sum = 0.0, tf_cpu_sum = 0.0;

    printf("\n=== [STEADY-STATE] %u-Round Vision (.espresso.net) & Transformer (MIL) ===\n", rounds);
    for (uint32_t r = 1u; r <= rounds; ++r) {
        double vc = 0.0, vcpu = 0.0, vcos = 0.0, vmx = 0.0;
        uint32_t vzc = 0u;
        int vrc = run_vision_workload(sock, use_iosurface, iters, &vc, &vcpu, &vcos, &vmx, &vzc);

        double tc = 0.0, tcpu = 0.0, tcos = 0.0, tmx = 0.0;
        uint32_t tzc = 0u;
        int trc = run_transformer_workload(sock, use_iosurface, iters, dim, &tc, &tcpu, &tcos, &tmx, &tzc);

        printf("  Round %u/%u | Vision: CDSP=%.3f ms CPU=%.3f ms (%.2fx) cos=%.6f max_err=%.0f zc=%u [%s]"
               " | Transformer(D=%u): CDSP=%.3f ms CPU=%.3f ms (%.2fx) cos=%.6f max_err=%.5f zc=%u [%s]\n",
               r, rounds,
               vc, vcpu, (vc > 0.0 ? vcpu / vc : 0.0), vcos, vmx, vzc, vrc == 0 ? "PASS" : "FAIL",
               dim, tc, tcpu, (tc > 0.0 ? tcpu / tc : 0.0), tcos, tmx, tzc, trc == 0 ? "PASS" : "FAIL");
        if (vrc != 0 || trc != 0) fail = 1;
        vis_cdsp_sum += vc; vis_cpu_sum += vcpu;
        tf_cdsp_sum += tc; tf_cpu_sum += tcpu;
    }

    if (rounds > 0u) {
        double vc_avg = vis_cdsp_sum / (double)rounds;
        double vcpu_avg = vis_cpu_sum / (double)rounds;
        double tc_avg = tf_cdsp_sum / (double)rounds;
        double tcpu_avg = tf_cpu_sum / (double)rounds;
        printf("  SUMMARY (%u rounds): Vision avg CDSP=%.3f ms vs CPU=%.3f ms (%.2fx) | "
               "Transformer avg CDSP=%.3f ms vs CPU=%.3f ms (%.2fx)\n",
               rounds, vc_avg, vcpu_avg, (vc_avg > 0.0 ? vcpu_avg / vc_avg : 0.0),
               tc_avg, tcpu_avg, (tc_avg > 0.0 ? tcpu_avg / tc_avg : 0.0));
    }

    if (run_fallback_and_gate_tests(sock, use_iosurface) != 0) fail = 1;
    if (run_concurrency_and_kill_test(sock, use_iosurface, n_clients) != 0) fail = 1;

    erhai_npud_status_t st_end;
    if (rpc_status(sock, &st_end) == 0) {
        printf("\n=== [FINAL DAEMON STATUS] active_graphs=%u active_mappings=%u total_reqs=%llu failed=%llu ===\n",
               st_end.active_graphs, st_end.active_mappings,
               (unsigned long long)st_end.total_requests,
               (unsigned long long)st_end.failed_requests);
        if (st_end.active_graphs != 0u || st_end.active_mappings != 0u) fail = 1;
    } else {
        fail = 1;
    }

    printf("\nerhai-npu-mil-bench: %s\n", fail ? "FAIL" : "ALL PASS");
    return fail ? 1 : 0;
}
