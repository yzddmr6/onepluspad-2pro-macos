// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "VKeyPanelController.h"
#import "VKeyView.h"
#import <QuartzCore/QuartzCore.h>

@interface VKeyNonActivatingPanel : NSPanel
@end

@implementation VKeyNonActivatingPanel
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

@interface VKeyCapsuleView : NSView
@property (nonatomic, copy, nullable) void (^onTap)(void);
@property (nonatomic, copy, nullable) void (^onDrag)(NSPoint delta);
@property (nonatomic) BOOL isDark;
@end

@implementation VKeyCapsuleView {
    NSPoint _downScreenPt;
    NSPoint _lastScreenPt;
    BOOL _dragged;
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)mouseDown:(NSEvent *)event {
    NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    NSPoint scr = self.window ? [self.window convertPointToScreen:[self convertPoint:pt toView:nil]] : pt;
    _downScreenPt = scr;
    _lastScreenPt = scr;
    _dragged = NO;
}
- (void)mouseDragged:(NSEvent *)event {
    if (!self.window) return;
    NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    NSPoint scr = [self.window convertPointToScreen:[self convertPoint:pt toView:nil]];
    if (hypot(scr.x - _downScreenPt.x, scr.y - _downScreenPt.y) > 4.0) _dragged = YES;
    NSPoint delta = NSMakePoint(scr.x - _lastScreenPt.x, scr.y - _lastScreenPt.y);
    _lastScreenPt = scr;
    if (_dragged && self.onDrag) self.onDrag(delta);
}
- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (!_dragged && self.onTap) self.onTap();
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSColor *fg = self.isDark ? [NSColor colorWithWhite:0.96 alpha:0.92]
                              : [NSColor colorWithWhite:0.12 alpha:0.90];
    NSImage *img = [NSImage imageWithSystemSymbolName:@"keyboard" accessibilityDescription:@"虚拟键盘"];
    if (!img) return;
    NSImageSymbolConfiguration *cfg = [NSImageSymbolConfiguration configurationWithPointSize:17.5 weight:NSFontWeightMedium];
    cfg = [cfg configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithHierarchicalColor:fg]];
    NSImage *styled = [img imageWithSymbolConfiguration:cfg] ?: img;
    NSSize sz = styled.size;
    NSRect dst = NSMakeRect((self.bounds.size.width - sz.width) * 0.5,
                            (self.bounds.size.height - sz.height) * 0.5,
                            sz.width, sz.height);
    [styled drawInRect:dst fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
}
@end

@protocol VKeyGlassViewLike <NSObject>
@property (nullable, strong) __kindof NSView *contentView;
@property CGFloat cornerRadius;
@property NSInteger style;
@end

static NSView *makeGlassContainer(NSRect frame, CGFloat radius, NSView *content) {
    content.frame = NSMakeRect(0, 0, frame.size.width, frame.size.height);
    content.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    Class glassCls = NSClassFromString(@"NSGlassEffectView");
    if (glassCls) {
        NSView<VKeyGlassViewLike> *glass = [[glassCls alloc] initWithFrame:frame];
        glass.style = 0; // NSGlassEffectViewStyleRegular
        glass.cornerRadius = radius;
        glass.contentView = content;
        glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        return glass;
    }
    NSVisualEffectView *fx = [[NSVisualEffectView alloc] initWithFrame:frame];
    fx.material = NSVisualEffectMaterialHUDWindow;
    fx.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    fx.state = NSVisualEffectStateActive;
    fx.wantsLayer = YES;
    fx.layer.cornerRadius = radius;
    fx.layer.masksToBounds = YES;
    fx.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [fx addSubview:content];
    return fx;
}

