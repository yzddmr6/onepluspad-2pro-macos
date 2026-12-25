// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "../Gpu.h"

#include <climits>
#include <cmath>
#include <functional>
#include <map>

namespace {

void needSimdgroups() {
    if (![device supportsFamily:MTLGPUFamilyMac2] && ![device supportsFamily:MTLGPUFamilyApple7]) refused(@"neither Mac2 nor Apple7");
}

// What a thread says of itself, then what each function gave it.
constexpr size_t places = 6;
NSString *const everyFunction = @R"metal(
kernel void run(device float *all [[buffer(0)]], constant uint &results [[buffer(1)]], uint3 at [[thread_position_in_grid]],
                uint3 grid [[threads_per_grid]], uint3 group [[threadgroup_position_in_grid]], uint3 groups [[threadgroups_per_grid]], uint simd [[simdgroup_index_in_threadgroup]],
                uint lane [[thread_index_in_simdgroup]], uint simds [[simdgroups_per_threadgroup]],
                uint most [[dispatch_simdgroups_per_threadgroup]], uint width [[threads_per_simdgroup]]) {
    uint index = at.y * grid.x + at.x;
    device float *mine = all + index * results;
    TYPE value = TYPE(index * 5 % 7 + 1), factor = TYPE(index % 8 == 3 ? 2 : 1), other = TYPE(value + TYPE(20));
    bool odd = index * 5 % 7 % 2 == 0;
    *mine++ = float(group.y * groups.x + group.x);
    *mine++ = simd;
    *mine++ = lane;
    *mine++ = simds;
    *mine++ = most;
    *mine++ = width;
#define SAY(result) *mine++ = float(result);
#define VOTES(vote) SAY(uint(simd_vote::vote_t(vote)) & 0xffff) SAY(uint(simd_vote::vote_t(vote)) >> 16)
    SAY(simd_sum(value)) SAY(simd_product(factor)) SAY(simd_min(value)) SAY(simd_max(value))
    SAY(simd_and(uint(value))) SAY(simd_or(uint(value))) SAY(simd_xor(uint(value)))
    SAY(simd_prefix_exclusive_sum(value)) SAY(simd_prefix_inclusive_sum(value))
    SAY(simd_prefix_exclusive_product(factor)) SAY(simd_prefix_inclusive_product(factor))
    SAY(simd_broadcast_first(value)) SAY(simd_broadcast(value, ushort(2))) SAY(simd_is_first()) SAY(simd_any(value == TYPE(7))) SAY(simd_all(value != TYPE(7)))
    VOTES(simd_ballot(odd)) VOTES(simd_active_threads_mask())
    SAY(simd_shuffle(value, ushort(width - 1 - lane))) SAY(simd_shuffle_xor(value, ushort(5)))
    SAY(simd_shuffle_down(value, ushort(3))) SAY(simd_shuffle_up(value, ushort(3)))
    SAY(simd_shuffle_rotate_down(value, ushort(3))) SAY(simd_shuffle_rotate_up(value, ushort(3)))
    SAY(simd_shuffle_and_fill_down(value, other, ushort(3))) SAY(simd_shuffle_and_fill_up(value, other, ushort(3)))
}
)metal";

struct Thread {
    float value, factor;
    bool odd;
};
using Simdgroup = std::map<int, Thread>;                   // by lane
constexpr float undefined = NAN;

struct Check {
    const char *name;
    std::function<float(const Simdgroup &, int lane, int width)> want;
};

float at(const Simdgroup &group, int lane, float added = 0) {
    auto found = group.find(lane);
    return found == group.end() ? undefined : found->second.value + added;
}
template <class Step> float fold(const Simdgroup &group, float start, Step step, int before = INT_MAX) {
    for (const auto &[lane, thread] : group)
        if (lane < before) start = step(start, thread);
    return start;
}
float votes(const Simdgroup &group, int half, bool all) {
    uint32_t mask = 0;
    for (const auto &[lane, thread] : group) mask |= uint32_t(all || thread.odd) << lane;
    return float(mask >> 16 * half & 0xffff);
}

