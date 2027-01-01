/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * erhai-npu-foundation-verify: End-to-end L2 verification tool for N6-4
 * Apple ~3B Foundation Model on SM8750 Hexagon v79 CDSP + Virtual ANE:
 *   [1/4] Read-only Apple Intelligence hardware gate probe (_ANEDeviceInfo,
 *         CoreML MLComputeDevice, Kernel AppleVirtIONeuralEngineDevice/H11ANEIn)
 *   [2/4] 3B (dim=3072, hidden=8192, layers=28, nh=24, nkv=8, hd=128)
 *         2-bit LUT & 4-bit LUT Palettization Decode + 32-token HMX Prefill
 *   [3/4] Dynamic LoRA Adapter Hot-Switching (WritingTools / Summarization /
 *         SmartReply, rank 16 via Virtual ANE -> erhai-npud -> CDSP zero-copy
 *         IOSurface weightsBuffer, plus rank 8/32 direct CDSP precision check)
 *   [4/4] 3B 28-Layer 2048 & 4096 Paged KV-Cache Decode + OOB/unmapped page
 *         (-22) rejection check.
 */
#ifndef __APPLE__
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
#include "cdsprpc.h"
#include "erhai_llm_abi.h"
#include "erhai_llm_ref.h"
#include "erhai_mil_graph.h"

/* Apple ~3B Foundation Model geometry */
#define FM3B_DIM        3072u
#define FM3B_HIDDEN     8192u
#define FM3B_LAYERS     28u
#define FM3B_N_HEADS    24u
#define FM3B_N_KV_HEADS 8u
#define FM3B_HEAD_DIM   128u
#define FM3B_KV_DIM     (FM3B_N_KV_HEADS * FM3B_HEAD_DIM) /* 1024 */

static uint64_t now_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void *alloc_page_aligned(size_t len) {
    size_t aligned = (len + 4095u) & ~(size_t)4095u;
    if (aligned == 0u) aligned = 4096u;
    void *p = NULL;
    if (posix_memalign(&p, 4096u, aligned) != 0) return NULL;
    memset(p, 0, aligned);
    return p;
}

static uint32_t make_sc(uint32_t method, uint32_t in_n, uint32_t out_n) {
    return (method << 24) | (in_n << 16) | (out_n << 8);
}

static int acc_ok(erhai_llm_accuracy_t a, double min_cos) {
    return a.nonfinite_count == 0u &&
           isfinite(a.cosine_sim) && isfinite(a.rmse) && isfinite(a.max_abs_err) &&
           a.cosine_sim >= min_cos;
}

/* ---- Direct CDSP FastRPC Session Wrapper ---- */
typedef struct {
    cdsprpc_session_t sess;
    cdsprpc_listener_t *listener;
    uint32_t skel_handle;
    uint32_t shell_map_id;
    void    *shell_buf;
} fm_rpc_t;

typedef struct {
    void    *buf;
    size_t   len;
    uint32_t map_id;
    int      mapped;
} fm_dma_t;

static int fm_dma_alloc(fm_rpc_t *r, fm_dma_t *d, size_t len, uint32_t flags) {
    memset(d, 0, sizeof(*d));
    d->buf = alloc_page_aligned(len);
    if (!d->buf) return ENOMEM;
    d->len = len;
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
    return 0;
}

static void fm_dma_free(fm_rpc_t *r, fm_dma_t *d) {
    if (!d) return;
    if (d->mapped) cdsprpc_mem_unmap(&r->sess, d->map_id);
    free(d->buf);
    memset(d, 0, sizeof(*d));
}

static int fm_rpc_invoke(fm_rpc_t *r, uint32_t method,
                         fm_dma_t *ins, uint32_t in_n,
                         fm_dma_t *outs, uint32_t out_n,
                         int *out_dsp_ret) {
    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    inv.handle = r->skel_handle;
    inv.sc = make_sc(method, in_n, out_n);
    inv.argCount = in_n + out_n;
    inv.timeoutMs = 15000u;
    for (uint32_t i = 0u; i < in_n; ++i) {
        inv.args[i].mapId = ins[i].map_id;
        inv.args[i].offset = 0u;
        inv.args[i].length = (uint32_t)ins[i].len;
        inv.args[i].flags = SM8750_FASTRPC_MAP_READ;
    }
    for (uint32_t i = 0u; i < out_n; ++i) {
        inv.args[in_n + i].mapId = outs[i].map_id;
        inv.args[in_n + i].offset = 0u;
        inv.args[in_n + i].length = (uint32_t)outs[i].len;
        inv.args[in_n + i].flags = SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE;
    }
    int rc = cdsprpc_invoke(&r->sess, &inv, &out);
    if (out_dsp_ret) *out_dsp_ret = out.dspRet;
    if (rc != 0) return rc;
    return out.dspRet;
}

static int fm_rpc_open(fm_rpc_t *r, const char *dir, const char *shell_path) {
    memset(r, 0, sizeof(*r));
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
        free(r->shell_buf);
        cdsprpc_close(&r->sess);
        return rc;
    }
    r->shell_map_id = smo.mapId;

    struct Sm8750FastRpcInitCreateUnsignedOut uo;
    static const uint32_t init_cands[] = { 8u * 1024u * 1024u, 4u * 1024u * 1024u, 3u * 1024u * 1024u };
    rc = ENOMEM;
    for (size_t i = 0u; i < 3u; ++i) {
        memset(&uo, 0, sizeof(uo));
        rc = cdsprpc_init_create_unsigned(&r->sess, Sm8750FastRpcDomainCompute, 2u,
                                          r->shell_map_id, (uint32_t)fsz, init_cands[i], &uo);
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

    const char *dirs[1] = { dir };
    rc = cdsprpc_listener_start(&r->sess, dirs, 1u, &r->listener);
    if (rc != 0) {
        cdsprpc_mem_unmap(&r->sess, r->shell_map_id);
        free(r->shell_buf);
        cdsprpc_close(&r->sess);
        return rc;
    }

    char errbuf[256] = {0};
    rc = cdsprpc_remotectl_open(&r->sess,
                                "file:///liberhai_llm_skel.so?erhai_llm_skel_handle_invoke&_modver=1.0",
                                &r->skel_handle, errbuf, sizeof(errbuf));
    if (rc != 0) {
        fprintf(stderr, "remotectl_open failed rc=%d err=%s\n", rc, errbuf);
        cdsprpc_listener_stop(r->listener);
        cdsprpc_mem_unmap(&r->sess, r->shell_map_id);
        free(r->shell_buf);
        cdsprpc_close(&r->sess);
        return rc;
    }

    /* Request Turbo + DDR BW + HVX + HMX power boost */
    fm_dma_t d_pin, d_pout;
    if (fm_dma_alloc(r, &d_pin, sizeof(erhai_llm_power_in_t), SM8750_FASTRPC_MAP_READ) == 0 &&
        fm_dma_alloc(r, &d_pout, sizeof(erhai_llm_power_out_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) == 0) {
        erhai_llm_power_in_t *pin = (erhai_llm_power_in_t *)d_pin.buf;
        pin->enable_boost = 1u;
        pin->probe_iters = 16384u;
        int dret = 0;
        if (fm_rpc_invoke(r, ERHAI_LLM_METHOD_POWER_CTRL, &d_pin, 1u, &d_pout, 1u, &dret) == 0) {
            erhai_llm_power_out_t *po = (erhai_llm_power_out_t *)d_pout.buf;
            double est_mhz = (po->ticks_delta > 0u)
                ? ((double)po->upcycle_delta * 19.2 / (double)po->ticks_delta) : 0.0;
            printf("[CDSP] Power Boost: active=%u threads=%u hvx=%u vtcm=%u KiB udma=0x%x est_clk=%.1f MHz\n",
                   po->boost_active, po->pool_threads, po->pool_hvx_locked,
                   po->vtcm_bytes / 1024u, po->udma_status, est_mhz);
        }
        fm_dma_free(r, &d_pin);
        fm_dma_free(r, &d_pout);
    }
    return 0;
#else
    (void)dir; (void)shell_path;
    return ENOSYS;
#endif
}

static void fm_rpc_close(fm_rpc_t *r) {
    if (r->skel_handle) { cdsprpc_remotectl_close(&r->sess, r->skel_handle); r->skel_handle = 0u; }
    if (r->listener) { cdsprpc_listener_stop(r->listener); r->listener = NULL; }
    if (r->shell_map_id) { cdsprpc_mem_unmap(&r->sess, r->shell_map_id); r->shell_map_id = 0u; }
    free(r->shell_buf);
    r->shell_buf = NULL;
    cdsprpc_close(&r->sess);
}

#ifdef __APPLE__
static IOSurfaceRef create_surface(size_t bytes) {
    size_t alloc = (bytes + 4095u) & ~(size_t)4095u;
    if (alloc == 0u) alloc = 4096u;
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!props) return NULL;
    int32_t w = (int32_t)alloc, h = 1, bpe = 1;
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
    IOSurfaceRef surf = IOSurfaceCreate(props);
    CFRelease(nw); CFRelease(nh); CFRelease(nb); CFRelease(props);
    return surf;
}