static VKeyNonActivatingPanel *makePanel(NSRect frame, NSView *rootView, NSWindowLevel level, BOOL clickThrough) {
    VKeyNonActivatingPanel *p = [[VKeyNonActivatingPanel alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    p.opaque = NO;
    p.backgroundColor = NSColor.clearColor;
    p.hasShadow = YES;
    p.hidesOnDeactivate = NO;
    p.canHide = NO;
    // Set floatingPanel BEFORE level: AppKit's setFloatingPanel:YES resets level to NSFloatingWindowLevel.
    p.floatingPanel = YES;
    p.level = level;
    p.becomesKeyOnlyIfNeeded = YES;
    p.ignoresMouseEvents = clickThrough;
    p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                           NSWindowCollectionBehaviorFullScreenAuxiliary |
                           NSWindowCollectionBehaviorStationary |
                           NSWindowCollectionBehaviorIgnoresCycle;
    p.contentView = rootView;
    return p;
}

static NSPoint clampOriginToScreen(NSPoint origin, NSSize size, NSRect visible) {
    CGFloat minX = NSMinX(visible) + 4.0;
    CGFloat maxX = NSMaxX(visible) - size.width - 4.0;
    CGFloat minY = NSMinY(visible) + 4.0;
    CGFloat maxY = NSMaxY(visible) - size.height - 4.0;
    if (maxX < minX) maxX = minX;
    if (maxY < minY) maxY = minY;
    return NSMakePoint(MIN(MAX(origin.x, minX), maxX), MIN(MAX(origin.y, minY), maxY));
}

@interface VKeyPanelController () <VKeyViewDelegate> {
    VKeyHidBridge *_bridge;
    VKeyNonActivatingPanel *_mainPanel;
    VKeyView *_mainView;
    VKeyNonActivatingPanel *_rightPanel;
    VKeyView *_rightView;
    VKeyNonActivatingPanel *_capsulePanel;
    VKeyCapsuleView *_capsuleView;

    uint8_t _heldMods;
    uint8_t _latchedMods;
    VKeyShiftState _shiftState;
    BOOL _shiftHeld;
    BOOL _keyTypedSinceModDown;
    NSTimeInterval _lastShiftTapTime;
    NSString *_inputBadge;

    BOOL _hasFloatingOrigin;
    NSPoint _floatingOrigin;
    BOOL _hasFloatingSize;
    NSSize _floatingSize;
    CGFloat _splitBottomOffset;
    BOOL _hasCapsuleOrigin;
    NSPoint _capsuleOrigin;
    BOOL _manualDismissed;
    BOOL _openedAutomatically;
    BOOL _externalKeyboard;
    BOOL _silenceOnExternal;
    NSTimer *_autoHideTimer;
}
@property (nonatomic, readwrite) BOOL visible;
@end

@implementation VKeyPanelController

- (instancetype)initWithBridge:(VKeyHidBridge *)bridge {
    self = [super init];
    if (self) {
        _bridge = bridge;
        _inputBadge = [bridge currentInputSourceBadge] ?: @"EN";
        _splitBottomOffset = 18.0;
        _showCapsuleWhenHidden = YES;
        [self loadSavedState];
        [self createPanels];
        [self applyTheme];
        [self updateCapsuleVisibility];
    }
    return self;
}

- (void)loadSavedState {
    NSUserDefaults *ud = NSUserDefaults.standardUserDefaults;
    _mode = (VKeyMode)[ud integerForKey:@"VKeyMode"];
    if (_mode < VKeyModeDocked || _mode > VKeyModeSplit) _mode = VKeyModeDocked;
    _theme = (VKeyTheme)[ud integerForKey:@"VKeyTheme"];
    if (_theme < VKeyThemeAuto || _theme > VKeyThemeDark) _theme = VKeyThemeAuto;
    _shortcutPage = (VKeyShortcutPage)[ud integerForKey:@"VKeyShortcutPage"];
    if (_shortcutPage < VKeyShortcutEdit || _shortcutPage > VKeyShortcutFn) _shortcutPage = VKeyShortcutEdit;
    if ([ud objectForKey:@"VKeyShowCapsule"]) {
        _showCapsuleWhenHidden = [ud boolForKey:@"VKeyShowCapsule"];
    }
    if ([ud objectForKey:@"VKeyFloatX"] && [ud objectForKey:@"VKeyFloatY"]) {
        _floatingOrigin = NSMakePoint([ud doubleForKey:@"VKeyFloatX"], [ud doubleForKey:@"VKeyFloatY"]);
        _hasFloatingOrigin = YES;
    }
    if ([ud objectForKey:@"VKeyFloatW"] && [ud objectForKey:@"VKeyFloatH"]) {
        _floatingSize = NSMakeSize([ud doubleForKey:@"VKeyFloatW"], [ud doubleForKey:@"VKeyFloatH"]);
        _hasFloatingSize = YES;
    }
    if ([ud objectForKey:@"VKeySplitY"]) {
        _splitBottomOffset = (CGFloat)[ud doubleForKey:@"VKeySplitY"];
    }
}

- (void)saveState {
    NSUserDefaults *ud = NSUserDefaults.standardUserDefaults;
    [ud setInteger:_mode forKey:@"VKeyMode"];
    [ud setInteger:_theme forKey:@"VKeyTheme"];
    [ud setInteger:_shortcutPage forKey:@"VKeyShortcutPage"];
    [ud setBool:_showCapsuleWhenHidden forKey:@"VKeyShowCapsule"];
    if (_hasFloatingOrigin) {
        [ud setDouble:_floatingOrigin.x forKey:@"VKeyFloatX"];
        [ud setDouble:_floatingOrigin.y forKey:@"VKeyFloatY"];
    }
    if (_hasFloatingSize) {
        [ud setDouble:_floatingSize.width forKey:@"VKeyFloatW"];
        [ud setDouble:_floatingSize.height forKey:@"VKeyFloatH"];
    }
    [ud setDouble:_splitBottomOffset forKey:@"VKeySplitY"];
    if (self.onSettingsChanged) self.onSettingsChanged();
}

- (void)createPanels {
    NSRect initR = NSMakeRect(0, 0, 800, 300);
    _mainView = [[VKeyView alloc] initWithFrame:initR];
    _mainView.delegate = self;
    _mainPanel = makePanel(initR, makeGlassContainer(initR, 20.0, _mainView),
                           NSScreenSaverWindowLevel, NO);

    NSRect rightR = NSMakeRect(0, 0, 380, 260);
    _rightView = [[VKeyView alloc] initWithFrame:rightR];
    _rightView.delegate = self;
    _rightView.side = 1;
    _rightPanel = makePanel(rightR, makeGlassContainer(rightR, 20.0, _rightView),
                            NSScreenSaverWindowLevel, NO);

    NSRect capR = NSMakeRect(0, 0, 54, 38);
    _capsuleView = [[VKeyCapsuleView alloc] initWithFrame:capR];
    __weak typeof(self) weakSelf = self;
    _capsuleView.onTap = ^{
        [weakSelf show];
    };
    _capsuleView.onDrag = ^(NSPoint delta) {
        __strong typeof(weakSelf) s = weakSelf;
        if (!s) return;
        NSScreen *scr = NSScreen.mainScreen;
        NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0, 0, 1280, 800);
        NSPoint o = s->_capsulePanel.frame.origin;
        o = clampOriginToScreen(NSMakePoint(o.x + delta.x, o.y + delta.y), s->_capsulePanel.frame.size, vis);
        [s->_capsulePanel setFrameOrigin:o];
        s->_capsuleOrigin = o;
        s->_hasCapsuleOrigin = YES;
    };
    _capsulePanel = makePanel(capR, makeGlassContainer(capR, 19.0, _capsuleView),
                              NSScreenSaverWindowLevel - 1, NO);
}

- (NSScreen *)activeScreen {
    NSPoint mouse = NSEvent.mouseLocation;
    for (NSScreen *s in NSScreen.screens) {
        if (NSPointInRect(mouse, s.frame)) return s;
    }
    return NSScreen.mainScreen ?: NSScreen.screens.firstObject;
}

- (BOOL)vkeyIsDark {
    if (_theme == VKeyThemeDark) return YES;
    if (_theme == VKeyThemeLight) return NO;
    NSAppearance *app = NSApp.effectiveAppearance;
    NSAppearanceName best = [app bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua, NSAppearanceNameDarkAqua]];
    return [best isEqualToString:NSAppearanceNameDarkAqua];
}

