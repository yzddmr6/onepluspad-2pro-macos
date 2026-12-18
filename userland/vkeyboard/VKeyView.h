// SPDX-License-Identifier: BSD-2-Clause-Patent
// Multi-touch Liquid Glass keyboard surface view (full or split half).
#import <AppKit/AppKit.h>
#import "VKeyLayout.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_OPTIONS(NSUInteger, VKeyResizeEdge) {
    VKeyResizeEdgeNone   = 0,
    VKeyResizeEdgeLeft   = 1 << 0,
    VKeyResizeEdgeRight  = 1 << 1,
    VKeyResizeEdgeTop    = 1 << 2,
    VKeyResizeEdgeBottom = 1 << 3,
};

@class VKeyView;

@protocol VKeyViewDelegate <NSObject>
- (uint8_t)vkeyEffectiveModifiers;
- (VKeyShiftState)vkeyShiftState;
- (BOOL)vkeyShiftHeld;
- (BOOL)vkeyIsDark;
- (NSString *)vkeyInputBadge;
- (void)vkeyView:(VKeyView *)view keyDown:(VKeySpec)spec flicked:(BOOL)flicked;
- (void)vkeyView:(VKeyView *)view keyUp:(VKeySpec)spec flicked:(BOOL)flicked heldDuration:(NSTimeInterval)dur;
- (void)vkeyView:(VKeyView *)view cursorDeltaStepsX:(int)dx stepsY:(int)dy;
- (void)vkeyView:(VKeyView *)view didDragWindowBy:(NSPoint)delta;
- (void)vkeyView:(VKeyView *)view didResizeEdges:(VKeyResizeEdge)edges by:(NSPoint)delta;
@end

@interface VKeyView : NSView

@property (nonatomic, weak, nullable) id<VKeyViewDelegate> delegate;
@property (nonatomic) VKeyMode mode;
@property (nonatomic) int side; // 0 = full/left, 1 = right
@property (nonatomic) VKeyLayer layerKind;
@property (nonatomic) VKeyShortcutPage shortcutPage;
@property (nonatomic) CGFloat handleHeight;

- (void)rebuildLayout;
- (void)cancelAllTouches;

@end

NS_ASSUME_NONNULL_END
