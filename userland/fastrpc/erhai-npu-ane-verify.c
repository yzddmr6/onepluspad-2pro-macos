/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * erhai-npu-ane-verify: End-to-end verification tool for N6-3 Clean-Room
 * Virtual ANE kernel driver (AppleVirtIONeuralEngineDevice / H11ANEIn) +
 * erhai-npud --ane-bridge + Hexagon v79 CDSP execution.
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
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurface.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif

#include "../../drivers/common/ane/VirtualAneAbi.h"
#include "erhai_llm_abi.h"
#include "erhai_llm_ref.h"
#include "erhai_mil_graph.h"
#include "erhai_ml_abi.h"

#ifdef __APPLE__
static uint64_t now_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}
#endif

static uint32_t xorshift32(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

/* Build Vision MobileNetV2 .espresso.net JSON (dw3x3 + pw1x1+relu6) + weights */
static int build_vision_model(char *ir_buf, size_t ir_cap,
                              uint8_t **out_weights, uint32_t *out_weights_len,
                              uint8_t **out_input, uint32_t *out_in_len,
                              uint32_t *out_out_len) {
    const uint32_t H = 28u, W = 28u, C = 32u, Cout = 32u;
    uint32_t in_bytes = H * W * C;
    uint32_t out_bytes = H * W * Cout;
    uint32_t dw_w_bytes = C * 9u;
    uint32_t dw_b_bytes = C * 4u;
    uint32_t pw_w_bytes = Cout * C;
    uint32_t pw_b_bytes = Cout * 4u;

    uint32_t off_dw_w = 0u;
    uint32_t off_dw_b = (off_dw_w + dw_w_bytes + 63u) & ~63u;
    uint32_t off_pw_w = (off_dw_b + dw_b_bytes + 63u) & ~63u;
    uint32_t off_pw_b = (off_pw_w + pw_w_bytes + 63u) & ~63u;
    uint32_t total_w = (off_pw_b + pw_b_bytes + 63u) & ~63u;

    int n = snprintf(ir_buf, ir_cap,
        "{\"inputs\":[{\"name\":\"x\",\"dtype\":\"i8\",\"shape\":[%u,%u,%u]}],"
        "\"layers\":["
        "{\"name\":\"dw0\",\"type\":\"depthwise_conv\",\"bottom\":\"x\",\"top\":\"h0\","
        "\"H\":%u,\"W\":%u,\"C\":%u,\"w_off\":%u,\"b_off\":%u,\"mult\":113,\"shift\":12,\"out_min\":-128,\"out_max\":127},"
        "{\"name\":\"pw0\",\"type\":\"conv\",\"bottom\":\"h0\",\"top\":\"y\","
        "\"H\":%u,\"W\":%u,\"Cin\":%u,\"Cout\":%u,\"w_off\":%u,\"b_off\":%u,\"mult\":97,\"shift\":13,\"has_relu6\":1,\"out_min\":0,\"out_max\":127}"
        "],\"outputs\":[\"y\"]}",
        H, W, C,
        H, W, C, off_dw_w, off_dw_b,
        H, W, C, Cout, off_pw_w, off_pw_b);
    if (n <= 0 || (size_t)n >= ir_cap) return -1;

    uint8_t *w = (uint8_t *)calloc(1u, total_w);
    uint8_t *in = (uint8_t *)calloc(1u, in_bytes);
    if (!w || !in) { free(w); free(in); return -1; }

    uint32_t rng = 0x13579bdfu;
    for (uint32_t i = 0; i < dw_w_bytes; ++i) ((int8_t *)(w + off_dw_w))[i] = (int8_t)((int)(xorshift32(&rng) % 15u) - 7);
    for (uint32_t i = 0; i < C; ++i) ((int32_t *)(w + off_dw_b))[i] = (int32_t)((int)(xorshift32(&rng) % 33u) - 16);
    for (uint32_t i = 0; i < pw_w_bytes; ++i) ((int8_t *)(w + off_pw_w))[i] = (int8_t)((int)(xorshift32(&rng) % 15u) - 7);
    for (uint32_t i = 0; i < Cout; ++i) ((int32_t *)(w + off_pw_b))[i] = (int32_t)((int)(xorshift32(&rng) % 33u) - 16);
    for (uint32_t i = 0; i < in_bytes; ++i) ((int8_t *)in)[i] = (int8_t)((int)(xorshift32(&rng) % 63u) - 31);

    *out_weights = w;
    *out_weights_len = total_w;
    *out_input = in;
    *out_in_len = in_bytes;
    *out_out_len = out_bytes;
    return n;
}

/* Build Transformer MIL text block (D=2048 rms_norm + linear Q4_0 + silu) */
static int build_transformer_model(char *ir_buf, size_t ir_cap,
                                   uint8_t **out_weights, uint32_t *out_weights_len,
                                   float **out_input, uint32_t *out_in_len,
                                   uint32_t *out_out_len) {
    const uint32_t K = 2048u, N = 256u;
    const uint32_t q4_bytes = (uint32_t)erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_Q4_0, ERHAI_LAYOUT_PLANAR);
    uint32_t norm_bytes = K * (uint32_t)sizeof(float);
    uint32_t off_norm = 0u;
    uint32_t off_w = (off_norm + norm_bytes + 127u) & ~127u;
    uint32_t total_w = (off_w + q4_bytes + 127u) & ~127u;

    int n = snprintf(ir_buf, ir_cap,
        "input %%x : f32[1,%u]\n"
        "%%h0 = rms_norm(%%x, w_off=%u, w_len=%u, eps=1e-5)\n"
        "%%h1 = linear(%%h0, M=1, N=%u, K=%u, quant=q4_0, layout=planar, w_off=%u, w_len=%u)\n"
        "%%y = silu(%%h1)\n"
        "output %%y\n",
        K, off_norm, norm_bytes, N, K, off_w, q4_bytes);
    if (n <= 0 || (size_t)n >= ir_cap) return -1;

    uint8_t *w = (uint8_t *)calloc(1u, total_w);
    float *in = (float *)calloc(K, sizeof(float));
    if (!w || !in) { free(w); free(in); return -1; }

    uint32_t rng = 0x2468ace0u;
    float *nw = (float *)(w + off_norm);
    for (uint32_t i = 0; i < K; ++i) {
        nw[i] = 0.8f + 0.4f * (float)(xorshift32(&rng) & 255u) / 255.0f;
        in[i] = ((float)(int)(xorshift32(&rng) % 201u) - 100.0f) * 0.01f;
    }
    erhai_llm_fill_q4_0_matrix(w + off_w, N, K, &rng, 0.02f);

    *out_weights = w;
    *out_weights_len = total_w;
    *out_input = in;
    *out_in_len = K * (uint32_t)sizeof(float);
    *out_out_len = N * (uint32_t)sizeof(float);
    return n;
}