- (void)applyTheme {
    NSAppearance *ap = nil;
    if (_theme == VKeyThemeDark) ap = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    else if (_theme == VKeyThemeLight) ap = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
    for (NSPanel *p in @[_mainPanel, _rightPanel, _capsulePanel]) {
        p.appearance = ap;
    }
    BOOL dark = [self vkeyIsDark];
    _capsuleView.isDark = dark;
    [_mainView setNeedsDisplay:YES];
    [_rightView setNeedsDisplay:YES];
    [_capsuleView setNeedsDisplay:YES];
}

- (void)layoutPanels {
    NSScreen *scr = [self activeScreen];
    NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0, 0, 1440, 900);
    BOOL portrait = vis.size.height > vis.size.width;

    _mainView.mode = _mode;
    _mainView.side = 0;
    _mainView.layerKind = _layerKind;
    _mainView.shortcutPage = _shortcutPage;

    _rightView.mode = _mode;
    _rightView.side = 1;
    _rightView.layerKind = _layerKind;
    _rightView.shortcutPage = _shortcutPage;

    if (_mode == VKeyModeDocked) {
        CGFloat marginX = 12.0;
        CGFloat marginY = 8.0;
        CGFloat w = MIN(vis.size.width - marginX * 2.0, 1360.0);
        CGFloat h = portrait ? MIN(vis.size.height * 0.28, 340.0)
                             : MIN(vis.size.height * 0.34, 320.0);
        h = MAX(h, 240.0);
        NSRect f = NSMakeRect(NSMidX(vis) - w * 0.5, NSMinY(vis) + marginY, w, h);
        _mainView.handleHeight = 0;
        [_mainPanel setFrame:f display:YES];
        [_mainView rebuildLayout];
    } else if (_mode == VKeyModeFloating) {
        CGFloat maxW = MIN(vis.size.width - 20.0, 1180.0);
        CGFloat maxH = MIN(vis.size.height * 0.62, 460.0);
        CGFloat w = _hasFloatingSize ? _floatingSize.width : 600.0;
        CGFloat h = _hasFloatingSize ? _floatingSize.height : 256.0;
        w = MIN(MAX(w, 360.0), maxW);
        h = MIN(MAX(h, 190.0), maxH);
        _floatingSize = NSMakeSize(w, h);
        NSPoint o = _hasFloatingOrigin
                  ? _floatingOrigin
                  : NSMakePoint(NSMidX(vis) - w * 0.5, NSMinY(vis) + 60.0);
        o = clampOriginToScreen(o, NSMakeSize(w, h), vis);
        _floatingOrigin = o;
        _mainView.handleHeight = 18.0;
        [_mainPanel setFrame:NSMakeRect(o.x, o.y, w, h) display:YES];
        [_mainView rebuildLayout];
    } else {
        // Split mode: two independent halves anchored left and right.
        CGFloat edgeX = 14.0;
        CGFloat halfW = MIN((vis.size.width - edgeX * 2.0) * 0.38, 430.0);
        halfW = MAX(halfW, 280.0);
        CGFloat h = 272.0;
        CGFloat y = NSMinY(vis) + _splitBottomOffset;
        y = MIN(MAX(y, NSMinY(vis) + 6.0), NSMaxY(vis) - h - 6.0);
        _splitBottomOffset = y - NSMinY(vis);

        _mainView.handleHeight = 16.0;
        _rightView.handleHeight = 16.0;
        [_mainPanel setFrame:NSMakeRect(NSMinX(vis) + edgeX, y, halfW, h) display:YES];
        [_rightPanel setFrame:NSMakeRect(NSMaxX(vis) - edgeX - halfW, y, halfW, h) display:YES];
        [_mainView rebuildLayout];
        [_rightView rebuildLayout];
    }

    if (!_hasCapsuleOrigin) {
        NSSize csz = _capsulePanel.frame.size;
        _capsuleOrigin = NSMakePoint(NSMaxX(vis) - csz.width - 18.0, NSMinY(vis) + 18.0);
    }
    _capsuleOrigin = clampOriginToScreen(_capsuleOrigin, _capsulePanel.frame.size, vis);
    [_capsulePanel setFrameOrigin:_capsuleOrigin];
}

