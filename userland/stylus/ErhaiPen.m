// SPDX-License-Identifier: BSD-2-Clause-Patent
// Turns the pen on: connects to it over Bluetooth, sends the commands PenSession.h describes and sets the touch controller's scan
// type. Bluetooth is first used once a pen was attached or the app is opened, so a tablet without a pen never looks for one.
#import <AppKit/AppKit.h>
#import <CoreBluetooth/CoreBluetooth.h>
#include <IOKit/IOKitLib.h>
#include "PenSession.h"

// Bluetooth Core 5.4, Vol 3, Part C, Appendix A: scan_fast_period, the window of a scan the user started.
static const NSTimeInterval kScanSeconds = 30.72;

static __kindof CBAttribute *find(NSArray<CBAttribute *> *attributes, const char *uuid) {
    CBUUID *wanted = [CBUUID UUIDWithString:@(uuid)];
    for (CBAttribute *a in attributes)
        if ([a.UUID isEqual:wanted]) return a;
    return nil;
}

// WindowServer moves the cursor with the pen on the display the cursor is on, not on the one the pen touches.
static void cursorToPanel(void) {
    CGDirectDisplayID ids[8];
    uint32_t n = 0;
    CGEventRef now = CGEventCreate(NULL);
    CGGetDisplaysWithPoint(CGEventGetLocation(now), 1, ids, &n);
    CFRelease(now);
    if (n && CGDisplayIsBuiltin(ids[0])) return;
    CGGetActiveDisplayList(8, ids, &n);
    for (uint32_t i = 0; i < n; ++i) {
        if (!CGDisplayIsBuiltin(ids[i])) continue;
        const CGRect panel = CGDisplayBounds(ids[i]);
        CGWarpMouseCursorPosition(CGPointMake(CGRectGetMidX(panel), CGRectGetMidY(panel)));
        CGAssociateMouseAndMouseCursorPosition(true);  // ends the pause in cursor events that follows a warp
    }
}

@interface Pen : NSObject <NSApplicationDelegate, CBCentralManagerDelegate, CBPeripheralDelegate>
- (void)dockChanged;
@end

static void chargerMessage(void *pen, io_service_t service, natural_t type, void *argument) {
    (void)service, (void)type, (void)argument;
    [(__bridge Pen *)pen dockChanged];
}

@implementation Pen {
    PenSession session;
    CBCentralManager *central;
    CBPeripheral *peer;
    CBCharacteristic *version, *commands, *doubleClick, *batteryNotify;
    bool commandsReady, doubleClickReady, batteryReady, notifyExpected, infoExpected, infoReady, initSent;
    NSTimer *scanEnd;
    NSString *stage, *failure;
    unsigned acknowledged;
    io_service_t charger;
    io_object_t interest;
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    stage = @"no pen yet";
    charger = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiPenCharger"));
    IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
    IONotificationPortSetDispatchQueue(port, dispatch_get_main_queue());
    IOServiceAddInterestNotification(port, charger, kIOGeneralInterest, chargerMessage, (__bridge void *)self, &interest);
    [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceDidWakeNotification object:nil queue:nil
                                                            usingBlock:^(NSNotification *n) { (void)n; [self send:penActivate(&self->session)]; }];
    [NSDistributedNotificationCenter.defaultCenter addObserverForName:@"org.erhai.pen.hapticChanged" object:nil queue:nil
                                                           usingBlock:^(NSNotification *n) { (void)n; [self applyHapticPreference]; }];
    [NSDistributedNotificationCenter.defaultCenter addObserverForName:@"org.erhai.pen.triggerFunctionVibe" object:nil queue:nil
                                                           usingBlock:^(NSNotification *n) { [self triggerFunctionVibeFromNotification:n]; }];
    [NSDistributedNotificationCenter.defaultCenter addObserverForName:@"org.erhai.pen.stopFunctionVibe" object:nil queue:nil
                                                           usingBlock:^(NSNotification *n) { (void)n; [self stopFunctionVibe]; }];
    [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskTabletProximity handler:^(NSEvent *event) {
        if (event.enteringProximity) cursorToPanel();
    }];
    session.type = (int)[NSUserDefaults.standardUserDefaults integerForKey:@"PenType"];
    if (self.remembered) [self useBluetooth];
    [self dockChanged];
    [self send:(PenFrames){0}];
    [self record:nil error:nil];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
    (void)app, (void)visible;
    [self useBluetooth];
    [self scan];
    return NO;
}

- (NSUUID *)remembered {
    NSString *text = [NSUserDefaults.standardUserDefaults stringForKey:@"Pen"];
    return text ? [[NSUUID alloc] initWithUUIDString:text] : nil;
}