#ifdef __APPLE__
static IOSurfaceRef create_surface(size_t bytes) {
    size_t alloc = (bytes + 4095u) & ~(size_t)4095u;
    if (alloc == 0u) alloc = 4096u;
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!props) return NULL;
    int32_t w = (int32_t)alloc;
    int32_t h = 1;
    int32_t bpe = 1;
    CFNumberRef nw = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &w);
    CFNumberRef nh = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &h);
    CFNumberRef nb = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &bpe);
    CFDictionarySetValue(props, kIOSurfaceWidth, nw);
    CFDictionarySetValue(props, kIOSurfaceHeight, nh);
    CFDictionarySetValue(props, kIOSurfaceBytesPerElement, nb);
    CFStringRef kglobal = CFStringCreateWithCString(
        kCFAllocatorDefault, "IOSurfaceIsGlobal", kCFStringEncodingUTF8);
    if (kglobal) {
        CFDictionarySetValue(props, kglobal, kCFBooleanTrue);
        CFRelease(kglobal);
    }
    IOSurfaceRef sf = IOSurfaceCreate(props);
    CFRelease(nw);
    CFRelease(nh);
    CFRelease(nb);
    CFRelease(props);
    return sf;
}

static io_connect_t open_ane_client(const char *svc_name) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(svc_name));
    if (!svc) return IO_OBJECT_NULL;
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), ErhaiAneClientTypeApp, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) return IO_OBJECT_NULL;
    return conn;
}