- (void)updateCapsuleVisibility {
    BOOL silenced = _externalKeyboard && _silenceOnExternal;
    if (!self.visible && _showCapsuleWhenHidden && !silenced) {
        NSScreen *scr = [self activeScreen];
        NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0, 0, 1440, 900);
        if (!_hasCapsuleOrigin) {
            NSSize csz = _capsulePanel.frame.size;
            _capsuleOrigin = NSMakePoint(NSMaxX(vis) - csz.width - 18.0, NSMinY(vis) + 18.0);
        }
        [_capsulePanel setFrameOrigin:clampOriginToScreen(_capsuleOrigin, _capsulePanel.frame.size, vis)];
        [_capsulePanel orderFrontRegardless];
    } else {
        [_capsulePanel orderOut:nil];
    }
}

- (void)setMode:(VKeyMode)mode {
    if (_mode == mode) return;
    _mode = mode;
    [_mainView cancelAllTouches];
    [_rightView cancelAllTouches];
    [self saveState];
    if (self.visible) {
        [self layoutPanels];
        [_mainPanel orderFrontRegardless];
        if (_mode == VKeyModeSplit) [_rightPanel orderFrontRegardless];
        else [_rightPanel orderOut:nil];
    }
}

- (void)setTheme:(VKeyTheme)theme {
    if (_theme == theme) return;
    _theme = theme;
    [self saveState];
    [self applyTheme];
}

