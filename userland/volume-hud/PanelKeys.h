// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Foundation/Foundation.h>
#import <IOKit/hid/IOHIDLib.h>
#import <IOKit/hid/IOHIDUsageTables.h>

// Match the SPMI device in ErhaiButtons.cpp:172-179 and HidReports.h:14-44.
static NSDictionary *identity(void) {
    return @{@"VendorID": @0x1af4, @"ProductID": @0x5042, @"LocationID": @0x50490000,
             @"Product": @"Erhai Buttons", @"Transport": @"SPMI",
             @"PrimaryUsagePage": @12, @"PrimaryUsage": @1};
}

typedef void (^PanelKeyHandler)(unsigned, BOOL);
@interface PanelKeys : NSObject {
    IOHIDManagerRef manager;
    IOHIDDeviceRef device;
    IOHIDQueueRef queue;
    NSArray *buttons;
    PanelKeyHandler callback;
}
- (BOOL)open:(PanelKeyHandler)handler;
- (BOOL)stillHeld:(unsigned)usage;
- (void)close;
@end

@implementation PanelKeys
- (BOOL)stillHeld:(unsigned)usage {
    if (!device) return NO;
    for (id candidate in buttons) {
        IOHIDElementRef element=(__bridge IOHIDElementRef)candidate;
        if (IOHIDElementGetUsage(element)!=usage) continue;
        IOHIDValueRef v=NULL;
        return IOHIDDeviceGetValueWithOptions(device,element,&v,kIOHIDDeviceGetValueWithoutUpdate)==kIOReturnSuccess &&
            v && IOHIDValueGetIntegerValue(v)!=0;
    }
    return NO;
}
- (void)drain {
    @autoreleasepool {
        IOHIDValueRef value;
        while (queue && (value=IOHIDQueueCopyNextValueWithTimeout(queue,0))) {
            IOHIDElementRef element=IOHIDValueGetElement(value);
            unsigned usage=IOHIDElementGetUsage(element);
            BOOL down=IOHIDValueGetIntegerValue(value)!=0;
            BOOL good=IOHIDElementGetUsagePage(element)==kHIDPage_Consumer &&
                 (usage==kHIDUsage_Csmr_VolumeIncrement || usage==kHIDUsage_Csmr_VolumeDecrement);
            CFRelease(value);
            if (good && callback) callback(usage,down);
        }
    }
}
static void gotKey(void *context, IOReturn result, void *sender) {
    (void)sender;
    if (result==kIOReturnSuccess) [(__bridge PanelKeys *)context drain];
}
- (BOOL)open:(PanelKeyHandler)handler {
    manager=IOHIDManagerCreate(kCFAllocatorDefault,kIOHIDOptionsTypeNone);
    if (!manager) return NO;
    IOHIDManagerSetDeviceMatching(manager,(__bridge CFDictionaryRef)identity());
    NSSet *devices=CFBridgingRelease(IOHIDManagerCopyDevices(manager));
    if (devices.count!=1) return NO;
    IOHIDDeviceRef candidate=(__bridge IOHIDDeviceRef)devices.anyObject;
    if (IOHIDDeviceOpen(candidate,kIOHIDOptionsTypeNone)) return NO;
    device=(IOHIDDeviceRef)CFRetain(candidate);
    queue=IOHIDQueueCreate(kCFAllocatorDefault,device,32,kIOHIDOptionsTypeNone);
    if (!queue) return NO;
    NSMutableArray *elements=[NSMutableArray new];
    for (NSNumber *usage in @[@(kHIDUsage_Csmr_VolumeIncrement),@(kHIDUsage_Csmr_VolumeDecrement)]) {
        NSDictionary *criteria=@{@kIOHIDElementUsagePageKey:@(kHIDPage_Consumer),@kIOHIDElementUsageKey:usage};
        NSArray *items=CFBridgingRelease(IOHIDDeviceCopyMatchingElements(device,(__bridge CFDictionaryRef)criteria,0));
        if(items.count!=1) return NO;
        IOHIDElementRef e=(__bridge IOHIDElementRef)items.firstObject;
        if(IOHIDElementGetType(e)!=kIOHIDElementTypeInput_Button) return NO;
        IOHIDQueueAddElement(queue,e);
        if (!IOHIDQueueContainsElement(queue,e)) return NO;
        [elements addObject:items.firstObject];
    }
    buttons=elements.copy;
    callback=[handler copy];
    IOHIDQueueRegisterValueAvailableCallback(queue,gotKey,(__bridge void *)self);
    IOHIDQueueScheduleWithRunLoop(queue,CFRunLoopGetMain(),kCFRunLoopCommonModes);
    IOHIDQueueStart(queue);
    return YES;
}
- (void)close {
    callback=nil;
    buttons=nil;
    if (queue) {
        IOHIDQueueStop(queue);
        IOHIDQueueUnscheduleFromRunLoop(queue,CFRunLoopGetMain(),kCFRunLoopCommonModes);
        CFRelease(queue);
        queue=NULL;
    }
    if (device) {
        IOHIDDeviceClose(device,kIOHIDOptionsTypeNone);
        CFRelease(device);
        device=NULL;
    }
    if (manager) { CFRelease(manager); manager=NULL; }
}
- (void)dealloc { [self close]; }
@end
