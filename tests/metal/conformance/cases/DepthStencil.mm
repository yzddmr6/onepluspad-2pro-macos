// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "../Gpu.h"
#include "../expect/OutputMerger.h"

namespace {

NSString *const sheet = @R"metal(
vertex float4 v(uint id [[vertex_id]], constant float &depth [[buffer(0)]]) { return cover(id, depth); }
fragment float4 f() { return 1; }
)metal";

id<MTLRenderPipelineState> sheetPipeline(MTLPixelFormat depth, MTLPixelFormat stencil, NSString *source = sheet) {
    return pipeline(source, ^(MTLRenderPipelineDescriptor *descriptor) {
        descriptor.depthAttachmentPixelFormat = depth;
        descriptor.stencilAttachmentPixelFormat = stencil;
    });
}

// Every texel of a depth or stencil texture, as a shader reads it.
std::vector<uint32_t> sampled(id<MTLTexture> texture, bool stencil) {
    static id<MTLLibrary> readers = library(@R"metal(
kernel void readDepth(depth2d<float> image [[texture(0)]], device uint *out [[buffer(0)]], uint2 at [[thread_position_in_grid]]) {
    out[at.y * image.get_width() + at.x] = as_type<uint>(image.read(at));
}
kernel void readStencil(texture2d<uint> image [[texture(0)]], device uint *out [[buffer(0)]], uint2 at [[thread_position_in_grid]]) {
    out[at.y * image.get_width() + at.x] = image.read(at).x;
}
)metal");
    id<MTLBuffer> out = buffer(texture.width * texture.height * 4);
    dispatch(kernel(readers, stencil ? @"readStencil" : @"readDepth"), MTLSizeMake(texture.width, texture.height, 1),
             ^(id<MTLComputeCommandEncoder> encoder) {
        [encoder setTexture:texture atIndex:0];
        [encoder setBuffer:out offset:0 atIndex:0];
    });
    return {contents<uint32_t>(out), contents<uint32_t>(out) + texture.width * texture.height};
}

const expect::StencilState stencilStates[] = {
    {7, 0, 0, 2, 0xff, 0xff}, {3, 1, 3, 4, 0xff, 0xff}, {2, 5, 6, 7, 0x0f, 0xff}, {5, 6, 5, 3, 0xff, 0x3c},
    {0, 7, 0, 0, 0xff, 0xff}, {6, 4, 2, 1, 0xf0, 0xf0}, {1, 2, 7, 5, 0x3f, 0xff}, {4, 3, 4, 6, 0xff, 0x0f},
};

MTLStencilDescriptor *stencilDescriptor(const expect::StencilState &state) {
    MTLStencilDescriptor *descriptor = [MTLStencilDescriptor new];
    descriptor.stencilCompareFunction = MTLCompareFunction(state.function);
    descriptor.stencilFailureOperation = MTLStencilOperation(state.stencilFailure);
    descriptor.depthFailureOperation = MTLStencilOperation(state.depthFailure);
    descriptor.depthStencilPassOperation = MTLStencilOperation(state.pass);
    descriptor.readMask = state.readMask;
    descriptor.writeMask = state.writeMask;
    return descriptor;
}

}  // namespace

CASE("depth.compare-functions") {
    id<MTLRenderPipelineState> state = sheetPipeline(MTLPixelFormatDepth32Float, MTLPixelFormatInvalid);
    const float stored = 0.5, incoming[] = {0.25, 0.5, 0.75};
    for (unsigned function = 0; function < 8; function++)
        for (bool writes : {false, true}) {
            id<MTLDepthStencilState> test = depthTest(MTLCompareFunction(function), writes);
            for (float z : incoming) {
                id<MTLTexture> color = target(4, 4), depth = target(4, 4, MTLPixelFormatDepth32Float);
                render(withDepth(passTo(color), depth, stored), ^(id<MTLRenderCommandEncoder> encoder) {
                    [encoder setRenderPipelineState:state];
                    [encoder setDepthStencilState:test];
                    [encoder setVertexBytes:&z length:4 atIndex:0];
                    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                });
                bool passed = expect::passes(function, z, stored);
                float got = colors(color)[5][0], left = depths(depth)[5], want = passed && writes ? z : stored;
                expect(got == float(passed), @"function %u, %g against %g: the pixel is %s", function, z, stored, got ? "drawn" : "missing");
                expect(left == want, @"function %u, %g against %g, writes %d: the depth is %g, not %g", function, z, stored, writes, left, want);
            }
        }
}

