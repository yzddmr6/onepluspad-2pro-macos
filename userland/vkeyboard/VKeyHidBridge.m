// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "VKeyHidBridge.h"
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/hid/IOHIDDevice.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hid/IOHIDManager.h>
#import <unistd.h>

typedef struct {
    uint8_t hid;
    uint8_t extraMods;
} ActiveKeySlot;

@interface VKeyHidBridge () {
    IOHIDManagerRef _ctrlMgr;
    IOHIDDeviceRef _ctrlDev;
    IOHIDManagerRef _extKbdMgr;
    NSMutableSet<NSValue *> *_extKbds;
    BOOL _coverAttached;

    uint8_t _baseMods;
    ActiveKeySlot _slots[6];
    size_t _slotCount;
    IOReturn _lastReportErr;

    NSTimer *_pollTimer;
    BOOL _lastEditable;
    BOOL _lastSecure;
    uint64_t _lastKeyChangeMs;
    id _tisObserver;
    id _mouseMonitor;
    AXObserverRef _axObserver;
    pid_t _axPid;
    AXUIElementRef _axAppElem;
    NSString *_lastLoggedRole;
}
@property (nonatomic, readwrite) BOOL hidConnected;
@property (nonatomic, readwrite) BOOL hasExternalKeyboard;
@property (nonatomic, readwrite) BOOL accessibilityTrusted;
@property (nonatomic, readwrite) uint32_t injectCount;
@end

static uint64_t nowMs(void) {
    return (uint64_t)(CACurrentMediaTime() * 1000.0);
}

static uint32_t hidUintProp(IOHIDDeviceRef dev, CFStringRef key) {
    CFTypeRef v = IOHIDDeviceGetProperty(dev, key);
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID()) return 0;
    int32_t out = 0;
    CFNumberGetValue((CFNumberRef)v, kCFNumberSInt32Type, &out);
    return (uint32_t)out;
}

static BOOL hidBoolProp(IOHIDDeviceRef dev, CFStringRef key) {
    CFTypeRef v = IOHIDDeviceGetProperty(dev, key);
    return v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)v);
}

static BOOL isIgnoredKeyboard(IOHIDDeviceRef dev) {
    if (!dev) return YES;
    if (hidBoolProp(dev, CFSTR(kIOHIDBuiltInKey))) return YES;
    uint32_t vid = hidUintProp(dev, CFSTR(kIOHIDVendorIDKey));
    uint32_t pid = hidUintProp(dev, CFSTR(kIOHIDProductIDKey));
    if (vid == VKEY_KBD_VID && pid == VKEY_KBD_PID) return YES;
    if (vid == VKEY_CTRL_VID && pid == VKEY_CTRL_PID) return YES;
    uint32_t page = hidUintProp(dev, CFSTR(kIOHIDPrimaryUsagePageKey));
    uint32_t usage = hidUintProp(dev, CFSTR(kIOHIDPrimaryUsageKey));
    if (page != 0x01 || usage != 0x06) return YES;
    CFTypeRef prod = IOHIDDeviceGetProperty(dev, CFSTR(kIOHIDProductKey));
    if (prod && CFGetTypeID(prod) == CFStringGetTypeID() &&
        CFStringCompare((CFStringRef)prod, CFSTR("OPD2515 Virtual Keyboard"), 0) == kCFCompareEqualTo) {
        return YES;
    }
    return NO;
}

static BOOL queryCoverAttached(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiKeyboard"));
    if (!svc) return NO;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("erhai-keyboard-attached"), kCFAllocatorDefault, 0);
    IOObjectRelease(svc);
    BOOL attached = prop && CFGetTypeID(prop) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)prop);
    if (prop) CFRelease(prop);
    return attached;
}

