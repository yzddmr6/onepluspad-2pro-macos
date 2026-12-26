// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "RenderEncoder.h"
#import "Events.h"
#import "Heap.h"
#import "IndirectCommands.h"

#include <algorithm>
#include <memory>

namespace {

struct Topology {
    VkPrimitiveTopology vulkan;
    bool restarts;                                     // at an index of all ones
};
constexpr Topology topologies[] = {
    {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_LINE_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, true},
    {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, true},
};
static_assert(MTLPrimitiveTypePoint == 0 && MTLPrimitiveTypeTriangleStrip == 4);
constexpr Topology patches = {VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, false};

constexpr MTLRenderStages drawStages = MTLRenderStageVertex | MTLRenderStageFragment;
constexpr uint32_t queriesPerPool = 64;

VkIndexType indexType(MTLIndexType type) { return type == MTLIndexTypeUInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32; }

}  // namespace

@implementation AdrenoRenderEncoder {
    AdrenoCommandBuffer *__unsafe_unretained _owner;
    AdrenoDevice *__unsafe_unretained _device;
    std::unique_ptr<RenderPass> _ownPass;
    std::unique_ptr<PassPart> _ownPart;
    RenderPass *_pass;
    PassPart *_part;
    Upkeep *_upkeep;
    VkCommandBuffer _commands;

    AdrenoRenderPipeline *__unsafe_unretained _pipeline;
    bool _pipelineChanged;
    VkPipeline _bound;
    VkPrimitiveTopology _topology;
    StageArguments _vertex, _fragment;
    uint32_t _viewports, _scissorsSet;
    VkRect2D _scissors[16], _scissor;                  // and all of them together
    shader::TessellationFactors _factors;
    AdrenoMemory *__unsafe_unretained _factorMemory;

    VkQueryPool _queries;
    uint32_t _queriesUsed;
    bool _counting;
}

// ---- beginning and ending

- (instancetype)initWithCommandBuffer:(AdrenoCommandBuffer *)commandBuffer descriptor:(MTLRenderPassDescriptor *)descriptor {
    auto pass = std::make_unique<RenderPass>();
    auto part = std::make_unique<PassPart>();
    NSString *problem = nil;
    if (!pass->make(descriptor, &problem)) [commandBuffer fail:[@"renderCommandEncoderWithDescriptor: " stringByAppendingString:problem]];
    if (!(self = [self initWithCommandBuffer:commandBuffer pass:pass.get() part:part.get() upkeep:&commandBuffer->_upkeep])) return nil;
    _ownPass = std::move(pass);
    _ownPart = std::move(part);
    return self;
}

- (instancetype)initWithCommandBuffer:(AdrenoCommandBuffer *)commandBuffer pass:(RenderPass *)pass part:(PassPart *)part {
    part->upkeep.begin(commandBuffer->_device);
    return [self initWithCommandBuffer:commandBuffer pass:pass part:part upkeep:&part->upkeep];
}

- (instancetype)initWithCommandBuffer:(AdrenoCommandBuffer *)commandBuffer
                                 pass:(RenderPass *)pass
                                 part:(PassPart *)part
                               upkeep:(Upkeep *)upkeep {
    if (!(self = [super initWithCommandBuffer:commandBuffer])) return nil;
    _owner = commandBuffer;
    _device = commandBuffer->_device;
    _pass = pass;
    _part = part;
    _upkeep = upkeep;
    _commands = _part->commands = pass->beginPart(_device->_gpu);
    _upkeep->retain(_commands);
    [self setInitialState];
    return self;
}

- (void)setInitialState {
    const double width = _pass->width(), height = _pass->height();
    _topology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    _factors.scale = 1;
    [self setViewport:{0, 0, width, height, 0, 1}];
    [self setCullMode:MTLCullModeNone];
    [self setFrontFacingWinding:MTLWindingClockwise];
    [self setTriangleFillMode:MTLTriangleFillModeFill];
    [self setLineWidth:1];
    [self setDepthClipMode:MTLDepthClipModeClip];
    [self setDepthBias:0 slopeScale:0 clamp:0];
    [self setDepthTestMinBound:0 maxBound:1];
    [self setBlendColorRed:0 green:0 blue:0 alpha:0];
    [self setStencilReferenceValue:0];
    vkCmdSetDepthTestEnable(_commands, false);
    vkCmdSetDepthWriteEnable(_commands, false);
    vkCmdSetStencilTestEnable(_commands, false);
}