static io_connect_t open_ane_client(const char *svc_name) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(svc_name));
    if (!svc) return IO_OBJECT_NULL;
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), ErhaiAneClientTypeApp, &conn);
    IOObjectRelease(svc);
    return (kr == KERN_SUCCESS) ? conn : IO_OBJECT_NULL;
}

/* ---- [1/4] Apple Intelligence Hardware Gate Probe ---- */
static int run_hardware_gate_probe(void) {
    printf("=== [1/4] Apple Intelligence Hardware Gate Probe ===\n");
    void *ane_fw = dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_NOW);
    void *cml_fw = dlopen("/System/Library/Frameworks/CoreML.framework/CoreML", RTLD_NOW);
    void *fm_fw  = dlopen("/System/Library/Frameworks/FoundationModels.framework/FoundationModels", RTLD_LAZY);
    void *gxr_fw = dlopen("/System/Library/PrivateFrameworks/GenerativeExperiencesRuntime.framework/GenerativeExperiencesRuntime", RTLD_LAZY);
    printf("dlopen: ANE=%s CoreML=%s FoundationModels=%s GenExpRuntime=%s\n",
           ane_fw ? "OK" : "FAIL", cml_fw ? "OK" : "FAIL",
           fm_fw ? "OK" : "NO", gxr_fw ? "OK" : "NO");
    if (!ane_fw) return 1;

    typedef BOOL (*fn_bool_t)(id, SEL);
    typedef uint32_t (*fn_u32_t)(id, SEL);
    typedef int64_t (*fn_i64_t)(id, SEL);
    typedef id (*fn_id_t)(id, SEL);
    typedef void (*fn_void_t)(id, SEL);
    typedef const char *(*fn_cstr_t)(id, SEL);

    Class poolCls = objc_getClass("NSAutoreleasePool");
    id pool = poolCls ? ((fn_id_t)objc_msgSend)(((fn_id_t)objc_msgSend)((id)poolCls, sel_registerName("alloc")),
                                                sel_registerName("init")) : NULL;

    Class di = objc_getClass("_ANEDeviceInfo");
    if (!di) {
        fprintf(stderr, "FAIL: _ANEDeviceInfo missing\n");
        if (pool) ((fn_void_t)objc_msgSend)(pool, sel_registerName("drain"));
        return 1;
    }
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
            printf("CoreML MLComputeDevice.allComputeDevices: %s\n", dstr);
        }
    }

    io_connect_t cVirt = open_ane_client(ERHAI_ANE_SERVICE_VIRTIO);
    if (cVirt == IO_OBJECT_NULL) {
        fprintf(stderr, "FAIL: cannot open %s\n", ERHAI_ANE_SERVICE_VIRTIO);
        if (pool) ((fn_void_t)objc_msgSend)(pool, sel_registerName("drain"));
        return 1;
    }
    ErhaiAneDeviceInfoOut info;
    memset(&info, 0, sizeof(info));
    size_t out_sz = sizeof(info);
    kern_return_t kr = IOConnectCallStructMethod(cVirt, ErhaiAneSelGetInfo, NULL, 0, &info, &out_sz);
    IOServiceClose(cVirt);
    if (pool) ((fn_void_t)objc_msgSend)(pool, sel_registerName("drain"));
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "FAIL: ErhaiAneSelGetInfo kr=0x%x\n", kr);
        return 1;
    }
    printf("VirtualANE Kernel: abi=%u num_anes=%u num_cores=%u broker_online=%u cdsp_online=%u backend=%s\n",
           info.abi_version, info.num_anes, info.num_cores,
           info.broker_online, info.cdsp_online, info.backend_name);

    if (!hasANE || numANEs < 1u || numCores < 16u || !info.broker_online || !info.cdsp_online) {
        fprintf(stderr, "FAIL [1/4]: Hardware/Broker gate check failed\n");
        return 1;
    }
    printf("PASS [1/4]: _ANEDeviceInfo=h15(16c) + VirtualANE Broker ONLINE\n");
    return 0;
}