static CGEventFlags modsToCGFlags(uint8_t mods) {
    CGEventFlags f = 0;
    if (mods & (VKEY_MOD_LCTRL | VKEY_MOD_RCTRL)) f |= kCGEventFlagMaskControl;
    if (mods & (VKEY_MOD_LSHIFT | VKEY_MOD_RSHIFT)) f |= kCGEventFlagMaskShift;
    if (mods & (VKEY_MOD_LALT | VKEY_MOD_RALT)) f |= kCGEventFlagMaskAlternate;
    if (mods & (VKEY_MOD_LGUI | VKEY_MOD_RGUI)) f |= kCGEventFlagMaskCommand;
    return f;
}

static void onCtrlMatched(void *ctx, IOReturn result, void *sender, IOHIDDeviceRef dev) {
    (void)result; (void)sender;
    VKeyHidBridge *self = (__bridge VKeyHidBridge *)ctx;
    [self performSelectorOnMainThread:@selector(attachControlDevice:)
                           withObject:(__bridge id)dev
                        waitUntilDone:NO];
}

static void onCtrlRemoved(void *ctx, IOReturn result, void *sender, IOHIDDeviceRef dev) {
    (void)result; (void)sender;
    VKeyHidBridge *self = (__bridge VKeyHidBridge *)ctx;
    [self performSelectorOnMainThread:@selector(detachControlDevice:)
                           withObject:(__bridge id)dev
                        waitUntilDone:NO];
}

static void onExtMatched(void *ctx, IOReturn result, void *sender, IOHIDDeviceRef dev) {
    (void)result; (void)sender;
    VKeyHidBridge *self = (__bridge VKeyHidBridge *)ctx;
    [self performSelectorOnMainThread:@selector(addExtKbd:)
                           withObject:[NSValue valueWithPointer:dev]
                        waitUntilDone:NO];
}

static void onExtRemoved(void *ctx, IOReturn result, void *sender, IOHIDDeviceRef dev) {
    (void)result; (void)sender;
    VKeyHidBridge *self = (__bridge VKeyHidBridge *)ctx;
    [self performSelectorOnMainThread:@selector(removeExtKbd:)
                           withObject:[NSValue valueWithPointer:dev]
                        waitUntilDone:NO];
}

@implementation VKeyHidBridge

- (instancetype)init {
    self = [super init];
    if (self) {
        _extKbds = [NSMutableSet set];
    }
    return self;
}

- (void)dealloc {
    [self stop];
}

- (NSString *)statusSummary {
    if (self.hidConnected) {
        return [NSString stringWithFormat:@"内核 HID 已连接 (已发送 %u)", self.injectCount];
    }
    if (_lastReportErr != kIOReturnSuccess) {
        return [NSString stringWithFormat:@"CGEvent 回退 (HID err %#x)", (unsigned)_lastReportErr];
    }
    return @"CGEvent 回退 (未找到 Opd2515TouchHid)";
}