static int run_device_info_test(void) {
    printf("=== [1/3] _ANEDeviceInfo & IOKit Service Verification ===\n");
    void *ane_fw = dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_NOW);
    void *cml_fw = dlopen("/System/Library/Frameworks/CoreML.framework/CoreML", RTLD_NOW);
    printf("dlopen: AppleNeuralEngine=%s CoreML=%s\n", ane_fw ? "OK" : "FAIL", cml_fw ? "OK" : "FAIL");
    if (!ane_fw) return 1;

    Class di = objc_getClass("_ANEDeviceInfo");
    if (!di) { fprintf(stderr, "FAIL: _ANEDeviceInfo class missing\n"); return 1; }

    typedef BOOL (*fn_bool_t)(id, SEL);
    typedef uint32_t (*fn_u32_t)(id, SEL);
    typedef int64_t (*fn_i64_t)(id, SEL);
    typedef id (*fn_id_t)(id, SEL);
    typedef const char *(*fn_cstr_t)(id, SEL);

    BOOL hasANE = ((fn_bool_t)objc_msgSend)((id)di, sel_registerName("hasANE"));
    BOOL isVM = ((fn_bool_t)objc_msgSend)((id)di, sel_registerName("isVirtualMachine"));
    uint32_t numANEs = ((fn_u32_t)objc_msgSend)((id)di, sel_registerName("numANEs"));
    uint32_t numCores = ((fn_u32_t)objc_msgSend)((id)di, sel_registerName("numANECores"));
    int64_t boardType = ((fn_i64_t)objc_msgSend)((id)di, sel_registerName("aneBoardType"));
    id subObj = ((fn_id_t)objc_msgSend)((id)di, sel_registerName("aneSubType"));
    id archObj = ((fn_id_t)objc_msgSend)((id)di, sel_registerName("aneArchitectureType"));
    const char *subStr = subObj ? ((fn_cstr_t)objc_msgSend)(subObj, sel_registerName("UTF8String")) : "nil";
    const char *archStr = archObj ? ((fn_cstr_t)objc_msgSend)(archObj, sel_registerName("UTF8String")) : "nil";

    printf("_ANEDeviceInfo: hasANE=%s numANEs=%u numANECores=%u aneBoardType=%lld aneSubType=%s aneArch=%s isVM=%s\n",
           hasANE ? "YES" : "NO", numANEs, numCores, (long long)boardType, subStr, archStr, isVM ? "YES" : "NO");

    if (cml_fw) {
        Class mlcd = objc_getClass("MLComputeDevice");
        if (mlcd) {
            id devs = ((fn_id_t)objc_msgSend)((id)mlcd, sel_registerName("allComputeDevices"));
            id desc = devs ? ((fn_id_t)objc_msgSend)(devs, sel_registerName("description")) : NULL;
            const char *dstr = desc ? ((fn_cstr_t)objc_msgSend)(desc, sel_registerName("UTF8String")) : "nil";
            printf("MLComputeDevice.allComputeDevices: %s\n", dstr);
        }
    }

    /* Check both AppleVirtIONeuralEngineDevice and H11ANEIn kernel services */
    io_connect_t cVirt = open_ane_client(ERHAI_ANE_SERVICE_VIRTIO);
    io_connect_t cH11 = open_ane_client(ERHAI_ANE_SERVICE_H11);
    if (cVirt == IO_OBJECT_NULL || cH11 == IO_OBJECT_NULL) {
        fprintf(stderr, "FAIL: IOServiceOpen VirtIO=%u H11=%u\n", (unsigned)cVirt, (unsigned)cH11);
        if (cVirt) IOServiceClose(cVirt);
        if (cH11) IOServiceClose(cH11);
        return 1;
    }

    ErhaiAneDeviceInfoOut info;
    memset(&info, 0, sizeof(info));
    size_t out_sz = sizeof(info);
    kern_return_t kr = IOConnectCallStructMethod(cVirt, ErhaiAneSelGetInfo, NULL, 0, &info, &out_sz);
    IOServiceClose(cVirt);
    IOServiceClose(cH11);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "FAIL: ErhaiAneSelGetInfo kr=0x%x\n", kr);
        return 1;
    }
    printf("Kernel VirtualANE: abi=%u num_anes=%u num_cores=%u broker_online=%u cdsp_online=%u gen=%llu clients=%u models=%u backend=%s\n",
           info.abi_version, info.num_anes, info.num_cores, info.broker_online,
           info.cdsp_online, (unsigned long long)info.cdsp_generation,
           info.active_clients, info.active_models, info.backend_name);

    if (!hasANE || numANEs < 1u || numCores < 16u) {
        fprintf(stderr, "FAIL: _ANEDeviceInfo online criteria not met (hasANE=%d numANEs=%u numCores=%u)\n",
                (int)hasANE, numANEs, numCores);
        return 1;
    }
    if (!info.broker_online || !info.cdsp_online) {
        fprintf(stderr, "FAIL: broker_online=%u cdsp_online=%u\n", info.broker_online, info.cdsp_online);
        return 1;
    }
    printf("PASS [1/3]: _ANEDeviceInfo ONLINE + Kernel VirtualANE + erhai-npud Broker READY\n");
    return 0;
}