- (void)endEncoding {
    [self endQuery];
    if (vkEndCommandBuffer(_commands) != VK_SUCCESS) [_owner failWithoutMemoryFor:@"commands"];
    if (_ownPass) {
        PassPart *parts[] = {_part};
        if (!_owner->_failure) _pass->record(_owner, parts);
        _ownPart.reset();
        _ownPass.reset();                              // which holds the attachments
    }
    [super endEncoding];
}

- (void)refuse:(SEL)method { [_owner fail:NSStringFromSelector(method)]; }
- (NSUInteger)getType { return 0; }                    // render, as the base class numbers its encoders

- (void)setColorStoreAction:(MTLStoreAction)action atIndex:(NSUInteger)index { _pass->setStoreAction(action, unsigned(index)); }
- (void)setDepthStoreAction:(MTLStoreAction)action { _pass->setDepthStoreAction(action); }
- (void)setStencilStoreAction:(MTLStoreAction)action { _pass->setStencilStoreAction(action); }
// The options are about custom sample positions, which there are none of.
- (void)setColorStoreActionOptions:(MTLStoreActionOptions)options atIndex:(NSUInteger)index {}
- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)options {}
- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)options {}

- (NSUInteger)tileWidth { return 0; }
- (NSUInteger)tileHeight { return 0; }
- (BOOL)isMemorylessRender { return NO; }

// ---- fixed function state

- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipeline {
    AdrenoRenderPipeline *next = (AdrenoRenderPipeline *)pipeline;
    if (next == _pipeline) return;
    _upkeep->retain(next);
    _pipeline = next;
    _pipelineChanged = true;
}

- (void)setDepthStencilState:(id<MTLDepthStencilState>)state {
    if (state) return [(AdrenoDepthStencil *)state setIn:_commands];
    vkCmdSetDepthTestEnable(_commands, false);
    vkCmdSetDepthWriteEnable(_commands, false);
    vkCmdSetStencilTestEnable(_commands, false);
}

- (void)setViewports:(const MTLViewport *)viewports count:(NSUInteger)count {
    VkViewport flipped[16];
    for (NSUInteger i = 0; i < count; i++) {
        const MTLViewport &one = viewports[i];         // Metal's clip space points up, Vulkan's down
        flipped[i] = {float(one.originX), float(one.originY + one.height), float(one.width), float(-one.height), float(one.znear), float(one.zfar)};
    }
    vkCmdSetViewportWithCount(_commands, uint32_t(count), flipped);
    if (count != _viewports) {
        _viewports = uint32_t(count);
        [self applyScissors];
    }
}
- (void)setViewport:(MTLViewport)viewport { [self setViewports:&viewport count:1]; }

- (void)setScissorRects:(const MTLScissorRect *)rects count:(NSUInteger)count {
    for (NSUInteger i = 0; i < count; i++) {
        const uint32_t x = uint32_t(std::min<NSUInteger>(rects[i].x, _pass->width())), y = uint32_t(std::min<NSUInteger>(rects[i].y, _pass->height()));
        const uint32_t width = uint32_t(std::min<NSUInteger>(rects[i].width, _pass->width() - x));
        const uint32_t height = uint32_t(std::min<NSUInteger>(rects[i].height, _pass->height() - y));
        _scissors[i] = {{int32_t(x), int32_t(y)}, {width, height}};
    }
    _scissorsSet = uint32_t(count);
    [self applyScissors];
}
- (void)setScissorRect:(MTLScissorRect)rect { [self setScissorRects:&rect count:1]; }

// Vulkan wants one for each viewport. Metal's are the whole target until they are set.
- (void)applyScissors __attribute__((objc_direct)) {
    _scissor = {};
    for (uint32_t i = 0; i < _viewports; i++) {
        if (i >= _scissorsSet) _scissors[i] = {{0, 0}, {_pass->width(), _pass->height()}};
        _scissor = join(_scissor, _scissors[i]);
    }
    vkCmdSetScissorWithCount(_commands, _viewports, _scissors);
}