- (void)start {
    if (_ctrlMgr) return;
    _ctrlMgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (_ctrlMgr) {
        NSDictionary *match = @{
            @(kIOHIDVendorIDKey): @(VKEY_CTRL_VID),
            @(kIOHIDProductIDKey): @(VKEY_CTRL_PID),
        };
        IOHIDManagerSetDeviceMatching(_ctrlMgr, (__bridge CFDictionaryRef)match);
        IOHIDManagerRegisterDeviceMatchingCallback(_ctrlMgr, onCtrlMatched, (__bridge void *)self);
        IOHIDManagerRegisterDeviceRemovalCallback(_ctrlMgr, onCtrlRemoved, (__bridge void *)self);
        IOHIDManagerScheduleWithRunLoop(_ctrlMgr, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
        IOHIDManagerOpen(_ctrlMgr, kIOHIDOptionsTypeNone);
        CFSetRef devs = IOHIDManagerCopyDevices(_ctrlMgr);
        if (devs) {
            CFIndex n = CFSetGetCount(devs);
            if (n > 0) {
                const void *vals[8];
                CFSetGetValues(devs, n > 8 ? NULL : vals);
                if (n <= 8) [self attachControlDevice:(__bridge id)vals[0]];
            }
            CFRelease(devs);
        }
    }

    _extKbdMgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (_extKbdMgr) {
        NSDictionary *match = @{
            @(kIOHIDDeviceUsagePageKey): @(0x01),
            @(kIOHIDDeviceUsageKey): @(0x06),
        };
        IOHIDManagerSetDeviceMatching(_extKbdMgr, (__bridge CFDictionaryRef)match);
        IOHIDManagerRegisterDeviceMatchingCallback(_extKbdMgr, onExtMatched, (__bridge void *)self);
        IOHIDManagerRegisterDeviceRemovalCallback(_extKbdMgr, onExtRemoved, (__bridge void *)self);
        IOHIDManagerScheduleWithRunLoop(_extKbdMgr, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
        IOHIDManagerOpen(_extKbdMgr, kIOHIDOptionsTypeNone);
        CFSetRef extDevs = IOHIDManagerCopyDevices(_extKbdMgr);
        if (extDevs) {
            CFIndex n = CFSetGetCount(extDevs);
            if (n > 0 && n <= 32) {
                const void *vals[32];
                CFSetGetValues(extDevs, vals);
                for (CFIndex i = 0; i < n; ++i) {
                    IOHIDDeviceRef d = (IOHIDDeviceRef)vals[i];
                    if (!isIgnoredKeyboard(d)) {
                        [_extKbds addObject:[NSValue valueWithPointer:d]];
                    }
                }
            }
            CFRelease(extDevs);
        }
    }

    __weak typeof(self) weakSelf = self;
    _tisObserver = [[NSDistributedNotificationCenter defaultCenter]
        addObserverForName:(__bridge NSString *)kTISNotifySelectedKeyboardInputSourceChanged
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification * _Nonnull note) {
        (void)note;
        __strong typeof(weakSelf) s = weakSelf;
        if (s && s.onInputSourceChanged) {
            s.onInputSourceChanged([s currentInputSourceBadge]);
        }
    }];

    _coverAttached = queryCoverAttached();
    self.accessibilityTrusted = AXIsProcessTrusted();
    [self refreshExternalKeyboardState];
    [self refreshFrontmostApp];

    _pollTimer = [NSTimer scheduledTimerWithTimeInterval:0.35
                                                 repeats:YES
                                                   block:^(NSTimer * _Nonnull timer) {
        (void)timer;
        [weakSelf pollState];
    }];

    // Re-evaluate focus shortly after any global click/tap (web views, Electron,
    // Spotlight, and some Cocoa fields focus asynchronously after mouseDown).
    _mouseMonitor = [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskLeftMouseDown
                                                           handler:^(NSEvent * _Nonnull ev) {
        (void)ev;
        __strong typeof(weakSelf) s = weakSelf;
        if (!s) return;
        const int64_t delaysMs[3] = {80, 220, 450};
        for (int i = 0; i < 3; ++i) {
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delaysMs[i] * NSEC_PER_MSEC),
                           dispatch_get_main_queue(), ^{
                [weakSelf evaluateFocusNow];
            });
        }
    }];
}

- (void)detachAxObserver {
    if (_axObserver && _axAppElem) {
        AXObserverRemoveNotification(_axObserver, _axAppElem, kAXFocusedUIElementChangedNotification);
        AXObserverRemoveNotification(_axObserver, _axAppElem, kAXSelectedTextChangedNotification);
    }
    if (_axObserver) {
        CFRunLoopRemoveSource(CFRunLoopGetMain(), AXObserverGetRunLoopSource(_axObserver), kCFRunLoopDefaultMode);
        CFRelease(_axObserver);
        _axObserver = NULL;
    }
    if (_axAppElem) {
        CFRelease(_axAppElem);
        _axAppElem = NULL;
    }
    _axPid = 0;
}