const std::vector<Check> &checks() {
    static const auto add = [](float sum, const Thread &t) { return sum + t.value; };
    static const auto multiply = [](float product, const Thread &t) { return product * t.factor; };
    using G = const Simdgroup &;
    static const std::vector<Check> all = {
        {"sum", [](G g, int, int) { return fold(g, 0, add); }},
        {"product", [](G g, int, int) { return fold(g, 1, multiply); }},
        {"min", [](G g, int, int) { return fold(g, 99, [](float x, const Thread &t) { return std::min(x, t.value); }); }},
        {"max", [](G g, int, int) { return fold(g, 0, [](float x, const Thread &t) { return std::max(x, t.value); }); }},
        {"and", [](G g, int, int) { return fold(g, 7, [](float x, const Thread &t) { return float(int(x) & int(t.value)); }); }},
        {"or", [](G g, int, int) { return fold(g, 0, [](float x, const Thread &t) { return float(int(x) | int(t.value)); }); }},
        {"xor", [](G g, int, int) { return fold(g, 0, [](float x, const Thread &t) { return float(int(x) ^ int(t.value)); }); }},
        {"prefix_exclusive_sum", [](G g, int lane, int) { return fold(g, 0, add, lane); }},
        {"prefix_inclusive_sum", [](G g, int lane, int) { return fold(g, 0, add, lane + 1); }},
        {"prefix_exclusive_product", [](G g, int lane, int) { return fold(g, 1, multiply, lane); }},
        {"prefix_inclusive_product", [](G g, int lane, int) { return fold(g, 1, multiply, lane + 1); }},
        {"broadcast_first", [](G g, int, int) { return g.begin()->second.value; }},
        {"broadcast", [](G g, int, int) { return at(g, 2); }},
        {"is_first", [](G g, int lane, int) { return float(lane == g.begin()->first); }},
        {"any", [](G g, int, int) { return float(fold(g, 0, [](float x, const Thread &t) { return x + (t.value == 7); }) > 0); }},
        {"all", [](G g, int, int) { return float(fold(g, 0, [](float x, const Thread &t) { return x + (t.value == 7); }) == 0); }},
        {"ballot, low half", [](G g, int, int) { return votes(g, 0, false); }},
        {"ballot, high half", [](G g, int, int) { return votes(g, 1, false); }},
        {"active_threads_mask, low half", [](G g, int, int) { return votes(g, 0, true); }},
        {"active_threads_mask, high half", [](G g, int, int) { return votes(g, 1, true); }},
        {"shuffle", [](G g, int lane, int width) { return at(g, width - 1 - lane); }},
        {"shuffle_xor", [](G g, int lane, int) { return at(g, lane ^ 5); }},
        {"shuffle_down", [](G g, int lane, int) { return at(g, lane + 3); }},
        {"shuffle_up", [](G g, int lane, int) { return at(g, lane - 3); }},
        {"shuffle_rotate_down", [](G g, int lane, int width) { return at(g, (lane + 3) % width); }},
        {"shuffle_rotate_up", [](G g, int lane, int width) { return at(g, (lane + width - 3) % width); }},
        {"shuffle_and_fill_down", [](G g, int lane, int width) { return lane + 3 < width ? at(g, lane + 3) : at(g, lane + 3 - width, 20); }},
        {"shuffle_and_fill_up", [](G g, int lane, int width) { return lane >= 3 ? at(g, lane - 3) : at(g, lane - 3 + width, 20); }},
    };
    return all;
}

}  // namespace