static int run_e2e_mil_test(void) {
    printf("=== [2/3] End-to-End MIL/Espresso via Virtual ANE -> erhai-npud -> Hexagon CDSP ===\n");
    io_connect_t conn = open_ane_client(ERHAI_ANE_SERVICE_VIRTIO);
    if (conn == IO_OBJECT_NULL) {
        fprintf(stderr, "FAIL: cannot open %s\n", ERHAI_ANE_SERVICE_VIRTIO);
        return 1;
    }

    int fail = 0;
    /* --- 2A. Vision MobileNetV2 .espresso.net --- */
    {
        char ir[2048];
        uint8_t *w_buf = NULL, *in_buf = NULL;
        uint32_t w_len = 0, in_len = 0, out_len = 0;
        int ir_len = build_vision_model(ir, sizeof(ir), &w_buf, &w_len, &in_buf, &in_len, &out_len);
        if (ir_len <= 0) { IOServiceClose(conn); return 1; }

        IOSurfaceRef sf_w = create_surface(w_len);
        IOSurfaceRef sf_in = create_surface(in_len);
        IOSurfaceRef sf_out = create_surface(out_len);
        IOSurfaceLock(sf_w, 0, NULL); memcpy(IOSurfaceGetBaseAddress(sf_w), w_buf, w_len); IOSurfaceUnlock(sf_w, 0, NULL);
        IOSurfaceLock(sf_in, 0, NULL); memcpy(IOSurfaceGetBaseAddress(sf_in), in_buf, in_len); IOSurfaceUnlock(sf_in, 0, NULL);

        ErhaiAneCompileIn cin;
        memset(&cin, 0, sizeof(cin));
        cin.ir_format = ERHAI_MIL_FMT_ESPRESSO_JSON;
        cin.ir_surface_id = 0u;
        cin.ir_len = (uint32_t)ir_len;
        memcpy(cin.inline_ir, ir, (size_t)ir_len);
        cin.weights_surface_id = IOSurfaceGetID(sf_w);
        cin.weights_len = w_len;
        cin.enable_gate = 1u;
        cin.verify_first_run = 1u;
        cin.min_cosine_x1e6 = 999000u;
        cin.max_abs_err_x1e6 = 10000u;
        cin.max_int_err = 0;

        ErhaiAneCompileOut cout;
        memset(&cout, 0, sizeof(cout));
        size_t csz = sizeof(cout);
        kern_return_t kr = IOConnectCallStructMethod(conn, ErhaiAneSelCompileModel, &cin, sizeof(cin), &cout, &csz);
        if (kr != KERN_SUCCESS || cout.model_handle == 0u) {
            fprintf(stderr, "FAIL Vision compile kr=0x%x status=%d\n", kr, cout.status);
            fail = 1;
        } else {
            ErhaiAneModelOpIn lin = { cout.model_handle, 0u };
            ErhaiAneModelOpOut lout;
            size_t lsz = sizeof(lout);
            kr = IOConnectCallStructMethod(conn, ErhaiAneSelLoadModel, &lin, sizeof(lin), &lout, &lsz);

            ErhaiAneEvalIn ein;
            memset(&ein, 0, sizeof(ein));
            ein.model_handle = cout.model_handle;
            ein.num_inputs = 1u;
            ein.num_outputs = 1u;
            ein.in_surface_ids[0] = IOSurfaceGetID(sf_in);
            ein.out_surface_ids[0] = IOSurfaceGetID(sf_out);
            ein.in_lens[0] = in_len;
            ein.out_lens[0] = out_len;

            ErhaiAneEvalOut eout;
            memset(&eout, 0, sizeof(eout));
            size_t esz = sizeof(eout);
            uint64_t t0 = now_us();
            kr = IOConnectCallStructMethod(conn, ErhaiAneSelEvaluate, &ein, sizeof(ein), &eout, &esz);
            uint64_t dt = now_us() - t0;

            printf("Vision (.espresso.net via VirtANE): kr=0x%x handle=%u cdsp=%u cpu=%u zc=%u cos=%.6f max_err=%.6f dsp=%llu us wall=%llu us\n",
                   kr, cout.model_handle, eout.cdsp_nodes_run, eout.cpu_nodes_run,
                   eout.zero_copy_surfaces, (double)eout.worst_cos_x1e6 / 1e6,
                   (double)eout.max_abs_err_x1e6 / 1e6,
                   (unsigned long long)eout.dsp_us, (unsigned long long)dt);

            if (kr != KERN_SUCCESS || eout.cdsp_nodes_run < 2u || eout.zero_copy_surfaces < 2u || eout.worst_cos_x1e6 < 999000u) {
                fprintf(stderr, "FAIL Vision eval criteria\n");
                fail = 1;
            }

            ErhaiAneModelOpOut uout;
            size_t usz = sizeof(uout);
            (void)IOConnectCallStructMethod(conn, ErhaiAneSelUnloadModel, &lin, sizeof(lin), &uout, &usz);
        }

        CFRelease(sf_w);
        CFRelease(sf_in);
        CFRelease(sf_out);
        free(w_buf);
        free(in_buf);
    }

    /* --- 2B. Transformer MIL D=2048 + NaN Accuracy-Gate Fallback --- */
    {
        char ir[2048];
        uint8_t *w_buf = NULL;
        float *in_buf = NULL;
        uint32_t w_len = 0, in_len = 0, out_len = 0;
        int ir_len = build_transformer_model(ir, sizeof(ir), &w_buf, &w_len, &in_buf, &in_len, &out_len);
        if (ir_len <= 0) { IOServiceClose(conn); return 1; }

        IOSurfaceRef sf_w = create_surface(w_len);
        IOSurfaceRef sf_in = create_surface(in_len);
        IOSurfaceRef sf_out = create_surface(out_len);
        IOSurfaceLock(sf_w, 0, NULL); memcpy(IOSurfaceGetBaseAddress(sf_w), w_buf, w_len); IOSurfaceUnlock(sf_w, 0, NULL);
        IOSurfaceLock(sf_in, 0, NULL); memcpy(IOSurfaceGetBaseAddress(sf_in), in_buf, in_len); IOSurfaceUnlock(sf_in, 0, NULL);

        ErhaiAneCompileIn cin;
        memset(&cin, 0, sizeof(cin));
        cin.ir_format = ERHAI_MIL_FMT_MIL_TEXT;
        cin.ir_surface_id = 0u;
        cin.ir_len = (uint32_t)ir_len;
        memcpy(cin.inline_ir, ir, (size_t)ir_len);
        cin.weights_surface_id = IOSurfaceGetID(sf_w);
        cin.weights_len = w_len;
        cin.enable_gate = 1u;
        cin.verify_first_run = 1u;
        cin.min_cosine_x1e6 = 999000u;
        cin.max_abs_err_x1e6 = 10000u;

        ErhaiAneCompileOut cout;
        memset(&cout, 0, sizeof(cout));
        size_t csz = sizeof(cout);
        kern_return_t kr = IOConnectCallStructMethod(conn, ErhaiAneSelCompileModel, &cin, sizeof(cin), &cout, &csz);
        if (kr != KERN_SUCCESS || cout.model_handle == 0u) {
            fprintf(stderr, "FAIL Transformer compile kr=0x%x status=%d\n", kr, cout.status);
            fail = 1;
        } else {
            ErhaiAneEvalIn ein;
            memset(&ein, 0, sizeof(ein));
            ein.model_handle = cout.model_handle;
            ein.num_inputs = 1u;
            ein.num_outputs = 1u;
            ein.in_surface_ids[0] = IOSurfaceGetID(sf_in);
            ein.out_surface_ids[0] = IOSurfaceGetID(sf_out);
            ein.in_lens[0] = in_len;
            ein.out_lens[0] = out_len;

            ErhaiAneEvalOut eout;
            memset(&eout, 0, sizeof(eout));
            size_t esz = sizeof(eout);
            uint64_t t0 = now_us();
            kr = IOConnectCallStructMethod(conn, ErhaiAneSelEvaluate, &ein, sizeof(ein), &eout, &esz);
            uint64_t dt = now_us() - t0;
            printf("Transformer (MIL D=2048 via VirtANE): kr=0x%x handle=%u cdsp=%u cpu=%u zc=%u cos=%.6f max_err=%.6f dsp=%llu us wall=%llu us\n",
                   kr, cout.model_handle, eout.cdsp_nodes_run, eout.cpu_nodes_run,
                   eout.zero_copy_surfaces, (double)eout.worst_cos_x1e6 / 1e6,
                   (double)eout.max_abs_err_x1e6 / 1e6,
                   (unsigned long long)eout.dsp_us, (unsigned long long)dt);
            if (kr != KERN_SUCCESS || eout.cdsp_nodes_run < 1u || eout.zero_copy_surfaces < 2u || eout.worst_cos_x1e6 < 999000u) {
                fprintf(stderr, "FAIL Transformer eval criteria\n");
                fail = 1;
            }

            /* NaN gate fallback check */
            ein.flags = ERHAI_MIL_EVAL_FLAG_INJECT_NAN;
            memset(&eout, 0, sizeof(eout));
            esz = sizeof(eout);
            kr = IOConnectCallStructMethod(conn, ErhaiAneSelEvaluate, &ein, sizeof(ein), &eout, &esz);
            printf("Transformer NaN Gate Fallback: kr=0x%x gate_fb=%u reason=%u cos=%.6f\n",
                   kr, eout.gate_fallbacks, eout.last_fallback_reason, (double)eout.worst_cos_x1e6 / 1e6);
            if (kr != KERN_SUCCESS || eout.gate_fallbacks < 1u || eout.last_fallback_reason != ERHAI_MIL_FALLBACK_NAN_INF) {
                fprintf(stderr, "FAIL NaN gate fallback criteria\n");
                fail = 1;
            }

            ErhaiAneModelOpIn uin = { cout.model_handle, 0u };
            ErhaiAneModelOpOut uout;
            size_t usz = sizeof(uout);
            (void)IOConnectCallStructMethod(conn, ErhaiAneSelUnloadModel, &uin, sizeof(uin), &uout, &usz);
        }

        CFRelease(sf_w);
        CFRelease(sf_in);
        CFRelease(sf_out);
        free(w_buf);
        free(in_buf);
    }

    IOServiceClose(conn);
    if (!fail) printf("PASS [2/3]: End-to-End MIL/Espresso + IOSurface Zero-Copy -> Hexagon CDSP VERIFIED\n");
    return fail;
}