- (void)stop {
    [_pollTimer invalidate];
    _pollTimer = nil;
    [self detachAxObserver];
    if (_tisObserver) {
        [[NSDistributedNotificationCenter defaultCenter] removeObserver:_tisObserver];
        _tisObserver = nil;
    }
    if (_mouseMonitor) {
        [NSEvent removeMonitor:_mouseMonitor];
        _mouseMonitor = nil;
    }
    [self clearAllKeys];
    if (_ctrlDev) {
        IOHIDDeviceClose(_ctrlDev, kIOHIDOptionsTypeNone);
        CFRelease(_ctrlDev);
        _ctrlDev = NULL;
    }
    if (_ctrlMgr) {
        IOHIDManagerClose(_ctrlMgr, kIOHIDOptionsTypeNone);
        CFRelease(_ctrlMgr);
        _ctrlMgr = NULL;
    }
    if (_extKbdMgr) {
        IOHIDManagerClose(_extKbdMgr, kIOHIDOptionsTypeNone);
        CFRelease(_extKbdMgr);
        _extKbdMgr = NULL;
    }
    [_extKbds removeAllObjects];
    self.hidConnected = NO;
}

- (void)attachControlDevice:(id)obj {
    IOHIDDeviceRef dev = (__bridge IOHIDDeviceRef)obj;
    if (!dev || _ctrlDev == dev) return;
    if (_ctrlDev) {
        CFRelease(_ctrlDev);
        _ctrlDev = NULL;
    }
    CFRetain(dev);
    IOReturn rc = IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone);
    if (rc == kIOReturnSuccess || rc == kIOReturnExclusiveAccess) {
        _ctrlDev = dev;
        _lastReportErr = kIOReturnSuccess;
        self.hidConnected = YES;
        fprintf(stderr, "ErhaiVKeyboard: attached Opd2515TouchHid (rc=%#x)\n", (unsigned)rc);
    } else {
        _lastReportErr = rc;
        CFRelease(dev);
        self.hidConnected = NO;
        fprintf(stderr, "ErhaiVKeyboard: failed to open Opd2515TouchHid (rc=%#x)\n", (unsigned)rc);
    }
    if (self.onStateChanged) self.onStateChanged();
}

- (void)detachControlDevice:(id)obj {
    IOHIDDeviceRef dev = (__bridge IOHIDDeviceRef)obj;
    if (_ctrlDev && (!dev || _ctrlDev == dev)) {
        CFRelease(_ctrlDev);
        _ctrlDev = NULL;
        self.hidConnected = NO;
        if (self.onStateChanged) self.onStateChanged();
    }
}

- (void)addExtKbd:(NSValue *)val {
    IOHIDDeviceRef dev = (IOHIDDeviceRef)val.pointerValue;
    if (isIgnoredKeyboard(dev)) return;
    [_extKbds addObject:val];
    [self refreshExternalKeyboardState];
}

- (void)removeExtKbd:(NSValue *)val {
    [_extKbds removeObject:val];
    [self refreshExternalKeyboardState];
}

- (void)refreshExternalKeyboardState {
    BOOL has = _coverAttached || (_extKbds.count > 0);
    if (has != self.hasExternalKeyboard) {
        self.hasExternalKeyboard = has;
        if (self.onExternalKeyboardChanged) self.onExternalKeyboardChanged(has);
        if (self.onStateChanged) self.onStateChanged();
    }
}

- (BOOL)sendHidPacket:(const uint8_t[12])pkt {
    IOHIDDeviceRef dev = _ctrlDev;
    if (!dev || !self.hidConnected) return NO;
    IOReturn rc = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, VKEY_CTRL_REPORT_INJECT, pkt, 12);
    if (rc != kIOReturnSuccess) {
        rc = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, VKEY_CTRL_REPORT_INJECT, pkt + 1, 11);
    }
    if (rc == kIOReturnSuccess) {
        _lastReportErr = kIOReturnSuccess;
        self.injectCount += 1;
        return YES;
    }
    _lastReportErr = rc;
    fprintf(stderr, "ErhaiVKeyboard: IOHIDDeviceSetReport failed (%#x)\n", (unsigned)rc);
    return NO;
}