- (void)setCullMode:(MTLCullMode)mode {
    static constexpr VkCullModeFlags modes[] = {VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT};
    vkCmdSetCullMode(_commands, modes[mode]);
}
- (void)setFrontFacingWinding:(MTLWinding)winding {
    vkCmdSetFrontFace(_commands, winding == MTLWindingClockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);
}
- (void)setTriangleFillMode:(MTLTriangleFillMode)mode {
    vkCmdSetPolygonModeEXT(_commands, mode == MTLTriangleFillModeFill ? VK_POLYGON_MODE_FILL : VK_POLYGON_MODE_LINE);
}
- (void)setDepthClipMode:(MTLDepthClipMode)mode {
    vkCmdSetDepthClampEnableEXT(_commands, mode == MTLDepthClipModeClamp);
    vkCmdSetDepthClipEnableEXT(_commands, mode == MTLDepthClipModeClip);
}
- (void)setDepthClipModeSPI:(NSUInteger)mode { [self setDepthClipMode:MTLDepthClipMode(mode)]; }
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp {
    vkCmdSetDepthBiasEnable(_commands, bias != 0 || slope != 0);
    vkCmdSetDepthBias(_commands, bias, clamp, slope);
}
- (void)setDepthTestMinBound:(float)min maxBound:(float)max {
    vkCmdSetDepthBoundsTestEnable(_commands, min > 0 || max < 1);
    vkCmdSetDepthBounds(_commands, min, max);
}
// gldClearFramebufferData can send these without checking. Like IOGPUMetalRenderCommandEncoder,
// accept the notifications without issuing another clear.
- (void)setDepthCleared {}
- (void)setStencilCleared {}
- (void)setBlendColorRed:(float)red green:(float)green blue:(float)blue alpha:(float)alpha {
    const float constants[4] = {red, green, blue, alpha};
    vkCmdSetBlendConstants(_commands, constants);
}
- (void)setStencilReferenceValue:(uint32_t)value { vkCmdSetStencilReference(_commands, VK_STENCIL_FACE_FRONT_AND_BACK, value); }
- (void)setStencilFrontReferenceValue:(uint32_t)front backReferenceValue:(uint32_t)back {
    vkCmdSetStencilReference(_commands, VK_STENCIL_FACE_FRONT_BIT, front);
    vkCmdSetStencilReference(_commands, VK_STENCIL_FACE_BACK_BIT, back);
}
- (void)setLineWidth:(float)width { vkCmdSetLineWidth(_commands, std::clamp(width, 1.f, _device.limits->maxLineWidth)); }
- (void)setVertexAmplificationCount:(NSUInteger)count viewMappings:(const MTLVertexAmplificationViewMapping *)mappings {
    if (count != 1 || (mappings && (mappings->viewportArrayIndexOffset || mappings->renderTargetArrayIndexOffset))) [self refuse:_cmd];
}
- (void)setVertexAmplificationMode:(NSUInteger)mode value:(NSUInteger)value {
    if (value > 1) [self refuse:_cmd];
}

// ---- arguments