CASE("depth.formats") {
    struct {
        MTLPixelFormat format;
        const char *name;
        double step;
    } formats[] = {{MTLPixelFormatDepth16Unorm, "Depth16Unorm", 1 / 65535.}, {MTLPixelFormatDepth32Float, "Depth32Float", 1e-6},
                   {MTLPixelFormatDepth32Float_Stencil8, "Depth32Float_Stencil8", 1e-6}};
    id<MTLDepthStencilState> greater = depthTest(MTLCompareFunctionGreater, true);
    for (auto &tested : formats) {
        bool stencil = tested.format == MTLPixelFormatDepth32Float_Stencil8;
        id<MTLRenderPipelineState> state = sheetPipeline(tested.format, stencil ? tested.format : MTLPixelFormatInvalid);
        id<MTLTexture> depth = target(64, 32, tested.format);
        MTLRenderPassDescriptor *pass = withDepth(passTo(target(64, 32)), depth, 0.3);
        if (stencil) pass.stencilAttachment.texture = depth;
        render(pass, ^(id<MTLRenderCommandEncoder> encoder) {
            const float z = 0.7f;
            [encoder setRenderPipelineState:state];
            [encoder setDepthStencilState:greater];
            [encoder setScissorRect:{0, 0, 40, 32}];
            [encoder setVertexBytes:&z length:4 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        });
        std::vector<uint32_t> seen = sampled(depth, false);
        std::vector<double> copied(64 * 32);
        if (tested.format == MTLPixelFormatDepth16Unorm) {
            std::vector<uint16_t> texels = read<uint16_t>(depth);
            for (size_t i = 0; i < copied.size(); i++) copied[i] = texels[i] / 65535.;
        } else {
            std::vector<float> texels = read<float>(depth, 0, 0, stencil ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone);
            copied.assign(texels.begin(), texels.end());
        }
        for (size_t i = 0; i < copied.size(); i++) {
            double want = i % 64 < 40 ? 0.7 : 0.3;
            float shader;
            memcpy(&shader, &seen[i], 4);
            if (fabs(shader - want) <= tested.step && fabs(copied[i] - want) <= tested.step) continue;
            mismatch(@"%s at (%zu, %zu): a shader reads %g and a copy has %g, not %g", tested.name, i % 64, i / 64, shader, copied[i], want);
            break;
        }
    }
}

CASE("depth.fragment-depth") {
    // A depth the fragment function computes replaces the interpolated one, for the test and for the write.
    id<MTLRenderPipelineState> state = sheetPipeline(MTLPixelFormatDepth32Float, MTLPixelFormatInvalid, @R"metal(
vertex float4 v(uint id [[vertex_id]], constant float &depth [[buffer(0)]]) { return cover(id, depth); }
struct Out {
    float4 color [[color(0)]];
    float depth [[depth(any)]];
};
fragment Out f(float4 position [[position]]) { return {float4(1), position.x / 64}; }
)metal");
    id<MTLDepthStencilState> less = depthTest(MTLCompareFunctionLess, true);
    id<MTLTexture> color = target(64, 4), depth = target(64, 4, MTLPixelFormatDepth32Float);
    render(withDepth(passTo(color), depth, 0.5), ^(id<MTLRenderCommandEncoder> encoder) {
        const float z = 0.9f;                              // which alone would hide everything
        [encoder setRenderPipelineState:state];
        [encoder setDepthStencilState:less];
        [encoder setVertexBytes:&z length:4 atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    });
    expectPixels(color, @"colour", ^Color(int x, int) {
        float drawn = (x + 0.5f) / 64 < 0.5f;
        return {drawn, drawn, drawn, drawn};
    });
    std::vector<float> left = depths(depth);
    for (size_t x = 0; x < 64; x++) {
        float want = fminf((float(x) + 0.5f) / 64, 0.5f);
        expect(fabsf(left[x] - want) < 1e-6f, @"the depth at x %zu is %g, not %g", x, left[x], want);
    }
}

CASE("depth.early-tests") {
    // With [[early_fragment_tests]] a hidden fragment does not run, whatever it writes.
    id<MTLRenderPipelineState> state = sheetPipeline(MTLPixelFormatDepth32Float, MTLPixelFormatInvalid, @R"metal(
vertex float4 v(uint id [[vertex_id]], constant float &depth [[buffer(0)]]) { return cover(id, depth); }
[[early_fragment_tests]] fragment float4 f(device atomic_uint &count [[buffer(0)]]) {
    atomic_fetch_add_explicit(&count, 1, memory_order_relaxed);
    return 1;
}
)metal");
    id<MTLDepthStencilState> less = depthTest(MTLCompareFunctionLess, false);
    id<MTLBuffer> count = buffer(4);
    render(withDepth(passTo(target(16, 16)), target(16, 16, MTLPixelFormatDepth32Float), 0.5), ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder setDepthStencilState:less];
        [encoder setFragmentBuffer:count offset:0 atIndex:0];
        for (float z : {0.75f, 0.25f}) {
            [encoder setVertexBytes:&z length:4 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
    });
    expect(contents<uint32_t>(count)[0] == 256, @"%u fragments ran, not the 256 visible ones", contents<uint32_t>(count)[0]);
}

CASE("stencil.operations", 60) {
    constexpr MTLPixelFormat format = MTLPixelFormatDepth32Float_Stencil8;
    id<MTLRenderPipelineState> state = sheetPipeline(format, format);
    const uint8_t references[] = {0, 1, 0x7f, 0x80, 0xc3, 0xff}, before[] = {0, 1, 0x80, 0xc3, 0xfe, 0xff};
    for (const expect::StencilState &tested : stencilStates)
        for (bool depthPasses : {true, false}) {
            MTLDepthStencilDescriptor *descriptor = [MTLDepthStencilDescriptor new];
            descriptor.depthCompareFunction = depthPasses ? MTLCompareFunctionAlways : MTLCompareFunctionNever;
            descriptor.frontFaceStencil = descriptor.backFaceStencil = stencilDescriptor(tested);
            id<MTLDepthStencilState> test = [device newDepthStencilStateWithDescriptor:descriptor];
            for (uint8_t stored : before) {
                id<MTLTexture> color = target(6, 1), stencil = target(6, 1, format);
                MTLRenderPassDescriptor *pass = withDepth(passTo(color), stencil, 0.5);
                pass.stencilAttachment.texture = stencil;
                pass.stencilAttachment.loadAction = MTLLoadActionClear;
                pass.stencilAttachment.storeAction = MTLStoreActionStore;
                pass.stencilAttachment.clearStencil = stored;
                const uint8_t *reference = references;
                render(pass, ^(id<MTLRenderCommandEncoder> encoder) {
                    const float z = 0.5;
                    [encoder setRenderPipelineState:state];
                    [encoder setDepthStencilState:test];
                    [encoder setVertexBytes:&z length:4 atIndex:0];
                    for (NSUInteger x = 0; x < 6; x++) {
                        [encoder setStencilReferenceValue:reference[x]];
                        [encoder setScissorRect:{x, 0, 1, 1}];
                        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                    }
                });
                std::vector<Color> drawn = colors(color);
                std::vector<uint8_t> left = read<uint8_t>(stencil, 0, 0, MTLBlitOptionStencilFromDepthStencil);
                for (size_t x = 0; x < 6; x++) {
                    bool written;
                    uint8_t want = expect::stencil(tested, stored, references[x], depthPasses, written);
                    expect(left[x] == want && drawn[x][0] == float(written),
                           @"function %u, operations %u %u %u, masks %#x %#x, stored %#x, reference %#x, depth %s: left %#x and %s, not %#x",
                           tested.function, tested.stencilFailure, tested.depthFailure, tested.pass, tested.readMask, tested.writeMask, stored,
                           references[x], depthPasses ? "passes" : "fails", left[x], drawn[x][0] ? "drawn" : "not drawn", want);
                }
            }
        }
}

CASE("stencil.two-sides-and-sampling") {
    constexpr MTLPixelFormat format = MTLPixelFormatDepth32Float_Stencil8;
    id<MTLRenderPipelineState> state = sheetPipeline(format, format, @R"metal(
vertex float4 v(uint id [[vertex_id]], constant float2 *points [[buffer(0)]]) { return place(points[id], 64); }
fragment float4 f() { return 1; }
)metal");
    MTLDepthStencilDescriptor *descriptor = [MTLDepthStencilDescriptor new];
    descriptor.frontFaceStencil = stencilDescriptor({7, 0, 0, 2, 0xff, 0xff});
    descriptor.backFaceStencil = stencilDescriptor({7, 0, 0, 2, 0xff, 0xff});
    id<MTLDepthStencilState> replace = [device newDepthStencilStateWithDescriptor:descriptor];
    // Clockwise, which is the front, on the left; the other way on the right.
    std::vector<Float2> points = {{0, 0}, {30, 0}, {0, 60}, {34, 0}, {34, 60}, {64, 0}};
    id<MTLBuffer> vertices = buffer(points);
    MTLTextureDescriptor *image = textureDescriptor(format, 64, 64, anyUse & ~MTLTextureUsageShaderWrite);
    image.usage |= MTLTextureUsagePixelFormatView;
    id<MTLTexture> stencil = texture(image);
    MTLRenderPassDescriptor *pass = withDepth(passTo(target(64, 64)), stencil, 1);
    pass.stencilAttachment.texture = stencil;
    pass.stencilAttachment.loadAction = MTLLoadActionClear;
    pass.stencilAttachment.storeAction = MTLStoreActionStore;
    pass.stencilAttachment.clearStencil = 3;
    render(pass, ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder setDepthStencilState:replace];
        [encoder setStencilFrontReferenceValue:0x51 backReferenceValue:0xa7];
        [encoder setVertexBuffer:vertices offset:0 atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    });
    std::vector<uint8_t> copied = read<uint8_t>(stencil, 0, 0, MTLBlitOptionStencilFromDepthStencil);
    std::vector<uint32_t> seen = sampled([stencil newTextureViewWithPixelFormat:MTLPixelFormatX32_Stencil8], true);
    struct {
        size_t x, y;
        uint32_t want;
        const char *where;
    } spots[] = {{2, 2, 0x51, "the front"}, {37, 2, 0xa7, "the back"}, {32, 30, 3, "between"}};
    for (auto &spot : spots) {
        size_t i = spot.y * 64 + spot.x;
        expect(copied[i] == spot.want && seen[i] == spot.want, @"%s: a copy has %#x and a shader reads %#x, not %#x", spot.where, copied[i],
               seen[i], spot.want);
    }
}

CASE("depth-stencil.separate") {
    // Separate depth and stencil textures (D32Float + Stencil8, D16Unorm + Stencil8, and memoryless).
    struct {
        MTLPixelFormat depthFormat;
        const char *name;
        double step;
    } formats[] = {
        {MTLPixelFormatDepth32Float, "Depth32Float + Stencil8", 1e-6},
        {MTLPixelFormatDepth16Unorm, "Depth16Unorm + Stencil8", 1 / 65535.},
    };
    MTLDepthStencilDescriptor *writeDesc = [MTLDepthStencilDescriptor new];
    writeDesc.depthCompareFunction = MTLCompareFunctionLess;
    writeDesc.depthWriteEnabled = YES;
    writeDesc.frontFaceStencil = writeDesc.backFaceStencil = stencilDescriptor({7, 0, 0, 2, 0xff, 0xff});
    id<MTLDepthStencilState> writeBoth = [device newDepthStencilStateWithDescriptor:writeDesc];

    MTLDepthStencilDescriptor *testDesc = [MTLDepthStencilDescriptor new];
    testDesc.depthCompareFunction = MTLCompareFunctionLess;
    testDesc.depthWriteEnabled = YES;
    testDesc.frontFaceStencil = testDesc.backFaceStencil = stencilDescriptor({2, 0, 0, 0, 0xff, 0x00});
    id<MTLDepthStencilState> testBoth = [device newDepthStencilStateWithDescriptor:testDesc];

    for (const auto &tested : formats) {
        id<MTLRenderPipelineState> state = sheetPipeline(tested.depthFormat, MTLPixelFormatStencil8);
        id<MTLTexture> color = target(64, 32), depth = target(64, 32, tested.depthFormat), stencil = target(64, 32, MTLPixelFormatStencil8);

        // Pass 1: clear depth to 0.5 and stencil to 0x10; draw x < 32 at z = 0.25 with stencil 0x5a and store both.
        MTLRenderPassDescriptor *first = withDepth(passTo(color), depth, 0.5);
        first.stencilAttachment.texture = stencil;
        first.stencilAttachment.loadAction = MTLLoadActionClear;
        first.stencilAttachment.storeAction = MTLStoreActionStore;
        first.stencilAttachment.clearStencil = 0x10;
        render(first, ^(id<MTLRenderCommandEncoder> encoder) {
            const float z = 0.25f;
            [encoder setRenderPipelineState:state];
            [encoder setDepthStencilState:writeBoth];
            [encoder setStencilReferenceValue:0x5a];
            [encoder setScissorRect:{0, 0, 32, 32}];
            [encoder setVertexBytes:&z length:4 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        });

        // Pass 2: load both separate textures; draw at z = 0.15 only where stencil == 0x5a (x < 32), updating x in [16, 32).
        id<MTLTexture> color2 = target(64, 32);
        MTLRenderPassDescriptor *second = passTo(color2);
        second.depthAttachment.texture = depth;
        second.depthAttachment.loadAction = MTLLoadActionLoad;
        second.depthAttachment.storeAction = MTLStoreActionStore;
        second.stencilAttachment.texture = stencil;
        second.stencilAttachment.loadAction = MTLLoadActionLoad;
        second.stencilAttachment.storeAction = MTLStoreActionStore;
        render(second, ^(id<MTLRenderCommandEncoder> encoder) {
            const float z = 0.15f;
            [encoder setRenderPipelineState:state];
            [encoder setDepthStencilState:testBoth];
            [encoder setStencilReferenceValue:0x5a];
            [encoder setScissorRect:{16, 0, 32, 32}];
            [encoder setVertexBytes:&z length:4 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        });

        std::vector<Color> drawn = colors(color2);
        std::vector<uint32_t> depthSeen = sampled(depth, false), stencilSeen = sampled(stencil, true);
        std::vector<uint8_t> stencilCopied = read<uint8_t>(stencil);
        std::vector<double> depthCopied(64 * 32);
        if (tested.depthFormat == MTLPixelFormatDepth16Unorm) {
            std::vector<uint16_t> texels = read<uint16_t>(depth);
            for (size_t i = 0; i < depthCopied.size(); i++) depthCopied[i] = texels[i] / 65535.;
        } else {
            std::vector<float> texels = read<float>(depth);
            depthCopied.assign(texels.begin(), texels.end());
        }
        for (size_t i = 0; i < 64 * 32; i++) {
            const size_t x = i % 64;
            const bool wantDrawn = x >= 16 && x < 32;
            const double wantDepth = wantDrawn ? 0.15 : x < 32 ? 0.25 : 0.5;
            const uint8_t wantStencil = x < 32 ? 0x5a : 0x10;
            float shaderDepth;
            memcpy(&shaderDepth, &depthSeen[i], 4);
            if (drawn[i][0] == float(wantDrawn) && fabs(shaderDepth - wantDepth) <= tested.step &&
                fabs(depthCopied[i] - wantDepth) <= tested.step && stencilCopied[i] == wantStencil && stencilSeen[i] == wantStencil)
                continue;
            mismatch(@"%s at (%zu, %zu): color %g (want %d), depth shader %g copy %g (want %g), stencil shader %#x copy %#x (want %#x)",
                     tested.name, x, i / 64, drawn[i][0], wantDrawn, shaderDepth, depthCopied[i], wantDepth, stencilSeen[i],
                     stencilCopied[i], wantStencil);
            break;
        }
    }

    // Memoryless separate depth + Stencil8 in a single pass (both Depth32Float and Depth16Unorm).
    // Clear depth to 0.5 and stencil to 0x10; Draw 1 disables color writes and writes z = 0.25 and stencil = 0x5a on [0, 16).
    // Draw 2 tests Greater (z = 0.35 > 0.25, failing against clearDepth 0.5) and stencil == 0x5a on [8, 24), so only [8, 16) paints
    // if both Draw 1's depth write and stencil write took effect.
    MTLDepthStencilDescriptor *memorylessTestDesc = [MTLDepthStencilDescriptor new];
    memorylessTestDesc.depthCompareFunction = MTLCompareFunctionGreater;
    memorylessTestDesc.depthWriteEnabled = NO;
    memorylessTestDesc.frontFaceStencil = memorylessTestDesc.backFaceStencil = stencilDescriptor({2, 0, 0, 0, 0xff, 0x00});
    id<MTLDepthStencilState> testGreaterAndStencil = [device newDepthStencilStateWithDescriptor:memorylessTestDesc];

    for (const auto &tested : formats) {
        id<MTLRenderPipelineState> depthOnlyState = pipeline(sheet, ^(MTLRenderPipelineDescriptor *descriptor) {
            descriptor.colorAttachments[0].writeMask = MTLColorWriteMaskNone;
            descriptor.depthAttachmentPixelFormat = tested.depthFormat;
            descriptor.stencilAttachmentPixelFormat = MTLPixelFormatStencil8;
        });
        id<MTLRenderPipelineState> state = sheetPipeline(tested.depthFormat, MTLPixelFormatStencil8);
        MTLTextureDescriptor *depthDesc = textureDescriptor(tested.depthFormat, 32, 32, MTLTextureUsageRenderTarget);
        depthDesc.storageMode = MTLStorageModeMemoryless;
        MTLTextureDescriptor *stencilDesc = textureDescriptor(MTLPixelFormatStencil8, 32, 32, MTLTextureUsageRenderTarget);
        stencilDesc.storageMode = MTLStorageModeMemoryless;
        id<MTLTexture> color = target(32, 32), depth = texture(depthDesc), stencil = texture(stencilDesc);
        MTLRenderPassDescriptor *pass = passTo(color);
        pass.depthAttachment.texture = depth;
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.storeAction = MTLStoreActionDontCare;
        pass.depthAttachment.clearDepth = 0.5;
        pass.stencilAttachment.texture = stencil;
        pass.stencilAttachment.loadAction = MTLLoadActionClear;
        pass.stencilAttachment.storeAction = MTLStoreActionDontCare;
        pass.stencilAttachment.clearStencil = 0x10;
        render(pass, ^(id<MTLRenderCommandEncoder> encoder) {
            const float z1 = 0.25f, z2 = 0.35f;
            [encoder setRenderPipelineState:depthOnlyState];
            [encoder setDepthStencilState:writeBoth];
            [encoder setStencilReferenceValue:0x5a];
            [encoder setScissorRect:{0, 0, 16, 32}];
            [encoder setVertexBytes:&z1 length:4 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];

            [encoder setRenderPipelineState:state];
            [encoder setDepthStencilState:testGreaterAndStencil];
            [encoder setStencilReferenceValue:0x5a];
            [encoder setScissorRect:{8, 0, 16, 32}];
            [encoder setVertexBytes:&z2 length:4 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        });
        expectPixels(color, [NSString stringWithFormat:@"memoryless %s", tested.name], ^Color(int x, int) {
            float drawn = x >= 8 && x < 16;
            return {drawn, drawn, drawn, drawn};
        });
    }
}

CASE("depth-stencil.separate-msaa-resolve") {
    struct {
        MTLPixelFormat depthFormat;
        const char *name;
        double step;
    } formats[] = {
        {MTLPixelFormatDepth32Float, "Depth32Float + Stencil8", 1e-6},
        {MTLPixelFormatDepth16Unorm, "Depth16Unorm + Stencil8", 1 / 65535.},
    };
    MTLDepthStencilDescriptor *dsDesc = [MTLDepthStencilDescriptor new];
    dsDesc.depthCompareFunction = MTLCompareFunctionLess;
    dsDesc.depthWriteEnabled = YES;
    dsDesc.frontFaceStencil = dsDesc.backFaceStencil = stencilDescriptor({7, 0, 0, 2, 0xff, 0xff});
    id<MTLDepthStencilState> writeBoth = [device newDepthStencilStateWithDescriptor:dsDesc];

    auto msaa = ^(MTLPixelFormat format) {
        MTLTextureDescriptor *d = textureDescriptor(format, 32, 32, MTLTextureUsageRenderTarget);
        d.textureType = MTLTextureType2DMultisample;
        d.sampleCount = 4;
        return texture(d);
    };

    for (const auto &tested : formats) {
        id<MTLRenderPipelineState> state = pipeline(sheet, ^(MTLRenderPipelineDescriptor *descriptor) {
            descriptor.rasterSampleCount = 4;
            descriptor.depthAttachmentPixelFormat = tested.depthFormat;
            descriptor.stencilAttachmentPixelFormat = MTLPixelFormatStencil8;
        });
        id<MTLTexture> color = msaa(MTLPixelFormatRGBA32Float), colorResolve = target(32, 32);
        id<MTLTexture> depth = msaa(tested.depthFormat), depthResolve = target(32, 32, tested.depthFormat);
        id<MTLTexture> stencil = msaa(MTLPixelFormatStencil8), stencilResolve = target(32, 32, MTLPixelFormatStencil8);

        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = color;
        pass.colorAttachments[0].resolveTexture = colorResolve;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
        pass.depthAttachment.texture = depth;
        pass.depthAttachment.resolveTexture = depthResolve;
        pass.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.storeAction = MTLStoreActionMultisampleResolve;
        pass.depthAttachment.clearDepth = 0.75;
        pass.stencilAttachment.texture = stencil;
        pass.stencilAttachment.resolveTexture = stencilResolve;
        pass.stencilAttachment.loadAction = MTLLoadActionClear;
        pass.stencilAttachment.storeAction = MTLStoreActionMultisampleResolve;
        pass.stencilAttachment.clearStencil = 0x11;

        render(pass, ^(id<MTLRenderCommandEncoder> encoder) {
            const float z = 0.25f;
            [encoder setRenderPipelineState:state];
            [encoder setDepthStencilState:writeBoth];
            [encoder setStencilReferenceValue:0x6b];
            [encoder setScissorRect:{0, 0, 16, 32}];
            [encoder setVertexBytes:&z length:4 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        });

        std::vector<double> gotDepth(32 * 32);
        if (tested.depthFormat == MTLPixelFormatDepth16Unorm) {
            std::vector<uint16_t> texels = read<uint16_t>(depthResolve);
            for (size_t i = 0; i < gotDepth.size(); i++) gotDepth[i] = texels[i] / 65535.;
        } else {
            std::vector<float> texels = read<float>(depthResolve);
            gotDepth.assign(texels.begin(), texels.end());
        }
        std::vector<uint8_t> gotStencil = read<uint8_t>(stencilResolve);
        for (size_t i = 0; i < 32 * 32; i++) {
            const bool left = i % 32 < 16;
            const double wantDepth = left ? 0.25 : 0.75;
            const uint8_t wantStencil = left ? 0x6b : 0x11;
            if (fabs(gotDepth[i] - wantDepth) <= tested.step && gotStencil[i] == wantStencil) continue;
            mismatch(@"separate MSAA resolve (%s) at (%zu, %zu): depth %g (want %g), stencil %#x (want %#x)", tested.name, i % 32, i / 32,
                     gotDepth[i], wantDepth, gotStencil[i], wantStencil);
            break;
        }
    }
}
