# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile and run NBIndirectArgumentBufferLayout and NBDeviceMethods against Metal.framework."""
from pathlib import Path
import subprocess
import sys

from submit_frontend import between, frontend_source

out, sdk = map(Path, sys.argv[1:])
repo = Path(__file__).resolve().parents[2]
frontend = frontend_source()
program = out / 'indirect-argument-layout.mm'
program.write_text('''
#import <Metal/Metal.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>
#include "NativeMetalObjects.h"

struct NmbDevice {};
struct NmbBuffer { uint64_t tag; };
struct NmbArgumentEncoder {};
struct CapturedMember {
    uint64_t offset, stride, pointer_alignment;
    uint32_t data_type, argument_index, element_type, array_length, argument_index_stride, flags;
    std::vector<CapturedMember> nested;
};
struct NmbArgumentLayout {
    uint64_t encodedLength, alignment;
    NmbArgumentLayout *nested0;
    NmbArgumentLayout *nested11;
};

static NmbDevice gDevStorage, *gDevice = &gDevStorage;
static NmbArgumentEncoder gEncStorage, gNestedEncStorage;
static unsigned gLayoutCreates, gLayoutReleases, gLayoutEncoderCalls, gArgEncoderCalls, gLogCount;
static uint64_t gReadReturn = 0x1122334455667788ULL;
static uint32_t gLastReadIndex, gLastReadDataType;
static const NmbBuffer *gLastReadBuf;
static uint64_t gLastReadOff;
static NmbArgumentLayout *gNextNested0, *gNextNested11;
static std::vector<CapturedMember> gLastCaptured;

static std::vector<CapturedMember> captureMembers(const NmbStructMember *members, size_t count) {
    std::vector<CapturedMember> out;
    for (size_t i = 0; i < count; ++i) {
        const auto &m = members[i];
        CapturedMember c{m.offset, m.stride, m.pointer_alignment, m.data_type, m.argument_index,
                         m.element_type, m.array_length, m.argument_index_stride, m.flags, {}};
        if (m.nested_count > 0) {
            assert(m.nested_members != nullptr);
            c.nested = captureMembers(m.nested_members, m.nested_count);
        }
        out.push_back(std::move(c));
    }
    return out;
}

uint64_t nmb_argument_layout_max_nesting(void) { return 64; }
NmbArgumentLayout *nmb_argument_layout_new(const NmbStructMember *members, size_t count) {
    ++gLayoutCreates;
    if (count > 0 && !members) return nullptr;
    gLastCaptured = captureMembers(members, count);
    auto *l = new NmbArgumentLayout{count ? 48u : 0u, count ? 16u : 1u, gNextNested0, gNextNested11};
    gNextNested0 = nullptr; gNextNested11 = nullptr;
    return l;
}
void nmb_argument_layout_release(NmbArgumentLayout *l) {
    if (!l) return;
    ++gLayoutReleases;
    delete l;
}
uint64_t nmb_argument_layout_encoded_length(const NmbArgumentLayout *l) { return l ? l->encodedLength : 0; }
uint64_t nmb_argument_layout_alignment(const NmbArgumentLayout *l) { return l ? l->alignment : 1; }
uint64_t nmb_argument_layout_constant_offset(const NmbArgumentLayout *l, uint32_t idx) { return (l && idx == 3) ? 32 : UINT64_MAX; }
NmbArgumentLayout *nmb_argument_layout_nested(const NmbArgumentLayout *l, uint32_t idx) {
    if (!l) return nullptr;
    if (idx == 0 && l->nested0) return new NmbArgumentLayout{l->nested0->encodedLength, l->nested0->alignment, nullptr, nullptr};
    if (idx == 11 && l->nested11) return new NmbArgumentLayout{l->nested11->encodedLength, l->nested11->alignment, nullptr, nullptr};
    return nullptr;
}
uint64_t nmb_argument_layout_read_word(const NmbArgumentLayout *l, uint32_t idx, uint32_t dt, const NmbBuffer *b, uint64_t off) {
    if (!l || !b) return 0;
    gLastReadIndex = idx; gLastReadDataType = dt; gLastReadBuf = b; gLastReadOff = off;
    return gReadReturn;
}
NmbArgumentEncoder *nmb_layout_argument_encoder(const NmbDevice *, const NmbArgumentLayout *l) {
    ++gLayoutEncoderCalls;
    return l ? &gEncStorage : nullptr;
}
NmbArgumentEncoder *nmb_argument_encoder_new(const NmbDevice *, const NmbArgumentDescriptor *, size_t) {
    ++gArgEncoderCalls;
    return &gEncStorage;
}
NmbArgumentEncoder *nmb_argument_encoder_nested(const NmbArgumentEncoder *, uint32_t idx) {
    return (idx == 0 || idx == 11) ? &gNestedEncStorage : nullptr;
}
void nmb_argument_encoder_release(NmbArgumentEncoder *) {}
static NSString *lastError() { return @"mock error"; }
static void NBLOG(NSString *, ...) { ++gLogCount; }

static id iabBufferLayoutAt(id s, SEL, NSUInteger i);
@interface NBObject : NSObject
@end
@implementation NBObject
@end
@interface NBBuffer : NBObject
@property(nonatomic) NmbBuffer *handle;
@end
@implementation NBBuffer
@end
@interface NBArgumentEncoder : NBObject
@property(nonatomic) NmbArgumentEncoder *handle;
@property(nonatomic,strong) id<MTLBuffer> argumentBuffer;
@property(nonatomic,strong) id layout;
- (id<MTLArgumentEncoder>)newArgumentEncoderForBufferAtIndex:(NSUInteger)i;
@end
@implementation NBArgumentEncoder
- (void)dealloc { nmb_argument_encoder_release(_handle); }
- (void)refused:(const char *)what { NBLOG(@"refused %s", what); }
''' + between(frontend, '- (id<MTLArgumentEncoder>)newArgumentEncoderForBufferAtIndex:', '\n@end') + '''
@end
static id<MTLArgumentEncoder> argumentEncoder(NmbArgumentEncoder *handle, const char *what) {
    if (!handle) { NBLOG(@"%s: %@", what, lastError()); return nil; }
    NBArgumentEncoder *e = [NBArgumentEncoder new];
    e.handle = handle;
    return (id<MTLArgumentEncoder>)e;
}
''' + between(frontend, '// Indirect argument buffer layout (_MTLIndirectArgumentBufferLayout SPI):', '\n// ---- events and fences ----') + '''
@interface FakePtr : MTLPointerType
@property(nonatomic) NSUInteger alignVal;
@property(nonatomic) BOOL argBuf;
@property(nonatomic,strong) MTLStructType *subStruct;
@end
@implementation FakePtr
- (NSUInteger)alignment { return _alignVal; }
- (BOOL)elementIsArgumentBuffer { return _argBuf; }
- (MTLStructType *)elementStructType { return _subStruct; }
@end
@interface FakeArray : MTLArrayType
@property(nonatomic) MTLDataType elemTypeVal;
@property(nonatomic) NSUInteger lenVal, strideVal, idxStrideVal;
@property(nonatomic,strong) FakePtr *elemPtrVal;
@property(nonatomic,strong) MTLStructType *elemStructVal;
@property(nonatomic,strong) MTLArrayType *elemArrVal;
@end
@implementation FakeArray
- (MTLDataType)elementType { return _elemTypeVal; }
- (NSUInteger)arrayLength { return _lenVal; }
- (NSUInteger)stride { return _strideVal; }
- (NSUInteger)argumentIndexStride { return _idxStrideVal; }
- (MTLPointerType *)elementPointerType { return _elemPtrVal; }
- (MTLStructType *)elementStructType { return _elemStructVal; }
- (MTLArrayType *)elementArrayType { return _elemArrVal; }
@end
@interface FakeMember : MTLStructMember
@property(nonatomic) NSUInteger offVal, idxVal;
@property(nonatomic) MTLDataType dtVal;
@property(nonatomic,strong) FakePtr *ptrVal;
@property(nonatomic,strong) FakeArray *arrVal;
@property(nonatomic,strong) MTLStructType *structVal;
@end
@implementation FakeMember
- (NSUInteger)offset { return _offVal; }
- (NSUInteger)argumentIndex { return _idxVal; }
- (MTLDataType)dataType { return _dtVal; }
- (MTLPointerType *)pointerType { return _ptrVal; }
- (MTLArrayType *)arrayType { return _arrVal; }
- (MTLStructType *)structType { return _structVal; }
@end
@interface FakeStruct : MTLStructType
@property(nonatomic,strong) NSArray<MTLStructMember *> *list;
@end
@implementation FakeStruct
- (NSArray<MTLStructMember *> *)members { return _list; }
@end

@interface FakeDevice : NSObject
@end
@implementation FakeDevice
- (id<MTLArgumentEncoder>)newArgumentEncoderWithArguments:(NSArray<MTLArgumentDescriptor *> *)arguments {
    std::vector<NmbArgumentDescriptor> raw;
    for (MTLArgumentDescriptor *a in arguments) raw.push_back({(uint32_t)a.dataType,(uint32_t)a.index,(uint32_t)a.arrayLength,(uint32_t)a.access,(uint32_t)a.textureType,(uint32_t)a.constantBlockAlignment});
    return argumentEncoder(nmb_argument_encoder_new(gDevice, raw.data(), raw.size()), "newArgumentEncoderWithArguments");
}
''' + between(frontend, '- (id)newIndirectArgumentBufferLayoutWithStructType:', '\n- (id<MTLSamplerState>)newSamplerStateWithDescriptor:') + '''
@end

int main() {
    @autoreleasepool {
        FakeDevice *dev = [FakeDevice new];
        assert([dev newIndirectArgumentBufferLayoutWithStructType:nil] == nil);

        // Verify out-of-range dataType/argumentIndex are rejected and logged via NBLOG.
        FakeMember *bad = [FakeMember new];
        bad.offVal = 0; bad.idxVal = 0; bad.dtVal = (MTLDataType)((uint64_t)UINT32_MAX + 1);
        FakeStruct *badStruct = [FakeStruct new]; badStruct.list = @[bad];
        unsigned logsBefore = gLogCount;
        assert([dev newIndirectArgumentBufferLayoutWithStructType:badStruct] == nil);
        assert(gLogCount > logsBefore);

        FakeStruct *inner = [FakeStruct new];
        FakeMember *im = [FakeMember new]; im.offVal = 0; im.idxVal = 0; im.dtVal = MTLDataTypeFloat;
        inner.list = @[im];

        FakeStruct *arrInner = [FakeStruct new];
        FakeMember *aim = [FakeMember new]; aim.offVal = 0; aim.idxVal = 0; aim.dtVal = MTLDataTypeTexture;
        arrInner.list = @[aim];

        FakePtr *ptr = [FakePtr new]; ptr.alignVal = 16; ptr.argBuf = YES; ptr.subStruct = inner;
        FakeMember *m0 = [FakeMember new]; m0.offVal = 0; m0.idxVal = 0; m0.dtVal = MTLDataTypePointer; m0.ptrVal = ptr;

        FakePtr *arrPtr = [FakePtr new]; arrPtr.alignVal = 32; arrPtr.argBuf = YES; arrPtr.subStruct = arrInner;
        FakeArray *ptrArr = [FakeArray new];
        ptrArr.elemTypeVal = MTLDataTypePointer; ptrArr.lenVal = 2; ptrArr.strideVal = 8; ptrArr.idxStrideVal = 2; ptrArr.elemPtrVal = arrPtr;
        FakeMember *m10 = [FakeMember new]; m10.offVal = 8; m10.idxVal = 10; m10.dtVal = MTLDataTypeArray; m10.arrVal = ptrArr;

        FakeArray *zeroStrideTex = [FakeArray new];
        zeroStrideTex.elemTypeVal = MTLDataTypeTexture; zeroStrideTex.lenVal = 3; zeroStrideTex.strideVal = 0; zeroStrideTex.idxStrideVal = 1;
        FakeMember *m20 = [FakeMember new]; m20.offVal = 24; m20.idxVal = 20; m20.dtVal = MTLDataTypeArray; m20.arrVal = zeroStrideTex;

        FakeMember *m3 = [FakeMember new]; m3.offVal = 32; m3.idxVal = 3; m3.dtVal = MTLDataTypeFloat4;
        FakeStruct *outer = [FakeStruct new]; outer.list = @[m0, m10, m20, m3];

        NmbArgumentLayout nestedModel0{16, 16, nullptr, nullptr};
        NmbArgumentLayout nestedModel11{8, 32, nullptr, nullptr};
        gNextNested0 = &nestedModel0;
        gNextNested11 = &nestedModel11;
        id layout = [dev newIndirectArgumentBufferLayoutWithStructType:outer];
        assert(layout != nil);

        // Verify every marshalled NmbStructMember field passed across the FFI boundary.
        assert(gLastCaptured.size() == 4);
        assert(gLastCaptured[0].offset == 0 && gLastCaptured[0].data_type == MTLDataTypePointer && gLastCaptured[0].argument_index == 0);
        assert(gLastCaptured[0].pointer_alignment == 16 && gLastCaptured[0].flags == (NMB_STRUCT_MEMBER_IS_ARG_BUFFER | NMB_STRUCT_MEMBER_HAS_NESTED_STRUCT));
        assert(gLastCaptured[0].nested.size() == 1 && gLastCaptured[0].nested[0].data_type == MTLDataTypeFloat);
        assert(gLastCaptured[1].offset == 8 && gLastCaptured[1].data_type == MTLDataTypeArray && gLastCaptured[1].argument_index == 10);
        assert(gLastCaptured[1].element_type == MTLDataTypePointer && gLastCaptured[1].array_length == 2 && gLastCaptured[1].stride == 8 && gLastCaptured[1].argument_index_stride == 2);
        assert(gLastCaptured[1].pointer_alignment == 32 && gLastCaptured[1].flags == (NMB_STRUCT_MEMBER_IS_ARG_BUFFER | NMB_STRUCT_MEMBER_HAS_NESTED_STRUCT));
        assert(gLastCaptured[1].nested.size() == 1 && gLastCaptured[1].nested[0].data_type == MTLDataTypeTexture);
        assert(gLastCaptured[2].offset == 24 && gLastCaptured[2].data_type == MTLDataTypeArray && gLastCaptured[2].stride == 0 && gLastCaptured[2].array_length == 3);
        assert(gLastCaptured[3].offset == 32 && gLastCaptured[3].data_type == MTLDataTypeFloat4 && gLastCaptured[3].argument_index == 3);

        Class base = objc_getClass("_MTLIndirectArgumentBufferLayout");
        assert(base != Nil && [layout isKindOfClass:base]);
        // Every overridden method must be a real subclass override matching _MTLIndirectArgumentBufferLayout's type encoding.
        const char *sels[] = {
            "device", "bufferLayoutMatchesFrontEndLayout", "encodedLength", "alignment",
            "constantOffsetAtIndex:", "bufferLayoutForResourceAtIndex:",
            "virtualAddressForBufferAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForTextureAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForSamplerAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForRenderPipelineAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForComputePipelineAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForIndirectCommandBufferAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForDepthStencilStateAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForVisibleFunctionTableAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForIntersectionFunctionTableAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForPrimitiveAccelerationStructureAtIndex:inIndirectArgumentBuffer:atOffset:",
            "uniqueIdentifierForInstanceAccelerationStructureAtIndex:inIndirectArgumentBuffer:atOffset:",
        };
        for (const char *name : sels) {
            SEL s = sel_registerName(name);
            Method bm = class_getInstanceMethod(base, s);
            Method sm = class_getInstanceMethod(object_getClass(layout), s);
            if (bm) {
                assert(sm && method_getImplementation(sm) != method_getImplementation(bm));
                assert(!strcmp(method_getTypeEncoding(bm), method_getTypeEncoding(sm)));
            }
        }

        assert(((id (*)(id, SEL))objc_msgSend)(layout, sel_registerName("device")) == dev);
        assert(((BOOL (*)(id, SEL))objc_msgSend)(layout, sel_registerName("bufferLayoutMatchesFrontEndLayout")) == YES);
        assert(((NSUInteger (*)(id, SEL))objc_msgSend)(layout, sel_registerName("encodedLength")) == 48);
        assert(((NSUInteger (*)(id, SEL))objc_msgSend)(layout, sel_registerName("alignment")) == 16);
        assert(((NSUInteger (*)(id, SEL, NSUInteger))objc_msgSend)(layout, sel_registerName("constantOffsetAtIndex:"), 3) == 32);
        assert(((NSUInteger (*)(id, SEL, NSUInteger))objc_msgSend)(layout, sel_registerName("constantOffsetAtIndex:"), 9) == NSUIntegerMax);

        id nested = ((id (*)(id, SEL, NSUInteger))objc_msgSend)(layout, sel_registerName("bufferLayoutForResourceAtIndex:"), 0);
        assert(nested != nil && [nested isKindOfClass:base]);
        assert(iabHolderOf(nested).structType == inner);
        assert(((id (*)(id, SEL))objc_msgSend)(nested, sel_registerName("device")) == dev);
        assert(((NSUInteger (*)(id, SEL))objc_msgSend)(nested, sel_registerName("encodedLength")) == 16);

        // Pointer array with argumentIndexStride == 2: rel/step < count must match ArgumentBufferLayout::place().
        id nestedArr = ((id (*)(id, SEL, NSUInteger))objc_msgSend)(layout, sel_registerName("bufferLayoutForResourceAtIndex:"), 11);
        assert(nestedArr != nil && [nestedArr isKindOfClass:base]);
        assert(iabHolderOf(nestedArr).structType == arrInner);
        assert(((NSUInteger (*)(id, SEL))objc_msgSend)(nestedArr, sel_registerName("alignment")) == 32);

        NmbBuffer rawBuf{1};
        NBBuffer *buf = [NBBuffer new]; buf.handle = &rawBuf;
        void *va = ((void *(*)(id, SEL, NSUInteger, id, NSUInteger))objc_msgSend)(
            layout, sel_registerName("virtualAddressForBufferAtIndex:inIndirectArgumentBuffer:atOffset:"), 0, buf, 64);
        assert((uintptr_t)va == gReadReturn && gLastReadDataType == MTLDataTypePointer && gLastReadOff == 64 && gLastReadBuf == &rawBuf);
        uint64_t tid = ((uint64_t (*)(id, SEL, NSUInteger, id, NSUInteger))objc_msgSend)(
            layout, sel_registerName("uniqueIdentifierForTextureAtIndex:inIndirectArgumentBuffer:atOffset:"), 1, buf, 12);
        assert(tid == gReadReturn && gLastReadDataType == MTLDataTypeTexture && gLastReadIndex == 1 && gLastReadOff == 12);

        id enc = [dev newArgumentEncoderWithLayout:layout];
        assert(enc != nil && [(NBArgumentEncoder *)enc layout] == layout && gLayoutEncoderCalls == 1);
        id nestedEnc = [(NBArgumentEncoder *)enc newArgumentEncoderForBufferAtIndex:0];
        assert(nestedEnc != nil && [(NBArgumentEncoder *)nestedEnc layout] != nil);
        assert(iabHolderOf([(NBArgumentEncoder *)nestedEnc layout]).structType == inner);
        assert([dev newIndirectArgumentEncoderWithLayout:layout] != nil && gLayoutEncoderCalls == 2);
        assert([dev newArgumentEncoderWithLayout:[NSObject new]] == nil);
        assert([dev newIndirectArgumentEncoderWithArguments:@[]] != nil && gArgEncoderCalls == 1);

        // Exercise real MTLStructTypeInternal through setStructType:withDevice: and dealloc on Metal.framework.
        Class realStructCls = objc_getClass("MTLStructTypeInternal");
        Class realMemberCls = objc_getClass("MTLStructMemberInternal");
        assert(realStructCls != Nil && realMemberCls != Nil);
        id rm0 = ((id (*)(id, SEL, id, NSUInteger, MTLDataType, NSUInteger, NSUInteger, NSUInteger, NSUInteger, NSUInteger, id))objc_msgSend)(
            [realMemberCls alloc],
            sel_registerName("initWithName:offset:dataType:pixelFormat:aluType:indirectArgumentIndex:render_target:raster_order_group:details:"),
            @"tex", 0, MTLDataTypeTexture, 0, 0, 0, 0, 0, nil);
        id rm1 = ((id (*)(id, SEL, id, NSUInteger, MTLDataType, NSUInteger, NSUInteger, NSUInteger, NSUInteger, NSUInteger, id))objc_msgSend)(
            [realMemberCls alloc],
            sel_registerName("initWithName:offset:dataType:pixelFormat:aluType:indirectArgumentIndex:render_target:raster_order_group:details:"),
            @"c", 16, MTLDataTypeFloat4, 0, 0, 1, 0, 0, nil);
        id __unsafe_unretained membersArr[2] = {rm0, rm1};
        MTLStructType *realStruct = ((MTLStructType *(*)(id, SEL, id __unsafe_unretained *, NSUInteger))objc_msgSend)(
            [realStructCls alloc], sel_registerName("initWithMembers:count:"), membersArr, 2);
        assert(realStruct != nil && [realStruct isKindOfClass:realStructCls]);
        id realLayout = [dev newIndirectArgumentBufferLayoutWithStructType:realStruct];
        assert(realLayout != nil && [realLayout isKindOfClass:base]);
        assert(iabHolderOf(realLayout).structType == realStruct);
        assert(gLastCaptured.size() == 2 && gLastCaptured[0].data_type == MTLDataTypeTexture && gLastCaptured[1].offset == 16 && gLastCaptured[1].data_type == MTLDataTypeFloat4);
    }
    assert(gLayoutCreates >= 2 && gLayoutReleases >= 5);
}
''')
exe = out / 'indirect-argument-layout'
subprocess.run(['xcrun', 'clang++', '-isysroot', sdk, '-std=c++17', '-fobjc-arc', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                '-I', str(repo / 'userland/metal/NativeMetal/bridge'), program,
                '-framework', 'Foundation', '-framework', 'Metal', '-o', exe], check=True)
subprocess.run([exe], check=True)