- (void)postCGKey:(uint8_t)hid mods:(uint8_t)mods down:(BOOL)down {
    uint16_t kc = vkey_hid_to_cgkeycode(hid);
    if (kc == 0xffffu) return;
    CGEventSourceRef src = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    CGEventRef ev = CGEventCreateKeyboardEvent(src, (CGKeyCode)kc, down);
    if (ev) {
        CGEventSetFlags(ev, modsToCGFlags(mods));
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
    if (src) CFRelease(src);
}

- (void)flushKeyStateWithFallbackHid:(uint8_t)hid mods:(uint8_t)mods down:(BOOL)down hasEvent:(BOOL)hasEvent {
    uint8_t keys[6] = {0, 0, 0, 0, 0, 0};
    uint8_t effMods = _baseMods;
    for (size_t i = 0; i < _slotCount && i < 6; ++i) {
        keys[i] = _slots[i].hid;
        effMods |= _slots[i].extraMods;
    }
    uint8_t pkt[12];
    vkey_encode_keys(effMods, keys, pkt);
    _lastKeyChangeMs = (_slotCount > 0 || effMods != 0) ? nowMs() : 0;
    if (![self sendHidPacket:pkt] && hasEvent) {
        [self postCGKey:hid mods:(mods | _baseMods) down:down];
    }
}

- (void)setBaseModifiers:(uint8_t)mods {
    if (_baseMods == mods) return;
    _baseMods = mods;
    [self flushKeyStateWithFallbackHid:0 mods:mods down:NO hasEvent:NO];
}

- (void)pressHidKey:(uint8_t)hid extraMods:(uint8_t)extraMods {
    if (hid == VHID_NONE) return;
    for (size_t i = 0; i < _slotCount; ++i) {
        if (_slots[i].hid == hid) return;
    }
    if (_slotCount < 6) {
        _slots[_slotCount++] = (ActiveKeySlot){hid, extraMods};
    } else {
        // Evict oldest slot on >6KRO.
        memmove(&_slots[0], &_slots[1], 5 * sizeof(ActiveKeySlot));
        _slots[5] = (ActiveKeySlot){hid, extraMods};
    }
    [self flushKeyStateWithFallbackHid:hid mods:extraMods down:YES hasEvent:YES];
}

- (void)releaseHidKey:(uint8_t)hid {
    if (hid == VHID_NONE) return;
    uint8_t extra = 0;
    BOOL found = NO;
    for (size_t i = 0; i < _slotCount; ++i) {
        if (_slots[i].hid == hid) {
            extra = _slots[i].extraMods;
            memmove(&_slots[i], &_slots[i + 1], (_slotCount - i - 1) * sizeof(ActiveKeySlot));
            _slotCount -= 1;
            found = YES;
            break;
        }
    }
    if (found) {
        [self flushKeyStateWithFallbackHid:hid mods:extra down:NO hasEvent:YES];
    }
}

- (void)tapHidKey:(uint8_t)hid extraMods:(uint8_t)extraMods {
    if (hid == VHID_NONE) return;
    [self pressHidKey:hid extraMods:extraMods];
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(16 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        [weakSelf releaseHidKey:hid];
    });
}

- (void)tapConsumer:(uint16_t)usage {
    if (!usage) return;
    uint8_t pkt[12];
    vkey_encode_consumer(usage, pkt);
    (void)[self sendHidPacket:pkt];
}

- (void)clearAllKeys {
    _baseMods = 0;
    _slotCount = 0;
    _lastKeyChangeMs = 0;
    uint8_t pkt[12];
    vkey_encode_clear(pkt);
    (void)[self sendHidPacket:pkt];
}