- (void)setShowCapsuleWhenHidden:(BOOL)show {
    _showCapsuleWhenHidden = show;
    [self saveState];
    [self updateCapsuleVisibility];
}

- (void)showAutomatic:(BOOL)automatic {
    [_autoHideTimer invalidate];
    _autoHideTimer = nil;
    _manualDismissed = NO;
    _openedAutomatically = automatic;
    [self applyTheme];
    [self layoutPanels];
    _mainPanel.level = NSScreenSaverWindowLevel;
    [_mainPanel orderFrontRegardless];
    if (_mode == VKeyModeSplit) {
        _rightPanel.level = NSScreenSaverWindowLevel;
        [_rightPanel orderFrontRegardless];
    } else {
        [_rightPanel orderOut:nil];
    }
    self.visible = YES;
    [self updateCapsuleVisibility];
}

- (void)show {
    [self showAutomatic:NO];
}

- (void)raiseIfVisible {
    if (self.visible) {
        _mainPanel.level = NSScreenSaverWindowLevel;
        [_mainPanel orderFrontRegardless];
        if (_mode == VKeyModeSplit) {
            _rightPanel.level = NSScreenSaverWindowLevel;
            [_rightPanel orderFrontRegardless];
        }
    } else if (_capsulePanel.isVisible) {
        _capsulePanel.level = NSScreenSaverWindowLevel - 1;
        [_capsulePanel orderFrontRegardless];
    }
}

- (void)hideManual:(BOOL)manual {
    [_autoHideTimer invalidate];
    _autoHideTimer = nil;
    if (manual) _manualDismissed = YES;
    _openedAutomatically = NO;
    [_mainView cancelAllTouches];
    [_rightView cancelAllTouches];
    [_mainPanel orderOut:nil];
    [_rightPanel orderOut:nil];
    _heldMods = 0;
    _latchedMods = 0;
    _shiftHeld = NO;
    if (_shiftState == VKeyShiftOnce) _shiftState = VKeyShiftOff;
    [_bridge clearAllKeys];
    self.visible = NO;
    [self updateCapsuleVisibility];
}