#define STAGE(NAME, TABLE)                                                                                                            \
    - (void)set##NAME##Buffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {                             \
        AdrenoBuffer *bound = (AdrenoBuffer *)buffer;                                                                                 \
        _upkeep->retain(bound);                                                                                                  \
        TABLE.setBuffer(bound, offset, index);                                                                                        \
    }                                                                                                                                 \
    - (void)set##NAME##BufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index { TABLE.setBufferOffset(offset, index); }            \
    - (void)set##NAME##Buffers:(const id<MTLBuffer> __unsafe_unretained [])buffers                                                    \
                       offsets:(const NSUInteger[])offsets                                                                            \
                     withRange:(NSRange)range {                                                                                       \
        for (NSUInteger i = 0; i < range.length; i++) [self set##NAME##Buffer:buffers[i] offset:offsets[i] atIndex:range.location + i]; \
    }                                                                                                                                 \
    - (void)set##NAME##Bytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {                                \
        TABLE.setBytes(_upkeep->copy(bytes, length), index);                                                                     \
    }                                                                                                                                 \
    - (void)set##NAME##Texture:(id<MTLTexture>)texture atIndex:(NSUInteger)index {                                                    \
        AdrenoTexture *bound = (AdrenoTexture *)texture;                                                                              \
        _upkeep->retain(bound);                                                                                                  \
        TABLE.setTexture(bound, index);                                                                                               \
    }                                                                                                                                 \
    - (void)set##NAME##Textures:(const id<MTLTexture> __unsafe_unretained [])textures withRange:(NSRange)range {                      \
        for (NSUInteger i = 0; i < range.length; i++) [self set##NAME##Texture:textures[i] atIndex:range.location + i];               \
    }                                                                                                                                 \
    - (void)set##NAME##SamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index {                                          \
        AdrenoSampler *bound = (AdrenoSampler *)sampler;                                                                              \
        if (bound) _upkeep->retain(bound);                                                                                       \
        TABLE.setSampler(bound ? bound->_slot : 0, index);                                                                            \
    }                                                                                                                                 \
    - (void)set##NAME##SamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])samplers withRange:(NSRange)range {            \
        for (NSUInteger i = 0; i < range.length; i++) [self set##NAME##SamplerState:samplers[i] atIndex:range.location + i];          \
    }                                                                                                                                 \
    - (void)set##NAME##SamplerState:(id<MTLSamplerState>)sampler                                                                      \
                        lodMinClamp:(float)min                                                                                        \
                        lodMaxClamp:(float)max                                                                                        \
                            atIndex:(NSUInteger)index {                                                                               \
        AdrenoSampler *bound = (AdrenoSampler *)sampler;                                                                              \
        if (bound) _upkeep->retain(bound);                                                                                       \
        TABLE.setSampler(bound ? [bound slotWithLodMin:min max:max] : 0, index);                                                      \
    }                                                                                                                                 \
    - (void)set##NAME##SamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])samplers                                       \
                        lodMinClamps:(const float[])min                                                                               \
                        lodMaxClamps:(const float[])max                                                                               \
                           withRange:(NSRange)range {                                                                                 \
        for (NSUInteger i = 0; i < range.length; i++)                                                                                 \
            [self set##NAME##SamplerState:samplers[i] lodMinClamp:min[i] lodMaxClamp:max[i] atIndex:range.location + i];              \
    }
STAGE(Vertex, _vertex)
STAGE(Fragment, _fragment)
#undef STAGE

- (void)setFragmentTexture:(id<MTLTexture>)texture
            atTextureIndex:(NSUInteger)textureIndex
              samplerState:(id<MTLSamplerState>)sampler
            atSamplerIndex:(NSUInteger)samplerIndex {
    [self setFragmentTexture:texture atIndex:textureIndex];
    [self setFragmentSamplerState:sampler atIndex:samplerIndex];
}

- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    AdrenoBuffer *bound = (AdrenoBuffer *)buffer;
    _upkeep->retain(bound);
    _vertex.setBuffer(bound, offset, index, stride);
}
- (void)setVertexBufferOffset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    _vertex.setBufferOffset(offset, index);
    _vertex.setStride(stride, index);
}
- (void)setVertexBuffers:(const id<MTLBuffer> __unsafe_unretained [])buffers
                 offsets:(const NSUInteger[])offsets
        attributeStrides:(const NSUInteger[])strides
               withRange:(NSRange)range {
    for (NSUInteger i = 0; i < range.length; i++)
        [self setVertexBuffer:buffers[i] offset:offsets[i] attributeStride:strides[i] atIndex:range.location + i];
}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    _vertex.setBytes(_upkeep->copy(bytes, length), index, stride);
}

- (void)setTessellationFactorBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset instanceStride:(NSUInteger)stride {
    AdrenoBuffer *bound = (AdrenoBuffer *)buffer;
    _upkeep->retain(bound);
    _factorMemory = bound ? bound->_memory : nil;
    _factors.address = bound ? bound->_address + offset : 0;
    _factors.instanceStride = uint32_t(stride);
    _vertex.rewrite();
}
- (void)setTessellationFactorScale:(float)scale {
    _factors.scale = scale;
    _vertex.rewrite();
}

// ---- drawing

