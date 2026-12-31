// SPDX-License-Identifier: MIT
// Custom GPU & Memory & Blur Pipeline Microbenchmark for X1E Adreno Metal / M1 Max Reference
// Compiles on macOS arm64/arm64e:
//   clang++ -O2 -std=c++17 -fobjc-arc -framework Foundation -framework Metal -framework OpenCL gpu_microbench.mm -o gpu_microbench

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <OpenCL/opencl.h>
#import <objc/message.h>
#include <mach/mach_time.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

static double now_ms() {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (double)mach_absolute_time() * (double)tb.numer / (double)tb.denom / 1e6;
}

static NSString *kMetalSource = @R"(
#include <metal_stdlib>
using namespace metal;

kernel void bw_scalar(device const float* src [[buffer(0)]],
                      device float* dst [[buffer(1)]],
                      uint gid [[thread_position_in_grid]]) {
    dst[gid] = src[gid] * 1.0001f + 0.5f;
}

kernel void bw_vec4(device const float4* src [[buffer(0)]],
                    device float4* dst [[buffer(1)]],
                    uint gid [[thread_position_in_grid]]) {
    dst[gid] = src[gid] * 1.0001f + 0.5f;
}

kernel void alu_fp32_fma(device float* dst [[buffer(0)]],
                         constant uint& iters [[buffer(1)]],
                         uint gid [[thread_position_in_grid]]) {
    float a = 1.0000001f + float(gid & 255) * 1e-9f;
    float b = 1e-7f;
    float x0 = 0.5f + float(gid & 255) * 1e-5f, x1 = 0.6f, x2 = 0.7f, x3 = 0.8f;
    float x4 = 0.9f, x5 = 1.0f, x6 = 1.1f, x7 = 1.2f;
    for (uint i = 0; i < iters; i++) {
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
    }
    dst[gid] = x0 + x1 + x2 + x3 + x4 + x5 + x6 + x7;
}

kernel void alu_fp16_fma(device half* dst [[buffer(0)]],
                         constant uint& iters [[buffer(1)]],
                         uint gid [[thread_position_in_grid]]) {
    half a = 1.0005h, b = 0.0001h;
    half g = half(gid & 15) * 0.001h;
    half x0 = 0.5h + g, x1 = 0.6h + g, x2 = 0.7h + g, x3 = 0.8h + g;
    half x4 = 0.9h + g, x5 = 1.0h + g, x6 = 1.1h + g, x7 = 1.2h + g;
    for (uint i = 0; i < iters; i++) {
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
        x0 = fma(x0, a, b); x1 = fma(x1, a, b); x2 = fma(x2, a, b); x3 = fma(x3, a, b);
        x4 = fma(x4, a, b); x5 = fma(x5, a, b); x6 = fma(x6, a, b); x7 = fma(x7, a, b);
    }
    dst[gid] = x0 + x1 + x2 + x3 + x4 + x5 + x6 + x7;
}

kernel void small_noop(device uint* buf [[buffer(0)]],
                       uint gid [[thread_position_in_grid]]) {
    if (gid < 64) buf[gid] = buf[gid] + 1u;
}