CASE("simdgroups.every-function", 120) {
    needSimdgroups();
    struct Work {
        MTLSize grid, threadgroup;
    };
    // Whole simdgroups, some that lack threads, and the smaller threadgroups at the edges of a grid.
    constexpr Work works[] = {{{32, 1, 1}, {32, 1, 1}},   {{128, 1, 1}, {64, 1, 1}}, {{192, 1, 1}, {96, 1, 1}}, {{256, 1, 1}, {128, 1, 1}}, {{14, 1, 1}, {7, 1, 1}},
                              {{80, 1, 1}, {40, 1, 1}},   {{230, 1, 1}, {100, 1, 1}}, {{32, 16, 1}, {8, 8, 1}},  {{29, 19, 1}, {16, 8, 1}},  {{50, 1, 1}, {32, 1, 1}}};
    const uint32_t results = uint32_t(places + checks().size());
    for (NSString *type : {@"float", @"half", @"int"}) {
        id<MTLComputePipelineState> state = kernel([everyFunction stringByReplacingOccurrencesOfString:@"TYPE" withString:type]);
        const int width = int(state.threadExecutionWidth);
        for (const Work &work : works) {
            const size_t count = work.grid.width * work.grid.height;
            NSString *where = [NSString stringWithFormat:@"%@, %lux%lu in threadgroups of %lux%lu", type, work.grid.width, work.grid.height,
                                                         work.threadgroup.width, work.threadgroup.height];
            id<MTLBuffer> out = buffer(count * results * 4);
            compute(^(id<MTLComputeCommandEncoder> encoder) {
                [encoder setComputePipelineState:state];
                [encoder setBuffer:out offset:0 atIndex:0];
                [encoder setBytes:&results length:4 atIndex:1];
                [encoder dispatchThreads:work.grid threadsPerThreadgroup:work.threadgroup];
            });
            const float *said = contents<float>(out);
            std::map<std::pair<int, int>, Simdgroup> simdgroups;
            std::map<int, int> threads;                    // of each threadgroup
            for (size_t i = 0; i < count; i++) {
                const float *mine = said + i * results;
                require(mine[2] < width, @"%@: lane %g of a simdgroup of %d", where, mine[2], width);
                const bool taken = !simdgroups[{int(mine[0]), int(mine[1])}]
                                        .insert({int(mine[2]), {float(i * 5 % 7 + 1), i % 8 == 3 ? 2.f : 1.f, i * 5 % 7 % 2 == 0}}).second;
                require(!taken, @"%@: two threads are in lane %g of simdgroup %g", where, mine[2], mine[1]);
                threads[int(mine[0])]++;
            }
            const int whole = int(work.threadgroup.width * work.threadgroup.height);
            for (size_t i = 0; i < count; i++) {
                const float *mine = said + i * results;
                const int index = int(mine[1]), lane = int(mine[2]), inGroup = threads[int(mine[0])];
                const Simdgroup &group = simdgroups[{int(mine[0]), index}];
                require(int(group.size()) == std::min(width, inGroup - index * width), @"%@: simdgroup %d of %d threads has %zu", where, index, inGroup,
                        group.size());
                require(mine[3] == (inGroup + width - 1) / width && mine[4] == (whole + width - 1) / width && mine[5] == width,
                        @"%@: %g and %g simdgroups of %g threads", where, mine[3], mine[4], mine[5]);
                for (size_t k = 0; k < checks().size(); k++) {
                    const float want = checks()[k].want(group, lane, width), got = mine[places + k];
                    if (!std::isnan(want) && got != want) {
                        mismatch(@"%@: simd_%s gives lane %d of simdgroup %d %g, not %g", where, checks()[k].name, lane, index, got, want);
                        return;
                    }
                }
            }
        }
    }
}