- (void)use:(AdrenoMemory *__unsafe_unretained)memory by:(Unit)unit written:(bool)written __attribute__((objc_direct)) {
    Access &access = _part->accesses[memory];
    access.reads |= bit(unit);
    if (written) access.writes |= bit(unit);
}

- (void)writeArgumentsOf:(StageArguments &)table
                   stage:(const StageInterface &)stage
                    unit:(Unit)unit
                  offset:(uint32_t)offset
                 factors:(const shader::TessellationFactors *)factors __attribute__((objc_direct)) {
    table.forEachMemory(stage.arguments,
                        [&](AdrenoMemory *__unsafe_unretained memory, bool written) { [self use:memory by:unit written:written]; });
    table.forEachCopy(stage.arguments, [&](AdrenoTexture *__unsafe_unretained texture, bool written) { _part->copies.add(texture, written); });
    const uint64_t record = table.write(*_upkeep, stage, nullptr, 0, factors);
    vkCmdPushConstants(_commands, _device->_gpu->layout, VK_SHADER_STAGE_ALL, offset, sizeof record, &record);
}

- (void)bindVertexBuffers __attribute__((objc_direct)) {
    const VertexBuffers &wanted = _pipeline->_vertexBuffers;
    if (!wanted.used) return;
    VkBuffer handles[31] = {};
    VkDeviceSize offsets[31] = {}, strides[31] = {};
    forEachBit(wanted.used, [&](unsigned i) {
        const BoundBuffer &bound = _vertex.buffer(i);
        handles[i] = bound.handle;
        offsets[i] = bound.offset;
        strides[i] = wanted.dynamicStrides >> i & 1 ? bound.stride : wanted.strides[i];
        if (bound.memory) [self use:bound.memory by:UnitVertex written:false];
    });
    // The whole range at once: each call has the GPU load every buffer again.
    const uint32_t first = std::countr_zero(wanted.used);
    vkCmdBindVertexBuffers2(_commands, first, std::bit_width(wanted.used) - first, handles + first, offsets + first, nullptr, strides + first);
}

// Everything a draw needs besides itself; false when it cannot be drawn.
- (bool)prepareToDraw:(const Topology &)topology __attribute__((objc_direct)) {
    if (!_pipeline) {
        [_owner fail:@"a draw without a render pipeline"];
        return false;
    }
    if (_pipelineChanged || _fragment.changed()) {
        // The fragment function is compiled for the textures that hold codes.
        AdrenoRenderPipeline *fitting = [_pipeline pipelineForCodedTextures:_fragment.coded(_pipeline->_fragment.arguments) in:_owner];
        if (!fitting) return false;
        if (fitting->_pipeline != _bound) {
            vkCmdBindPipeline(_commands, VK_PIPELINE_BIND_POINT_GRAPHICS, fitting->_pipeline);
            _bound = fitting->_pipeline;
        }
        [self writeArgumentsOf:_fragment
                         stage:fitting->_fragment
                          unit:UnitFragment
                        offset:shader::recordAddressOffset(shader::Stage::Fragment)
                       factors:nullptr];
    }
    if (_pipelineChanged || _vertex.changed()) {
        if (_vertex.coded(_pipeline->_vertex.arguments)) {
            [_owner fail:@"a texture of video or an extended range in a vertex function"];
            return false;
        }
        const bool tessellated = _pipeline->_tessellation.vertices != 0;
        shader::TessellationFactors factors = _factors;
        if (tessellated) {
            const MTLTessellationFactorStepFunction step = _pipeline->_factorStep;
            const bool perPatch = step == MTLTessellationFactorStepFunctionPerPatch || step == MTLTessellationFactorStepFunctionPerPatchAndPerInstance;
            const bool perInstance = step == MTLTessellationFactorStepFunctionPerInstance || step == MTLTessellationFactorStepFunctionPerPatchAndPerInstance;
            const uint32_t bytes = _pipeline->_tessellation.vertices == 3 ? sizeof(MTLTriangleTessellationFactorsHalf) : sizeof(MTLQuadTessellationFactorsHalf);
            factors.patchStride = perPatch ? bytes : 0;
            if (!perInstance) factors.instanceStride = 0;
            if (!_pipeline->_scalesFactors) factors.scale = 1;
            factors.most = _pipeline->_mostFactor;
            if (_factorMemory) [self use:_factorMemory by:UnitVertex written:false];
        }
        [self bindVertexBuffers];
        [self writeArgumentsOf:_vertex
                         stage:_pipeline->_vertex
                          unit:UnitVertex
                        offset:shader::recordAddressOffset(shader::Stage::Vertex)
                       factors:tessellated ? &factors : nullptr];
    }
    _part->usedColors |= _pipeline->_usedColors;
    _pipelineChanged = false;
    if (topology.vulkan != _topology) {
        _topology = topology.vulkan;
        vkCmdSetPrimitiveTopology(_commands, topology.vulkan);
        vkCmdSetPrimitiveRestartEnable(_commands, topology.restarts);
    }
    _part->drawn = join(_part->drawn, _scissor);
    _part->draws = true;
    return true;
}