- (void)record:(NSString *)now error:(NSError *)error {
    if (now) stage = now;
    if (error) failure = error.localizedDescription;
    [NSUserDefaults.standardUserDefaults setObject:@{
        @"Process": @(getpid()), @"Radio": @(central.state), @"Stage": stage,
        @"Name": peer.name ?: @"", @"Firmware": @(session.firmware), @"Acknowledged": @(acknowledged), @"Error": failure ?: @"",
    } forKey:@"State"];
}

- (bool)hapticEnabled {
    return [NSUserDefaults.standardUserDefaults boolForKey:@"HapticEnabled"];
}

- (uint8_t)hapticType {
    const NSInteger t = [NSUserDefaults.standardUserDefaults integerForKey:@"HapticType"];
    return (t >= 0 && t <= 3) ? (uint8_t)t : 0;
}

- (uint8_t)hapticLevel {
    id obj = [NSUserDefaults.standardUserDefaults objectForKey:@"HapticLevel"];
    if (!obj) return 5;
    const NSInteger lv = [obj integerValue];
    return (lv >= 0 && lv <= 5) ? (uint8_t)lv : 5;
}

- (uint8_t)pulseWave {
    id obj = [NSUserDefaults.standardUserDefaults objectForKey:@"PulseWave"];
    if (!obj) return 2;
    const NSInteger v = [obj integerValue];
    return (v >= 1 && v <= 4) ? (uint8_t)v : 2;
}

- (uint8_t)pulseStrength {
    id obj = [NSUserDefaults.standardUserDefaults objectForKey:@"PulseStrength"];
    if (!obj) return 255;
    const NSInteger v = [obj integerValue];
    return (v >= 0 && v <= 255) ? (uint8_t)v : 255;
}

- (uint8_t)pulseDuration {
    id obj = [NSUserDefaults.standardUserDefaults objectForKey:@"PulseDuration"];
    if (!obj) return 2;
    const NSInteger v = [obj integerValue];
    return (v >= 1 && v <= 255) ? (uint8_t)v : 2;
}

- (PenFrame)configuredDoubleTapVibeFrame {
    return penFunctionVibeFrame([self pulseWave], [self pulseStrength], [self pulseDuration]);
}

- (bool)writeCommandFrame:(PenFrame)frame {
    if (!commands || !peer) return false;
    NSData *data = [NSData dataWithBytes:frame.bytes length:frame.size];
    const bool noResp = (commands.properties & CBCharacteristicPropertyWriteWithoutResponse) != 0;
    [peer writeValue:data forCharacteristic:commands
                type:noResp ? CBCharacteristicWriteWithoutResponse : CBCharacteristicWriteWithResponse];
    if (noResp) ++acknowledged;
    return noResp;
}

- (void)triggerFunctionVibeFromNotification:(NSNotification *)note {
    if (!(session.linked && !session.docked && commands && peer)) return;
    PenFrame frame = [self configuredDoubleTapVibeFrame];
    if ([note.object isKindOfClass:[NSString class]]) {
        unsigned w = 0, s = 0, d = 0;
        if (sscanf(((NSString *)note.object).UTF8String, "%u,%u,%u", &w, &s, &d) == 3 &&
            w >= 1 && w <= 4 && s <= 255 && d <= 255) {
            frame = penFunctionVibeFrame((uint8_t)w, (uint8_t)s, (uint8_t)d);
        }
    }
    if ([self writeCommandFrame:frame]) [self record:nil error:nil];
}

- (void)stopFunctionVibe {
    if (session.linked && commands && peer) {
        if ([self writeCommandFrame:kPenFunctionVibeStop]) [self record:nil error:nil];
    }
}

- (void)applyHapticPreference {
    const bool enabled = [self hapticEnabled];
    NSNumber *choice = [NSUserDefaults.standardUserDefaults objectForKey:@"ScanType"];
    const int scanType = penScanType(session.docked, choice ? choice.intValue : -1, session.type);
    io_service_t touch = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiTouchHID"));
    if (touch) {
        IORegistryEntrySetCFProperty(touch, CFSTR("ErhaiPenHaptic"),
                                     (enabled && penInUse(&session, scanType)) ? kCFBooleanTrue : kCFBooleanFalse);
        IOObjectRelease(touch);
    }
    if (session.linked && !session.docked && commands && peer) {
        const PenFrame frame = penWriteVibeFrame([self hapticType], enabled ? [self hapticLevel] : 0);
        if ([self writeCommandFrame:frame]) [self record:nil error:nil];
    }
}