// A radix sort that matches digits by ballots. Like the kernels of Apple's libraries it knows simdgroups of 32 threads only.
CASE("simdgroups.kernels-that-count-on-32") {
    needSimdgroups();
    id<MTLComputePipelineState> state = kernel(@R"metal(
constant uint digits = 16;
kernel void run(device const uint *keys [[buffer(0)]], device uint *sorted [[buffer(1)]], constant uint &shift [[buffer(2)]],
                threadgroup atomic_uint *counts [[threadgroup(0)]], threadgroup uint *carried [[threadgroup(1)]],
                uint simd [[simdgroup_index_in_threadgroup]], uint lane [[thread_index_in_simdgroup]], uint simds [[simdgroups_per_threadgroup]]) {
    uint index = simd * 32 + lane;
    bool counts_here = index < digits * simds;
    if (counts_here) atomic_store_explicit(&counts[index], 0, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uint key = keys[index], digit = key >> shift & (digits - 1), mine = digit * simds + simd;
    atomic_fetch_add_explicit(&counts[mine], 1, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);

    uint count = counts_here ? atomic_load_explicit(&counts[index], memory_order_relaxed) : 0;
    uint before = simd_prefix_exclusive_sum(count);
    if (lane == 31) carried[simd] = before + count;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    before += simd_sum(lane < simd ? carried[lane] : 0);
    if (counts_here) atomic_store_explicit(&counts[index], before, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);

    uint same = ~0u;
    for (uint bit = 1; bit < digits; bit <<= 1) {
        uint set = uint(simd_vote::vote_t(simd_ballot((digit & bit) != 0)));
        same &= digit & bit ? set : ~set;
    }
    uint rank = popcount(same & ((1u << lane) - 1));
    sorted[atomic_load_explicit(&counts[mine], memory_order_relaxed) + rank] = key;
}
)metal");
    expect(state.threadExecutionWidth == 32, @"a simdgroup has %lu threads", state.threadExecutionWidth);
    for (NSUInteger threads : {32u, 64u, 128u, 256u}) {
        std::vector<uint32_t> keys(threads);
        for (uint32_t i = 0; i < threads; i++) keys[i] = i * 2654435761u ^ i << 13;
        id<MTLBuffer> from = buffer(keys), to = buffer(threads * 4);
        for (uint32_t shift = 0; shift < 32; shift += 4) {
            compute(^(id<MTLComputeCommandEncoder> encoder) {
                [encoder setComputePipelineState:state];
                [encoder setBuffer:from offset:0 atIndex:0];
                [encoder setBuffer:to offset:0 atIndex:1];
                [encoder setBytes:&shift length:4 atIndex:2];
                [encoder setThreadgroupMemoryLength:16 * 8 * 4 atIndex:0];
                [encoder setThreadgroupMemoryLength:32 atIndex:1];
                [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(threads, 1, 1)];
            });
            std::swap(from, to);
        }
        std::sort(keys.begin(), keys.end());
        const uint32_t *got = contents<uint32_t>(from);
        for (NSUInteger i = 0; i < threads; i++) require(got[i] == keys[i], @"%lu keys: place %lu holds %#x, not %#x", threads, i, got[i], keys[i]);
    }
}

// Apple's libraries reduce the rows of a threadgroup by shuffles without ever asking for a thread's lane.
CASE("simdgroups.rows-of-a-threadgroup") {
    needSimdgroups();
    id<MTLComputePipelineState> down = kernel(@R"metal(
kernel void run(device uint *out [[buffer(0)]], uint index [[thread_index_in_threadgroup]]) { out[index] = simd_shuffle_down(index, ushort(1)); }
)metal"), sum = kernel(@R"metal(
kernel void run(device uint *out [[buffer(0)]], uint index [[thread_index_in_threadgroup]]) { out[index] = simd_sum(index); }
)metal"), quad = kernel(@R"metal(
kernel void run(device uint *out [[buffer(0)]], uint index [[thread_index_in_threadgroup]]) { out[index] = quad_sum(index); }
)metal"), wait = kernel(@R"metal(
kernel void run(device uint *out [[buffer(0)]], uint index [[thread_index_in_threadgroup]]) {
    threadgroup uint held[128];
    uint value = index;
    for (uint round = 0; round < 33; round++) {
        held[index] = value;
        simdgroup_barrier(mem_flags::mem_threadgroup);
        value = held[index ^ 16] + 1;
        simdgroup_barrier(mem_flags::mem_threadgroup);
    }
    out[index] = value;
}
)metal");
    for (MTLSize size : {MTLSizeMake(4, 16, 1), MTLSizeMake(2, 16, 1), MTLSizeMake(8, 8, 1), MTLSizeMake(16, 8, 1), MTLSizeMake(32, 4, 1), MTLSizeMake(4, 4, 4)}) {
        const uint32_t threads = uint32_t(size.width * size.height * size.depth);
        auto check = [&](NSString *what, id<MTLComputePipelineState> state, uint32_t (^want)(uint32_t)) {
            id<MTLBuffer> out = buffer(threads * 4);
            compute(^(id<MTLComputeCommandEncoder> encoder) {
                [encoder setComputePipelineState:state];
                [encoder setBuffer:out offset:0 atIndex:0];
                [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:size];
            });
            const uint32_t *got = contents<uint32_t>(out);
            for (uint32_t i = 0; i < threads; i++)
                if (want(i) != ~0u && got[i] != want(i)) {
                    mismatch(@"%@ in %lux%lux%lu: thread %u has %u, not %u", what, size.width, size.height, size.depth, i, got[i], want(i));
                    return;
                }
        };
        check(@"simd_shuffle_down", down, ^uint32_t(uint32_t i) { return i % 32 < 31 ? i + 1 : ~0u; });
        check(@"simd_sum", sum, ^uint32_t(uint32_t i) { return 32 * (i / 32 * 32) + 31 * 16; });
        check(@"quad_sum", quad, ^uint32_t(uint32_t i) { return 4 * (i / 4 * 4) + 6; });
        check(@"simdgroup_barrier", wait, ^uint32_t(uint32_t i) { return (i ^ 16) + 33; });
    }
}

CASE("simdgroups.in-a-fragment-function") {
    needSimdgroups();
    id<MTLRenderPipelineState> state = pipeline(@R"metal(
vertex float4 v(uint id [[vertex_id]]) { return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1); }
fragment float4 f(float4 at [[position]], uint lane [[thread_index_in_simdgroup]], uint width [[threads_per_simdgroup]]) {
    uint active = popcount(uint(simd_vote::vote_t(simd_active_threads_mask())));
    float x = floor(at.x), most = simd_max(x);
    return float4(simd_sum(1u) == active, lane < width && most >= x && simd_any(most == x), simd_broadcast_first(active) == active, width);
}
)metal");
    id<MTLTexture> image = target(64, 64);
    render(passTo(image), ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    });
    expectPixels(image, @"every fragment", ^Color(int, int) { return {1, 1, 1, 32}; });
}

