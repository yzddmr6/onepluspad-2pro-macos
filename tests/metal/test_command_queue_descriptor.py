# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the installed queue factories and exercise them with Metal descriptors."""
from pathlib import Path
import subprocess
import sys

from submit_frontend import between, frontend_source


frontend = frontend_source()
device = between(frontend, '@implementation NBDeviceMethods', '\n@end')
plain = '- (id<MTLCommandQueue>)newCommandQueue {'
counted = '- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:'
described = '- (id<MTLCommandQueue>)newCommandQueueWithDescriptor:'
assert described in device, 'NBDeviceMethods lacks newCommandQueueWithDescriptor:'
assert device.index(described) > device.index(counted)
assert 'newCommandQueueWithDescriptor:' not in between(frontend, '- (id)newTextureLayoutWithDescriptor:', counted)


def method(signature):
    return between(device, signature, '\n}') + '\n}\n'


if sys.argv[1:] == ['--verify-frontend']:
    descriptor = ''.join(method(described).split())
    assert 'if(!descriptor)returnnil;' in descriptor
    assert 'sel_registerName("maxCommandBufferCount")' in descriptor
    assert ('count=[descriptorrespondsToSelector:maxCountSel]'
            '?((NSUInteger(*)(id,SEL))objc_msgSend)(descriptor,maxCountSel):0;') in descriptor
    assert ('returncount?[(id<MTLDevice>)selfnewCommandQueueWithMaxCommandBufferCount:count]'
            ':[(id<MTLDevice>)selfnewCommandQueue];') in descriptor
    assert 'if(!handle){NBLOG(@"native-metal: command queue refused: %@",lastError());return nil;}' in method(plain)
    sys.exit(0)

out, sdk = map(Path, sys.argv[1:])
program = out / 'command-queue-descriptor.mm'
program.write_text('''
#import <Metal/Metal.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <atomic>
#include <cassert>
#include <cstring>

struct NmbDevice {};
struct NmbQueue {};
static NmbDevice deviceStorage, *gDevice = &deviceStorage;
static NmbQueue queueStorage;
static unsigned plainCalls, countedCalls, logs;
static size_t lastCount;
static bool refuse;
static NmbQueue *nmb_queue_new(NmbDevice *) {
    ++plainCalls;
    return refuse ? nullptr : &queueStorage;
}
static NmbQueue *nmb_queue_new_with_max_command_buffer_count(NmbDevice *, size_t count) {
    ++countedCalls;
    lastCount = count;
    return refuse ? nullptr : &queueStorage;
}
static NSString *lastError() { return @"refused"; }
static void NBLOG(NSString *, NSString *) { ++logs; }
static bool iconMetalTrace() { return false; }
static void iconMetalText(const char *) {}

@interface NBQueue : NSObject
@property(nonatomic) NmbQueue *handle;
@end
@implementation NBQueue
@end
@interface NBDeviceMethods : NSObject
@end
@implementation NBDeviceMethods
''' + method(plain) + method(counted) + method(described) + '''
@end

int main() {
    @autoreleasepool {
        NBDeviceMethods *device = [NBDeviceMethods new];
        SEL selector = @selector(newCommandQueueWithDescriptor:);
        Method factory = class_getInstanceMethod(NBDeviceMethods.class, selector);
        assert(factory && !strcmp(method_getTypeEncoding(factory), "@24@0:8@16"));
        const char *expected = protocol_getMethodDescription(@protocol(MTLDevice), selector, YES, YES).types;
        if (!expected) expected = protocol_getMethodDescription(@protocol(MTLDevice), selector, NO, YES).types;
        if (expected) assert(!strcmp(method_getTypeEncoding(factory), expected));

        assert([device newCommandQueueWithDescriptor:nil] == nil);
        assert(!plainCalls && !countedCalls && !logs);
        id descriptor = [NSClassFromString(@"MTLCommandQueueDescriptor") new];
        assert(descriptor != nil);
        assert([device newCommandQueueWithDescriptor:descriptor] != nil);
        assert(countedCalls == 1 && lastCount == 64 && !plainCalls);
        [descriptor setValue:@128 forKey:@"maxCommandBufferCount"];
        assert([device newCommandQueueWithDescriptor:descriptor] != nil);
        assert(countedCalls == 2 && lastCount == 128 && !plainCalls);
        [descriptor setValue:@0 forKey:@"maxCommandBufferCount"];
        assert([device newCommandQueueWithDescriptor:descriptor] != nil);
        assert(plainCalls == 1 && countedCalls == 2);
        assert([device newCommandQueueWithDescriptor:[NSObject new]] != nil);
        assert(plainCalls == 2 && countedCalls == 2 && !logs);

        refuse = true;
        assert([device newCommandQueue] == nil && plainCalls == 3 && logs == 1);
        assert([device newCommandQueueWithDescriptor:descriptor] == nil && plainCalls == 4 && logs == 2);
        [descriptor setValue:@128 forKey:@"maxCommandBufferCount"];
        assert([device newCommandQueueWithDescriptor:descriptor] == nil && countedCalls == 3 && logs == 3);
    }
}
''')
exe = out / 'command-queue-descriptor'
subprocess.run(['xcrun', 'clang++', '-isysroot', sdk, '-std=c++17', '-fobjc-arc', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all', program,
                '-framework', 'Foundation', '-framework', 'Metal', '-o', exe], check=True)
subprocess.run([exe], check=True)