- (void)send:(PenFrames)out {
    NSNumber *choice = [NSUserDefaults.standardUserDefaults objectForKey:@"ScanType"];
    const int type = penScanType(session.docked, choice ? choice.intValue : -1, session.type);
    const bool inUse = penInUse(&session, type);
    const bool haptic = [self hapticEnabled];
    bool hasLifted = false;
    for (unsigned i = 0; i < out.count; ++i) {
        if (out.frame[i].size == kPenLifted.size && !memcmp(out.frame[i].bytes, kPenLifted.bytes, kPenLifted.size))
            hasLifted = true;
    }
    if (hasLifted && haptic && out.count < 4)
        penAdd(&out, penWriteVibeFrame([self hapticType], [self hapticLevel]));
    io_service_t touch = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiTouchHID"));
    if (touch) {
        IORegistryEntrySetCFProperty(touch, CFSTR("ErhaiPenType"), (__bridge CFNumberRef)@(type));
        IORegistryEntrySetCFProperty(touch, CFSTR("ErhaiPenInUse"), inUse ? kCFBooleanTrue : kCFBooleanFalse);
        IORegistryEntrySetCFProperty(touch, CFSTR("ErhaiPenHaptic"), (inUse && haptic) ? kCFBooleanTrue : kCFBooleanFalse);
        IOObjectRelease(touch);
    }
    if (!commands || !peer) return;
    bool recorded = false;
    for (unsigned i = 0; i < out.count; ++i) {
        if ([self writeCommandFrame:out.frame[i]]) recorded = true;
    }
    if (recorded) [self record:nil error:nil];
}

- (void)dockChanged {
    NSDictionary *state = CFBridgingRelease(IORegistryEntryCreateCFProperty(charger, CFSTR("PenCharger"), NULL, 0));
    const bool docked = [state[@"Attached"] boolValue];
    if (docked == session.docked) return;
    [self send:penDock(&session, docked)];
    if (docked) [self useBluetooth];
    else if (!session.linked) [self seek];
}

- (void)useBluetooth {
    if (!central) central = [[CBCentralManager alloc] initWithDelegate:self queue:nil];
}

// The pen of last time needs no scan: the connection waits until it advertises.
- (void)seek {
    if (central.state != CBManagerStatePoweredOn) return;
    CBPeripheral *known = [central retrieveConnectedPeripheralsWithServices:@[[CBUUID UUIDWithString:@kPenService]]].firstObject;
    if (!known && self.remembered) known = [central retrievePeripheralsWithIdentifiers:@[self.remembered]].firstObject;
    if (known) [self connect:known];
    [self scan];
}

- (void)scan {
    if (central.state != CBManagerStatePoweredOn || session.docked) return;
    [central scanForPeripheralsWithServices:nil options:nil];
    [scanEnd invalidate];
    scanEnd = [NSTimer scheduledTimerWithTimeInterval:kScanSeconds repeats:NO block:^(NSTimer *t) { (void)t; [self->central stopScan]; }];
    if (!peer) [self record:@"looking for a pen" error:nil];
}

- (void)connect:(CBPeripheral *)p {
    if (peer && peer != p) [central cancelPeripheralConnection:peer];
    peer = p;
    if (penUnlink(&session)) [self send:(PenFrames){0}];
    [central connectPeripheral:p options:nil];
    [self record:@"waiting for the pen to answer" error:nil];
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)manager {
    // Every peripheral of before is invalid once the radio went off.
    if (manager.state != CBManagerStatePoweredOn) {
        peer = nil;
        version = commands = doubleClick = batteryNotify = nil;
        commandsReady = doubleClickReady = batteryReady = notifyExpected = infoExpected = infoReady = initSent = false;
        if (penUnlink(&session)) [self send:(PenFrames){0}];
    }
    [self record:manager.state == CBManagerStatePoweredOn ? @"no pen yet" : @"Bluetooth is not available" error:nil];
    [self seek];
}

- (void)centralManager:(CBCentralManager *)manager didDiscoverPeripheral:(CBPeripheral *)p
     advertisementData:(NSDictionary<NSString *, id> *)data RSSI:(NSNumber *)rssi {
    (void)manager, (void)rssi;
    NSString *name = data[CBAdvertisementDataLocalNameKey] ?: p.name;
    if (penIsCandidate(name.UTF8String)) [self connect:p];
}

- (void)centralManager:(CBCentralManager *)manager didConnectPeripheral:(CBPeripheral *)p {
    if (p != peer) return;
    [manager stopScan];
    version = commands = doubleClick = batteryNotify = nil;
    commandsReady = doubleClickReady = batteryReady = notifyExpected = infoExpected = infoReady = initSent = false;
    p.delegate = self;
    [p discoverServices:nil];
    [self record:@"connected, reading its services" error:nil];
}

- (void)centralManager:(CBCentralManager *)manager didFailToConnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    (void)manager;
    if (p == peer) [self record:@"could not connect" error:error];
}

- (void)centralManager:(CBCentralManager *)manager didDisconnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    (void)manager;
    if (p != peer) return;
    if (session.linked) [self connect:p];
    [self record:nil error:error];
}