- (void)toggle {
    if (self.visible) [self hideManual:YES];
    else [self show];
}

- (void)cycleMode {
    self.mode = (VKeyMode)((_mode + 1) % 3);
}

- (void)updateInputBadge:(NSString *)badge {
    _inputBadge = badge ?: @"EN";
    [_mainView setNeedsDisplay:YES];
    [_rightView setNeedsDisplay:YES];
}

- (void)handleScreenParametersChanged {
    [self applyTheme];
    if (self.visible) [self layoutPanels];
    else [self updateCapsuleVisibility];
}

- (void)handleEditableFocus:(BOOL)editable secure:(BOOL)secure autoPopupEnabled:(BOOL)autoPopup {
    if (!autoPopup && !secure) return;
    if (_externalKeyboard && _silenceOnExternal) return;
    if (editable) {
        [_autoHideTimer invalidate];
        _autoHideTimer = nil;
        if (!self.visible && (!_manualDismissed || secure)) {
            [self showAutomatic:YES];
        } else if (self.visible) {
            [self raiseIfVisible];
        }
    } else {
        _manualDismissed = NO;
        if (self.visible && _openedAutomatically && !_autoHideTimer) {
            __weak typeof(self) weakSelf = self;
            _autoHideTimer = [NSTimer scheduledTimerWithTimeInterval:0.45
                                                             repeats:NO
                                                               block:^(NSTimer * _Nonnull t) {
                (void)t;
                __strong typeof(weakSelf) s = weakSelf;
                if (s && s.visible && s->_openedAutomatically) {
                    [s hideManual:NO];
                }
            }];
        }
    }
}

- (void)handleExternalKeyboard:(BOOL)connected silenceEnabled:(BOOL)silence {
    _externalKeyboard = connected;
    _silenceOnExternal = silence;
    if (connected && silence && self.visible) {
        [self hideManual:NO];
    }
    [self updateCapsuleVisibility];
}

- (void)teardown {
    [self hideManual:NO];
    [_capsulePanel orderOut:nil];
}

#pragma mark - VKeyViewDelegate

- (uint8_t)vkeyEffectiveModifiers {
    return (uint8_t)(_heldMods | _latchedMods);
}

- (VKeyShiftState)vkeyShiftState {
    return _shiftState;
}

- (BOOL)vkeyShiftHeld {
    return _shiftHeld;
}

- (NSString *)vkeyInputBadge {
    return _inputBadge ?: @"EN";
}

- (void)syncModifiersToBridge {
    uint8_t mods = (uint8_t)(_heldMods | _latchedMods);
    if (_shiftHeld || _shiftState == VKeyShiftOnce) {
        mods |= VKEY_MOD_LSHIFT;
    }
    [_bridge setBaseModifiers:mods];
    [_mainView setNeedsDisplay:YES];
    [_rightView setNeedsDisplay:YES];
}

