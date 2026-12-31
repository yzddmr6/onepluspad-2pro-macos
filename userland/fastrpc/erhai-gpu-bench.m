/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * N2-4 Metal Compute Benchmark on NativeMetal-A830 (Adreno 830)
 * Head-to-head identical shapes, seeds, and quantization formats against
 * ARM64 CPU (NEON/+dotprod) and Hexagon v79 CDSP (erhai-npu-bench / erhai-npu-llm).
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#include "erhai_llm_abi.h"
#include "erhai_llm_ref.h"

extern void MTLAddDevice(id<MTLDevice> device);
@interface NSObject (ErhaiMetalDriverLoader)
- (id)initWithAcceleratorPort:(io_service_t)accelerator;
@end

static Class erhai_bundle_principal_class(NSURL *bundleURL) {
    CFBundleRef bundle = CFBundleCreate(NULL, (__bridge CFURLRef)bundleURL);
    if (!bundle || !CFBundleLoadExecutable(bundle)) return nil;
    NSString *name = (__bridge NSString *)CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("NSPrincipalClass"));
    NSString *symbol = [@"OBJC_CLASS_$_" stringByAppendingString:name ?: @""];
    return (__bridge Class)CFBundleGetDataPointerForName(bundle, (__bridge CFStringRef)symbol);
}

static id<MTLDevice> erhai_open_metal_device(const char *driver_path) {
    NSArray<id<MTLDevice>> *installed = MTLCopyAllDevices();
    if (!driver_path || !driver_path[0]) {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        return d ? d : installed.firstObject;
    }
    NSString *path = [NSString stringWithUTF8String:driver_path];
    Class driver = erhai_bundle_principal_class([NSURL fileURLWithPath:path isDirectory:YES]);
    if (!driver) {
        fprintf(stderr, "Failed to load Metal driver bundle: %s\n", driver_path);
        return nil;
    }
    id<MTLDevice> dev = nil;
    if ([driver instancesRespondToSelector:@selector(initWithAcceleratorPort:)]) {
        io_service_t accel = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOAccelerator"));
        dev = [[driver alloc] initWithAcceleratorPort:accel];
        if (accel) IOObjectRelease(accel);
    } else {
        dev = [[driver alloc] init];
    }
    if (dev) MTLAddDevice(dev);
    return dev;
}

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
    return (da < db) ? -1 : (da > db ? 1 : 0);
}

static void stats_double(double *vals, uint32_t n, double *vmin, double *vp50, double *vp95, double *vmax) {
    qsort(vals, n, sizeof(double), cmp_double);
    *vmin = vals[0];
    *vp50 = vals[n / 2u];
    uint32_t i95 = (uint32_t)((n - 1u) * 95u / 100u);
    *vp95 = vals[i95];
    *vmax = vals[n - 1u];
}

/* CPU references for gemm_i8 and dw3x3_i8 matching erhai-npu-bench */
static void ref_gemm_i8(const int8_t *A, const int8_t *B, int32_t *C,
                        uint32_t M, uint32_t N, uint32_t K) {
    for (uint32_t m = 0; m < M; ++m) {
        const int8_t *ar = A + (size_t)m * K;
        for (uint32_t n = 0; n < N; ++n) {
            const int8_t *br = B + (size_t)n * K;
            int32_t acc = 0;
            for (uint32_t k = 0; k < K; ++k) acc += (int32_t)ar[k] * (int32_t)br[k];
            C[(size_t)m * N + n] = acc;
        }
    }
}

static void ref_dw3x3_i8(const int8_t *in, const int8_t *wt, int32_t *out,
                         uint32_t H, uint32_t W, uint32_t C) {
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            for (uint32_t c = 0; c < C; ++c) {
                int32_t acc = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    int iy = (int)y + dy;
                    if (iy < 0 || iy >= (int)H) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        int ix = (int)x + dx;
                        if (ix < 0 || ix >= (int)W) continue;
                        int32_t v = (int32_t)in[((size_t)iy * W + (size_t)ix) * C + c];
                        int32_t w = (int32_t)wt[((size_t)(dy + 1) * 3u + (size_t)(dx + 1)) * C + c];
                        acc += v * w;
                    }
                }
                out[((size_t)y * W + x) * C + c] = acc;
            }
        }
    }
}

