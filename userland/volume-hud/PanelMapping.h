// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "PanelKeys.h"
#import <IOKit/hidsystem/IOHIDEventSystemClient.h>
#import <IOKit/hidsystem/IOHIDServiceClient.h>
#import <IOKit/hidsystem/IOHIDParameter.h>
#import <IOKit/hid/IOHIDProperties.h>
#import <CoreGraphics/CoreGraphics.h>

static NSArray *hudRules(void) {
    // IOHIDKeyboardFilter::processKeyMappings drops the zero destination.
    // IOHIDQueue still receives the corresponding original element values.
    uint64_t page = (uint64_t)kHIDPage_Consumer << 32;
    return @[@{@kIOHIDKeyboardModifierMappingSrcKey: @(page | kHIDUsage_Csmr_VolumeIncrement),
               @kIOHIDKeyboardModifierMappingDstKey: @0},
             @{@kIOHIDKeyboardModifierMappingSrcKey: @(page | kHIDUsage_Csmr_VolumeDecrement),
               @kIOHIDKeyboardModifierMappingDstKey: @0}];
}
static BOOL isHUDMap(id value) {
    NSArray *ours = hudRules();
    return [value isKindOfClass:NSArray.class] && [value count] == 2 &&
           [value containsObject:ours[0]] && [value containsObject:ours[1]];
}
static id valueForService(IOHIDServiceClientRef s, NSString *key) {
    return CFBridgingRelease(IOHIDServiceClientCopyProperty(s, (__bridge CFStringRef)key));
}
static BOOL hasExpectedIdentity(IOHIDServiceClientRef s) {
    NSDictionary *expected = identity();
    for (NSString *k in expected) if (![expected[k] isEqual:valueForService(s, k)]) return NO;
    return YES;
}

@interface PanelMapping : NSObject {
    id systemClient, selectedService;
    BOOL acquired;
}
- (BOOL)acquire;
- (BOOL)ownsRules;
- (BOOL)restore;
@end

@implementation PanelMapping
- (BOOL)locate {
    systemClient = CFBridgingRelease(IOHIDEventSystemClientCreateSimpleClient(NULL));
    if (!systemClient) return NO;
    NSArray *all = CFBridgingRelease(IOHIDEventSystemClientCopyServices((__bridge IOHIDEventSystemClientRef)systemClient));
    id candidate = nil;
    for (id obj in all) {
        if (!hasExpectedIdentity((__bridge IOHIDServiceClientRef)obj)) continue;
        if (candidate) return NO;
        candidate = obj;
    }
    selectedService = candidate;
    return selectedService != nil;
}
- (id)mapping {
    return valueForService((__bridge IOHIDServiceClientRef)selectedService, @kIOHIDUserKeyUsageMapKey);
}
- (BOOL)write:(NSArray *)rules {
    return IOHIDServiceClientSetProperty((__bridge IOHIDServiceClientRef)selectedService,
                                        CFSTR(kIOHIDUserKeyUsageMapKey), (__bridge CFArrayRef)rules);
}
- (BOOL)ownsRules {
    return acquired && isHUDMap([self mapping]);
}
- (BOOL)acquire {
    if (acquired) return [self ownsRules];
    if (![self locate]) return NO;
    id existing = [self mapping];
    if (existing && (![existing isKindOfClass:NSArray.class] || [existing count])) return NO;
    acquired = [self write:hudRules()];
    return [self ownsRules];
}
- (BOOL)restore {
    if (!acquired) return YES;
    if ([self ownsRules] && (![self write:@[]] || [self ownsRules])) return NO;
    acquired = NO;
    selectedService = nil;
    systemClient = nil;
    return YES;
}
@end

static BOOL activeConsole(void) {
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    return [session[(__bridge NSString *)kCGSessionOnConsoleKey] boolValue] &&
        ![session[@"CGSSessionScreenIsLocked"] boolValue];
}