typedef struct {
    int tid;
    int fail;
} stress_worker_t;

static void *stress_worker_fn(void *arg) {
    stress_worker_t *w = (stress_worker_t *)arg;
    io_connect_t conn = open_ane_client(ERHAI_ANE_SERVICE_VIRTIO);
    if (conn == IO_OBJECT_NULL) { w->fail = 1; return NULL; }

    char ir[2048];
    uint8_t *w_buf = NULL, *in_buf = NULL;
    uint32_t w_len = 0, in_len = 0, out_len = 0;
    int ir_len = build_vision_model(ir, sizeof(ir), &w_buf, &w_len, &in_buf, &in_len, &out_len);
    if (ir_len <= 0) { IOServiceClose(conn); w->fail = 1; return NULL; }

    IOSurfaceRef sf_w = create_surface(w_len);
    IOSurfaceRef sf_in = create_surface(in_len);
    IOSurfaceRef sf_out = create_surface(out_len);
    IOSurfaceLock(sf_w, 0, NULL); memcpy(IOSurfaceGetBaseAddress(sf_w), w_buf, w_len); IOSurfaceUnlock(sf_w, 0, NULL);
    IOSurfaceLock(sf_in, 0, NULL); memcpy(IOSurfaceGetBaseAddress(sf_in), in_buf, in_len); IOSurfaceUnlock(sf_in, 0, NULL);

    ErhaiAneCompileIn cin;
    memset(&cin, 0, sizeof(cin));
    cin.ir_format = ERHAI_MIL_FMT_ESPRESSO_JSON;
    cin.ir_len = (uint32_t)ir_len;
    memcpy(cin.inline_ir, ir, (size_t)ir_len);
    cin.weights_surface_id = IOSurfaceGetID(sf_w);
    cin.weights_len = w_len;
    cin.enable_gate = 1u;
    cin.verify_first_run = 1u;
    cin.min_cosine_x1e6 = 999000u;

    ErhaiAneCompileOut cout;
    memset(&cout, 0, sizeof(cout));
    size_t csz = sizeof(cout);
    kern_return_t kr = IOConnectCallStructMethod(conn, ErhaiAneSelCompileModel, &cin, sizeof(cin), &cout, &csz);
    if (kr != KERN_SUCCESS || cout.model_handle == 0u) {
        w->fail = 1;
    } else {
        for (int iter = 0; iter < 4; ++iter) {
            ErhaiAneEvalIn ein;
            memset(&ein, 0, sizeof(ein));
            ein.model_handle = cout.model_handle;
            ein.num_inputs = 1u;
            ein.num_outputs = 1u;
            ein.in_surface_ids[0] = IOSurfaceGetID(sf_in);
            ein.out_surface_ids[0] = IOSurfaceGetID(sf_out);
            ein.in_lens[0] = in_len;
            ein.out_lens[0] = out_len;
            ErhaiAneEvalOut eout;
            memset(&eout, 0, sizeof(eout));
            size_t esz = sizeof(eout);
            kr = IOConnectCallStructMethod(conn, ErhaiAneSelEvaluate, &ein, sizeof(ein), &eout, &esz);
            if (kr != KERN_SUCCESS || eout.cdsp_nodes_run < 2u || eout.worst_cos_x1e6 < 999000u) {
                w->fail = 1;
                break;
            }
        }
        ErhaiAneModelOpIn uin = { cout.model_handle, 0u };
        ErhaiAneModelOpOut uout;
        size_t usz = sizeof(uout);
        (void)IOConnectCallStructMethod(conn, ErhaiAneSelUnloadModel, &uin, sizeof(uin), &uout, &usz);
    }

    CFRelease(sf_w);
    CFRelease(sf_in);
    CFRelease(sf_out);
    free(w_buf);
    free(in_buf);
    IOServiceClose(conn);
    return NULL;
}