- (void)drawPrimitives:(MTLPrimitiveType)type
           vertexStart:(NSUInteger)start
           vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)instances
          baseInstance:(NSUInteger)base {
    if (![self prepareToDraw:topologies[type]]) return;
    vkCmdDraw(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), uint32_t(base));
}
- (void)drawPrimitives:(MTLPrimitiveType)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count instanceCount:(NSUInteger)instances {
    [self drawPrimitives:type vertexStart:start vertexCount:count instanceCount:instances baseInstance:0];
}
- (void)drawPrimitives:(MTLPrimitiveType)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count {
    [self drawPrimitives:type vertexStart:start vertexCount:count instanceCount:1 baseInstance:0];
}

- (void)readBuffer:(AdrenoBuffer *)buffer by:(Unit)unit __attribute__((objc_direct)) {
    _upkeep->retain(buffer);
    [self use:buffer->_memory by:unit written:false];
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)indices
                  indexBuffer:(id<MTLBuffer>)buffer
            indexBufferOffset:(NSUInteger)offset
                instanceCount:(NSUInteger)instances
                   baseVertex:(NSInteger)baseVertex
                 baseInstance:(NSUInteger)baseInstance {
    if (![self prepareToDraw:topologies[type]]) return;
    AdrenoBuffer *index = (AdrenoBuffer *)buffer;
    [self readBuffer:index by:UnitVertex];
    vkCmdBindIndexBuffer(_commands, index->_buffer, offset, indexType(indices));
    vkCmdDrawIndexed(_commands, uint32_t(count), uint32_t(instances), 0, int32_t(baseVertex), uint32_t(baseInstance));
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)indices
                  indexBuffer:(id<MTLBuffer>)buffer
            indexBufferOffset:(NSUInteger)offset
                instanceCount:(NSUInteger)instances {
    [self drawIndexedPrimitives:type indexCount:count indexType:indices indexBuffer:buffer indexBufferOffset:offset
                  instanceCount:instances baseVertex:0 baseInstance:0];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)indices
                  indexBuffer:(id<MTLBuffer>)buffer
            indexBufferOffset:(NSUInteger)offset {
    [self drawIndexedPrimitives:type indexCount:count indexType:indices indexBuffer:buffer indexBufferOffset:offset
                  instanceCount:1 baseVertex:0 baseInstance:0];
}