- (void)cycleInputSource {
    NSDictionary *filter = @{
        (__bridge NSString *)kTISPropertyInputSourceCategory: (__bridge NSString *)kTISCategoryKeyboardInputSource,
        (__bridge NSString *)kTISPropertyInputSourceIsSelectCapable: @YES,
        (__bridge NSString *)kTISPropertyInputSourceIsEnabled: @YES,
    };
    CFArrayRef rawList = TISCreateInputSourceList((__bridge CFDictionaryRef)filter, false);
    if (!rawList) return;
    NSMutableArray *sources = [NSMutableArray array];
    CFIndex rawCount = CFArrayGetCount(rawList);
    for (CFIndex i = 0; i < rawCount; ++i) {
        TISInputSourceRef item = (TISInputSourceRef)CFArrayGetValueAtIndex(rawList, i);
        CFStringRef typ = TISGetInputSourceProperty(item, kTISPropertyInputSourceType);
        if (typ && (CFStringCompare(typ, kTISTypeKeyboardLayout, 0) == kCFCompareEqualTo ||
                    CFStringCompare(typ, kTISTypeKeyboardInputMode, 0) == kCFCompareEqualTo)) {
            [sources addObject:(__bridge id)item];
        }
    }
    CFRelease(rawList);

    OSStatus err = noErr;
    if (sources.count > 1) {
        TISInputSourceRef cur = TISCopyCurrentKeyboardInputSource();
        CFStringRef curID = cur ? TISGetInputSourceProperty(cur, kTISPropertyInputSourceID) : NULL;
        NSUInteger curIdx = 0;
        if (curID) {
            for (NSUInteger i = 0; i < sources.count; ++i) {
                TISInputSourceRef item = (__bridge TISInputSourceRef)sources[i];
                CFStringRef itemID = TISGetInputSourceProperty(item, kTISPropertyInputSourceID);
                if (itemID && CFStringCompare(curID, itemID, 0) == kCFCompareEqualTo) {
                    curIdx = i;
                    break;
                }
            }
        }
        if (cur) CFRelease(cur);
        TISInputSourceRef next = (__bridge TISInputSourceRef)sources[(curIdx + 1) % sources.count];
        err = TISSelectInputSource(next);
        if (err != noErr) {
            fprintf(stderr, "ErhaiVKeyboard: TISSelectInputSource failed (%d), falling back to Ctrl+Space\n", (int)err);
            [self tapHidKey:VHID_SPACE extraMods:VKEY_MOD_LCTRL];
        }
    } else {
        fprintf(stderr, "ErhaiVKeyboard: only %lu enabled keyboard input source(s)\n", (unsigned long)sources.count);
    }

    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(40 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s && s.onInputSourceChanged) {
            s.onInputSourceChanged([s currentInputSourceBadge]);
        }
    });
}

- (NSString *)currentInputSourceBadge {
    TISInputSourceRef cur = TISCopyCurrentKeyboardInputSource();
    if (!cur) return @"EN";
    CFStringRef sid = TISGetInputSourceProperty(cur, kTISPropertyInputSourceID);
    NSString *idStr = sid ? (__bridge NSString *)sid : @"";
    NSString *badge = @"EN";
    if ([idStr containsString:@"Pinyin"] || [idStr containsString:@"SCIM"] || [idStr containsString:@"TCIM"]) {
        badge = @"中";
    } else if ([idStr containsString:@"Kotoeri"] || [idStr containsString:@"Japanese"]) {
        badge = @"あ";
    } else if ([idStr containsString:@"Korean"] || [idStr containsString:@"Hangul"]) {
        badge = @"한";
    }
    CFRelease(cur);
    return badge;
}

static void onAxFocusChanged(AXObserverRef observer, AXUIElementRef element, CFStringRef notification, void *refcon) {
    (void)observer; (void)element; (void)notification;
    VKeyHidBridge *self = (__bridge VKeyHidBridge *)refcon;
    [self performSelectorOnMainThread:@selector(evaluateFocusNow) withObject:nil waitUntilDone:NO];
}