// 16x16 tiled SGEMM (C = A * B) to test threadgroup memory + ALU + barrier efficiency
kernel void gemm_tiled(device const float* A [[buffer(0)]],
                       device const float* B [[buffer(1)]],
                       device float* C [[buffer(2)]],
                       constant uint& N [[buffer(3)]],
                       uint2 tid [[thread_position_in_threadgroup]],
                       uint2 gid [[thread_position_in_grid]]) {
    threadgroup float As[16][16];
    threadgroup float Bs[16][16];
    float acc = 0.0f;
    uint tiles = N / 16u;
    for (uint t = 0; t < tiles; t++) {
        As[tid.y][tid.x] = A[gid.y * N + (t * 16u + tid.x)];
        Bs[tid.y][tid.x] = B[(t * 16u + tid.y) * N + gid.x];
        threadgroup_barrier(mem_flags::mem_threadgroup);
        for (uint k = 0; k < 16u; k++) {
            acc = fma(As[tid.y][k], Bs[k][tid.x], acc);
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
    C[gid.y * N + gid.x] = acc;
}

// 9-tap separable blur fragment shader to simulate Liquid Glass / Safari backdrop blur
struct VSOut {
    float4 pos [[position]];
    float2 uv;
};

vertex VSOut fs_quad_vs(uint vid [[vertex_id]]) {
    float2 pos[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    float2 uv[3]  = { float2(0.0, 0.0),   float2(2.0, 0.0),  float2(0.0, 2.0) };
    VSOut o;
    o.pos = float4(pos[vid], 0.0, 1.0);
    o.uv = uv[vid];
    return o;
}

fragment half4 blur_fs(VSOut in [[stage_in]],
                       texture2d<half> src [[texture(0)]],
                       constant float2& stepUV [[buffer(0)]]) {
    constexpr sampler s(filter::linear, address::clamp_to_edge);
    const half w[5] = { 0.227027h, 0.1945946h, 0.1216216h, 0.054054h, 0.016216h };
    half4 acc = src.sample(s, in.uv) * w[0];
    for (int i = 1; i < 5; i++) {
        float2 off = stepUV * float(i);
        acc += src.sample(s, in.uv + off) * w[i];
        acc += src.sample(s, in.uv - off) * w[i];
    }
    return acc;
}
)";

static id<MTLComputePipelineState> makePSO(id<MTLDevice> dev, id<MTLLibrary> lib, NSString *name) {
    NSError *err = nil;
    id<MTLFunction> fn = [lib newFunctionWithName:name];
    if (!fn) { fprintf(stderr, "Missing fn %s\n", name.UTF8String); exit(1); }
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:fn error:&err];
    if (!pso) { fprintf(stderr, "PSO %s failed: %s\n", name.UTF8String, err.localizedDescription.UTF8String); exit(1); }
    return pso;
}

static void printTelemetry(id<MTLDevice> dev, const char *label) {
    SEL sel = NSSelectorFromString(@"nmTelemetrySnapshot");
    if ([dev respondsToSelector:sel]) {
        NSDictionary *snap = ((id (*)(id, SEL))objc_msgSend)(dev, sel);
        printf("  [Telemetry %s] gmem_pass=%llu sysmem_pass=%llu ubwc_pass=%llu gmem_fused=%llu cache_clean=%llu(%lluB) inline_sub=%llu queued_sub=%llu\n",
               label,
               [snap[@"gmem_pass_count"] unsignedLongLongValue],
               [snap[@"sysmem_pass_count"] unsignedLongLongValue],
               [snap[@"ubwc_pass_count"] unsignedLongLongValue],
               [snap[@"gmem_fused_pass_count"] unsignedLongLongValue],
               [snap[@"cache_clean_calls"] unsignedLongLongValue],
               [snap[@"cache_clean_bytes"] unsignedLongLongValue],
               [snap[@"inline_submit_count"] unsignedLongLongValue],
               [snap[@"queued_submit_count"] unsignedLongLongValue]);
    }
}

static void resetTelemetry(id<MTLDevice> dev) {
    SEL sel = NSSelectorFromString(@"nmResetTelemetry");
    if ([dev respondsToSelector:sel]) {
        ((void (*)(id, SEL))objc_msgSend)(dev, sel);
    }
}

static void runOpenCLInfo() {
    cl_uint numPlatforms = 0;
    if (clGetPlatformIDs(0, nullptr, &numPlatforms) != CL_SUCCESS || numPlatforms == 0) {
        printf("OPENCL: none\n");
        return;
    }
    std::vector<cl_platform_id> plats(numPlatforms);
    clGetPlatformIDs(numPlatforms, plats.data(), nullptr);
    for (cl_uint p = 0; p < numPlatforms; p++) {
        cl_uint numDevs = 0;
        if (clGetDeviceIDs(plats[p], CL_DEVICE_TYPE_GPU, 0, nullptr, &numDevs) != CL_SUCCESS || numDevs == 0) continue;
        std::vector<cl_device_id> devs(numDevs);
        clGetDeviceIDs(plats[p], CL_DEVICE_TYPE_GPU, numDevs, devs.data(), nullptr);
        for (cl_uint d = 0; d < numDevs; d++) {
            char name[256] = {};
            cl_uint cu = 0, freq = 0;
            cl_ulong gmem = 0, maxAlloc = 0, lmem = 0;
            size_t maxWg = 0;
            clGetDeviceInfo(devs[d], CL_DEVICE_NAME, sizeof(name), name, nullptr);
            clGetDeviceInfo(devs[d], CL_DEVICE_MAX_COMPUTE_UNITS, sizeof(cu), &cu, nullptr);
            clGetDeviceInfo(devs[d], CL_DEVICE_MAX_CLOCK_FREQUENCY, sizeof(freq), &freq, nullptr);
            clGetDeviceInfo(devs[d], CL_DEVICE_GLOBAL_MEM_SIZE, sizeof(gmem), &gmem, nullptr);
            clGetDeviceInfo(devs[d], CL_DEVICE_MAX_MEM_ALLOC_SIZE, sizeof(maxAlloc), &maxAlloc, nullptr);
            clGetDeviceInfo(devs[d], CL_DEVICE_LOCAL_MEM_SIZE, sizeof(lmem), &lmem, nullptr);
            clGetDeviceInfo(devs[d], CL_DEVICE_MAX_WORK_GROUP_SIZE, sizeof(maxWg), &maxWg, nullptr);
            printf("OPENCL_GPU: name=\"%s\" CU=%u freq=%uMHz globalMem=%.2fGiB maxAlloc=%.2fGiB localMem=%lluKiB maxWG=%zu\n",
                   name, cu, freq, (double)gmem / (1024.0*1024.0*1024.0),
                   (double)maxAlloc / (1024.0*1024.0*1024.0), (unsigned long long)(lmem / 1024ULL), maxWg);
        }
    }
}

int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { fprintf(stderr, "No Metal device\n"); return 1; }
        printf("METAL_DEVICE: name=\"%s\" maxWS=%.2fGiB maxBuf=%.2fMiB tgMem=%zuKiB unified=%d\n",
               dev.name.UTF8String,
               (double)dev.recommendedMaxWorkingSetSize / (1024.0*1024.0*1024.0),
               (double)dev.maxBufferLength / (1024.0*1024.0),
               dev.maxThreadgroupMemoryLength / 1024,
               dev.hasUnifiedMemory ? 1 : 0);
        runOpenCLInfo();

        NSError *err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:kMetalSource options:nil error:&err];
        if (!lib) { fprintf(stderr, "Compile failed: %s\n", err.localizedDescription.UTF8String); return 1; }
        id<MTLCommandQueue> q = [dev newCommandQueue];

        auto psoBwScalar = makePSO(dev, lib, @"bw_scalar");
        auto psoBwVec4   = makePSO(dev, lib, @"bw_vec4");
        auto psoFp32     = makePSO(dev, lib, @"alu_fp32_fma");
        auto psoFp16     = makePSO(dev, lib, @"alu_fp16_fma");
        auto psoNoop     = makePSO(dev, lib, @"small_noop");
        auto psoGemm     = makePSO(dev, lib, @"gemm_tiled");
        printf("PSO_WIDTHS: bw_scalar=(tew=%zu,max=%zu) bw_vec4=(tew=%zu,max=%zu) fp32=(tew=%zu,max=%zu) gemm=(tew=%zu,max=%zu)\n",
               psoBwScalar.threadExecutionWidth, psoBwScalar.maxTotalThreadsPerThreadgroup,
               psoBwVec4.threadExecutionWidth, psoBwVec4.maxTotalThreadsPerThreadgroup,
               psoFp32.threadExecutionWidth, psoFp32.maxTotalThreadsPerThreadgroup,
               psoGemm.threadExecutionWidth, psoGemm.maxTotalThreadsPerThreadgroup);

        // 1. Memory Bandwidth (64 MiB src + 64 MiB dst = 128 MiB traffic per pass)
        {
            const size_t bytes = 64ULL * 1024ULL * 1024ULL;
            id<MTLBuffer> src = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
            id<MTLBuffer> dst = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
            memset(src.contents, 0x3f, bytes);

            auto benchBW = [&](id<MTLComputePipelineState> pso, size_t elems, const char *tag) {
                const int iters = 16;
                // warmup
                id<MTLCommandBuffer> w = [q commandBuffer];
                id<MTLComputeCommandEncoder> e = [w computeCommandEncoder];
                [e setComputePipelineState:pso];
                [e setBuffer:src offset:0 atIndex:0];
                [e setBuffer:dst offset:0 atIndex:1];
                [e dispatchThreads:MTLSizeMake(elems, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
                [e endEncoding];
                [w commit]; [w waitUntilCompleted];

                double t0 = now_ms();
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                [enc setComputePipelineState:pso];
                for (int i = 0; i < iters; i++) {
                    [enc setBuffer:src offset:0 atIndex:0];
                    [enc setBuffer:dst offset:0 atIndex:1];
                    [enc dispatchThreads:MTLSizeMake(elems, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
                }
                [enc endEncoding];
                [cb commit]; [cb waitUntilCompleted];
                double dt = now_ms() - t0;
                double gb = (double)bytes * 2.0 * iters / 1e9;
                printf("BENCH_%s: %.2f GB/s (%.2f ms for %d x 128MB)\n", tag, gb / (dt / 1000.0), dt, iters);
            };
            benchBW(psoBwScalar, bytes / 4, "BW_SCALAR");
            benchBW(psoBwVec4,   bytes / 16, "BW_VEC4");
        }

        // 2. FP32 & FP16 ALU Throughput
        {
            const uint32_t elems = 262144; // 256K threads
            const uint32_t iters = 1024;
            id<MTLBuffer> dst32 = [dev newBufferWithLength:elems * 4 options:MTLResourceStorageModeShared];
            id<MTLBuffer> dst16 = [dev newBufferWithLength:elems * 2 options:MTLResourceStorageModeShared];

            auto benchALU = [&](id<MTLComputePipelineState> pso, id<MTLBuffer> dst, const char *tag) {
                id<MTLCommandBuffer> w = [q commandBuffer];
                id<MTLComputeCommandEncoder> e = [w computeCommandEncoder];
                [e setComputePipelineState:pso];
                [e setBuffer:dst offset:0 atIndex:0];
                [e setBytes:&iters length:4 atIndex:1];
                [e dispatchThreads:MTLSizeMake(elems, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
                [e endEncoding]; [w commit]; [w waitUntilCompleted];

                const int reps = 8;
                double t0 = now_ms();
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                [enc setComputePipelineState:pso];
                [enc setBuffer:dst offset:0 atIndex:0];
                [enc setBytes:&iters length:4 atIndex:1];
                for (int r = 0; r < reps; r++) {
                    [enc dispatchThreads:MTLSizeMake(elems, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
                }
                [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
                double dt = now_ms() - t0;
                // 8 fma * 8 unroll * 2 flops = 128 flops/iter/thread
                double tflops = (double)elems * (double)iters * 128.0 * reps / 1e12 / (dt / 1000.0);
                printf("BENCH_%s: %.3f TFLOPS (%.2f ms)\n", tag, tflops, dt);
            };
            benchALU(psoFp32, dst32, "ALU_FP32");
            benchALU(psoFp16, dst16, "ALU_FP16");
        }

        // 3. Small Compute Dispatch Overhead (batched same-buffer RAW vs independent buffers vs per-CB submit)
        {
            const int N = 500;
            id<MTLBuffer> bSame = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];
            id<MTLBuffer> bIndep[8];
            for (int i = 0; i < 8; i++) bIndep[i] = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];

            // 3a. Same buffer (triggers hazard barrier between every dispatch)
            double t0 = now_ms();
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:psoNoop];
            [enc setBuffer:bSame offset:0 atIndex:0];
            for (int i = 0; i < N; i++) {
                [enc dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            }
            [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
            double dtSame = now_ms() - t0;
            printf("BENCH_DISPATCH_RAW_500: %.2f ms (%.2f us/dispatch)\n", dtSame, dtSame * 1000.0 / N);

            // 3b. Independent buffers (no RAW dependency across consecutive 8 dispatches)
            t0 = now_ms();
            cb = [q commandBuffer];
            enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:psoNoop];
            for (int i = 0; i < N; i++) {
                [enc setBuffer:bIndep[i & 7] offset:0 atIndex:0];
                [enc dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            }
            [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
            double dtIndep = now_ms() - t0;
            printf("BENCH_DISPATCH_INDEP_500: %.2f ms (%.2f us/dispatch)\n", dtIndep, dtIndep * 1000.0 / N);

            // 3c. Separate CommandBuffers (100 submits)
            const int M = 100;
            t0 = now_ms();
            for (int i = 0; i < M; i++) {
                id<MTLCommandBuffer> c = [q commandBuffer];
                id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
                [e setComputePipelineState:psoNoop];
                [e setBuffer:bSame offset:0 atIndex:0];
                [e dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                [e endEncoding];
                [c commit];
                [c waitUntilCompleted];
            }
            double dtSub = now_ms() - t0;
            printf("BENCH_SUBMIT_SYNC_100: %.2f ms (%.2f us/submit)\n", dtSub, dtSub * 1000.0 / M);
        }

        // 4. Tiled SGEMM 1024x1024 (tests threadgroup shared mem + barrier + ALU)
        {
            const uint32_t N = 1024;
            id<MTLBuffer> A = [dev newBufferWithLength:N*N*4 options:MTLResourceStorageModeShared];
            id<MTLBuffer> B = [dev newBufferWithLength:N*N*4 options:MTLResourceStorageModeShared];
            id<MTLBuffer> C = [dev newBufferWithLength:N*N*4 options:MTLResourceStorageModeShared];
            float *ap = (float*)A.contents, *bp = (float*)B.contents;
            for (uint32_t i = 0; i < N*N; i++) { ap[i] = (float)(i & 7) * 0.1f; bp[i] = (float)((i+3) & 7) * 0.1f; }

            id<MTLCommandBuffer> w = [q commandBuffer];
            id<MTLComputeCommandEncoder> e = [w computeCommandEncoder];
            [e setComputePipelineState:psoGemm];
            [e setBuffer:A offset:0 atIndex:0];
            [e setBuffer:B offset:0 atIndex:1];
            [e setBuffer:C offset:0 atIndex:2];
            [e setBytes:&N length:4 atIndex:3];
            [e dispatchThreadgroups:MTLSizeMake(N/16, N/16, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            [e endEncoding]; [w commit]; [w waitUntilCompleted];

            const int reps = 10;
            double t0 = now_ms();
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:psoGemm];
            [enc setBuffer:A offset:0 atIndex:0];
            [enc setBuffer:B offset:0 atIndex:1];
            [enc setBuffer:C offset:0 atIndex:2];
            [enc setBytes:&N length:4 atIndex:3];
            for (int r = 0; r < reps; r++) {
                [enc dispatchThreadgroups:MTLSizeMake(N/16, N/16, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
            }
            [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
            double dt = now_ms() - t0;
            double gflops = 2.0 * (double)N * N * N * reps / 1e9 / (dt / 1000.0);
            printf("BENCH_SGEMM_1024: %.2f GFLOPS (%.2f ms for %d reps, C[0]=%.2f)\n",
                   gflops, dt, reps, ((float*)C.contents)[0]);
        }

        // 5. 3K Liquid Glass 6-pass Blur Chain (2944x1840 -> 1472x920 -> 736x460 -> H/V blur -> upsample to 2944x1840)
        {
            MTLRenderPipelineDescriptor *rpd = [MTLRenderPipelineDescriptor new];
            rpd.vertexFunction = [lib newFunctionWithName:@"fs_quad_vs"];
            rpd.fragmentFunction = [lib newFunctionWithName:@"blur_fs"];
            rpd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            id<MTLRenderPipelineState> rpso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
            if (!rpso) { fprintf(stderr, "RenderPSO failed: %s\n", err.localizedDescription.UTF8String); return 1; }

            auto makeTex = [&](NSUInteger w, NSUInteger h, MTLStorageMode sm) {
                MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                              width:w height:h mipmapped:NO];
                td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
                td.storageMode = sm;
                return [dev newTextureWithDescriptor:td];
            };
            id<MTLTexture> tFullA = makeTex(2944, 1840, MTLStorageModePrivate);
            id<MTLTexture> tFullB = makeTex(2944, 1840, MTLStorageModePrivate);
            id<MTLTexture> tHalfA = makeTex(1472, 920,  MTLStorageModePrivate);
            id<MTLTexture> tHalfB = makeTex(1472, 920,  MTLStorageModePrivate);
            id<MTLTexture> tQuarA = makeTex(736,  460,  MTLStorageModePrivate);
            id<MTLTexture> tQuarB = makeTex(736,  460,  MTLStorageModePrivate);

            auto runBlurFrame = [&]() {
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLTexture> srcs[6] = { tFullA, tHalfA, tQuarA, tQuarB, tQuarA, tHalfB };
                id<MTLTexture> dsts[6] = { tHalfA, tQuarA, tQuarB, tQuarA, tHalfB, tFullB };
                float sx[6] = { 1.f/2944, 1.f/1472, 1.f/736, 0,        1.f/736, 1.f/1472 };
                float sy[6] = { 0,        1.f/920,  0,       1.f/460,  1.f/460, 0 };
                for (int p = 0; p < 6; p++) {
                    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                    rp.colorAttachments[0].texture = dsts[p];
                    rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
                    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                    id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
                    [re setRenderPipelineState:rpso];
                    [re setFragmentTexture:srcs[p] atIndex:0];
                    float step[2] = { sx[p], sy[p] };
                    [re setFragmentBytes:step length:8 atIndex:0];
                    [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                    [re endEncoding];
                }
                [cb commit];
                [cb waitUntilCompleted];
            };

            runBlurFrame(); // warmup
            resetTelemetry(dev);
            const int frames = 30;
            std::vector<double> times;
            times.reserve(frames);
            for (int f = 0; f < frames; f++) {
                double t0 = now_ms();
                runBlurFrame();
                times.push_back(now_ms() - t0);
            }
            std::sort(times.begin(), times.end());
            double sum = 0; for (double v : times) sum += v;
            printf("BENCH_BLUR3K_6PASS: avg=%.2f ms p50=%.2f ms p95=%.2f ms max=%.2f ms (eq %.1f FPS)\n",
                   sum / frames, times[frames/2], times[(int)(frames*0.95)], times.back(), 1000.0 / (sum / frames));
            printTelemetry(dev, "BLUR3K_6PASS");
        }
    }
    return 0;
}