static int run_stress_and_failclosed_test(void) {
    printf("=== [3/3] 4-Client Concurrency, SIGKILL Reclaim & Fail-Closed Tests ===\n");
    int fail = 0;

    /* 3A. SIGKILL child reclaim (fork before any IOSurface in child; child uses inline MIL IR) */
    {
        int pfd[2];
        if (pipe(pfd) != 0) return 1;
        pid_t pid = fork();
        if (pid == 0) {
            close(pfd[0]);
            io_connect_t c = open_ane_client(ERHAI_ANE_SERVICE_VIRTIO);
            if (c != IO_OBJECT_NULL) {
                const char *simple_mil =
                    "input %x : f32[1,64]\n"
                    "%y = silu(%x)\n"
                    "output %y\n";
                ErhaiAneCompileIn cin;
                memset(&cin, 0, sizeof(cin));
                cin.ir_format = ERHAI_MIL_FMT_MIL_TEXT;
                cin.ir_len = (uint32_t)strlen(simple_mil);
                memcpy(cin.inline_ir, simple_mil, cin.ir_len);
                cin.enable_gate = 1u;
                ErhaiAneCompileOut cout;
                memset(&cout, 0, sizeof(cout));
                size_t csz = sizeof(cout);
                kern_return_t kr = IOConnectCallStructMethod(c, ErhaiAneSelCompileModel, &cin, sizeof(cin), &cout, &csz);
                char ok = (kr == KERN_SUCCESS && cout.model_handle != 0u) ? '1' : '0';
                (void)write(pfd[1], &ok, 1);
                for (;;) pause();
            }
            char no = '0';
            (void)write(pfd[1], &no, 1);
            _exit(1);
        }
        close(pfd[1]);
        char ch = '0';
        (void)read(pfd[0], &ch, 1);
        close(pfd[0]);

        io_connect_t mon = open_ane_client(ERHAI_ANE_SERVICE_VIRTIO);
        ErhaiAneDeviceInfoOut before, after;
        memset(&before, 0, sizeof(before));
        memset(&after, 0, sizeof(after));
        size_t sz = sizeof(before);
        (void)IOConnectCallStructMethod(mon, ErhaiAneSelGetInfo, NULL, 0, &before, &sz);

        kill(pid, SIGKILL);
        int wst = 0;
        waitpid(pid, &wst, 0);
        usleep(250000);

        sz = sizeof(after);
        (void)IOConnectCallStructMethod(mon, ErhaiAneSelGetInfo, NULL, 0, &after, &sz);
        IOServiceClose(mon);

        printf("SIGKILL reclaim: child_compiled=%c models %u->%u clients %u->%u\n",
               ch, before.active_models, after.active_models, before.active_clients, after.active_clients);
        if (ch != '1' || before.active_models < 1u || after.active_models != 0u) {
            fprintf(stderr, "FAIL: SIGKILL reclaim failed\n");
            fail = 1;
        }
    }

    /* 3B. 4-client pthread concurrency */
    {
        pthread_t thrs[4];
        stress_worker_t workers[4];
        for (int i = 0; i < 4; ++i) {
            workers[i].tid = i;
            workers[i].fail = 0;
            pthread_create(&thrs[i], NULL, stress_worker_fn, &workers[i]);
        }
        int conc_fail = 0;
        for (int i = 0; i < 4; ++i) {
            pthread_join(thrs[i], NULL);
            if (workers[i].fail) conc_fail++;
        }
        printf("4-client pthread concurrency: failed=%d/4\n", conc_fail);
        if (conc_fail != 0) fail = 1;
    }

    /* 3C. Fail-closed unsupported selector & malformed inputs */
    {
        io_connect_t conn = open_ane_client(ERHAI_ANE_SERVICE_VIRTIO);
        if (conn == IO_OBJECT_NULL) return 1;

        size_t zero = 0;
        kern_return_t kr_unsup = IOConnectCallStructMethod(conn, 99u, NULL, 0, NULL, &zero);

        ErhaiAneCompileIn bad_cin;
        memset(&bad_cin, 0, sizeof(bad_cin));
        bad_cin.ir_len = 0u;
        ErhaiAneCompileOut bad_cout;
        size_t csz = sizeof(bad_cout);
        kern_return_t kr_bad_ir = IOConnectCallStructMethod(conn, ErhaiAneSelCompileModel,
                                                            &bad_cin, sizeof(bad_cin), &bad_cout, &csz);

        ErhaiAneModelOpIn bad_mod = { 0xdeadbeefu, 0u };
        ErhaiAneModelOpOut bad_mout;
        size_t msz = sizeof(bad_mout);
        kern_return_t kr_bad_hdl = IOConnectCallStructMethod(conn, ErhaiAneSelLoadModel,
                                                             &bad_mod, sizeof(bad_mod), &bad_mout, &msz);

        ErhaiAneDeviceInfoOut fin;
        memset(&fin, 0, sizeof(fin));
        size_t fsz = sizeof(fin);
        (void)IOConnectCallStructMethod(conn, ErhaiAneSelGetInfo, NULL, 0, &fin, &fsz);
        IOServiceClose(conn);

        printf("Fail-closed checks: unsup=0x%x bad_ir=0x%x bad_hdl=0x%x active_models=%u unsup_cnt=%llu\n",
               kr_unsup, kr_bad_ir, kr_bad_hdl, fin.active_models, (unsigned long long)fin.unsupported_calls);
        if (kr_unsup != kIOReturnUnsupported || kr_bad_ir != kIOReturnBadArgument ||
            kr_bad_hdl != kIOReturnNotFound || fin.active_models != 0u) {
            fprintf(stderr, "FAIL: fail-closed checks failed\n");
            fail = 1;
        }
    }

    if (!fail) printf("PASS [3/3]: Concurrency, SIGKILL Reclaim & Fail-Closed VERIFIED\n");
    return fail;
}
#endif