static BOOL isSingleElementEditable(AXUIElementRef el, NSString **outRole) {
    if (!el) return NO;
    CFTypeRef role = NULL;
    NSString *roleStr = nil;
    if (AXUIElementCopyAttributeValue(el, kAXRoleAttribute, &role) == kAXErrorSuccess && role) {
        if (CFGetTypeID(role) == CFStringGetTypeID()) roleStr = [(__bridge NSString *)role copy];
    }
    if (outRole && !*outRole) *outRole = roleStr;
    BOOL editable = NO;
    if ([roleStr isEqualToString:@"AXTextField"] ||
        [roleStr isEqualToString:@"AXTextArea"] ||
        [roleStr isEqualToString:@"AXSearchField"] ||
        [roleStr isEqualToString:@"AXComboBox"]) {
        editable = YES;
    }
    if (!editable) {
        CFTypeRef sub = NULL;
        if (AXUIElementCopyAttributeValue(el, kAXSubroleAttribute, &sub) == kAXErrorSuccess && sub) {
            if (CFGetTypeID(sub) == CFStringGetTypeID()) {
                NSString *ss = (__bridge NSString *)sub;
                if ([ss isEqualToString:@"AXSearchField"] ||
                    [ss isEqualToString:@"AXSecureTextField"] ||
                    [ss isEqualToString:@"AXTextInput"]) {
                    editable = YES;
                }
            }
            CFRelease(sub);
        }
    }
    if (!editable) {
        CFTypeRef ed = NULL;
        if (AXUIElementCopyAttributeValue(el, CFSTR("AXEditable"), &ed) == kAXErrorSuccess && ed) {
            if (CFGetTypeID(ed) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)ed)) {
                editable = YES;
            }
            CFRelease(ed);
        }
    }
    if (!editable && roleStr &&
        ![roleStr isEqualToString:@"AXSlider"] &&
        ![roleStr isEqualToString:@"AXCheckBox"] &&
        ![roleStr isEqualToString:@"AXRadioButton"] &&
        ![roleStr isEqualToString:@"AXPopUpButton"] &&
        ![roleStr isEqualToString:@"AXScrollBar"] &&
        ![roleStr isEqualToString:@"AXSplitGroup"] &&
        ![roleStr isEqualToString:@"AXSplitter"] &&
        ![roleStr isEqualToString:@"AXWebArea"]) {
        Boolean settable = false;
        if (AXUIElementIsAttributeSettable(el, kAXValueAttribute, &settable) == kAXErrorSuccess && settable) {
            editable = YES;
        }
        if (!editable &&
            AXUIElementIsAttributeSettable(el, kAXSelectedTextRangeAttribute, &settable) == kAXErrorSuccess &&
            settable &&
            ([roleStr isEqualToString:@"AXGroup"] || [roleStr isEqualToString:@"AXStaticText"] ||
             [roleStr isEqualToString:@"AXUnknown"])) {
            editable = YES;
        }
    }
    if (role) CFRelease(role);
    return editable;
}

static BOOL isElementEditable(AXUIElementRef el, NSString **outRole) {
    if (!el) return NO;
    // Walk up at most 3 ancestors to catch contenteditable wrappers (e.g. Safari/Chrome/Electron).
    AXUIElementRef cur = el;
    CFRetain(cur);
    BOOL result = NO;
    for (int depth = 0; depth < 4 && cur; ++depth) {
        if (isSingleElementEditable(cur, depth == 0 ? outRole : NULL)) {
            result = YES;
            break;
        }
        CFTypeRef parent = NULL;
        if (AXUIElementCopyAttributeValue(cur, kAXParentAttribute, &parent) != kAXErrorSuccess || !parent) {
            break;
        }
        CFRelease(cur);
        cur = (AXUIElementRef)parent;
    }
    if (cur) CFRelease(cur);
    return result;
}