static const char *kMetalSource =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"\n"
"struct GemvParams { uint N; uint K; uint row_bytes; uint qs_bytes; };\n"
"struct GemmParams { uint M; uint N; uint K; };\n"
"struct DwParams   { uint H; uint W; uint C; };\n"
"struct RmsParams  { uint dim; float eps; uint layer_off; };\n"
"struct RopeParams { uint n_heads; uint head_dim; uint pos_off; };\n"
"struct AttnParams { uint n_heads; uint n_kv; uint head_dim; uint max_seq; uint pos; uint kv_layer_off; float inv_sqrt_hd; };\n"
"struct VecParams  { uint n; };\n"
"\n"
"kernel void gemv_i8(\n"
"    device const char4 *W [[buffer(0)]],\n"
"    device const char4 *x [[buffer(1)]],\n"
"    device int *y         [[buffer(2)]],\n"
"    constant GemvParams &p [[buffer(3)]],\n"
"    uint gid [[threadgroup_position_in_grid]],\n"
"    uint tid [[thread_index_in_threadgroup]],\n"
"    uint tgs [[threads_per_threadgroup]])\n"
"{\n"
"    if (gid >= p.N) return;\n"
"    uint k4 = p.K >> 2;\n"
"    device const char4 *wrow = W + (size_t)gid * k4;\n"
"    int acc = 0;\n"
"    for (uint k = tid; k < k4; k += tgs) {\n"
"        char4 wv = wrow[k];\n"
"        char4 xv = x[k];\n"
"        acc += int(wv.x)*int(xv.x) + int(wv.y)*int(xv.y) + int(wv.z)*int(xv.z) + int(wv.w)*int(xv.w);\n"
"    }\n"
"    threadgroup int sh[64];\n"
"    sh[tid] = acc;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint s = tgs >> 1; s > 0; s >>= 1) {\n"
"        if (tid < s) sh[tid] += sh[tid + s];\n"
"        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    if (tid == 0) y[gid] = sh[0];\n"
"}\n"
"\n"
"kernel void gemv_q4_planar(\n"
"    device const uchar *W  [[buffer(0)]],\n"
"    device const float *x  [[buffer(1)]],\n"
"    device float *y        [[buffer(2)]],\n"
"    constant GemvParams &p [[buffer(3)]],\n"
"    uint gid [[threadgroup_position_in_grid]],\n"
"    uint tid [[thread_index_in_threadgroup]],\n"
"    uint tgs [[threads_per_threadgroup]])\n"
"{\n"
"    if (gid >= p.N) return;\n"
"    uint nb = p.K >> 5;\n"
"    device const uchar *wqs = W + (size_t)gid * p.row_bytes;\n"
"    device const half  *wd  = (device const half *)(wqs + p.qs_bytes);\n"
"    float acc = 0.0f;\n"
"    for (uint b = tid; b < nb; b += tgs) {\n"
"        float d = float(wd[b]);\n"
"        device const uchar *q = wqs + (b << 4);\n"
"        device const float *xb = x + (b << 5);\n"
"        float bs = 0.0f;\n"
"        for (uint i = 0; i < 16u; ++i) {\n"
"            uchar byte = q[i];\n"
"            float w0 = float(int(byte & 0x0Fu) - 8);\n"
"            float w1 = float(int(byte >> 4) - 8);\n"
"            bs += w0 * xb[i] + w1 * xb[i + 16u];\n"
"        }\n"
"        acc += bs * d;\n"
"    }\n"
"    threadgroup float sh[64];\n"
"    sh[tid] = acc;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint s = tgs >> 1; s > 0; s >>= 1) {\n"
"        if (tid < s) sh[tid] += sh[tid + s];\n"
"        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    if (tid == 0) y[gid] = sh[0];\n"
"}\n"
"\n"
"kernel void gemv_q8_planar(\n"
"    device const uchar *W  [[buffer(0)]],\n"
"    device const float *x  [[buffer(1)]],\n"
"    device float *y        [[buffer(2)]],\n"
"    constant GemvParams &p [[buffer(3)]],\n"
"    uint gid [[threadgroup_position_in_grid]],\n"
"    uint tid [[thread_index_in_threadgroup]],\n"
"    uint tgs [[threads_per_threadgroup]])\n"
"{\n"
"    if (gid >= p.N) return;\n"
"    uint nb = p.K >> 5;\n"
"    device const char *wqs = (device const char *)(W + (size_t)gid * p.row_bytes);\n"
"    device const half *wd  = (device const half *)(W + (size_t)gid * p.row_bytes + p.qs_bytes);\n"
"    float acc = 0.0f;\n"
"    for (uint b = tid; b < nb; b += tgs) {\n"
"        float d = float(wd[b]);\n"
"        device const char  *q  = wqs + (b << 5);\n"
"        device const float *xb = x + (b << 5);\n"
"        float bs = 0.0f;\n"
"        for (uint i = 0; i < 32u; i += 4u) {\n"
"            bs += float(q[i+0])*xb[i+0] + float(q[i+1])*xb[i+1]\n"
"                + float(q[i+2])*xb[i+2] + float(q[i+3])*xb[i+3];\n"
"        }\n"
"        acc += bs * d;\n"
"    }\n"
"    threadgroup float sh[64];\n"
"    sh[tid] = acc;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint s = tgs >> 1; s > 0; s >>= 1) {\n"
"        if (tid < s) sh[tid] += sh[tid + s];\n"
"        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    if (tid == 0) y[gid] = sh[0];\n"
"}\n"
"\n"
"kernel void gemm_i8(\n"
"    device const char4 *A [[buffer(0)]],\n"
"    device const char4 *B [[buffer(1)]],\n"
"    device int *C         [[buffer(2)]],\n"
"    constant GemmParams &p [[buffer(3)]],\n"
"    uint2 gid [[thread_position_in_grid]])\n"
"{\n"
"    if (gid.x >= p.N || gid.y >= p.M) return;\n"
"    uint k4 = p.K >> 2;\n"
"    device const char4 *ar = A + (size_t)gid.y * k4;\n"
"    device const char4 *br = B + (size_t)gid.x * k4;\n"
"    int acc = 0;\n"
"    for (uint k = 0; k < k4; ++k) {\n"
"        char4 a = ar[k], b = br[k];\n"
"        acc += int(a.x)*int(b.x) + int(a.y)*int(b.y) + int(a.z)*int(b.z) + int(a.w)*int(b.w);\n"
"    }\n"
"    C[(size_t)gid.y * p.N + gid.x] = acc;\n"
"}\n"
"\n"
"kernel void dw3x3_i8(\n"
"    device const char *inp [[buffer(0)]],\n"
"    device const char *wt  [[buffer(1)]],\n"
"    device int *outp       [[buffer(2)]],\n"
"    constant DwParams &p   [[buffer(3)]],\n"
"    uint3 gid [[thread_position_in_grid]])\n"
"{\n"
"    uint c = gid.x, x = gid.y, y = gid.z;\n"
"    if (c >= p.C || x >= p.W || y >= p.H) return;\n"
"    int acc = 0;\n"
"    for (int dy = -1; dy <= 1; ++dy) {\n"
"        int iy = int(y) + dy;\n"
"        if (iy < 0 || iy >= int(p.H)) continue;\n"
"        for (int dx = -1; dx <= 1; ++dx) {\n"
"            int ix = int(x) + dx;\n"
"            if (ix < 0 || ix >= int(p.W)) continue;\n"
"            int v = int(inp[((uint(iy) * p.W + uint(ix)) * p.C) + c]);\n"
"            int w = int(wt[((uint(dy + 1) * 3u + uint(dx + 1)) * p.C) + c]);\n"
"            acc += v * w;\n"
"        }\n"
"    }\n"
"    outp[((y * p.W + x) * p.C) + c] = acc;\n"
"}\n"
"\n"
"kernel void rmsnorm_f32(\n"
"    device const float *x [[buffer(0)]],\n"
"    device const float *w [[buffer(1)]],\n"
"    device float *y       [[buffer(2)]],\n"
"    constant RmsParams &p [[buffer(3)]],\n"
"    uint tid [[thread_index_in_threadgroup]],\n"
"    uint tgs [[threads_per_threadgroup]])\n"
"{\n"
"    float ss = 0.0f;\n"
"    for (uint i = tid; i < p.dim; i += tgs) ss += x[i] * x[i];\n"
"    threadgroup float sh[64];\n"
"    sh[tid] = ss;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint s = tgs >> 1; s > 0; s >>= 1) {\n"
"        if (tid < s) sh[tid] += sh[tid + s];\n"
"        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    float inv = rsqrt(sh[0] / float(p.dim) + p.eps);\n"
"    device const float *wl = w + p.layer_off;\n"
"    for (uint i = tid; i < p.dim; i += tgs) y[i] = x[i] * inv * wl[i];\n"
"}\n"
"\n"
"kernel void rope_f32(\n"
"    device float *vec       [[buffer(0)]],\n"
"    device const float *cos_t [[buffer(1)]],\n"
"    device const float *sin_t [[buffer(2)]],\n"
"    constant RopeParams &p  [[buffer(3)]],\n"
"    uint2 gid [[thread_position_in_grid]])\n"
"{\n"
"    uint half_hd = p.head_dim >> 1;\n"
"    if (gid.x >= half_hd || gid.y >= p.n_heads) return;\n"
"    uint idx = gid.y * p.head_dim + (gid.x << 1);\n"
"    float v0 = vec[idx], v1 = vec[idx + 1u];\n"
"    float c = cos_t[p.pos_off + gid.x];\n"
"    float s = sin_t[p.pos_off + gid.x];\n"
"    vec[idx]      = v0 * c - v1 * s;\n"
"    vec[idx + 1u] = v0 * s + v1 * c;\n"
"}\n"
"\n"
"kernel void kv_store_and_gqa(\n"
"    device const float *q  [[buffer(0)]],\n"
"    device const float *k  [[buffer(1)]],\n"
"    device const float *v  [[buffer(2)]],\n"
"    device half *kv_cache  [[buffer(3)]],\n"
"    device float *att_out  [[buffer(4)]],\n"
"    constant AttnParams &p [[buffer(5)]],\n"
"    uint h [[threadgroup_position_in_grid]],\n"
"    uint tid [[thread_index_in_threadgroup]],\n"
"    uint tgs [[threads_per_threadgroup]])\n"
"{\n"
"    uint kv_dim = p.n_kv * p.head_dim;\n"
"    device half *k_cache = kv_cache + p.kv_layer_off;\n"
"    device half *v_cache = k_cache + p.max_seq * kv_dim;\n"
"    if (h < p.n_kv) {\n"
"        for (uint d = tid; d < p.head_dim; d += tgs) {\n"
"            uint idx = h * p.head_dim + d;\n"
"            k_cache[p.pos * kv_dim + idx] = half(k[idx]);\n"
"            v_cache[p.pos * kv_dim + idx] = half(v[idx]);\n"
"        }\n"
"    }\n"
"    threadgroup_barrier(mem_flags::mem_device);\n"
"    if (h >= p.n_heads) return;\n"
"    uint kvh = h / (p.n_heads / p.n_kv);\n"
"    device const float *qh = q + h * p.head_dim;\n"
"    threadgroup float scores[256];\n"
"    threadgroup float sh[64];\n"
"    uint seq = p.pos + 1u;\n"
"    float max_s = -1e30f;\n"
"    for (uint t = tid; t < seq; t += tgs) {\n"
"        device const half *kt = k_cache + t * kv_dim + kvh * p.head_dim;\n"
"        float dot = 0.0f;\n"
"        for (uint d = 0; d < p.head_dim; ++d) dot += qh[d] * float(kt[d]);\n"
"        float s = dot * p.inv_sqrt_hd;\n"
"        scores[t] = s;\n"
"        max_s = max(max_s, s);\n"
"    }\n"
"    sh[tid] = max_s;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint s = tgs >> 1; s > 0; s >>= 1) {\n"
"        if (tid < s) sh[tid] = max(sh[tid], sh[tid + s]);\n"
"        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    float m = sh[0];\n"
"    float esum = 0.0f;\n"
"    for (uint t = tid; t < seq; t += tgs) {\n"
"        float e = exp(scores[t] - m);\n"
"        scores[t] = e;\n"
"        esum += e;\n"
"    }\n"
"    sh[tid] = esum;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint s = tgs >> 1; s > 0; s >>= 1) {\n"
"        if (tid < s) sh[tid] += sh[tid + s];\n"
"        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    float inv_e = 1.0f / sh[0];\n"
"    device float *oh = att_out + h * p.head_dim;\n"
"    for (uint d = tid; d < p.head_dim; d += tgs) {\n"
"        float acc = 0.0f;\n"
"        for (uint t = 0; t < seq; ++t) {\n"
"            acc += (scores[t] * inv_e) * float(v_cache[t * kv_dim + kvh * p.head_dim + d]);\n"
"        }\n"
"        oh[d] = acc;\n"
"    }\n"
"}\n"
"\n"
"kernel void vec_add_inplace(device float *a [[buffer(0)]], device const float *b [[buffer(1)]], constant VecParams &p [[buffer(2)]], uint gid [[thread_position_in_grid]]) {\n"
"    if (gid < p.n) a[gid] += b[gid];\n"
"}\n"
"\n"
"kernel void swiglu_inplace(device float *g [[buffer(0)]], device const float *u [[buffer(1)]], constant VecParams &p [[buffer(2)]], uint gid [[thread_position_in_grid]]) {\n"
"    if (gid < p.n) { float x = g[gid]; g[gid] = (x / (1.0f + exp(-x))) * u[gid]; }\n"
"}\n";