- (void)peripheral:(CBPeripheral *)p didDiscoverServices:(NSError *)error {
    CBService *pen = find(p.services, kPenService);
    CBService *information = find(p.services, kPenDeviceInformation);
    CBService *notifyService = find(p.services, kPenServiceNotify);
    if (pen) {
        notifyExpected = (notifyService != nil);
        infoExpected = (information != nil);
        [p discoverCharacteristics:nil forService:information ?: pen];
        if (information) [p discoverCharacteristics:nil forService:pen];
        if (notifyService) [p discoverCharacteristics:nil forService:notifyService];
        return;
    }
    // A pen keeps one pairing per tablet: after it was paired in the other system it connects and offers nothing.
    [self record:[@"no command service, forget the pen in Bluetooth settings and lift it again; it offers: " stringByAppendingString:
                     [[p.services valueForKeyPath:@"UUID.UUIDString"] componentsJoinedByString:@" "] ?: @""] error:error];
    [central cancelPeripheralConnection:p];
}

- (void)maybeFinishLink:(CBPeripheral *)p error:(NSError *)error {
    if (initSent || !commandsReady || (notifyExpected && (!doubleClickReady || !batteryReady)) || (infoExpected && !infoReady)) return;
    initSent = true;
    NSUserDefaults *store = NSUserDefaults.standardUserDefaults;
    penLinked(&session, [p.identifier isEqual:self.remembered] ? (int)[store integerForKey:@"PenType"] : 0);
    [store setObject:p.identifier.UUIDString forKey:@"Pen"];
    [store setInteger:session.type forKey:@"PenType"];
    [self record:@"ready" error:error];
    if (version) [p readValueForCharacteristic:version];
    else [self send:penFirmwareRead(&session, NULL)];
}

- (void)peripheral:(CBPeripheral *)p didDiscoverCharacteristicsForService:(CBService *)service error:(NSError *)error {
    CBService *pen = find(p.services, kPenService);
    CBService *notifyService = find(p.services, kPenServiceNotify);
    if (service == pen) {
        commands = find(service.characteristics, kPenCommands);
        [self record:commands ? @"asking for the pen's reports" : @"the pen has no command characteristic" error:error];
        if (commands) [p setNotifyValue:YES forCharacteristic:commands];
    } else if (service == notifyService) {
        doubleClick = find(service.characteristics, kPenDoubleClick);
        batteryNotify = find(service.characteristics, kPenBatteryNotify);
        if (doubleClick) [p setNotifyValue:YES forCharacteristic:doubleClick];
        else doubleClickReady = true;
        if (batteryNotify) [p setNotifyValue:YES forCharacteristic:batteryNotify];
        else batteryReady = true;
        if (doubleClickReady && batteryReady) [self maybeFinishLink:p error:error];
    } else {
        version = find(service.characteristics, kPenFirmwareRevision);
        infoReady = true;
        [self maybeFinishLink:p error:error];
    }
}

- (void)peripheral:(CBPeripheral *)p didUpdateNotificationStateForCharacteristic:(CBCharacteristic *)c error:(NSError *)error {
    if (c == commands) commandsReady = true;
    if (c == doubleClick) doubleClickReady = true;
    if (c == batteryNotify) batteryReady = true;
    [self maybeFinishLink:p error:error];
}

- (void)peripheral:(CBPeripheral *)p didUpdateValueForCharacteristic:(CBCharacteristic *)c error:(NSError *)error {
    if (c == doubleClick) {
        if (penIsDoubleClick(c.value.bytes, c.value.length) && commands) {
            if ([self writeCommandFrame:[self configuredDoubleTapVibeFrame]]) [self record:nil error:error];
            else if (error) [self record:nil error:error];
        } else if (error) {
            [self record:nil error:error];
        }
        return;
    }
    if (c == batteryNotify) {
        if (error) [self record:nil error:error];
        return;
    }
    if (c == version) {
        NSString *text = c.value ? [[NSString alloc] initWithData:c.value encoding:NSUTF8StringEncoding] : nil;
        [self send:penFirmwareRead(&session, text.UTF8String)];
    } else {
        penReceived(&session, c.value.bytes, c.value.length);
        [self send:(PenFrames){0}];
    }
    [NSUserDefaults.standardUserDefaults setInteger:session.type forKey:@"PenType"];
    [self record:nil error:error];
}

- (void)peripheral:(CBPeripheral *)p didWriteValueForCharacteristic:(CBCharacteristic *)c error:(NSError *)error {
    (void)p, (void)c;
    if (!error) ++acknowledged;
    [self record:nil error:error];
}
@end

int main(void) {
    @autoreleasepool {
        static Pen *pen;  // the application does not retain its delegate
        pen = [Pen new];
        NSApplication.sharedApplication.delegate = pen;
        [NSApp run];
    }
}