- (void)requestAccessibilityPermission {
    NSDictionary *opts = @{(__bridge NSString *)kAXTrustedCheckOptionPrompt: @YES};
    BOOL trusted = AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
    if (trusted != self.accessibilityTrusted) {
        self.accessibilityTrusted = trusted;
        if (self.onStateChanged) self.onStateChanged();
    }
    if (trusted) {
        [self refreshFrontmostApp];
    } else {
        NSURL *url = [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"];
        if (url) [NSWorkspace.sharedWorkspace openURL:url];
    }
}

- (void)refreshFrontmostApp {
    if (!AXIsProcessTrusted()) {
        [self detachAxObserver];
        return;
    }
    NSRunningApplication *front = NSWorkspace.sharedWorkspace.frontmostApplication;
    pid_t pid = front ? front.processIdentifier : 0;
    if (pid <= 0 || pid == getpid()) {
        return;
    }
    if (pid != _axPid) {
        [self detachAxObserver];
        AXObserverRef obs = NULL;
        if (AXObserverCreate(pid, onAxFocusChanged, &obs) == kAXErrorSuccess && obs) {
            AXUIElementRef appEl = AXUIElementCreateApplication(pid);
            if (appEl) {
                // Ask Chromium/Electron/WebKit apps to populate their AX tree (public AX attribute).
                AXUIElementSetAttributeValue(appEl, CFSTR("AXManualAccessibility"), kCFBooleanTrue);
                AXUIElementSetAttributeValue(appEl, CFSTR("AXEnhancedUserInterface"), kCFBooleanTrue);
                AXObserverAddNotification(obs, appEl, kAXFocusedUIElementChangedNotification, (__bridge void *)self);
                AXObserverAddNotification(obs, appEl, kAXSelectedTextChangedNotification, (__bridge void *)self);
                CFRunLoopAddSource(CFRunLoopGetMain(), AXObserverGetRunLoopSource(obs), kCFRunLoopDefaultMode);
                _axObserver = obs;
                _axAppElem = appEl;
                _axPid = pid;
            } else {
                CFRelease(obs);
            }
        }
    }
    [self evaluateFocusNow];
}

- (void)evaluateFocusNow {
    BOOL secure = IsSecureEventInputEnabled();
    BOOL editable = secure;
    NSString *roleStr = nil;
    if (!editable && AXIsProcessTrusted()) {
        AXUIElementRef focused = NULL;
        AXUIElementRef sys = AXUIElementCreateSystemWide();
        if (sys) {
            CFTypeRef f = NULL;
            if (AXUIElementCopyAttributeValue(sys, kAXFocusedUIElementAttribute, &f) == kAXErrorSuccess && f) {
                focused = (AXUIElementRef)f;
            }
            CFRelease(sys);
        }
        if (!focused && _axAppElem) {
            CFTypeRef f = NULL;
            if (AXUIElementCopyAttributeValue(_axAppElem, kAXFocusedUIElementAttribute, &f) == kAXErrorSuccess && f) {
                focused = (AXUIElementRef)f;
            }
        }
        if (focused) {
            editable = isElementEditable(focused, &roleStr);
            CFRelease(focused);
        }
    }
    if (roleStr && ![roleStr isEqualToString:_lastLoggedRole]) {
        _lastLoggedRole = roleStr;
        fprintf(stderr, "ErhaiVKeyboard: focus role=%s editable=%d secure=%d\n",
                roleStr.UTF8String, editable ? 1 : 0, secure ? 1 : 0);
    }
    if (editable != _lastEditable || secure != _lastSecure) {
        _lastEditable = editable;
        _lastSecure = secure;
        if (self.onEditableFocusChanged) {
            self.onEditableFocusChanged(editable, secure);
        }
    }
}

- (void)pollState {
    // Stuck-key watchdog (3.5s) in case a touch is lost during rotation/sleep.
    if (_lastKeyChangeMs && (nowMs() - _lastKeyChangeMs) > 3500) {
        [self clearAllKeys];
    }

    // Track Accessibility trust state dynamically.
    BOOL trusted = AXIsProcessTrusted();
    if (trusted != self.accessibilityTrusted) {
        self.accessibilityTrusted = trusted;
        if (trusted) [self refreshFrontmostApp];
        if (self.onStateChanged) self.onStateChanged();
    }

    // Re-check cover attachment.
    BOOL cover = queryCoverAttached();
    if (cover != _coverAttached) {
        _coverAttached = cover;
        [self refreshExternalKeyboardState];
    }

    [self evaluateFocusNow];
}

@end