static int run_mock_self_test(void) {
    char ir[2048];
    uint8_t *w = NULL, *in = NULL;
    uint32_t w_len = 0, in_len = 0, out_len = 0;
    int n = build_vision_model(ir, sizeof(ir), &w, &w_len, &in, &in_len, &out_len);
    if (n <= 0) return 1;
    erhai_mil_compile_desc_t cd;
    memset(&cd, 0, sizeof(cd));
    cd.ir_data = ir;
    cd.ir_len = (uint32_t)n;
    cd.ir_format = ERHAI_MIL_FMT_ESPRESSO_JSON;
    cd.weights_data = w;
    cd.weights_len = w_len;
    cd.gate = erhai_mil_gate_default();
    erhai_mil_graph_t *g = NULL;
    erhai_mil_compile_report_t rep;
    int rc = erhai_mil_compile(&cd, &g, &rep);
    free(w);
    free(in);
    if (rc != 0 || !g || rep.cdsp_ml_nodes != 2u) {
        if (g) erhai_mil_destroy(g);
        return 1;
    }
    erhai_mil_destroy(g);

    uint8_t *tw = NULL;
    float *tin = NULL;
    uint32_t tw_len = 0, tin_len = 0, tout_len = 0;
    n = build_transformer_model(ir, sizeof(ir), &tw, &tw_len, &tin, &tin_len, &tout_len);
    if (n <= 0) return 1;
    memset(&cd, 0, sizeof(cd));
    cd.ir_data = ir;
    cd.ir_len = (uint32_t)n;
    cd.ir_format = ERHAI_MIL_FMT_MIL_TEXT;
    cd.weights_data = tw;
    cd.weights_len = tw_len;
    cd.gate = erhai_mil_gate_default();
    rc = erhai_mil_compile(&cd, &g, &rep);
    free(tw);
    free(tin);
    if (rc != 0 || !g || rep.cdsp_llm_nodes < 1u) {
        if (g) erhai_mil_destroy(g);
        return 1;
    }
    erhai_mil_destroy(g);
    printf("erhai-npu-ane-verify --mock: ALL PASS\n");
    return 0;
}