- (void)vkeyView:(VKeyView *)view keyDown:(VKeySpec)spec flicked:(BOOL)flicked {
    (void)view;
    switch (spec.kind) {
    case VKeyKindModifier:
        if (spec.tag & (VKEY_MOD_LSHIFT | VKEY_MOD_RSHIFT)) {
            _shiftHeld = YES;
        } else {
            _heldMods |= spec.tag;
        }
        _keyTypedSinceModDown = NO;
        [self syncModifiersToBridge];
        break;
    case VKeyKindCaps:
        // Software-managed Caps Lock: avoids macOS's short-tap accidental
        // delay and keeps UI state 100% in sync with typed output.
        _shiftState = (_shiftState == VKeyShiftLocked) ? VKeyShiftOff : VKeyShiftLocked;
        _lastShiftTapTime = 0;
        [self syncModifiersToBridge];
        break;
    case VKeyKindLayer:
        _layerKind = (VKeyLayer)spec.tag;
        _mainView.layerKind = _layerKind;
        _rightView.layerKind = _layerKind;
        [_mainView rebuildLayout];
        [_rightView rebuildLayout];
        break;
    case VKeyKindPage:
        _shortcutPage = (VKeyShortcutPage)spec.tag;
        _mainView.shortcutPage = _shortcutPage;
        _rightView.shortcutPage = _shortcutPage;
        [_mainView rebuildLayout];
        [_rightView rebuildLayout];
        [self saveState];
        break;
    case VKeyKindGlobe:
        [_bridge cycleInputSource];
        break;
    case VKeyKindMode:
        [self cycleMode];
        break;
    case VKeyKindDismiss:
        [self hideManual:YES];
        break;
    case VKeyKindShortcut:
        _keyTypedSinceModDown = YES;
        if (spec.consumer) {
            [_bridge tapConsumer:spec.consumer];
        } else {
            [_bridge tapHidKey:spec.hid extraMods:spec.mods];
        }
        break;
    case VKeyKindChar:
    case VKeyKindAction:
    case VKeyKindSpace: {
        _keyTypedSinceModDown = YES;
        uint8_t hid = flicked && spec.flickHid != VHID_NONE ? spec.flickHid : spec.hid;
        uint8_t mods = flicked && spec.flickHid != VHID_NONE ? spec.flickMods : spec.mods;
        if (_shiftState == VKeyShiftLocked && vkey_is_letter(hid)) {
            mods |= VKEY_MOD_LSHIFT;
        }
        [_bridge pressHidKey:hid extraMods:mods];
        break;
    }
    case VKeyKindSpacer:
        break;
    }
}

- (void)vkeyView:(VKeyView *)view keyUp:(VKeySpec)spec flicked:(BOOL)flicked heldDuration:(NSTimeInterval)dur {
    (void)view;
    if (spec.kind == VKeyKindModifier) {
        if (spec.tag & (VKEY_MOD_LSHIFT | VKEY_MOD_RSHIFT)) {
            _shiftHeld = NO;
            if (dur < 0.35 && !_keyTypedSinceModDown) {
                NSTimeInterval now = CACurrentMediaTime();
                if (_shiftState == VKeyShiftLocked) {
                    _shiftState = VKeyShiftOff;
                    _lastShiftTapTime = 0;
                } else if (_shiftState == VKeyShiftOnce && (now - _lastShiftTapTime) < 0.38) {
                    _shiftState = VKeyShiftLocked;
                    _lastShiftTapTime = 0;
                } else if (_shiftState == VKeyShiftOnce) {
                    _shiftState = VKeyShiftOff;
                    _lastShiftTapTime = 0;
                } else {
                    _shiftState = VKeyShiftOnce;
                    _lastShiftTapTime = now;
                }
            }
        } else {
            _heldMods &= (uint8_t)~spec.tag;
            if (dur < 0.35 && !_keyTypedSinceModDown) {
                _latchedMods ^= spec.tag;
            }
        }
        [self syncModifiersToBridge];
        return;
    }
    if (spec.kind == VKeyKindChar || spec.kind == VKeyKindAction || spec.kind == VKeyKindSpace) {
        uint8_t hid = flicked && spec.flickHid != VHID_NONE ? spec.flickHid : spec.hid;
        [_bridge releaseHidKey:hid];
        BOOL changed = NO;
        if (_shiftState == VKeyShiftOnce && !_shiftHeld) {
            _shiftState = VKeyShiftOff;
            changed = YES;
        }
        if (_latchedMods != 0) {
            _latchedMods = 0;
            changed = YES;
        }
        if (changed) {
            [self syncModifiersToBridge];
        }
    }
}