// Metal and Vulkan lay the arguments of indirect draws out alike.
- (void)drawPrimitives:(MTLPrimitiveType)type indirectBuffer:(id<MTLBuffer>)buffer indirectBufferOffset:(NSUInteger)offset {
    static_assert(sizeof(MTLDrawPrimitivesIndirectArguments) == sizeof(VkDrawIndirectCommand));
    if (![self prepareToDraw:topologies[type]]) return;
    AdrenoBuffer *indirect = (AdrenoBuffer *)buffer;
    [self readBuffer:indirect by:UnitCommand];
    vkCmdDrawIndirect(_commands, indirect->_buffer, offset, 1, 0);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                    indexType:(MTLIndexType)indices
                  indexBuffer:(id<MTLBuffer>)buffer
            indexBufferOffset:(NSUInteger)offset
               indirectBuffer:(id<MTLBuffer>)indirectBuffer
         indirectBufferOffset:(NSUInteger)indirectOffset {
    static_assert(sizeof(MTLDrawIndexedPrimitivesIndirectArguments) == sizeof(VkDrawIndexedIndirectCommand));
    if (![self prepareToDraw:topologies[type]]) return;
    AdrenoBuffer *index = (AdrenoBuffer *)buffer, *indirect = (AdrenoBuffer *)indirectBuffer;
    [self readBuffer:index by:UnitVertex];
    [self readBuffer:indirect by:UnitCommand];
    vkCmdBindIndexBuffer(_commands, index->_buffer, offset, indexType(indices));
    vkCmdDrawIndexedIndirect(_commands, indirect->_buffer, indirectOffset, 1, 0);
}

// A patch is one vertex, whose index is the patch's; see shader::TessellationFactors.
- (void)drawPatches:(NSUInteger)controlPoints
                patchStart:(NSUInteger)start
                patchCount:(NSUInteger)count
          patchIndexBuffer:(id<MTLBuffer>)buffer
    patchIndexBufferOffset:(NSUInteger)offset
             instanceCount:(NSUInteger)instances
              baseInstance:(NSUInteger)baseInstance {
    if (![self prepareToDraw:patches]) return;
    if (!buffer) return vkCmdDraw(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), uint32_t(baseInstance));
    AdrenoBuffer *index = (AdrenoBuffer *)buffer;
    [self readBuffer:index by:UnitVertex];
    vkCmdBindIndexBuffer(_commands, index->_buffer, offset, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), 0, uint32_t(baseInstance));
}
// The function itself reads the indices, which its pipeline knows the width of.
- (void)drawIndexedPatches:(NSUInteger)controlPoints
                       patchStart:(NSUInteger)start
                       patchCount:(NSUInteger)count
                 patchIndexBuffer:(id<MTLBuffer>)buffer
           patchIndexBufferOffset:(NSUInteger)offset
          controlPointIndexBuffer:(id<MTLBuffer>)indices
    controlPointIndexBufferOffset:(NSUInteger)indexOffset
                    instanceCount:(NSUInteger)instances
                     baseInstance:(NSUInteger)baseInstance {
    AdrenoBuffer *points = (AdrenoBuffer *)indices;
    _factors.controlPointIndices = points->_address + indexOffset;
    _vertex.rewrite();
    [self readBuffer:points by:UnitVertex];
    [self drawPatches:controlPoints patchStart:start patchCount:count patchIndexBuffer:buffer patchIndexBufferOffset:offset
        instanceCount:instances baseInstance:baseInstance];
}

- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)buffer withRange:(NSRange)range {
    AdrenoIndirectCommands *commands = (AdrenoIndirectCommands *)buffer;
    _upkeep->retain((id)commands);
    const StageArguments vertex = _vertex, fragment = _fragment;
    AdrenoRenderPipeline *pipeline = _pipeline;
    if (![commands executeRange:range inRenderEncoder:self]) [self refuse:_cmd];
    _vertex = vertex;
    _fragment = fragment;
    _pipeline = pipeline;
    _pipelineChanged = true;
}

// ---- what draws reach without being given it

- (void)useMemory:(AdrenoMemory *)memory usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages {
    Access &access = _part->accesses[memory];
    access.reads |= unitsOf(stages);
    if (usage & MTLResourceUsageWrite) access.writes |= unitsOf(stages);
}
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages {
    if (![(id)resource isKindOfClass:AdrenoResource.class]) return _upkeep->retain((id)resource);
    AdrenoResource *used = (AdrenoResource *)resource;
    _upkeep->retain(used);
    if ([(id)used isKindOfClass:AdrenoTexture.class] && ((AdrenoTexture *)used)->_copied)
        _part->copies.add((AdrenoTexture *)used, usage & MTLResourceUsageWrite);
    [self useMemory:used->_memory usage:usage stages:stages];
}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])resources
               count:(NSUInteger)count
               usage:(MTLResourceUsage)usage
              stages:(MTLRenderStages)stages {
    for (NSUInteger i = 0; i < count; i++) [self useResource:resources[i] usage:usage stages:stages];
}
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage { [self useResource:resource usage:usage stages:drawStages]; }
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])resources count:(NSUInteger)count usage:(MTLResourceUsage)usage {
    [self useResources:resources count:count usage:usage stages:drawStages];
}
- (void)useHeap:(id<MTLHeap>)heap stages:(MTLRenderStages)stages {
    AdrenoHeap *used = (AdrenoHeap *)heap;
    _upkeep->retain(used, used->_retainer);
    [self useMemory:used->_memory usage:MTLResourceUsageRead stages:stages];
}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])heaps count:(NSUInteger)count stages:(MTLRenderStages)stages {
    for (NSUInteger i = 0; i < count; i++) [self useHeap:heaps[i] stages:stages];
}
- (void)useHeap:(id<MTLHeap>)heap { [self useHeap:heap stages:drawStages]; }
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])heaps count:(NSUInteger)count { [self useHeaps:heaps count:count stages:drawStages]; }
- (void)useResidencySet:(id<MTLResidencySet>)set { [_owner useResidencySet:set]; }
- (void)useResidencySets:(const id<MTLResidencySet> __unsafe_unretained [])sets count:(NSUInteger)count {
    [_owner useResidencySets:sets count:count];
}