/* ---- [2/4] 3B Foundation Model LUT2 & LUT4 Decode + 32-Token HMX Prefill ---- */
static int run_lut_3b_one(fm_rpc_t *rpc, uint32_t qt, const char *label, uint32_t rounds) {
    uint32_t seed = (qt == ERHAI_QUANT_LUT2) ? 0x3B020001u : 0x3B040001u;
    const uint32_t dim = FM3B_DIM, hidden = FM3B_HIDDEN, n_layers = FM3B_LAYERS;
    const uint32_t nh = FM3B_N_HEADS, nkv = FM3B_N_KV_HEADS, hd = FM3B_HEAD_DIM;
    const uint32_t kv_dim = FM3B_KV_DIM, max_seq = 32u, n_pre = 32u;

    size_t p_wq = erhai_llm_matrix_bytes(dim, dim, qt, ERHAI_LAYOUT_PLANAR);
    size_t p_wk = erhai_llm_matrix_bytes(kv_dim, dim, qt, ERHAI_LAYOUT_PLANAR);
    size_t p_wg = erhai_llm_matrix_bytes(hidden, dim, qt, ERHAI_LAYOUT_PLANAR);
    size_t p_wd = erhai_llm_matrix_bytes(dim, hidden, qt, ERHAI_LAYOUT_PLANAR);

    size_t v_wq = erhai_llm_matrix_bytes(dim, dim, qt, ERHAI_LAYOUT_V128_4ROW);
    size_t v_wk = erhai_llm_matrix_bytes(kv_dim, dim, qt, ERHAI_LAYOUT_V128_4ROW);
    size_t v_wg = erhai_llm_matrix_bytes(hidden, dim, qt, ERHAI_LAYOUT_V128_4ROW);
    size_t v_wd = erhai_llm_matrix_bytes(dim, hidden, qt, ERHAI_LAYOUT_V128_4ROW);

    size_t p_attn_sz = 2u * p_wq + 2u * p_wk;
    size_t p_ffn_sz  = 2u * p_wg + p_wd;
    size_t v_attn_sz = 2u * v_wq + 2u * v_wk;
    size_t v_ffn_up  = v_wg; /* share Wgate/Wup slot to stay within 64 MiB CDSP DMA pool */

    uint8_t *ap = (uint8_t *)malloc(p_attn_sz);
    uint8_t *fp = (uint8_t *)malloc(p_ffn_sz);
    if (!ap || !fp) { free(ap); free(fp); return 1; }

    fm_dma_t d_cfg, d_attn, d_ffn_up, d_ffn_down, d_norms, d_x, d_kv, d_st;
    memset(&d_cfg, 0, sizeof(d_cfg)); memset(&d_attn, 0, sizeof(d_attn));
    memset(&d_ffn_up, 0, sizeof(d_ffn_up)); memset(&d_ffn_down, 0, sizeof(d_ffn_down));
    memset(&d_norms, 0, sizeof(d_norms)); memset(&d_x, 0, sizeof(d_x));
    memset(&d_kv, 0, sizeof(d_kv)); memset(&d_st, 0, sizeof(d_st));

    size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
    size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;

    if (fm_dma_alloc(rpc, &d_cfg, sizeof(erhai_llm_step_cfg_t), SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_attn, v_attn_sz, SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_ffn_up, v_ffn_up, SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_ffn_down, v_wd, SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_norms, norms_cnt * sizeof(float), SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_x, (size_t)n_pre * dim * sizeof(float), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0 ||
        fm_dma_alloc(rpc, &d_kv, kv_cnt * sizeof(uint16_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0 ||
        fm_dma_alloc(rpc, &d_st, sizeof(erhai_llm_step_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        fprintf(stderr, "FAIL [%s]: DMA alloc failed\n", label);
        goto fail_cleanup;
    }

    uint8_t *av = (uint8_t *)d_attn.buf;
    uint8_t *fv = (uint8_t *)d_ffn_up.buf;
    uint8_t *dv = (uint8_t *)d_ffn_down.buf;

    if (qt == ERHAI_QUANT_LUT2) {
        erhai_llm_fill_lut2_matrix(ap, dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut2_matrix(ap + p_wq, kv_dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut2_matrix(ap + p_wq + p_wk, kv_dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut2_matrix(ap + p_wq + 2u * p_wk, dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut2_matrix(fp, hidden, dim, &seed, 0.012f);
        erhai_llm_fill_lut2_matrix(fp + 2u * p_wg, dim, hidden, &seed, 0.012f);

        erhai_llm_repack_lut2_planar_to_v128(ap, av, dim, dim);
        erhai_llm_repack_lut2_planar_to_v128(ap + p_wq, av + v_wq, kv_dim, dim);
        erhai_llm_repack_lut2_planar_to_v128(ap + p_wq + p_wk, av + v_wq + v_wk, kv_dim, dim);
        erhai_llm_repack_lut2_planar_to_v128(ap + p_wq + 2u * p_wk, av + v_wq + 2u * v_wk, dim, dim);
        erhai_llm_repack_lut2_planar_to_v128(fp, fv, hidden, dim);
        erhai_llm_repack_lut2_planar_to_v128(fp + 2u * p_wg, dv, dim, hidden);
    } else {
        erhai_llm_fill_lut4_matrix(ap, dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut4_matrix(ap + p_wq, kv_dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut4_matrix(ap + p_wq + p_wk, kv_dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut4_matrix(ap + p_wq + 2u * p_wk, dim, dim, &seed, 0.012f);
        erhai_llm_fill_lut4_matrix(fp, hidden, dim, &seed, 0.012f);
        erhai_llm_fill_lut4_matrix(fp + 2u * p_wg, dim, hidden, &seed, 0.012f);

        erhai_llm_repack_lut4_planar_to_v128(ap, av, dim, dim);
        erhai_llm_repack_lut4_planar_to_v128(ap + p_wq, av + v_wq, kv_dim, dim);
        erhai_llm_repack_lut4_planar_to_v128(ap + p_wq + p_wk, av + v_wq + v_wk, kv_dim, dim);
        erhai_llm_repack_lut4_planar_to_v128(ap + p_wq + 2u * p_wk, av + v_wq + 2u * v_wk, dim, dim);
        erhai_llm_repack_lut4_planar_to_v128(fp, fv, hidden, dim);
        erhai_llm_repack_lut4_planar_to_v128(fp + 2u * p_wg, dv, dim, hidden);
    }

    float *norms = (float *)d_norms.buf;
    for (uint32_t i = 0u; i < 2u * n_layers * dim; ++i) norms[i] = 1.0f;
    erhai_llm_precompute_rope(norms + (size_t)2u * n_layers * dim,
                              norms + (size_t)2u * n_layers * dim + (size_t)max_seq * (hd / 2u),
                              max_seq, hd, 500000.0f);

    float *x_init = (float *)malloc((size_t)n_pre * dim * sizeof(float));
    float *x_ref  = (float *)malloc((size_t)n_pre * dim * sizeof(float));
    uint16_t *kv_ref = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    if (!x_init || !x_ref || !kv_ref) { free(x_init); free(x_ref); free(kv_ref); goto fail_cleanup; }
    for (uint32_t i = 0u; i < n_pre * dim; ++i) x_init[i] = erhai_llm_rand_f32(&seed, 0.25f);

    erhai_llm_step_cfg_t cp, cv;
    memset(&cp, 0, sizeof(cp));
    cp.dim = dim; cp.hidden_dim = hidden; cp.n_heads = nh; cp.n_kv_heads = nkv;
    cp.head_dim = hd; cp.max_seq_len = max_seq; cp.n_layers = n_layers;
    cp.layer_count = 1u; cp.seq_pos = 0u; cp.n_tokens = 1u;
    cp.weight_quant = qt; cp.weight_layout = ERHAI_LAYOUT_PLANAR;
    cp.phase_mask = ERHAI_LLM_PHASE_ALL; cp.shared_layer_weights = 1u;
    cp.n_threads = 4u; cp.use_vtcm = 1u; cp.rms_eps = 1e-5f;
    cp.off_wq = 0u; cp.off_wk = (uint32_t)p_wq;
    cp.off_wv = (uint32_t)(p_wq + p_wk); cp.off_wo = (uint32_t)(p_wq + 2u * p_wk);
    cp.off_wgate = 0u; cp.off_wup = 0u; cp.off_wdown = (uint32_t)(2u * p_wg);

    cv = cp;
    cv.weight_layout = ERHAI_LAYOUT_V128_4ROW;
    cv.off_wq = 0u; cv.off_wk = (uint32_t)v_wq;
    cv.off_wv = (uint32_t)(v_wq + v_wk); cv.off_wo = (uint32_t)(v_wq + 2u * v_wk);
    cv.off_wgate = 0u; cv.off_wup = 0u; cv.off_wdown = 0u;

    fm_dma_t ins[5] = { d_cfg, d_attn, d_ffn_up, d_norms, d_ffn_down };
    fm_dma_t outs[3] = { d_x, d_kv, d_st };

    /* 1. 1-Layer Decode Accuracy Check (CPU Ref vs CDSP HVX+UserDMA) */
    memcpy(x_ref, x_init, dim * sizeof(float));
    memcpy(d_x.buf, x_init, dim * sizeof(float));
    memset(kv_ref, 0, kv_cnt * sizeof(uint16_t));
    memset(d_kv.buf, 0, kv_cnt * sizeof(uint16_t));
    erhai_llm_ref_transformer_step(&cp, ap, fp, norms, x_ref, kv_ref);
    memcpy(d_cfg.buf, &cv, sizeof(cv));
    int dret = 0;
    if (fm_rpc_invoke(rpc, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 5u, outs, 3u, &dret) != 0) {
        fprintf(stderr, "FAIL [%s] Decode accuracy invoke rc=%d\n", label, dret);
        free(x_init); free(x_ref); free(kv_ref); goto fail_cleanup;
    }
    erhai_llm_accuracy_t acc_dec = erhai_llm_compare_f32(x_ref, (const float *)d_x.buf, dim);
    printf("[%s] Decode 1L Accuracy: cos=%.6f rmse=%.5f max_err=%.5f nan=%u\n",
           label, acc_dec.cosine_sim, acc_dec.rmse, acc_dec.max_abs_err, acc_dec.nonfinite_count);

    /* 2. 1-Layer 32-Token HMX Prefill Accuracy Check */
    cp.n_tokens = n_pre; cp.seq_pos = 0u;
    cv.n_tokens = n_pre; cv.seq_pos = 0u;
    memcpy(x_ref, x_init, (size_t)n_pre * dim * sizeof(float));
    memcpy(d_x.buf, x_init, (size_t)n_pre * dim * sizeof(float));
    memset(kv_ref, 0, kv_cnt * sizeof(uint16_t));
    memset(d_kv.buf, 0, kv_cnt * sizeof(uint16_t));
    erhai_llm_ref_transformer_step(&cp, ap, fp, norms, x_ref, kv_ref);
    memcpy(d_cfg.buf, &cv, sizeof(cv));
    if (fm_rpc_invoke(rpc, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 5u, outs, 3u, &dret) != 0) {
        fprintf(stderr, "FAIL [%s] Prefill32 accuracy invoke rc=%d\n", label, dret);
        free(x_init); free(x_ref); free(kv_ref); goto fail_cleanup;
    }
    erhai_llm_accuracy_t acc_pre = erhai_llm_compare_f32(x_ref, (const float *)d_x.buf, n_pre * dim);
    printf("[%s] Prefill32 1L HMX Accuracy: cos=%.6f rmse=%.5f max_err=%.5f nan=%u\n",
           label, acc_pre.cosine_sim, acc_pre.rmse, acc_pre.max_abs_err, acc_pre.nonfinite_count);

    free(x_init); free(x_ref); free(kv_ref);
    if (!acc_ok(acc_dec, 0.9999) || !acc_ok(acc_pre, 0.9999)) {
        fprintf(stderr, "FAIL [%s]: Accuracy below 0.9999 threshold\n", label);
        goto fail_cleanup;
    }

    /* 3. 5-Round Steady-State 28-Layer 3B Multi-Step Autoregressive Decode Benchmark
     *    Uses decode_steps=8 in a single FastRPC INVOKE (matching N5-2b 3B Q4_0 methodology)
     *    to amortize host/IPC round-trip overhead and expose steady-state CDSP throughput. */
    const uint32_t msteps = 8u;
    cv.layer_start = 0u;
    cv.layer_count = n_layers;
    cv.n_tokens = 1u;
    cv.decode_steps = msteps;
    double sum_dec_ms = 0.0, sum_dec_dsp_ms = 0.0, sum_dec_bw = 0.0;
    for (uint32_t r = 0u; r < rounds; ++r) {
        cv.seq_pos = 16u;
        memcpy(d_cfg.buf, &cv, sizeof(cv));
        uint64_t t0 = now_us();
        if (fm_rpc_invoke(rpc, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 5u, outs, 3u, &dret) != 0) {
            fprintf(stderr, "FAIL [%s] 28L Decode round %u rc=%d\n", label, r, dret);
            goto fail_cleanup;
        }
        uint64_t t1 = now_us();
        const erhai_llm_step_stats_t *st = (const erhai_llm_step_stats_t *)d_st.buf;
        double wall_ms = (double)(t1 - t0) / 1000.0;
        double dsp_ms = (double)st->dsp_ticks / 19200.0;
        double wall_per_tok = wall_ms / (double)msteps;
        double dsp_per_tok  = dsp_ms / (double)msteps;
        double bw_gbs = (dsp_ms > 0.0) ? ((double)st->weight_bytes_read / (dsp_ms * 1e6)) : 0.0;
        sum_dec_ms += wall_per_tok; sum_dec_dsp_ms += dsp_per_tok; sum_dec_bw += bw_gbs;
        printf("  [%s Decode(%ustep) R%u/%u] 28L wall=%.2f ms/tok dsp=%.2f ms/tok tok/s=%.2f (pure=%.2f) eff_bw=%.2f GB/s (%.1f MB/tok)\n",
               label, msteps, r + 1u, rounds, wall_per_tok, dsp_per_tok,
               1000.0 / wall_per_tok, 1000.0 / dsp_per_tok, bw_gbs,
               ((double)st->weight_bytes_read / (double)msteps) / (1024.0 * 1024.0));
        if (r == rounds - 1u) {
            double s = 19200.0 * (double)msteps;
            printf("  [%s Prof ms/tok] rms=%.2f quant=%.2f qkv=%.2f rope=%.2f attn=%.2f oproj=%.2f gateup=%.2f swi=%.2f down=%.2f res=%.2f\n",
                   label,
                   (double)st->prof_ticks[ERHAI_PROF_RMSNORM] / s,
                   (double)st->prof_ticks[ERHAI_PROF_QUANT] / s,
                   (double)st->prof_ticks[ERHAI_PROF_QKV] / s,
                   (double)st->prof_ticks[ERHAI_PROF_ROPE_KV] / s,
                   (double)st->prof_ticks[ERHAI_PROF_ATTN] / s,
                   (double)st->prof_ticks[ERHAI_PROF_OPROJ] / s,
                   (double)st->prof_ticks[ERHAI_PROF_GATE_UP] / s,
                   (double)st->prof_ticks[ERHAI_PROF_SWIGLU] / s,
                   (double)st->prof_ticks[ERHAI_PROF_DOWN] / s,
                   (double)st->prof_ticks[ERHAI_PROF_RESIDUAL] / s);
        }
    }
    double avg_dec_ms = sum_dec_ms / (double)rounds;
    double avg_dec_dsp_ms = sum_dec_dsp_ms / (double)rounds;
    printf("SUMMARY [%s 3B-28L Decode(%ustep) %uR]: avg_wall=%.2f ms/tok avg_dsp=%.2f ms/tok avg_tok/s=%.2f (pure=%.2f) avg_bw=%.2f GB/s\n",
           label, msteps, rounds, avg_dec_ms, avg_dec_dsp_ms,
           1000.0 / avg_dec_ms, 1000.0 / avg_dec_dsp_ms, sum_dec_bw / (double)rounds);

    /* 4. 5-Round Steady-State 28-Layer 3B 32-Token HMX Prefill Benchmark (single 28L INVOKE) */
    cv.layer_start = 0u;
    cv.layer_count = n_layers;
    cv.n_tokens = n_pre;
    cv.decode_steps = 0u;
    cv.seq_pos = 0u;
    double sum_pre_ms = 0.0, sum_pre_dsp_ms = 0.0;
    for (uint32_t r = 0u; r < rounds; ++r) {
        memcpy(d_cfg.buf, &cv, sizeof(cv));
        uint64_t t0 = now_us();
        int irc = fm_rpc_invoke(rpc, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 5u, outs, 3u, &dret);
        uint64_t t1 = now_us();
        if (irc != 0) {
            fprintf(stderr, "FAIL [%s] 28L Prefill32 round %u rc=%d dret=%d\n", label, r, irc, dret);
            goto fail_cleanup;
        }
        const erhai_llm_step_stats_t *st = (const erhai_llm_step_stats_t *)d_st.buf;
        double wall_ms = (double)(t1 - t0) / 1000.0;
        double dsp_ms = (double)st->dsp_ticks / 19200.0;
        sum_pre_ms += wall_ms; sum_pre_dsp_ms += dsp_ms;
        printf("  [%s Prefill32 R%u/%u] 28L wall=%.2f ms dsp=%.2f ms tok/s=%.2f\n",
               label, r + 1u, rounds, wall_ms, dsp_ms, (double)n_pre * 1000.0 / wall_ms);
    }
    double avg_pre_ms = sum_pre_ms / (double)rounds;
    printf("SUMMARY [%s 3B-28L Prefill32 %uR]: avg_wall=%.2f ms avg_dsp=%.2f ms avg_tok/s=%.2f\n",
           label, rounds, avg_pre_ms, sum_pre_dsp_ms / (double)rounds,
           (double)n_pre * 1000.0 / avg_pre_ms);

    fm_dma_free(rpc, &d_cfg); fm_dma_free(rpc, &d_attn); fm_dma_free(rpc, &d_ffn_up);
    fm_dma_free(rpc, &d_ffn_down); fm_dma_free(rpc, &d_norms); fm_dma_free(rpc, &d_x);
    fm_dma_free(rpc, &d_kv); fm_dma_free(rpc, &d_st);
    free(ap); free(fp);
    return 0;

fail_cleanup:
    fm_dma_free(rpc, &d_cfg); fm_dma_free(rpc, &d_attn); fm_dma_free(rpc, &d_ffn_up);
    fm_dma_free(rpc, &d_ffn_down); fm_dma_free(rpc, &d_norms); fm_dma_free(rpc, &d_x);
    fm_dma_free(rpc, &d_kv); fm_dma_free(rpc, &d_st);
    free(ap); free(fp);
    return 1;
}

/* ---- [3/4] Dynamic LoRA Hot-Switching via Virtual ANE -> erhai-npud -> CDSP ---- */
static int run_lora_virtual_ane_test(uint32_t rounds) {
    printf("=== [3/4] Dynamic LoRA Hot-Switch (Virtual ANE -> erhai-npud -> CDSP) ===\n");
    const uint32_t N = FM3B_DIM, K = FM3B_DIM;
    const uint32_t rank = 16u;
    uint32_t seed = 0x10CA0001u;

    size_t p_sz = erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_LUT4, ERHAI_LAYOUT_PLANAR);
    size_t v_sz = erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_LUT4, ERHAI_LAYOUT_V128_4ROW);
    uint8_t *Wp = (uint8_t *)malloc(p_sz);
    uint8_t *Wv = (uint8_t *)malloc(v_sz);
    float *x_in = (float *)malloc((size_t)K * sizeof(float));
    if (!Wp || !Wv || !x_in) { free(Wp); free(Wv); free(x_in); return 1; }

    erhai_llm_fill_lut4_matrix(Wp, N, K, &seed, 0.02f);
    erhai_llm_repack_lut4_planar_to_v128(Wp, Wv, N, K);
    for (uint32_t i = 0u; i < K; ++i) x_in[i] = erhai_llm_rand_f32(&seed, 0.8f);

    /* 3 Task LoRA Adapters (rank 16): WritingTools, Summarization, SmartReply */
    static const char *const task_names[3] = { "WritingTools", "Summarization", "SmartReply" };
    size_t lbytes = erhai_lora_buffer_bytes(N, K, rank, NULL, NULL);
    uint8_t *lbufs[3] = { NULL, NULL, NULL };
    float   *y_refs[3] = { NULL, NULL, NULL };
    IOSurfaceRef sf_loras[3] = { NULL, NULL, NULL };

    for (uint32_t a = 0u; a < 3u; ++a) {
        lbufs[a] = (uint8_t *)calloc(1u, lbytes);
        y_refs[a] = (float *)calloc(N, sizeof(float));
        sf_loras[a] = create_surface(lbytes);
        if (!lbufs[a] || !y_refs[a] || !sf_loras[a]) return 1;
        erhai_llm_fill_lora_adapter(lbufs[a], a + 1u, N, K, rank, 2.0f / (float)rank, &seed);
        erhai_llm_ref_lora_gemv(Wp, x_in, lbufs[a], lbytes, y_refs[a], N, K, ERHAI_QUANT_LUT4, 1u);
        IOSurfaceLock(sf_loras[a], 0, NULL);
        memcpy(IOSurfaceGetBaseAddress(sf_loras[a]), lbufs[a], lbytes);
        IOSurfaceUnlock(sf_loras[a], 0, NULL);
    }

    IOSurfaceRef sf_w = create_surface(v_sz);
    IOSurfaceRef sf_x = create_surface((size_t)K * sizeof(float));
    IOSurfaceRef sf_y = create_surface((size_t)N * sizeof(float));
    IOSurfaceLock(sf_w, 0, NULL); memcpy(IOSurfaceGetBaseAddress(sf_w), Wv, v_sz); IOSurfaceUnlock(sf_w, 0, NULL);
    IOSurfaceLock(sf_x, 0, NULL); memcpy(IOSurfaceGetBaseAddress(sf_x), x_in, (size_t)K * sizeof(float)); IOSurfaceUnlock(sf_x, 0, NULL);

    /* Compile ONE model with base weights resident; dynamic LoRA passed as in1 IOSurface */
    char ir[1024];
    int ir_len = snprintf(ir, sizeof(ir),
        "input %%x : f32[1,%u]\n"
        "input %%lora : i8[1,%zu]\n"
        "%%y = linear(%%x, %%lora, M=1, N=%u, K=%u, quant=lut4, layout=v128_4row, w_off=0, w_len=%zu)\n"
        "output %%y\n",
        K, lbytes, N, K, v_sz);

    io_connect_t conn = open_ane_client(ERHAI_ANE_SERVICE_VIRTIO);
    if (conn == IO_OBJECT_NULL) {
        fprintf(stderr, "FAIL [3/4]: cannot open %s\n", ERHAI_ANE_SERVICE_VIRTIO);
        return 1;
    }

    ErhaiAneCompileIn cin;
    memset(&cin, 0, sizeof(cin));
    cin.ir_format = ERHAI_MIL_FMT_MIL_TEXT;
    cin.ir_len = (uint32_t)ir_len;
    memcpy(cin.inline_ir, ir, (size_t)ir_len);
    cin.weights_surface_id = IOSurfaceGetID(sf_w);
    cin.weights_len = (uint32_t)v_sz;
    cin.enable_gate = 1u;
    cin.verify_first_run = 1u;
    cin.min_cosine_x1e6 = 999900u;
    cin.max_abs_err_x1e6 = 50000u;

    ErhaiAneCompileOut cout;
    memset(&cout, 0, sizeof(cout));
    size_t csz = sizeof(cout);
    uint64_t ct0 = now_us();
    kern_return_t kr = IOConnectCallStructMethod(conn, ErhaiAneSelCompileModel, &cin, sizeof(cin), &cout, &csz);
    uint64_t ct1 = now_us();
    if (kr != KERN_SUCCESS || cout.model_handle == 0u) {
        fprintf(stderr, "FAIL [3/4]: Virtual ANE compile kr=0x%x status=%d\n", kr, cout.status);
        IOServiceClose(conn);
        return 1;
    }
    printf("[VirtualANE LoRA] Compiled resident base LUT4 3072x3072 (handle=%u, %.2f ms, cdsp_llm_nodes=%u)\n",
           cout.model_handle, (double)(ct1 - ct0) / 1000.0, cout.cdsp_llm_nodes);

    int fail = 0;
    double sum_wall_ms = 0.0, sum_dsp_ms = 0.0;
    uint32_t total_switches = 0u;
    float *y_got = (float *)calloc(N, sizeof(float));
    float *y_prev = (float *)calloc(N, sizeof(float));

    for (uint32_t r = 0u; r < rounds; ++r) {
        for (uint32_t a = 0u; a < 3u; ++a) {
            ErhaiAneEvalIn ein;
            memset(&ein, 0, sizeof(ein));
            ein.model_handle = cout.model_handle;
            ein.num_inputs = 2u;
            ein.num_outputs = 1u;
            ein.in_surface_ids[0] = IOSurfaceGetID(sf_x);
            ein.in_surface_ids[1] = IOSurfaceGetID(sf_loras[a]);
            ein.in_lens[0] = (uint32_t)(K * sizeof(float));
            ein.in_lens[1] = (uint32_t)lbytes;
            ein.out_surface_ids[0] = IOSurfaceGetID(sf_y);
            ein.out_lens[0] = (uint32_t)(N * sizeof(float));

            ErhaiAneEvalOut eout;
            memset(&eout, 0, sizeof(eout));
            size_t esz = sizeof(eout);
            uint64_t et0 = now_us();
            kr = IOConnectCallStructMethod(conn, ErhaiAneSelEvaluate, &ein, sizeof(ein), &eout, &esz);
            uint64_t et1 = now_us();
            if (kr != KERN_SUCCESS || eout.status != 0) {
                fprintf(stderr, "FAIL [3/4]: Eval R%u adapter=%s kr=0x%x status=%d\n",
                        r + 1u, task_names[a], kr, eout.status);
                fail = 1;
                break;
            }
            IOSurfaceLock(sf_y, kIOSurfaceLockReadOnly, NULL);
            memcpy(y_got, IOSurfaceGetBaseAddress(sf_y), (size_t)N * sizeof(float));
            IOSurfaceUnlock(sf_y, kIOSurfaceLockReadOnly, NULL);

            erhai_llm_accuracy_t acc = erhai_llm_compare_f32(y_refs[a], y_got, N);
            double wall_ms = (double)(et1 - et0) / 1000.0;
            double dsp_ms = (double)eout.dsp_us / 1000.0;
            sum_wall_ms += wall_ms;
            sum_dsp_ms += dsp_ms;
            total_switches++;

            if (!acc_ok(acc, 0.9999) || eout.cdsp_nodes_run < 1u || eout.gate_fallbacks > 0u) {
                fprintf(stderr, "FAIL [3/4]: adapter=%s cos=%.6f nan=%u cdsp=%u fb=%u\n",
                        task_names[a], acc.cosine_sim, acc.nonfinite_count, eout.cdsp_nodes_run, eout.gate_fallbacks);
                fail = 1;
            }
            if (a > 0u) {
                erhai_llm_accuracy_t diff = erhai_llm_compare_f32(y_prev, y_got, N);
                if (diff.max_abs_err < 1e-2) {
                    fprintf(stderr, "FAIL [3/4]: adapter %s output did not diverge from previous\n", task_names[a]);
                    fail = 1;
                }
            }
            memcpy(y_prev, y_got, (size_t)N * sizeof(float));
            if (r == 0u || r + 1u == rounds) {
                printf("  [LoRA R%u/%u %-13s rank=16] wall=%.3f ms dsp=%.3f ms cos=%.6f max_err=%.5f cdsp=%u fb=%u\n",
                       r + 1u, rounds, task_names[a], wall_ms, dsp_ms, acc.cosine_sim, acc.max_abs_err,
                       eout.cdsp_nodes_run, eout.gate_fallbacks);
            }
        }
        if (fail) break;
    }

    ErhaiAneModelOpIn uin = { cout.model_handle, 0u };
    ErhaiAneModelOpOut uout;
    size_t usz = sizeof(uout);
    IOConnectCallStructMethod(conn, ErhaiAneSelUnloadModel, &uin, sizeof(uin), &uout, &usz);

    if (total_switches > 0u) {
        printf("SUMMARY [VirtualANE LoRA Hot-Switch %u switches]: avg_wall=%.3f ms avg_dsp=%.3f ms\n",
               total_switches, sum_wall_ms / (double)total_switches, sum_dsp_ms / (double)total_switches);
    }

    /* Virtual ANE Rank 8 & Rank 32 precision check (same single broker session, zero VTCM conflict) */
    if (!fail) {
        const uint32_t extra_ranks[2] = { 8u, 32u };
        for (int ri = 0; ri < 2 && !fail; ++ri) {
            uint32_t rk = extra_ranks[ri];
            size_t lb = erhai_lora_buffer_bytes(N, K, rk, NULL, NULL);
            uint8_t *lbuf = (uint8_t *)calloc(1u, lb);
            IOSurfaceRef sf_l = create_surface(lb);
            if (!lbuf || !sf_l) { free(lbuf); if (sf_l) CFRelease(sf_l); fail = 1; break; }
            erhai_llm_fill_lora_adapter(lbuf, 10u + rk, N, K, rk, 2.0f / (float)rk, &seed);
            erhai_llm_ref_lora_gemv(Wp, x_in, lbuf, lb, y_refs[0], N, K, ERHAI_QUANT_LUT4, 1u);
            IOSurfaceLock(sf_l, 0, NULL);
            memcpy(IOSurfaceGetBaseAddress(sf_l), lbuf, lb);
            IOSurfaceUnlock(sf_l, 0, NULL);

            int rir_len = snprintf(ir, sizeof(ir),
                "input %%x : f32[1,%u]\n"
                "input %%lora : i8[1,%zu]\n"
                "%%y = linear(%%x, %%lora, M=1, N=%u, K=%u, quant=lut4, layout=v128_4row, w_off=0, w_len=%zu)\n"
                "output %%y\n",
                K, lb, N, K, v_sz);
            memset(&cin, 0, sizeof(cin));
            cin.ir_format = ERHAI_MIL_FMT_MIL_TEXT;
            cin.ir_len = (uint32_t)rir_len;
            memcpy(cin.inline_ir, ir, (size_t)rir_len);
            cin.weights_surface_id = IOSurfaceGetID(sf_w);
            cin.weights_len = (uint32_t)v_sz;
            cin.enable_gate = 1u;
            cin.verify_first_run = 1u;
            cin.min_cosine_x1e6 = 999900u;
            cin.max_abs_err_x1e6 = 50000u;

            memset(&cout, 0, sizeof(cout));
            csz = sizeof(cout);
            kr = IOConnectCallStructMethod(conn, ErhaiAneSelCompileModel, &cin, sizeof(cin), &cout, &csz);
            if (kr != KERN_SUCCESS || cout.model_handle == 0u) {
                fprintf(stderr, "FAIL [3/4]: Virtual ANE compile rank=%u kr=0x%x status=%d\n", rk, kr, cout.status);
                fail = 1;
            } else {
                ErhaiAneEvalIn ein;
                memset(&ein, 0, sizeof(ein));
                ein.model_handle = cout.model_handle;
                ein.num_inputs = 2u;
                ein.num_outputs = 1u;
                ein.in_surface_ids[0] = IOSurfaceGetID(sf_x);
                ein.in_surface_ids[1] = IOSurfaceGetID(sf_l);
                ein.in_lens[0] = (uint32_t)(K * sizeof(float));
                ein.in_lens[1] = (uint32_t)lb;
                ein.out_surface_ids[0] = IOSurfaceGetID(sf_y);
                ein.out_lens[0] = (uint32_t)(N * sizeof(float));

                ErhaiAneEvalOut eout;
                memset(&eout, 0, sizeof(eout));
                size_t esz = sizeof(eout);
                uint64_t et0 = now_us();
                kr = IOConnectCallStructMethod(conn, ErhaiAneSelEvaluate, &ein, sizeof(ein), &eout, &esz);
                uint64_t et1 = now_us();
                if (kr != KERN_SUCCESS || eout.status != 0) {
                    fprintf(stderr, "FAIL [3/4]: Virtual ANE eval rank=%u kr=0x%x status=%d\n", rk, kr, eout.status);
                    fail = 1;
                } else {
                    IOSurfaceLock(sf_y, kIOSurfaceLockReadOnly, NULL);
                    memcpy(y_got, IOSurfaceGetBaseAddress(sf_y), (size_t)N * sizeof(float));
                    IOSurfaceUnlock(sf_y, kIOSurfaceLockReadOnly, NULL);
                    erhai_llm_accuracy_t acc = erhai_llm_compare_f32(y_refs[0], y_got, N);
                    printf("  [VirtualANE LoRA rank=%2u] wall=%.3f ms dsp=%.3f ms cos=%.6f max_err=%.5f cdsp=%u fb=%u\n",
                           rk, (double)(et1 - et0) / 1000.0, (double)eout.dsp_us / 1000.0,
                           acc.cosine_sim, acc.max_abs_err, eout.cdsp_nodes_run, eout.gate_fallbacks);
                    if (!acc_ok(acc, 0.9999) || eout.cdsp_nodes_run < 1u || eout.gate_fallbacks > 0u) fail = 1;
                }
                ErhaiAneModelOpIn uin2 = { cout.model_handle, 0u };
                usz = sizeof(uout);
                IOConnectCallStructMethod(conn, ErhaiAneSelUnloadModel, &uin2, sizeof(uin2), &uout, &usz);
            }
            free(lbuf);
            CFRelease(sf_l);
        }
    }

    IOServiceClose(conn);

    for (uint32_t a = 0u; a < 3u; ++a) {
        free(lbufs[a]); free(y_refs[a]);
        if (sf_loras[a]) CFRelease(sf_loras[a]);
    }
    if (sf_w) CFRelease(sf_w);
    if (sf_x) CFRelease(sf_x);
    if (sf_y) CFRelease(sf_y);
    free(Wp); free(Wv); free(x_in); free(y_got); free(y_prev);

    if (!fail) printf("PASS [3/4]: Dynamic LoRA Hot-Switch (Virtual ANE Rank 8/16/32) Verified\n");
    return fail;
}

/* ---- Optional Direct CDSP LoRA Rank 8/16/32 Check (when erhai-npud is stopped) ---- */
static int run_lora_direct_test(fm_rpc_t *rpc) {
    printf("=== [3/4-direct] Direct CDSP LoRA Rank 8/16/32 Precision Check ===\n");
    const uint32_t N = FM3B_DIM, K = FM3B_DIM;
    uint32_t seed = 0x10CA0099u;
    size_t p_sz = erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_LUT4, ERHAI_LAYOUT_PLANAR);
    size_t v_sz = erhai_llm_matrix_bytes(N, K, ERHAI_QUANT_LUT4, ERHAI_LAYOUT_V128_4ROW);
    uint8_t *Wp = (uint8_t *)malloc(p_sz);
    uint8_t *Wv = (uint8_t *)malloc(v_sz);
    float *x_in = (float *)malloc((size_t)K * sizeof(float));
    float *y_ref = (float *)calloc(N, sizeof(float));
    if (!Wp || !Wv || !x_in || !y_ref) { free(Wp); free(Wv); free(x_in); free(y_ref); return 1; }

    erhai_llm_fill_lut4_matrix(Wp, N, K, &seed, 0.02f);
    erhai_llm_repack_lut4_planar_to_v128(Wp, Wv, N, K);
    for (uint32_t i = 0u; i < K; ++i) x_in[i] = erhai_llm_rand_f32(&seed, 0.8f);

    int fail = 0;
    const uint32_t ranks[3] = { 8u, 16u, 32u };
    fm_dma_t d_cfg, d_w, d_x, d_y, d_st;
    if (fm_dma_alloc(rpc, &d_cfg, sizeof(erhai_llm_lora_gemv_cfg_t), SM8750_FASTRPC_MAP_READ) == 0 &&
        fm_dma_alloc(rpc, &d_w, v_sz, SM8750_FASTRPC_MAP_READ) == 0 &&
        fm_dma_alloc(rpc, &d_x, (size_t)K * sizeof(float), SM8750_FASTRPC_MAP_READ) == 0 &&
        fm_dma_alloc(rpc, &d_y, (size_t)N * sizeof(float), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) == 0 &&
        fm_dma_alloc(rpc, &d_st, sizeof(erhai_llm_gemv_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) == 0) {
        memcpy(d_w.buf, Wv, v_sz);
        memcpy(d_x.buf, x_in, (size_t)K * sizeof(float));
        for (int ri = 0; ri < 3; ++ri) {
            uint32_t rk = ranks[ri];
            size_t lb = erhai_lora_buffer_bytes(N, K, rk, NULL, NULL);
            fm_dma_t d_l;
            if (fm_dma_alloc(rpc, &d_l, lb, SM8750_FASTRPC_MAP_READ) == 0) {
                erhai_llm_fill_lora_adapter((uint8_t *)d_l.buf, 10u + rk, N, K, rk, 2.0f / (float)rk, &seed);
                erhai_llm_ref_lora_gemv(Wp, x_in, (const uint8_t *)d_l.buf, lb, y_ref, N, K, ERHAI_QUANT_LUT4, 1u);
                erhai_llm_lora_gemv_cfg_t lcfg = { K, N, ERHAI_QUANT_LUT4, ERHAI_LAYOUT_V128_4ROW, 4u, 1u, 1u, 1u };
                memcpy(d_cfg.buf, &lcfg, sizeof(lcfg));
                fm_dma_t ins[4] = { d_cfg, d_w, d_x, d_l };
                fm_dma_t outs[2] = { d_y, d_st };
                int dret = 0;
                if (fm_rpc_invoke(rpc, ERHAI_LLM_METHOD_LORA_GEMV, ins, 4u, outs, 2u, &dret) != 0) {
                    fail = 1;
                } else {
                    erhai_llm_accuracy_t acc = erhai_llm_compare_f32(y_ref, (const float *)d_y.buf, N);
                    const erhai_llm_gemv_stats_t *gs = (const erhai_llm_gemv_stats_t *)d_st.buf;
                    printf("  [Direct CDSP LoRA rank=%2u] dsp=%.3f ms cos=%.6f max_err=%.5f nan=%u\n",
                           rk, (double)gs->dsp_ticks / 19200.0, acc.cosine_sim, acc.max_abs_err, acc.nonfinite_count);
                    if (!acc_ok(acc, 0.9999)) fail = 1;
                }
                fm_dma_free(rpc, &d_l);
            } else {
                fail = 1;
            }
        }
        fm_dma_free(rpc, &d_cfg); fm_dma_free(rpc, &d_w); fm_dma_free(rpc, &d_x);
        fm_dma_free(rpc, &d_y); fm_dma_free(rpc, &d_st);
    } else {
        fail = 1;
    }

    free(Wp); free(Wv); free(x_in); free(y_ref);
    if (!fail) printf("PASS [3/4-direct]: Direct CDSP LoRA Rank 8/16/32 Verified\n");
    return fail;
}

/* ---- [4/4] 3B 28-Layer 2048 & 4096 Paged KV-Cache Verification ---- */
static int run_paged_kv_3b_test(fm_rpc_t *rpc, uint32_t rounds) {
    printf("=== [4/4] 3B 28-Layer 2048 & 4096 Paged KV-Cache Verification ===\n");
    const uint32_t dim = FM3B_DIM, hidden = FM3B_HIDDEN, n_layers = FM3B_LAYERS;
    const uint32_t nh = FM3B_N_HEADS, nkv = FM3B_N_KV_HEADS, hd = FM3B_HEAD_DIM;
    const uint32_t kv_dim = FM3B_KV_DIM;
    const uint32_t qt = ERHAI_QUANT_LUT2;
    uint32_t seed = 0x4B560001u;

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
    if (!ap || !fp) { free(ap); free(fp); return 1; }

    fm_dma_t d_cfg, d_attn, d_ffn_up, d_ffn_down, d_x, d_st;
    memset(&d_cfg, 0, sizeof(d_cfg)); memset(&d_attn, 0, sizeof(d_attn));
    memset(&d_ffn_up, 0, sizeof(d_ffn_up)); memset(&d_ffn_down, 0, sizeof(d_ffn_down));
    memset(&d_x, 0, sizeof(d_x)); memset(&d_st, 0, sizeof(d_st));

    if (fm_dma_alloc(rpc, &d_cfg, sizeof(erhai_llm_step_cfg_t), SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_attn, 2u * v_wq + 2u * v_wk, SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_ffn_up, 2u * v_wg, SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_ffn_down, v_wd, SM8750_FASTRPC_MAP_READ) != 0 ||
        fm_dma_alloc(rpc, &d_x, dim * sizeof(float), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0 ||
        fm_dma_alloc(rpc, &d_st, sizeof(erhai_llm_step_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        free(ap); free(fp);
        return 1;
    }

    erhai_llm_fill_lut2_matrix(ap, dim, dim, &seed, 0.012f);
    erhai_llm_fill_lut2_matrix(ap + p_wq, kv_dim, dim, &seed, 0.012f);
    erhai_llm_fill_lut2_matrix(ap + p_wq + p_wk, kv_dim, dim, &seed, 0.012f);
    erhai_llm_fill_lut2_matrix(ap + p_wq + 2u * p_wk, dim, dim, &seed, 0.012f);
    erhai_llm_fill_lut2_matrix(fp, hidden, dim, &seed, 0.012f);
    erhai_llm_fill_lut2_matrix(fp + p_wg, hidden, dim, &seed, 0.012f);
    erhai_llm_fill_lut2_matrix(fp + 2u * p_wg, dim, hidden, &seed, 0.012f);

    erhai_llm_repack_lut2_planar_to_v128(ap, (uint8_t *)d_attn.buf, dim, dim);
    erhai_llm_repack_lut2_planar_to_v128(ap + p_wq, (uint8_t *)d_attn.buf + v_wq, kv_dim, dim);
    erhai_llm_repack_lut2_planar_to_v128(ap + p_wq + p_wk, (uint8_t *)d_attn.buf + v_wq + v_wk, kv_dim, dim);
    erhai_llm_repack_lut2_planar_to_v128(ap + p_wq + 2u * p_wk, (uint8_t *)d_attn.buf + v_wq + 2u * v_wk, dim, dim);
    erhai_llm_repack_lut2_planar_to_v128(fp, (uint8_t *)d_ffn_up.buf, hidden, dim);
    erhai_llm_repack_lut2_planar_to_v128(fp + p_wg, (uint8_t *)d_ffn_up.buf + v_wg, hidden, dim);
    erhai_llm_repack_lut2_planar_to_v128(fp + 2u * p_wg, (uint8_t *)d_ffn_down.buf, dim, hidden);

    float *x_init = (float *)malloc(dim * sizeof(float));
    float *x_ref = (float *)malloc(dim * sizeof(float));
    for (uint32_t i = 0u; i < dim; ++i) x_init[i] = erhai_llm_rand_f32(&seed, 0.25f);

    int fail = 0;
    const uint32_t ctx_lens[2] = { 2048u, 4096u };
    for (int ci = 0; ci < 2 && !fail; ++ci) {
        uint32_t max_seq = ctx_lens[ci];
        uint32_t max_lp = max_seq / ERHAI_KV_PAGE_TOKENS;
        uint32_t num_pp = max_lp;
        size_t kv_bytes = erhai_kv_paged_buffer_bytes(n_layers, max_lp, num_pp, kv_dim, 1u, NULL);
        size_t norms_cnt = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);

        fm_dma_t d_norms, d_kv;
        if (fm_dma_alloc(rpc, &d_norms, norms_cnt * sizeof(float), SM8750_FASTRPC_MAP_READ) != 0 ||
            fm_dma_alloc(rpc, &d_kv, kv_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
            fail = 1;
            break;
        }
        float *norms = (float *)d_norms.buf;
        for (uint32_t i = 0u; i < 2u * n_layers * dim; ++i) norms[i] = 1.0f;
        erhai_llm_precompute_rope(norms + (size_t)2u * n_layers * dim,
                                  norms + (size_t)2u * n_layers * dim + (size_t)max_seq * (hd / 2u),
                                  max_seq, hd, 500000.0f);

        erhai_kv_paged_init((uint8_t *)d_kv.buf, n_layers, max_seq, num_pp, kv_dim, 1u, 37u);
        /* Bijective non-contiguous permutation: pt[lp] = (lp * 37 + 13) % num_pp (gcd(37,128/256)=1) */
        int32_t *pt = (int32_t *)((uint8_t *)d_kv.buf + sizeof(erhai_kv_paged_hdr_t));
        for (uint32_t lp = 0u; lp < max_lp; ++lp) {
            pt[lp] = (int32_t)((lp * 37u + 13u) % num_pp);
        }
        /* Seed paged KV pool with deterministic fp16 values so attention over 2K/4K is non-trivial */
        erhai_kv_paged_hdr_t *khdr = (erhai_kv_paged_hdr_t *)d_kv.buf;
        uint16_t *pool = (uint16_t *)((uint8_t *)d_kv.buf + khdr->pool_byte_offset);
        size_t pool_elems = (kv_bytes - khdr->pool_byte_offset) / sizeof(uint16_t);
        for (size_t i = 0u; i < pool_elems; i += 64u) {
            uint16_t v = erhai_fp32_to_fp16(erhai_llm_rand_f32(&seed, 0.15f));
            for (size_t j = 0u; j < 64u && (i + j) < pool_elems; ++j) pool[i + j] = v;
        }

        uint8_t *kv_ref = (uint8_t *)malloc(kv_bytes);
        memcpy(kv_ref, d_kv.buf, kv_bytes);

        erhai_llm_step_cfg_t cp, cv;
        memset(&cp, 0, sizeof(cp));
        cp.dim = dim; cp.hidden_dim = hidden; cp.n_heads = nh; cp.n_kv_heads = nkv;
        cp.head_dim = hd; cp.max_seq_len = max_seq; cp.n_layers = n_layers;
        cp.layer_count = 1u; cp.seq_pos = max_seq - 8u; cp.n_tokens = 1u;
        cp.weight_quant = qt; cp.weight_layout = ERHAI_LAYOUT_PLANAR;
        cp.phase_mask = ERHAI_LLM_PHASE_ALL | ERHAI_LLM_PHASE_PAGED_KV;
        cp.shared_layer_weights = 1u; cp.n_threads = 4u; cp.use_vtcm = 1u; cp.rms_eps = 1e-5f;
        cp.off_wq = 0u; cp.off_wk = (uint32_t)p_wq;
        cp.off_wv = (uint32_t)(p_wq + p_wk); cp.off_wo = (uint32_t)(p_wq + 2u * p_wk);
        cp.off_wgate = 0u; cp.off_wup = (uint32_t)p_wg; cp.off_wdown = (uint32_t)(2u * p_wg);

        cv = cp;
        cv.weight_layout = ERHAI_LAYOUT_V128_4ROW;
        cv.off_wq = 0u; cv.off_wk = (uint32_t)v_wq;
        cv.off_wv = (uint32_t)(v_wq + v_wk); cv.off_wo = (uint32_t)(v_wq + 2u * v_wk);
        cv.off_wgate = 0u; cv.off_wup = (uint32_t)v_wg; cv.off_wdown = 0u;

        /* 1L Accuracy check at pos = max_seq - 8 */
        memcpy(x_ref, x_init, dim * sizeof(float));
        memcpy(d_x.buf, x_init, dim * sizeof(float));
        erhai_llm_ref_transformer_step(&cp, ap, fp, norms, x_ref, (uint16_t *)kv_ref);
        memcpy(d_cfg.buf, &cv, sizeof(cv));
        fm_dma_t ins[5] = { d_cfg, d_attn, d_ffn_up, d_norms, d_ffn_down };
        fm_dma_t outs[3] = { d_x, d_kv, d_st };
        int dret = 0;
        if (fm_rpc_invoke(rpc, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 5u, outs, 3u, &dret) != 0) {
            fprintf(stderr, "FAIL [PagedKV %u]: 1L accuracy invoke rc=%d\n", max_seq, dret);
            fail = 1;
        } else {
            erhai_llm_accuracy_t acc = erhai_llm_compare_f32(x_ref, (const float *)d_x.buf, dim);
            printf("[PagedKV %u ctx=%u] 1L Accuracy: cos=%.6f rmse=%.5f max_err=%.5f nan=%u (pool=%.1f MiB, %u pages)\n",
                   max_seq, cp.seq_pos + 1u, acc.cosine_sim, acc.rmse, acc.max_abs_err, acc.nonfinite_count,
                   (double)kv_bytes / (1024.0 * 1024.0), num_pp);
            if (!acc_ok(acc, 0.9999)) fail = 1;
        }

        /* 5-Round 28-Layer Steady-State Paged KV Decode */
        if (!fail) {
            cv.layer_count = n_layers;
            double sum_wall = 0.0, sum_dsp = 0.0, sum_attn = 0.0;
            for (uint32_t r = 0u; r < rounds; ++r) {
                cv.seq_pos = max_seq - 8u + (r % 8u);
                memcpy(d_cfg.buf, &cv, sizeof(cv));
                uint64_t t0 = now_us();
                if (fm_rpc_invoke(rpc, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 5u, outs, 3u, &dret) != 0) {
                    fprintf(stderr, "FAIL [PagedKV %u]: 28L R%u rc=%d\n", max_seq, r + 1u, dret);
                    fail = 1;
                    break;
                }
                uint64_t t1 = now_us();
                const erhai_llm_step_stats_t *st = (const erhai_llm_step_stats_t *)d_st.buf;
                double wall_ms = (double)(t1 - t0) / 1000.0;
                double dsp_ms = (double)st->dsp_ticks / 19200.0;
                double attn_ms = (double)st->prof_ticks[ERHAI_PROF_ATTN] / 19200.0;
                sum_wall += wall_ms; sum_dsp += dsp_ms; sum_attn += attn_ms;
                printf("  [PagedKV %u R%u/%u pos=%u] 28L wall=%.2f ms dsp=%.2f ms attn=%.2f ms tok/s=%.2f\n",
                       max_seq, r + 1u, rounds, cv.seq_pos, wall_ms, dsp_ms, attn_ms, 1000.0 / wall_ms);
            }
            if (!fail) {
                double avg_w = sum_wall / (double)rounds;
                printf("SUMMARY [PagedKV %u 3B-28L %uR]: avg_wall=%.2f ms avg_dsp=%.2f ms avg_attn=%.2f ms avg_tok/s=%.2f\n",
                       max_seq, rounds, avg_w, sum_dsp / (double)rounds, sum_attn / (double)rounds, 1000.0 / avg_w);
            }
        }

        /* OOB / Unmapped Page (-1) Rejection Check on Real CDSP */
        if (!fail && ci == 1) {
            pt[max_lp - 1u] = -1;
            cv.layer_count = 1u;
            cv.seq_pos = max_seq - 1u;
            memcpy(d_cfg.buf, &cv, sizeof(cv));
            int oob_ret = 0;
            int oob_rc = fm_rpc_invoke(rpc, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 5u, outs, 3u, &oob_ret);
            printf("[PagedKV 4096 Bounds Check] unmapped page (-1) -> rc=%d dspRet=%d (expect -22)\n",
                   oob_rc, oob_ret);
            if (oob_rc != -22 && oob_ret != -22) {
                fprintf(stderr, "FAIL [PagedKV 4096]: expected -22 on unmapped page\n");
                fail = 1;
            }
        }

        free(kv_ref);
        fm_dma_free(rpc, &d_norms);
        fm_dma_free(rpc, &d_kv);
    }

    free(x_init); free(x_ref); free(ap); free(fp);
    fm_dma_free(rpc, &d_cfg); fm_dma_free(rpc, &d_attn); fm_dma_free(rpc, &d_ffn_up);
    fm_dma_free(rpc, &d_ffn_down); fm_dma_free(rpc, &d_x); fm_dma_free(rpc, &d_st);

    if (!fail) printf("PASS [4/4]: 3B 28-Layer 2048 & 4096 Paged KV-Cache + Bounds Check Verified\n");
    return fail;
}
#endif

int main(int argc, char **argv) {
#ifndef __APPLE__
    (void)argc; (void)argv;
    fprintf(stderr, "erhai-npu-foundation-verify is a macOS arm64e target binary.\n");
    return 1;
#else
    int do_probe = 1, do_lut = 1, do_lora = 1, do_lora_direct = 0, do_paged = 1;
    uint32_t rounds = 5u;
    const char *dir = "/var/tmp/n6-4";
    const char *shell_path = "/usr/local/share/erhai-cdsp/fastrpc_shell_unsigned_3";

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--all") == 0) {
            do_probe = do_lut = do_lora = do_paged = 1;
            do_lora_direct = 0;
        } else if (strcmp(argv[i], "--probe-only") == 0) {
            do_probe = 1; do_lut = do_lora = do_lora_direct = do_paged = 0;
        } else if (strcmp(argv[i], "--lut-only") == 0) {
            do_probe = 0; do_lut = 1; do_lora = do_lora_direct = do_paged = 0;
        } else if (strcmp(argv[i], "--lora-only") == 0) {
            do_probe = 0; do_lut = 0; do_lora = 1; do_lora_direct = 0; do_paged = 0;
        } else if (strcmp(argv[i], "--lora-direct") == 0) {
            do_probe = 0; do_lut = 0; do_lora = 0; do_lora_direct = 1; do_paged = 0;
        } else if (strcmp(argv[i], "--paged-kv-only") == 0) {
            do_probe = 0; do_lut = 0; do_lora = 0; do_lora_direct = 0; do_paged = 1;
        } else if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            rounds = (uint32_t)atoi(argv[++i]);
            if (rounds < 1u) rounds = 1u;
        } else if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            dir = argv[++i];
        } else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) {
            shell_path = argv[++i];
        }
    }

    int rc = 0;
    if (do_probe) {
        rc |= run_hardware_gate_probe();
    }
    if (do_lora) {
        rc |= run_lora_virtual_ane_test(rounds);
    }

    fm_rpc_t rpc;
    int rpc_opened = 0;
    if (do_lut || do_lora_direct || do_paged) {
        if (fm_rpc_open(&rpc, dir, shell_path) != 0) {
            fprintf(stderr, "FAIL: cannot open direct CDSP session (dir=%s)\n", dir);
            return 1;
        }
        rpc_opened = 1;
    }

    if (do_lut) {
        printf("=== [2/4] 3B Foundation Model 2-bit & 4-bit LUT Palettization ===\n");
        rc |= run_lut_3b_one(&rpc, ERHAI_QUANT_LUT2, "LUT2-2bit", rounds);
        rc |= run_lut_3b_one(&rpc, ERHAI_QUANT_LUT4, "LUT4-4bit", rounds);
        if (rc == 0) printf("PASS [2/4]: 3B 2-bit & 4-bit LUT Decode + 32-Token HMX Prefill Verified\n");
    }
    if (do_lora_direct) {
        rc |= run_lora_direct_test(&rpc);
    }
    if (do_paged) {
        rc |= run_paged_kv_3b_test(&rpc, rounds);
    }

    if (rpc_opened) fm_rpc_close(&rpc);

    if (rc == 0) {
        printf("=== N6-4 FOUNDATION MODEL VERIFY: ALL PASS ===\n");
    } else {
        printf("=== N6-4 FOUNDATION MODEL VERIFY: FAILED (rc=%d) ===\n", rc);
    }
    return rc ? 1 : 0;
#endif
}
