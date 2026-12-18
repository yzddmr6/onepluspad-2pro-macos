// SPDX-License-Identifier: BSD-2-Clause-Patent
// Kernel HID bridge (Opd2515TouchHid), CGEvent fallback, Carbon TIS switcher,
// external keyboard monitor, and focus/secure-input monitor for ErhaiVKeyboard.
#import <Foundation/Foundation.h>
#import "VKeyTypes.h"

NS_ASSUME_NONNULL_BEGIN

@interface VKeyHidBridge : NSObject

@property (nonatomic, readonly) BOOL hidConnected;
@property (nonatomic, readonly) BOOL hasExternalKeyboard;
@property (nonatomic, readonly) BOOL accessibilityTrusted;
@property (nonatomic, readonly) uint32_t injectCount;
@property (nonatomic, readonly) NSString *statusSummary;

@property (nonatomic, copy, nullable) void (^onStateChanged)(void);
@property (nonatomic, copy, nullable) void (^onExternalKeyboardChanged)(BOOL connected);
@property (nonatomic, copy, nullable) void (^onEditableFocusChanged)(BOOL editable, BOOL secure);
@property (nonatomic, copy, nullable) void (^onInputSourceChanged)(NSString *badge);

- (void)start;
- (void)stop;
- (void)requestAccessibilityPermission;
- (void)refreshFrontmostApp;

// 6KRO keyboard injection (primary HID Report ID 7, fallback CGEvent).
- (void)setBaseModifiers:(uint8_t)mods;
- (void)pressHidKey:(uint8_t)hid extraMods:(uint8_t)extraMods;
- (void)releaseHidKey:(uint8_t)hid;
- (void)tapHidKey:(uint8_t)hid extraMods:(uint8_t)extraMods;
- (void)tapConsumer:(uint16_t)usage;
- (void)clearAllKeys;

// Input source switching via Carbon TIS.
- (void)cycleInputSource;
- (NSString *)currentInputSourceBadge;

@end

NS_ASSUME_NONNULL_END