// ---- order

- (void)waitForFence:(id<MTLFence>)fence beforeStages:(MTLRenderStages)stages {
    // Attachments are loaded before anything runs, so a wait of either stage is one of theirs too.
    _part->waits.push_back({(AdrenoFence *)fence, Units(bit(UnitCommand) | unitsOf(stages) | bit(UnitAttachment))});
}
- (void)updateFence:(id<MTLFence>)fence afterStages:(MTLRenderStages)stages {
    _part->updates.push_back({(AdrenoFence *)fence, Units(unitsOf(stages) | bit(UnitAttachment))});
}
- (void)barrierAfterQueueStages:(MTLStages)after beforeStages:(MTLStages)before { _part->waits.push_back({nil, everyUnit}); }

- (void)memoryBarrierWithScope:(MTLBarrierScope)scope afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before {
    Barrier barrier;
    barrier.add(unitsOf(after), unitsOf(before));
    // The client reads its attachments as textures now, at any place: naming the vertex functions as readers takes the pass out of tile
    // memory, where only an attachment's own pixel could be read.
    if (scope & MTLBarrierScopeRenderTargets) barrier.add(bit(UnitAttachment), unitsOf(before) | bit(UnitVertex));
    record(_commands, barrier, VK_DEPENDENCY_BY_REGION_BIT);
}
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained [])resources
                             count:(NSUInteger)count
                       afterStages:(MTLRenderStages)after
                      beforeStages:(MTLRenderStages)before {
    [self memoryBarrierWithScope:MTLBarrierScopeBuffers | MTLBarrierScopeTextures afterStages:after beforeStages:before];
}
- (void)textureBarrier {
    [self memoryBarrierWithScope:MTLBarrierScopeRenderTargets afterStages:MTLRenderStageFragment beforeStages:MTLRenderStageFragment];
}
// There is nothing to split: a pass of any size goes to the GPU whole.
- (void)insertSplit {}
- (void)addSplitHandler:(void (^)(void))handler {}

// ---- counting visible samples

- (void)endQuery {
    if (_counting) vkCmdEndQuery(_commands, _queries, _queriesUsed - 1);
    _counting = false;
}

- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset {
    [self endQuery];
    if (mode == MTLVisibilityResultModeDisabled) return;
    if (!_pass->hasVisibilityBuffer()) return [_owner fail:@"setVisibilityResultMode: without a visibility result buffer"];
    if (!_queries || _queriesUsed == queriesPerPool) {
        const VkQueryPoolCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_OCCLUSION,
            .queryCount = queriesPerPool,
        };
        if (vkCreateQueryPool(_device->_gpu->handle, &info, nullptr, &_queries) != VK_SUCCESS) return [_owner failWithoutMemoryFor:@"queries"];
        _upkeep->retain(_queries);
        _queriesUsed = 0;
    }
    _part->queries.push_back({_queries, _queriesUsed, offset});
    vkCmdBeginQuery(_commands, _queries, _queriesUsed++, mode == MTLVisibilityResultModeCounting ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    _counting = true;
}

#include "RenderRefused.inc"

@end