int main(int argc, char **argv) {
    int do_mock = 0, do_info = 0, do_e2e = 0, do_stress = 0;
    if (argc <= 1) {
        do_info = do_e2e = do_stress = 1;
    }
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mock") == 0) do_mock = 1;
        else if (strcmp(argv[i], "--device-info") == 0) do_info = 1;
        else if (strcmp(argv[i], "--e2e-mil") == 0) do_e2e = 1;
        else if (strcmp(argv[i], "--stress") == 0) do_stress = 1;
        else if (strcmp(argv[i], "--all") == 0) { do_info = do_e2e = do_stress = 1; }
        else {
            fprintf(stderr, "Usage: %s [--all|--device-info|--e2e-mil|--stress|--mock]\n", argv[0]);
            return 2;
        }
    }

    if (do_mock) return run_mock_self_test();

#ifdef __APPLE__
    int rc = 0;
    if (do_info) rc |= run_device_info_test();
    if (do_e2e) rc |= run_e2e_mil_test();
    if (do_stress) rc |= run_stress_and_failclosed_test();
    return rc ? 1 : 0;
#else
    (void)do_info; (void)do_e2e; (void)do_stress;
    fprintf(stderr, "Live ANE verification requires macOS; use --mock on Linux host.\n");
    return 1;
#endif
}