// Matrices of 8x8 that a simdgroup holds together. PyTorch's kernels also take a thread's own two numbers from one and put them there, by
// where Apple's GPUs keep them.
CASE("simdgroups.matrices") {
    needSimdgroups();
    NSString *const source = @R"metal(
typedef simdgroup_matrix<TYPE, 8, 8> Matrix;
kernel void load(device TYPE *out [[buffer(0)]], const device TYPE *a [[buffer(1)]], constant uint &mode [[buffer(3)]]) {
    Matrix m;
    simdgroup_load(m, a, 16, ulong2(mode & 1 ? 3 : 0, mode & 2 ? 5 : 0), (mode & 4) != 0);
    simdgroup_store(m, out, 8);
}
kernel void store(device TYPE *out [[buffer(0)]], const device TYPE *a [[buffer(1)]], constant uint &mode [[buffer(3)]]) {
    Matrix m;
    simdgroup_load(m, a, 8);
    simdgroup_store(m, out, 16, ulong2(mode & 1 ? 3 : 0, mode & 2 ? 5 : 0), (mode & 4) != 0);
}
kernel void multiply(device TYPE *out [[buffer(0)]], const device TYPE *a [[buffer(1)]], const device TYPE *b [[buffer(2)]], constant uint &mode [[buffer(3)]],
                     threadgroup TYPE *held [[threadgroup(0)]], uint index [[thread_index_in_threadgroup]], uint simd [[simdgroup_index_in_threadgroup]]) {
    for (uint i = index; i < 64; i += 32) held[i] = b[i];
    threadgroup_barrier(mem_flags::mem_threadgroup);
    Matrix left, right, sum(TYPE(3));
    simdgroup_load(left, a, 8);
    if (mode & 1) simdgroup_load(right, held, 8);
    else simdgroup_load(right, b, 8);
    for (uint i = 0; i < 2; i++) simdgroup_multiply_accumulate(sum, left, right, sum);
    simdgroup_store(sum, out + 64 * simd, 8);
}
kernel void own(device TYPE *out [[buffer(0)]], const device TYPE *a [[buffer(1)]], const device TYPE *b [[buffer(2)]], uint lane [[thread_index_in_simdgroup]]) {
    uint first = ((lane >> 1 & 3) | (lane >> 4) << 2) * 8 + ((lane & 1) | (lane >> 3 & 1) << 1) * 2;
    Matrix left, right;
    for (uint i = 0; i < 2; i++) left.thread_elements()[i] = a[first + i];
    simdgroup_load(right, b, 8);
    Matrix product = left * right;
    for (uint i = 0; i < 2; i++) out[first + i] = product.thread_elements()[i];
}
struct Pair { Matrix first, second; TYPE after; };
kernel void copy(device TYPE *out [[buffer(0)]], const device TYPE *a [[buffer(1)]], constant uint &mode [[buffer(3)]]) {
    Matrix kept[4];
    for (uint i = 0; i < 4; i++) simdgroup_load(kept[i], a + 64 * i, 8);
    kept[mode & 3] = kept[mode >> 2 & 3];
    Pair pairs[2] = {{kept[0], kept[1], 5}, {kept[2], kept[3], 7}}, moved = pairs[mode >> 4 & 1];
    pairs[mode >> 5 & 1] = moved;
    simdgroup_store(pairs[0].first, out, 8);
    simdgroup_store(pairs[0].second, out + 64, 8);
    simdgroup_store(pairs[1].first, out + 128, 8);
    Matrix last;
    simdgroup_multiply_accumulate(last, pairs[1].second, Matrix(1), Matrix(pairs[0].after + pairs[1].after));
    simdgroup_store(last, out + 192, 8);
}
)metal";
    // Small whole numbers, so that halves are exact as well.
    auto a = [](size_t i) { return float(i * 37 % 7) - 3; };
    auto b = [](size_t i) { return float(i * 29 % 5) - 2; };
    auto product = [&](size_t i) {
        float sum = 0;
        for (size_t k = 0; k < 8; k++) sum += a(i / 8 * 8 + k) * b(k * 8 + i % 8);
        return sum;
    };
    auto check = [&]<class Number>(NSString *type, Number) {
        id<MTLLibrary> made = library([source stringByReplacingOccurrencesOfString:@"TYPE" withString:type]);
        std::vector<Number> left(256), right(256);
        for (size_t i = 0; i < 256; i++) left[i] = a(i), right[i] = b(i);
        id<MTLBuffer> first = buffer(left), second = buffer(right);
        auto run = [&](NSString *name, uint32_t mode, NSUInteger threads, float (^want)(size_t)) {
            id<MTLComputePipelineState> state = kernel(made, name);
            expect(state.threadExecutionWidth == 32, @"a simdgroup has %lu threads", state.threadExecutionWidth);
            id<MTLBuffer> out = buffer(256 * sizeof(Number));
            compute(^(id<MTLComputeCommandEncoder> encoder) {
                [encoder setComputePipelineState:state];
                [encoder setBuffer:out offset:0 atIndex:0];
                [encoder setBuffer:first offset:0 atIndex:1];
                [encoder setBuffer:second offset:0 atIndex:2];
                [encoder setBytes:&mode length:4 atIndex:3];
                [encoder setThreadgroupMemoryLength:256 atIndex:0];
                [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(threads, 1, 1)];
            });
            const Number *got = contents<Number>(out);
            for (size_t i = 0; i < 256; i++) require(float(got[i]) == want(i), @"%@ of %@, mode %u: place %zu has %g, not %g", name, type, mode, i, float(got[i]), want(i));
        };
        for (uint32_t mode = 0; mode < 8; mode++) {
            const size_t column = mode & 1 ? 3 : 0, row = mode & 2 ? 5 : 0;
            run(@"load", mode, 32, ^(size_t i) { return i >= 64 ? 0 : mode & 4 ? a((row + i % 8) * 16 + column + i / 8) : a((row + i / 8) * 16 + column + i % 8); });
            run(@"store", mode, 32, ^(size_t i) {
                const size_t y = i / 16 - row, x = i % 16 - column;
                return y >= 8 || x >= 8 ? 0 : mode & 4 ? a(x * 8 + y) : a(y * 8 + x);
            });
        }
        for (uint32_t mode = 0; mode < 2; mode++) run(@"multiply", mode, 128, ^(size_t i) { return 2 * product(i % 64) + (i % 64 % 9 == 0 ? 3 : 0); });
        for (uint32_t mode = 0; mode < 64; mode++)
            run(@"copy", mode, 32, ^(size_t i) {
                const size_t half = i / 128 == (mode >> 5 & 1) ? mode >> 4 & 1 : i / 128, kept = half * 2 + i / 64 % 2;
                auto after = [&](size_t pair) { return (pair == (mode >> 5 & 1) ? mode >> 4 & 1 : pair) ? 7 : 5; };
                return a((kept == (mode & 3) ? mode >> 2 & 3 : kept) * 64 + i % 64) + (i >= 192 && i % 64 % 9 == 0 ? after(0) + after(1) : 0);
            });
        run(@"own", 0, 32, ^(size_t i) { return i < 64 ? product(i) : 0; });
    };
    check(@"float", 0.f);
    check(@"half", __fp16(0));
}