- (void)vkeyView:(VKeyView *)view cursorDeltaStepsX:(int)dx stepsY:(int)dy {
    (void)view;
    int ax = dx < 0 ? -dx : dx;
    int ay = dy < 0 ? -dy : dy;
    uint8_t kx = dx > 0 ? VHID_RIGHT : VHID_LEFT;
    uint8_t ky = dy > 0 ? VHID_DOWN : VHID_UP;
    for (int i = 0; i < ax; ++i) {
        [_bridge pressHidKey:kx extraMods:0];
        [_bridge releaseHidKey:kx];
    }
    for (int i = 0; i < ay; ++i) {
        [_bridge pressHidKey:ky extraMods:0];
        [_bridge releaseHidKey:ky];
    }
}

- (void)vkeyView:(VKeyView *)view didDragWindowBy:(NSPoint)delta {
    (void)view;
    NSScreen *scr = [self activeScreen];
    NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0, 0, 1440, 900);
    if (_mode == VKeyModeFloating) {
        NSPoint o = _mainPanel.frame.origin;
        o = clampOriginToScreen(NSMakePoint(o.x + delta.x, o.y + delta.y), _mainPanel.frame.size, vis);
        [_mainPanel setFrameOrigin:o];
        _floatingOrigin = o;
        _hasFloatingOrigin = YES;
        [self saveState];
    } else if (_mode == VKeyModeSplit) {
        // Move both split halves vertically together so thumbs stay aligned.
        NSPoint lo = _mainPanel.frame.origin;
        NSPoint ro = _rightPanel.frame.origin;
        CGFloat ny = lo.y + delta.y;
        ny = MIN(MAX(ny, NSMinY(vis) + 6.0), NSMaxY(vis) - _mainPanel.frame.size.height - 6.0);
        [_mainPanel setFrameOrigin:NSMakePoint(lo.x, ny)];
        [_rightPanel setFrameOrigin:NSMakePoint(ro.x, ny)];
        _splitBottomOffset = ny - NSMinY(vis);
        [self saveState];
    }
}

- (void)vkeyView:(VKeyView *)view didResizeEdges:(VKeyResizeEdge)edges by:(NSPoint)delta {
    (void)view;
    if (_mode != VKeyModeFloating) return;
    NSScreen *scr = [self activeScreen];
    NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0, 0, 1440, 900);
    CGFloat minW = 360.0, maxW = MIN(vis.size.width - 20.0, 1180.0);
    CGFloat minH = 190.0, maxH = MIN(vis.size.height * 0.62, 460.0);
    NSRect f = _mainPanel.frame;
    CGFloat left = NSMinX(f), right = NSMaxX(f), bottom = NSMinY(f), top = NSMaxY(f);
    if (edges & VKeyResizeEdgeLeft) {
        left += delta.x;
        left = MAX(left, NSMinX(vis) + 4.0);
        left = MIN(MAX(left, right - maxW), right - minW);
    }
    if (edges & VKeyResizeEdgeRight) {
        right += delta.x;
        right = MIN(right, NSMaxX(vis) - 4.0);
        right = MIN(MAX(right, left + minW), left + maxW);
    }
    if (edges & VKeyResizeEdgeBottom) {
        bottom += delta.y;
        bottom = MAX(bottom, NSMinY(vis) + 4.0);
        bottom = MIN(MAX(bottom, top - maxH), top - minH);
    }
    if (edges & VKeyResizeEdgeTop) {
        top += delta.y;
        top = MIN(top, NSMaxY(vis) - 4.0);
        top = MIN(MAX(top, bottom + minH), bottom + maxH);
    }
    NSRect nf = NSMakeRect(left, bottom, right - left, top - bottom);
    _floatingOrigin = nf.origin;
    _floatingSize = nf.size;
    _hasFloatingOrigin = YES;
    _hasFloatingSize = YES;
    [_mainPanel setFrame:nf display:YES];
    [_mainView rebuildLayout];
    [self saveState];
}

@end
