// SPDX-License-Identifier: BSD-2-Clause-Patent
// OS switch support for ErhaiStatus: reads OS presence without touching any
// block device write path, sets ErhaiBootMailbox "request-next", and triggers
// a normal macOS restart via loginwindow kAERestart.
#import "BootSwitch.h"
#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOKitLib.h>
#include <string.h>

static NSString *canonicalSwitchTarget(NSString *target) {
    NSString *lower = [target lowercaseString];
    if ([lower isEqualToString:@"linux"] || [lower isEqualToString:@"ubuntu"]) return @"linux";
    if ([lower isEqualToString:@"android"]) return @"android";
    if ([lower isEqualToString:@"fastboot"]) return @"fastboot";
    if ([lower isEqualToString:@"none"]) return @"none";
    return nil;
}

static BOOL readMailboxBool(CFStringRef key) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiBootMailbox"));
    if (!svc) return NO;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0);
    IOObjectRelease(svc);
    if (!prop) return NO;
    BOOL have = CFGetTypeID(prop) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)prop);
    CFRelease(prop);
    return have;
}

BOOL erhaiHaveLinux(void) {
    return readMailboxBool(CFSTR("have-linux"));
}

BOOL erhaiHaveAndroid(void) {
    return readMailboxBool(CFSTR("have-android"));
}

NSString *erhaiPendingNext(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiBootMailbox"));
    if (!svc) return nil;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("pending-next"), kCFAllocatorDefault, 0);
    IOObjectRelease(svc);
    if (!prop) return nil;
    NSString *result = nil;
    if (CFGetTypeID(prop) == CFStringGetTypeID()) {
        result = [(__bridge NSString *)prop copy];
    }
    CFRelease(prop);
    return result.length > 0 ? result : nil;
}

static OSStatus sendLoginWindowRestart(void) {
    ProcessSerialNumber psn = { 0, kSystemProcess };
    AEAddressDesc targetDesc;
    OSStatus err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof(psn), &targetDesc);
    if (err != noErr) return err;

    AppleEvent event = { typeNull, NULL };
    err = AECreateAppleEvent(kCoreEventClass, kAERestart, &targetDesc,
                             kAutoGenerateReturnID, kAnyTransactionID, &event);
    AEDisposeDesc(&targetDesc);
    if (err != noErr) return err;

    err = AESendMessage(&event, NULL, kAENoReply, kAEDefaultTimeout);
    AEDisposeDesc(&event);
    return err;
}

BOOL erhaiPerformSwitch(NSString *target, BOOL restart, NSString **errorOut) {
    NSString *canonical = canonicalSwitchTarget(target);
    if (!canonical) {
        if (errorOut) *errorOut = [NSString stringWithFormat:@"Unknown boot target '%@'", target];
        return NO;
    }

    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiBootMailbox"));
    if (!svc) {
        if (errorOut) *errorOut = @"ErhaiBootMailbox kernel service is not available";
        return NO;
    }

    NSDictionary *props = @{ @"request-next": canonical };
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, (__bridge CFDictionaryRef)props);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        if (errorOut) {
            *errorOut = [NSString stringWithFormat:@"ErhaiBootMailbox rejected request-next=%@ (0x%x)", canonical, kr];
        }
        return NO;
    }

    if (restart && ![canonical isEqualToString:@"none"]) {
        OSStatus err = sendLoginWindowRestart();
        if (err != noErr) {
            if (errorOut) {
                *errorOut = [NSString stringWithFormat:@"Failed to send restart event to loginwindow (%d)", (int)err];
            }
            return NO;
        }
    }
    return YES;
}