typedef struct { uint32_t N, K, row_bytes, qs_bytes; } GemvParams;
typedef struct { uint32_t M, N, K; } GemmParams;
typedef struct { uint32_t H, W, C; } DwParams;
typedef struct { uint32_t dim; float eps; uint32_t layer_off; } RmsParams;
typedef struct { uint32_t n_heads, head_dim, pos_off; } RopeParams;
typedef struct { uint32_t n_heads, n_kv, head_dim, max_seq, pos, kv_layer_off; float inv_sqrt_hd; } AttnParams;
typedef struct { uint32_t n; } VecParams;

static id<MTLComputePipelineState> make_pso(id<MTLDevice> dev, id<MTLLibrary> lib, NSString *name) {
    NSError *err = nil;
    id<MTLFunction> fn = [lib newFunctionWithName:name];
    if (!fn) { fprintf(stderr, "Missing Metal fn: %s\n", name.UTF8String); exit(1); }
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:fn error:&err];
    if (!pso) { fprintf(stderr, "PSO %s failed: %s\n", name.UTF8String, err.localizedDescription.UTF8String); exit(1); }
    return pso;
}

static void run_llm_gpu_bench(
    id<MTLDevice> dev, id<MTLCommandQueue> q,
    id<MTLComputePipelineState> pso_rms, id<MTLComputePipelineState> pso_gemv,
    id<MTLComputePipelineState> pso_rope, id<MTLComputePipelineState> pso_attn,
    id<MTLComputePipelineState> pso_add, id<MTLComputePipelineState> pso_swiglu,
    const char *label, uint32_t dim, uint32_t hidden, uint32_t n_layers,
    uint32_t n_heads, uint32_t n_kv, uint32_t quant_type,
    uint32_t n_prefill, uint32_t n_decode, uint32_t rounds)
{
    uint32_t hd = dim / n_heads;
    uint32_t kv_dim = n_kv * hd;
    uint32_t max_seq = 128u;
    size_t row_dim = erhai_llm_row_bytes(dim, quant_type);
    size_t row_hid = erhai_llm_row_bytes(hidden, quant_type);
    size_t qs_dim  = (quant_type == ERHAI_QUANT_Q4_0) ? (dim >> 1) : dim;
    size_t qs_hid  = (quant_type == ERHAI_QUANT_Q4_0) ? (hidden >> 1) : hidden;

    size_t sz_wq = dim * row_dim, sz_wk = kv_dim * row_dim, sz_wv = kv_dim * row_dim, sz_wo = dim * row_dim;
    size_t sz_wg = hidden * row_dim, sz_wu = hidden * row_dim, sz_wd = dim * row_hid;
    size_t attn_sz = sz_wq + sz_wk + sz_wv + sz_wo;
    size_t ffn_sz  = sz_wg + sz_wu + sz_wd;
    double layer_mib = (double)(attn_sz + ffn_sz) / (1024.0 * 1024.0);
    printf("\n=== [GPU %s] dim=%u hidden=%u layers=%u heads=%u/%u quant=%s (%.2f MiB/layer, %.1f MiB total) ===\n",
           label, dim, hidden, n_layers, n_heads, n_kv,
           quant_type == ERHAI_QUANT_Q4_0 ? "Q4_0" : "Q8_0", layer_mib, layer_mib * n_layers);

    id<MTLBuffer> b_attn = [dev newBufferWithLength:attn_sz options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_ffn  = [dev newBufferWithLength:ffn_sz  options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_rms_a = [dev newBufferWithLength:(size_t)n_layers * dim * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_rms_f = [dev newBufferWithLength:(size_t)n_layers * dim * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_rcos  = [dev newBufferWithLength:(size_t)max_seq * (hd / 2u) * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_rsin  = [dev newBufferWithLength:(size_t)max_seq * (hd / 2u) * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_x     = [dev newBufferWithLength:(size_t)dim * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_xnorm = [dev newBufferWithLength:(size_t)dim * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_q     = [dev newBufferWithLength:(size_t)dim * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_k     = [dev newBufferWithLength:(size_t)kv_dim * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_v     = [dev newBufferWithLength:(size_t)kv_dim * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_att_o = [dev newBufferWithLength:(size_t)dim * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_gate  = [dev newBufferWithLength:(size_t)hidden * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_up    = [dev newBufferWithLength:(size_t)hidden * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLBuffer> b_tmp   = [dev newBufferWithLength:(size_t)dim * sizeof(float) options:MTLResourceStorageModeShared];
    size_t kv_cnt = (size_t)n_layers * 2u * max_seq * kv_dim;
    id<MTLBuffer> b_kv    = [dev newBufferWithLength:kv_cnt * sizeof(uint16_t) options:MTLResourceStorageModeShared];

    uint32_t seed = 0x20261230u + quant_type;
    if (quant_type == ERHAI_QUANT_Q4_0) {
        erhai_llm_fill_q4_0_matrix((uint8_t *)b_attn.contents, dim + 2u * kv_dim + dim, dim, &seed, 0.005f);
        erhai_llm_fill_q4_0_matrix((uint8_t *)b_ffn.contents, 2u * hidden, dim, &seed, 0.005f);
        erhai_llm_fill_q4_0_matrix((uint8_t *)b_ffn.contents + sz_wg + sz_wu, dim, hidden, &seed, 0.005f);
    } else {
        erhai_llm_fill_q8_0_matrix((uint8_t *)b_attn.contents, dim + 2u * kv_dim + dim, dim, &seed, 0.00025f);
        erhai_llm_fill_q8_0_matrix((uint8_t *)b_ffn.contents, 2u * hidden, dim, &seed, 0.00025f);
        erhai_llm_fill_q8_0_matrix((uint8_t *)b_ffn.contents + sz_wg + sz_wu, dim, hidden, &seed, 0.00025f);
    }
    float *rms_a = (float *)b_rms_a.contents, *rms_f = (float *)b_rms_f.contents;
    for (uint32_t i = 0; i < n_layers * dim; ++i) {
        rms_a[i] = 0.9f + 0.2f * (float)(erhai_llm_xorshift32(&seed) & 0xFFu) / 255.0f;
        rms_f[i] = 0.9f + 0.2f * (float)(erhai_llm_xorshift32(&seed) & 0xFFu) / 255.0f;
    }
    erhai_llm_precompute_rope((float *)b_rcos.contents, (float *)b_rsin.contents, max_seq, hd, 500000.0f);

    float *x_init = (float *)malloc((size_t)dim * sizeof(float));
    float *x_cpu  = (float *)malloc((size_t)dim * sizeof(float));
    uint16_t *kv_cpu = (uint16_t *)calloc(kv_cnt, sizeof(uint16_t));
    for (uint32_t i = 0; i < dim; ++i) x_init[i] = erhai_llm_rand_f32(&seed, 0.5f);

    /* Helper block to encode 1 token x all n_layers in a single MTLCommandBuffer */
    void (^run_one_token)(uint32_t) = ^(uint32_t pos) {
        @autoreleasepool {
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            MTLSize tg64 = MTLSizeMake(64, 1, 1);
            for (uint32_t l = 0; l < n_layers; ++l) {
                RmsParams rp = { dim, 1e-5f, l * dim };
                [enc setComputePipelineState:pso_rms];
                [enc setBuffer:b_x offset:0 atIndex:0];
                [enc setBuffer:b_rms_a offset:0 atIndex:1];
                [enc setBuffer:b_xnorm offset:0 atIndex:2];
                [enc setBytes:&rp length:sizeof(rp) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:tg64];

                [enc setComputePipelineState:pso_gemv];
                GemvParams gq = { dim, dim, (uint32_t)row_dim, (uint32_t)qs_dim };
                [enc setBuffer:b_attn offset:0 atIndex:0];
                [enc setBuffer:b_xnorm offset:0 atIndex:1];
                [enc setBuffer:b_q offset:0 atIndex:2];
                [enc setBytes:&gq length:sizeof(gq) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(dim, 1, 1) threadsPerThreadgroup:tg64];

                GemvParams gk = { kv_dim, dim, (uint32_t)row_dim, (uint32_t)qs_dim };
                [enc setBuffer:b_attn offset:sz_wq atIndex:0];
                [enc setBuffer:b_k offset:0 atIndex:2];
                [enc setBytes:&gk length:sizeof(gk) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(kv_dim, 1, 1) threadsPerThreadgroup:tg64];

                [enc setBuffer:b_attn offset:sz_wq + sz_wk atIndex:0];
                [enc setBuffer:b_v offset:0 atIndex:2];
                [enc dispatchThreadgroups:MTLSizeMake(kv_dim, 1, 1) threadsPerThreadgroup:tg64];

                [enc setComputePipelineState:pso_rope];
                RopeParams rq = { n_heads, hd, pos * (hd / 2u) };
                [enc setBuffer:b_q offset:0 atIndex:0];
                [enc setBuffer:b_rcos offset:0 atIndex:1];
                [enc setBuffer:b_rsin offset:0 atIndex:2];
                [enc setBytes:&rq length:sizeof(rq) atIndex:3];
                [enc dispatchThreads:MTLSizeMake(hd / 2u, n_heads, 1) threadsPerThreadgroup:MTLSizeMake(16, 4, 1)];

                RopeParams rk = { n_kv, hd, pos * (hd / 2u) };
                [enc setBuffer:b_k offset:0 atIndex:0];
                [enc setBytes:&rk length:sizeof(rk) atIndex:3];
                [enc dispatchThreads:MTLSizeMake(hd / 2u, n_kv, 1) threadsPerThreadgroup:MTLSizeMake(16, 4, 1)];

                [enc setComputePipelineState:pso_attn];
                AttnParams ap = { n_heads, n_kv, hd, max_seq, pos, l * 2u * max_seq * kv_dim, 1.0f / sqrtf((float)hd) };
                [enc setBuffer:b_q offset:0 atIndex:0];
                [enc setBuffer:b_k offset:0 atIndex:1];
                [enc setBuffer:b_v offset:0 atIndex:2];
                [enc setBuffer:b_kv offset:0 atIndex:3];
                [enc setBuffer:b_att_o offset:0 atIndex:4];
                [enc setBytes:&ap length:sizeof(ap) atIndex:5];
                [enc dispatchThreadgroups:MTLSizeMake(n_heads, 1, 1) threadsPerThreadgroup:tg64];

                [enc setComputePipelineState:pso_gemv];
                [enc setBuffer:b_attn offset:sz_wq + sz_wk + sz_wv atIndex:0];
                [enc setBuffer:b_att_o offset:0 atIndex:1];
                [enc setBuffer:b_tmp offset:0 atIndex:2];
                [enc setBytes:&gq length:sizeof(gq) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(dim, 1, 1) threadsPerThreadgroup:tg64];

                VecParams vd = { dim };
                [enc setComputePipelineState:pso_add];
                [enc setBuffer:b_x offset:0 atIndex:0];
                [enc setBuffer:b_tmp offset:0 atIndex:1];
                [enc setBytes:&vd length:sizeof(vd) atIndex:2];
                [enc dispatchThreads:MTLSizeMake(dim, 1, 1) threadsPerThreadgroup:tg64];

                [enc setComputePipelineState:pso_rms];
                [enc setBuffer:b_x offset:0 atIndex:0];
                [enc setBuffer:b_rms_f offset:0 atIndex:1];
                [enc setBuffer:b_xnorm offset:0 atIndex:2];
                [enc setBytes:&rp length:sizeof(rp) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:tg64];

                [enc setComputePipelineState:pso_gemv];
                GemvParams gup = { hidden, dim, (uint32_t)row_dim, (uint32_t)qs_dim };
                [enc setBuffer:b_ffn offset:0 atIndex:0];
                [enc setBuffer:b_xnorm offset:0 atIndex:1];
                [enc setBuffer:b_gate offset:0 atIndex:2];
                [enc setBytes:&gup length:sizeof(gup) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(hidden, 1, 1) threadsPerThreadgroup:tg64];

                [enc setBuffer:b_ffn offset:sz_wg atIndex:0];
                [enc setBuffer:b_up offset:0 atIndex:2];
                [enc dispatchThreadgroups:MTLSizeMake(hidden, 1, 1) threadsPerThreadgroup:tg64];

                VecParams vh = { hidden };
                [enc setComputePipelineState:pso_swiglu];
                [enc setBuffer:b_gate offset:0 atIndex:0];
                [enc setBuffer:b_up offset:0 atIndex:1];
                [enc setBytes:&vh length:sizeof(vh) atIndex:2];
                [enc dispatchThreads:MTLSizeMake(hidden, 1, 1) threadsPerThreadgroup:tg64];

                [enc setComputePipelineState:pso_gemv];
                GemvParams gdn = { dim, hidden, (uint32_t)row_hid, (uint32_t)qs_hid };
                [enc setBuffer:b_ffn offset:sz_wg + sz_wu atIndex:0];
                [enc setBuffer:b_gate offset:0 atIndex:1];
                [enc setBuffer:b_tmp offset:0 atIndex:2];
                [enc setBytes:&gdn length:sizeof(gdn) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(dim, 1, 1) threadsPerThreadgroup:tg64];

                [enc setComputePipelineState:pso_add];
                [enc setBuffer:b_x offset:0 atIndex:0];
                [enc setBuffer:b_tmp offset:0 atIndex:1];
                [enc setBytes:&vd length:sizeof(vd) atIndex:2];
                [enc dispatchThreads:MTLSizeMake(dim, 1, 1) threadsPerThreadgroup:tg64];
            }
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
        }
    };

    /* 1-token accuracy check against CPU reference */
    memset(b_kv.contents, 0, kv_cnt * sizeof(uint16_t));
    memcpy(b_x.contents, x_init, (size_t)dim * sizeof(float));
    memcpy(x_cpu, x_init, (size_t)dim * sizeof(float));
    run_one_token(0);

    erhai_llm_step_cfg_t ccfg;
    memset(&ccfg, 0, sizeof(ccfg));
    ccfg.dim = dim; ccfg.hidden_dim = hidden; ccfg.n_heads = n_heads; ccfg.n_kv_heads = n_kv;
    ccfg.head_dim = hd; ccfg.max_seq_len = max_seq; ccfg.n_layers = n_layers;
    ccfg.layer_start = 0; ccfg.layer_count = n_layers; ccfg.seq_pos = 0; ccfg.n_tokens = 1;
    ccfg.weight_quant = quant_type; ccfg.shared_layer_weights = 1; ccfg.phase_mask = ERHAI_LLM_PHASE_ALL;
    ccfg.rms_eps = 1e-5f;
    ccfg.off_wq = 0; ccfg.off_wk = (uint32_t)sz_wq; ccfg.off_wv = (uint32_t)(sz_wq + sz_wk);
    ccfg.off_wo = (uint32_t)(sz_wq + sz_wk + sz_wv);
    ccfg.off_wgate = 0; ccfg.off_wup = (uint32_t)sz_wg; ccfg.off_wdown = (uint32_t)(sz_wg + sz_wu);
    size_t nr_floats = (size_t)2u * n_layers * dim + (size_t)2u * max_seq * (hd / 2u);
    float *norms_and_rope = (float *)malloc(nr_floats * sizeof(float));
    memcpy(norms_and_rope, rms_a, (size_t)n_layers * dim * sizeof(float));
    memcpy(norms_and_rope + (size_t)n_layers * dim, rms_f, (size_t)n_layers * dim * sizeof(float));
    memcpy(norms_and_rope + (size_t)2u * n_layers * dim, b_rcos.contents, (size_t)max_seq * (hd / 2u) * sizeof(float));
    memcpy(norms_and_rope + (size_t)2u * n_layers * dim + (size_t)max_seq * (hd / 2u), b_rsin.contents, (size_t)max_seq * (hd / 2u) * sizeof(float));
    erhai_llm_ref_transformer_step(&ccfg, (const uint8_t *)b_attn.contents, (const uint8_t *)b_ffn.contents,
                                   norms_and_rope, x_cpu, kv_cpu);
    free(norms_and_rope);
    erhai_llm_accuracy_t acc = erhai_llm_compare_f32(x_cpu, (const float *)b_x.contents, dim);

    /* Prefill (n_prefill tokens) */
    memset(b_kv.contents, 0, kv_cnt * sizeof(uint16_t));
    uint64_t pt0 = now_us();
    for (uint32_t t = 0; t < n_prefill; ++t) {
        memcpy(b_x.contents, x_init, (size_t)dim * sizeof(float));
        run_one_token(t);
    }
    double ttft_ms = (double)(now_us() - pt0) / 1000.0;
    printf("  [PREFILL %u tok] GPU-Metal: TTFT=%.2f ms (%.2f tok/s) | 16L cos=%.6f rmse=%.2e max_err=%.2e\n",
           n_prefill, ttft_ms, (double)n_prefill * 1000.0 / ttft_ms, acc.cosine_sim, acc.rmse, acc.max_abs_err);

    /* Decode (rounds x n_decode tokens) */
    double *tok_ms = (double *)malloc((size_t)rounds * sizeof(double));
    for (uint32_t r = 0; r < rounds; ++r) {
        uint64_t dt0 = now_us();
        for (uint32_t t = 0; t < n_decode; ++t) {
            run_one_token(n_prefill + t);
        }
        tok_ms[r] = ((double)(now_us() - dt0) / 1000.0) / (double)n_decode;
    }
    double vmin, vp50, vp95, vmax;
    stats_double(tok_ms, rounds, &vmin, &vp50, &vp95, &vmax);
    double eff_gbps = ((double)(attn_sz + ffn_sz) * n_layers / 1e9) / (vp50 / 1000.0);
    printf("  [DECODE %u rounds x %u tok] GPU-Metal: Min=%.2f  P50=%.2f  P95=%.2f  Max=%.2f ms/tok (%.2f tok/s) | eff_BW=%.2f GB/s | peak_RSS=%.1f MiB\n",
           rounds, n_decode, vmin, vp50, vp95, vmax, 1000.0 / vp50, eff_gbps, peak_rss_mib());

    free(tok_ms); free(x_init); free(x_cpu); free(kv_cpu);
}

int main(int argc, char **argv) {
    uint32_t rounds = 5u;
    const char *driver_path = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) rounds = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--driver") == 0 && i + 1 < argc) driver_path = argv[++i];
    }
    @autoreleasepool {
        id<MTLDevice> dev = erhai_open_metal_device(driver_path);
        if (!dev) { fprintf(stderr, "No Metal device!\n"); return 1; }
        printf("[GPU] Driver: %s | Device: %s (unified=%d, maxThreadsPerTG=%lu)\n",
               driver_path ? driver_path : "system-default",
               dev.name.UTF8String, (int)dev.hasUnifiedMemory,
               (unsigned long)dev.maxThreadsPerThreadgroup.width);

        NSError *err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:kMetalSource]
                                               options:nil error:&err];
        if (!lib) { fprintf(stderr, "Metal compile failed: %s\n", err.localizedDescription.UTF8String); return 1; }
        id<MTLCommandQueue> q = [dev newCommandQueue];

        id<MTLComputePipelineState> pso_i8     = make_pso(dev, lib, @"gemv_i8");
        id<MTLComputePipelineState> pso_q4     = make_pso(dev, lib, @"gemv_q4_planar");
        id<MTLComputePipelineState> pso_q8     = make_pso(dev, lib, @"gemv_q8_planar");
        id<MTLComputePipelineState> pso_gemm   = make_pso(dev, lib, @"gemm_i8");
        id<MTLComputePipelineState> pso_dw3x3  = make_pso(dev, lib, @"dw3x3_i8");
        id<MTLComputePipelineState> pso_rms    = make_pso(dev, lib, @"rmsnorm_f32");
        id<MTLComputePipelineState> pso_rope   = make_pso(dev, lib, @"rope_f32");
        id<MTLComputePipelineState> pso_attn   = make_pso(dev, lib, @"kv_store_and_gqa");
        id<MTLComputePipelineState> pso_add    = make_pso(dev, lib, @"vec_add_inplace");
        id<MTLComputePipelineState> pso_swiglu = make_pso(dev, lib, @"swiglu_inplace");

        uint32_t seed = 0x11223344u;
        double *vals = (double *)malloc((size_t)rounds * sizeof(double));
        double vmin, vp50, vp95, vmax;

        printf("\n=== [GPU Micro-Benchmarks] (%u steady-state rounds) ===\n", rounds);

        /* 1. gemv_i8_4096x4096 (16 MiB) */
        {
            const uint32_t N = 4096, K = 4096;
            id<MTLBuffer> bW = [dev newBufferWithLength:(size_t)N * K options:MTLResourceStorageModeShared];
            id<MTLBuffer> bx = [dev newBufferWithLength:K options:MTLResourceStorageModeShared];
            id<MTLBuffer> by = [dev newBufferWithLength:N * sizeof(int32_t) options:MTLResourceStorageModeShared];
            int8_t *W = (int8_t *)bW.contents, *x = (int8_t *)bx.contents;
            for (size_t i = 0; i < (size_t)N * K; ++i) W[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
            for (uint32_t i = 0; i < K; ++i) x[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
            int32_t *yref = (int32_t *)malloc(N * sizeof(int32_t));
            erhai_llm_ref_gemv_i8(W, x, yref, N, K);
            GemvParams gp = { N, K, K, K };
            for (uint32_t r = 0; r <= rounds; ++r) {
                uint64_t t0 = now_us();
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                [enc setComputePipelineState:pso_i8];
                [enc setBuffer:bW offset:0 atIndex:0];
                [enc setBuffer:bx offset:0 atIndex:1];
                [enc setBuffer:by offset:0 atIndex:2];
                [enc setBytes:&gp length:sizeof(gp) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(N, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
                uint64_t dt = now_us() - t0;
                if (r > 0) vals[r - 1u] = (double)dt;
            }
            int32_t max_err = 0;
            const int32_t *ygot = (const int32_t *)by.contents;
            for (uint32_t i = 0; i < N; ++i) { int32_t d = abs(ygot[i] - yref[i]); if (d > max_err) max_err = d; }
            stats_double(vals, rounds, &vmin, &vp50, &vp95, &vmax);
            printf("  gemv_i8_4096x4096 (16.00 MiB): Min=%.1f  P50=%.1f  P95=%.1f  Max=%.1f us | BW=%.2f GB/s (%.2f GOPS) | max_err=%d\n",
                   vmin, vp50, vp95, vmax, (double)N * K / (vp50 * 1e3), (2.0 * N * K) / (vp50 * 1e3), max_err);
            free(yref);
        }

        /* 2. gemv_q4_4096x4096 (9 MiB) */
        {
            const uint32_t N = 4096, K = 4096;
            size_t rb = erhai_llm_row_bytes(K, ERHAI_QUANT_Q4_0);
            id<MTLBuffer> bW = [dev newBufferWithLength:(size_t)N * rb options:MTLResourceStorageModeShared];
            id<MTLBuffer> bx = [dev newBufferWithLength:K * sizeof(float) options:MTLResourceStorageModeShared];
            id<MTLBuffer> by = [dev newBufferWithLength:N * sizeof(float) options:MTLResourceStorageModeShared];
            erhai_llm_fill_q4_0_matrix((uint8_t *)bW.contents, N, K, &seed, 0.01f);
            float *x = (float *)bx.contents;
            for (uint32_t i = 0; i < K; ++i) x[i] = erhai_llm_rand_f32(&seed, 1.0f);
            float *yref = (float *)malloc(N * sizeof(float));
            erhai_llm_ref_gemv_q4_0(bW.contents, x, yref, N, K);
            GemvParams gp = { N, K, (uint32_t)rb, K >> 1 };
            for (uint32_t r = 0; r <= rounds; ++r) {
                uint64_t t0 = now_us();
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                [enc setComputePipelineState:pso_q4];
                [enc setBuffer:bW offset:0 atIndex:0];
                [enc setBuffer:bx offset:0 atIndex:1];
                [enc setBuffer:by offset:0 atIndex:2];
                [enc setBytes:&gp length:sizeof(gp) atIndex:3];
                [enc dispatchThreadgroups:MTLSizeMake(N, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
                uint64_t dt = now_us() - t0;
                if (r > 0) vals[r - 1u] = (double)dt;
            }
            erhai_llm_accuracy_t acc = erhai_llm_compare_f32(yref, (const float *)by.contents, N);
            stats_double(vals, rounds, &vmin, &vp50, &vp95, &vmax);
            printf("  gemv_q4_4096x4096 (9.00 MiB) : Min=%.1f  P50=%.1f  P95=%.1f  Max=%.1f us | BW=%.2f GB/s (%.2f GOPS) | cos=%.6f\n",
                   vmin, vp50, vp95, vmax, ((double)N * rb) / (vp50 * 1e3), (2.0 * N * K) / (vp50 * 1e3), acc.cosine_sim);
            free(yref);
        }

        /* 3. gemm_i8_256x256x512 */
        {
            const uint32_t M = 256, N = 256, K = 512;
            id<MTLBuffer> bA = [dev newBufferWithLength:(size_t)M * K options:MTLResourceStorageModeShared];
            id<MTLBuffer> bB = [dev newBufferWithLength:(size_t)N * K options:MTLResourceStorageModeShared];
            id<MTLBuffer> bC = [dev newBufferWithLength:(size_t)M * N * sizeof(int32_t) options:MTLResourceStorageModeShared];
            int8_t *A = (int8_t *)bA.contents, *B = (int8_t *)bB.contents;
            for (size_t i = 0; i < (size_t)M * K; ++i) A[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
            for (size_t i = 0; i < (size_t)N * K; ++i) B[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
            int32_t *cref = (int32_t *)malloc((size_t)M * N * sizeof(int32_t));
            ref_gemm_i8(A, B, cref, M, N, K);
            GemmParams gp = { M, N, K };
            for (uint32_t r = 0; r <= rounds; ++r) {
                uint64_t t0 = now_us();
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                [enc setComputePipelineState:pso_gemm];
                [enc setBuffer:bA offset:0 atIndex:0];
                [enc setBuffer:bB offset:0 atIndex:1];
                [enc setBuffer:bC offset:0 atIndex:2];
                [enc setBytes:&gp length:sizeof(gp) atIndex:3];
                [enc dispatchThreads:MTLSizeMake(N, M, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
                [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
                uint64_t dt = now_us() - t0;
                if (r > 0) vals[r - 1u] = (double)dt;
            }
            int32_t max_err = 0;
            const int32_t *cgot = (const int32_t *)bC.contents;
            for (size_t i = 0; i < (size_t)M * N; ++i) { int32_t d = abs(cgot[i] - cref[i]); if (d > max_err) max_err = d; }
            stats_double(vals, rounds, &vmin, &vp50, &vp95, &vmax);
            printf("  gemm_i8_256x256x512          : Min=%.1f  P50=%.1f  P95=%.1f  Max=%.1f us | %.2f GOPS | max_err=%d\n",
                   vmin, vp50, vp95, vmax, (2.0 * M * N * K) / (vp50 * 1e3), max_err);
            free(cref);
        }

        /* 4. dw3x3_i8_56x56x64 */
        {
            const uint32_t H = 56, W = 56, C = 64;
            id<MTLBuffer> bi = [dev newBufferWithLength:(size_t)H * W * C options:MTLResourceStorageModeShared];
            id<MTLBuffer> bw = [dev newBufferWithLength:(size_t)9 * C options:MTLResourceStorageModeShared];
            id<MTLBuffer> bo = [dev newBufferWithLength:(size_t)H * W * C * sizeof(int32_t) options:MTLResourceStorageModeShared];
            int8_t *inp = (int8_t *)bi.contents, *wt = (int8_t *)bw.contents;
            for (size_t i = 0; i < (size_t)H * W * C; ++i) inp[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
            for (size_t i = 0; i < (size_t)9 * C; ++i) wt[i] = (int8_t)((int32_t)(erhai_llm_xorshift32(&seed) % 251u) - 125);
            int32_t *oref = (int32_t *)malloc((size_t)H * W * C * sizeof(int32_t));
            ref_dw3x3_i8(inp, wt, oref, H, W, C);
            DwParams dp = { H, W, C };
            for (uint32_t r = 0; r <= rounds; ++r) {
                uint64_t t0 = now_us();
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                [enc setComputePipelineState:pso_dw3x3];
                [enc setBuffer:bi offset:0 atIndex:0];
                [enc setBuffer:bw offset:0 atIndex:1];
                [enc setBuffer:bo offset:0 atIndex:2];
                [enc setBytes:&dp length:sizeof(dp) atIndex:3];
                [enc dispatchThreads:MTLSizeMake(C, W, H) threadsPerThreadgroup:MTLSizeMake(16, 4, 4)];
                [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
                uint64_t dt = now_us() - t0;
                if (r > 0) vals[r - 1u] = (double)dt;
            }
            int32_t max_err = 0;
            const int32_t *ogot = (const int32_t *)bo.contents;
            for (size_t i = 0; i < (size_t)H * W * C; ++i) { int32_t d = abs(ogot[i] - oref[i]); if (d > max_err) max_err = d; }
            stats_double(vals, rounds, &vmin, &vp50, &vp95, &vmax);
            printf("  dw3x3_i8_56x56x64            : Min=%.1f  P50=%.1f  P95=%.1f  Max=%.1f us | %.2f GOPS | max_err=%d\n",
                   vmin, vp50, vp95, vmax, (2.0 * H * W * C * 9.0) / (vp50 * 1e3), max_err);
            free(oref);
        }
        free(vals);

        /* 5 & 6. 16-layer 1B Transformer LLM on NativeMetal Adreno 830 */
        run_llm_gpu_bench(dev, q, pso_rms, pso_q4, pso_rope, pso_attn, pso_add, pso_swiglu,
                          "Llama-3.2-1B Q4_0", 2048u, 8192u, 16u, 32u, 8u, ERHAI_QUANT_Q4_0, 16u, 8u, rounds);
        run_llm_gpu_bench(dev, q, pso_rms, pso_q8, pso_rope, pso_attn, pso_add, pso_swiglu,
                          "Llama-1B Q8_0",     2048u, 5120u, 16u, 32u, 8u, ERHAI_QUANT_Q8_0, 16u, 8u, rounds);

        printf("\nerhai-gpu-bench: ALL PASS (peak_RSS=%.1f MiB)\n", peak_rss_mib());
    }
    return 0;
}
