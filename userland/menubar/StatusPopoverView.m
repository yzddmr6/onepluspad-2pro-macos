// SPDX-License-Identifier: BSD-2-Clause-Patent
// Apple Control Center–style Bento popover implementation for ErhaiStatus.
#import "StatusPopoverView.h"
#include <CoreGraphics/CoreGraphics.h>
#include <math.h>
#include <string.h>

static NSString *LPop(NSString *key) {
    return NSLocalizedString(key, nil);
}

static const CGFloat kPopoverWidth = 360.0;
static const CGFloat kPadX         = 12.0;
static const CGFloat kInnerWidth   = 336.0;
static const CGFloat kTileWidth    = 164.0;
static const CGFloat kTileGap      = 8.0;
static const CGFloat kCardRadius   = 12.0;

static BOOL isDarkAppearance(NSAppearance *appearance) {
    NSAppearanceName match = [appearance bestMatchFromAppearancesWithNames:@[
        NSAppearanceNameAqua,
        NSAppearanceNameDarkAqua,
    ]];
    return [match isEqualToString:NSAppearanceNameDarkAqua];
}

static NSColor *bentoCardFillColor(BOOL hovered) {
    NSAppearance *app = [NSAppearance currentDrawingAppearance] ?: [NSApp effectiveAppearance];
    BOOL dark = isDarkAppearance(app);
    if (dark) {
        return [NSColor colorWithWhite:1.0 alpha:(hovered ? 0.095 : 0.065)];
    }
    return [NSColor colorWithWhite:1.0 alpha:(hovered ? 0.76 : 0.62)];
}

static NSColor *bentoHairlineColor(void) {
    return [[NSColor separatorColor] colorWithAlphaComponent:0.45];
}

static NSColor *subtleTrackColor(void) {
    NSAppearance *app = [NSAppearance currentDrawingAppearance] ?: [NSApp effectiveAppearance];
    return isDarkAppearance(app)
        ? [NSColor colorWithWhite:1.0 alpha:0.09]
        : [NSColor colorWithWhite:0.0 alpha:0.075];
}

static NSString *formatBytesCompact(uint64_t bytes) {
    static const double kKiB = 1024.0;
    static const double kMiB = 1024.0 * 1024.0;
    static const double kGiB = 1024.0 * 1024.0 * 1024.0;
    if (bytes == 0) return @"0 MB";
    if ((double)bytes >= kGiB) {
        double gb = (double)bytes / kGiB;
        return gb >= 100.0
            ? [NSString stringWithFormat:@"%.0f GB", gb]
            : [NSString stringWithFormat:@"%.1f GB", gb];
    }
    if ((double)bytes >= kMiB) {
        double mb = (double)bytes / kMiB;
        return mb >= 10.0
            ? [NSString stringWithFormat:@"%.0f MB", mb]
            : [NSString stringWithFormat:@"%.1f MB", mb];
    }
    if ((double)bytes >= kKiB) {
        return [NSString stringWithFormat:@"%.0f KB", (double)bytes / kKiB];
    }
    return [NSString stringWithFormat:@"%llu B", (unsigned long long)bytes];
}

static NSString *formatGiBValue(uint64_t bytes) {
    double gb = (double)bytes / (1024.0 * 1024.0 * 1024.0);
    return [NSString stringWithFormat:@"%.1f", gb];
}

static NSString *formatTimeRemaining(unsigned minutes, BOOL toFull) {
    if (minutes == 0 || minutes >= 65535) return nil;
    unsigned h = minutes / 60;
    unsigned m = minutes % 60;
    if (h == 0) {
        return [NSString stringWithFormat:LPop(toFull ? @"power.timeToFullMin" : @"power.timeToEmptyMin"), m];
    }
    if (m == 0) {
        return [NSString stringWithFormat:LPop(toFull ? @"power.timeToFullHrExact" : @"power.timeToEmptyHrExact"), h];
    }
    return [NSString stringWithFormat:LPop(toFull ? @"power.timeToFullHr" : @"power.timeToEmptyHr"), h, m];
}

static NSString *localizedThermalLabel(NSProcessInfoThermalState state) {
    switch (state) {
        case NSProcessInfoThermalStateNominal:  return LPop(@"thermal.nominal");
        case NSProcessInfoThermalStateFair:     return LPop(@"thermal.fair");
        case NSProcessInfoThermalStateSerious:  return LPop(@"thermal.serious");
        case NSProcessInfoThermalStateCritical: return LPop(@"thermal.critical");
    }
    return LPop(@"thermal.nominal");
}

static NSColor *thermalDotColor(NSProcessInfoThermalState state) {
    switch (state) {
        case NSProcessInfoThermalStateNominal:  return [NSColor systemGreenColor];
        case NSProcessInfoThermalStateFair:     return [NSColor systemYellowColor];
        case NSProcessInfoThermalStateSerious:  return [NSColor systemOrangeColor];
        case NSProcessInfoThermalStateCritical: return [NSColor systemRedColor];
    }
    return [NSColor systemGreenColor];
}

static NSString *localizedPressureShort(int level) {
    if (level >= 4) return LPop(@"mem.pressure.critical");
    if (level >= 2) return LPop(@"mem.pressure.warn");
    return LPop(@"mem.pressure.normal");
}

static NSColor *pressureColorForLevel(int level) {
    if (level >= 4) return [NSColor systemRedColor];
    if (level >= 2) return [NSColor systemOrangeColor];
    return [NSColor systemGreenColor];
}

static NSString *localizedBootTargetName(NSString *target) {
    NSString *lower = target.lowercaseString;
    if ([lower isEqualToString:@"linux"] || [lower isEqualToString:@"ubuntu"]) return LPop(@"switch.target.linux");
    if ([lower isEqualToString:@"android"]) return LPop(@"switch.target.android");
    if ([lower isEqualToString:@"macos"]) return LPop(@"switch.target.macos");
    if ([lower isEqualToString:@"menu"]) return LPop(@"switch.target.menu");
    if ([lower isEqualToString:@"fastboot"]) return LPop(@"switch.target.fastboot");
    return target;
}

static NSString *truncateComposedString(NSString *str, NSUInteger maxUnits) {
    if (str.length <= maxUnits) return str;
    NSRange r = [str rangeOfComposedCharacterSequencesForRange:NSMakeRange(0, maxUnits)];
    if (r.location == 0 && r.length > 0 && r.length < str.length) {
        return [str substringWithRange:r];
    }
    return str;
}

static NSTextField *makeLabel(NSFont *font, NSColor *color, NSTextAlignment align) {
    NSTextField *lbl = [NSTextField labelWithString:@""];
    lbl.font = font;
    lbl.textColor = color;
    lbl.alignment = align;
    lbl.lineBreakMode = NSLineBreakByTruncatingTail;
    return lbl;
}

static NSString *formatPacketCount(uint64_t n) {
    static NSNumberFormatter *sFmt = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        sFmt = [[NSNumberFormatter alloc] init];
        sFmt.numberStyle = NSNumberFormatterDecimalStyle;
        sFmt.usesGroupingSeparator = YES;
    });
    return [sFmt stringFromNumber:@(n)] ?: [NSString stringWithFormat:@"%llu", (unsigned long long)n];
}

static void addKvRow(NSView *parent, CGFloat y, CGFloat x, CGFloat keyW, CGFloat totalW, CGFloat fontSize,
                     NSString *keyText, NSTextField *__strong *outValLabel) {
    NSTextField *kLbl = makeLabel([NSFont systemFontOfSize:fontSize weight:NSFontWeightRegular],
                                  [NSColor tertiaryLabelColor], NSTextAlignmentLeft);
    kLbl.stringValue = keyText;
    kLbl.frame = NSMakeRect(x, y, keyW, 14.0);
    [parent addSubview:kLbl];

    NSTextField *vLbl = makeLabel([NSFont monospacedDigitSystemFontOfSize:fontSize weight:NSFontWeightMedium],
                                  [NSColor secondaryLabelColor], NSTextAlignmentRight);
    vLbl.stringValue = @"--";
    vLbl.frame = NSMakeRect(x + keyW + 2.0, y, totalW - keyW - 2.0, 14.0);
    [parent addSubview:vLbl];
    if (outValLabel) *outValLabel = vLbl;
}

static NSImageView *makeSymbolView(NSString *symbolName, CGFloat ptSize, NSFontWeight weight, NSColor *tint) {
    NSImageSymbolConfiguration *cfg = [NSImageSymbolConfiguration configurationWithPointSize:ptSize weight:weight];
    NSImage *img = [[NSImage imageWithSystemSymbolName:symbolName accessibilityDescription:nil]
                    imageWithSymbolConfiguration:cfg];
    img.template = YES;
    NSImageView *iv = [[NSImageView alloc] initWithFrame:NSZeroRect];
    iv.image = img;
    iv.imageScaling = NSImageScaleProportionallyDown;
    iv.contentTintColor = tint;
    return iv;
}

#pragma mark - Flipped Layout Container

@interface ErhaiFlippedView : NSView
@end

@implementation ErhaiFlippedView
- (BOOL)isFlipped { return YES; }
@end

#pragma mark - Header Squircle Icon View

@interface ErhaiSquircleIconView : NSView
@end

@implementation ErhaiSquircleIconView {
    NSImageView *_symbolView;
}

- (instancetype)initWithFrame:(NSRect)frameRect symbolName:(NSString *)symbolName {
    self = [super initWithFrame:frameRect];
    if (!self) return nil;
    _symbolView = makeSymbolView(symbolName, 15.5, NSFontWeightMedium, [NSColor controlAccentColor]);
    _symbolView.frame = NSMakeRect(5.0, 5.0, frameRect.size.width - 10.0, frameRect.size.height - 10.0);
    [self addSubview:_symbolView];
    return self;
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect r = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:9.0 yRadius:9.0];
    [[[NSColor controlAccentColor] colorWithAlphaComponent:0.16] setFill];
    [p fill];
    p.lineWidth = 0.5;
    [[[NSColor controlAccentColor] colorWithAlphaComponent:0.28] setStroke];
    [p stroke];
}

@end

#pragma mark - Hairline Divider & Status Dot Views

@interface ErhaiHairlineView : NSView
@end

@implementation ErhaiHairlineView
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [bentoHairlineColor() setFill];
    NSRectFillUsingOperation(NSMakeRect(0, 0, self.bounds.size.width, 0.5), NSCompositingOperationSourceOver);
}
@end

@interface ErhaiDotView : NSView
@property (nonatomic, strong) NSColor *dotColor;
@end

@implementation ErhaiDotView
- (void)setDotColor:(NSColor *)dotColor {
    _dotColor = dotColor;
    [self setNeedsDisplay:YES];
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(self.bounds, 0.5, 0.5)];
    [(_dotColor ?: [NSColor systemGreenColor]) setFill];
    [p fill];
}
@end

#pragma mark - Bento Card View

@interface ErhaiBentoCardView : NSView
@property (nonatomic, copy, nullable) void (^onClick)(void);
@property (nonatomic, strong, nullable) NSColor *tintOverlayColor;
@end

@implementation ErhaiBentoCardView {
    NSTrackingArea *_trackingArea;
    BOOL _hovered;
    BOOL _pressed;
}

- (BOOL)isFlipped { return YES; }

- (NSView *)hitTest:(NSPoint)point {
    NSView *hit = [super hitTest:point];
    if (hit && self.onClick) {
        return self;
    }
    return hit;
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_trackingArea) [self removeTrackingArea:_trackingArea];
    if (!self.onClick) {
        _hovered = NO;
        return;
    }
    NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect;
    _trackingArea = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:opts owner:self userInfo:nil];
    [self addTrackingArea:_trackingArea];
}

- (void)setOnClick:(void (^)(void))onClick {
    _onClick = [onClick copy];
    [self updateTrackingAreas];
    [self setNeedsDisplay:YES];
}

- (void)mouseEntered:(NSEvent *)event {
    (void)event;
    if (!self.onClick) return;
    _hovered = YES;
    [self setNeedsDisplay:YES];
}

- (void)mouseExited:(NSEvent *)event {
    (void)event;
    _hovered = NO;
    _pressed = NO;
    [self setNeedsDisplay:YES];
}

- (void)mouseDown:(NSEvent *)event {
    if (!self.onClick) {
        [super mouseDown:event];
        return;
    }
    _pressed = YES;
    [self setNeedsDisplay:YES];
}

- (void)mouseUp:(NSEvent *)event {
    if (!self.onClick) {
        [super mouseUp:event];
        return;
    }
    BOOL wasPressed = _pressed;
    _pressed = NO;
    NSPoint loc = [self convertPoint:event.locationInWindow fromView:nil];
    BOOL inside = NSPointInRect(loc, self.bounds);
    _hovered = inside;
    [self setNeedsDisplay:YES];
    if (wasPressed && inside && self.onClick) {
        self.onClick();
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect r = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:r xRadius:kCardRadius yRadius:kCardRadius];
    [bentoCardFillColor(_hovered || _pressed) setFill];
    [path fill];

    if (self.tintOverlayColor) {
        [self.tintOverlayColor setFill];
        [path fill];
    }

    path.lineWidth = 0.5;
    [bentoHairlineColor() setStroke];
    [path stroke];
}

@end

#pragma mark - Circular Hover Icon Button

@interface ErhaiCircleIconButton : NSView
@property (nonatomic, assign) BOOL activeHighlight;
@property (nonatomic, copy, nullable) void (^onAction)(NSView *sender);
- (instancetype)initWithFrame:(NSRect)frame symbolName:(NSString *)symbolName pointSize:(CGFloat)ptSize;
@end

@implementation ErhaiCircleIconButton {
    NSImageView *_iconView;
    NSTrackingArea *_tracking;
    BOOL _hovered;
    BOOL _pressed;
}

- (BOOL)isFlipped { return YES; }

- (instancetype)initWithFrame:(NSRect)frame symbolName:(NSString *)symbolName pointSize:(CGFloat)ptSize {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    _iconView = makeSymbolView(symbolName, ptSize, NSFontWeightMedium, [NSColor secondaryLabelColor]);
    _iconView.frame = NSMakeRect(4.0, 4.0, frame.size.width - 8.0, frame.size.height - 8.0);
    [self addSubview:_iconView];
    return self;
}

- (void)setActiveHighlight:(BOOL)activeHighlight {
    _activeHighlight = activeHighlight;
    _iconView.contentTintColor = activeHighlight ? [NSColor controlAccentColor] : [NSColor secondaryLabelColor];
    [self setNeedsDisplay:YES];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect;
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:opts owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)mouseEntered:(NSEvent *)e { (void)e; _hovered = YES; [self setNeedsDisplay:YES]; }
- (void)mouseExited:(NSEvent *)e  { (void)e; _hovered = NO; _pressed = NO; [self setNeedsDisplay:YES]; }
- (void)mouseDown:(NSEvent *)e    { (void)e; _pressed = YES; [self setNeedsDisplay:YES]; }

- (void)mouseUp:(NSEvent *)e {
    BOOL wasPressed = _pressed;
    _pressed = NO;
    NSPoint loc = [self convertPoint:e.locationInWindow fromView:nil];
    BOOL inside = NSPointInRect(loc, self.bounds);
    _hovered = inside;
    [self setNeedsDisplay:YES];
    if (wasPressed && inside && self.onAction) {
        self.onAction(self);
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    if (!_activeHighlight && !_hovered && !_pressed) return;
    NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(self.bounds, 0.5, 0.5)];
    if (_activeHighlight) {
        [[[NSColor controlAccentColor] colorWithAlphaComponent:(_pressed ? 0.28 : 0.18)] setFill];
    } else {
        [[[NSColor labelColor] colorWithAlphaComponent:(_pressed ? 0.14 : 0.08)] setFill];
    }
    [p fill];
}

@end

#pragma mark - Capsule Pill Badge / Clickable Pill Button

typedef NS_ENUM(NSInteger, ErhaiPillStyle) {
    ErhaiPillStyleNeutral = 0,
    ErhaiPillStyleCard,
    ErhaiPillStyleAccentSubtle,
    ErhaiPillStyleAccentSolid,
    ErhaiPillStyleFastCharge,
};

@interface ErhaiPillView : NSView
@property (nonatomic, copy) NSString *text;
@property (nonatomic, strong) NSFont *font;
@property (nonatomic, assign) ErhaiPillStyle pillStyle;
@property (nonatomic, assign) CGFloat cornerRadius;
@property (nonatomic, assign) CGFloat horizontalPadding;
@property (nonatomic, assign) BOOL enabled;
@property (nonatomic, copy, nullable) NSString *symbolName;
@property (nonatomic, copy, nullable) void (^onAction)(void);
- (CGFloat)fittedWidth;
@end

@implementation ErhaiPillView {
    NSTrackingArea *_tracking;
    BOOL _hovered;
    BOOL _pressed;
}

- (instancetype)initWithFrame:(NSRect)frameRect {
    self = [super initWithFrame:frameRect];
    if (!self) return nil;
    _text = @"";
    _font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium];
    _pillStyle = ErhaiPillStyleNeutral;
    _cornerRadius = 6.0;
    _horizontalPadding = 7.0;
    _enabled = YES;
    return self;
}

- (CGFloat)fittedWidth {
    NSSize sz = [_text sizeWithAttributes:@{ NSFontAttributeName: _font }];
    CGFloat symExtra = _symbolName.length > 0 ? 15.0 : 0.0;
    return ceil(sz.width + symExtra + _horizontalPadding * 2.0 + 2.0);
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    if (!self.onAction) return;
    NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect;
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:opts owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)setOnAction:(void (^)(void))onAction {
    _onAction = [onAction copy];
    [self updateTrackingAreas];
}

- (void)mouseEntered:(NSEvent *)e { (void)e; if (_enabled && _onAction) { _hovered = YES; [self setNeedsDisplay:YES]; } }
- (void)mouseExited:(NSEvent *)e  { (void)e; _hovered = NO; _pressed = NO; [self setNeedsDisplay:YES]; }

- (void)mouseDown:(NSEvent *)e {
    if (!_enabled || !_onAction) {
        [super mouseDown:e];
        return;
    }
    _pressed = YES;
    [self setNeedsDisplay:YES];
}

- (void)mouseUp:(NSEvent *)e {
    if (!_enabled || !_onAction) {
        [super mouseUp:e];
        return;
    }
    BOOL wasPressed = _pressed;
    _pressed = NO;
    NSPoint loc = [self convertPoint:e.locationInWindow fromView:nil];
    BOOL inside = NSPointInRect(loc, self.bounds);
    _hovered = inside;
    [self setNeedsDisplay:YES];
    if (wasPressed && inside && _onAction) {
        _onAction();
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect r = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:_cornerRadius yRadius:_cornerRadius];

    NSColor *fill = nil;
    NSColor *stroke = nil;
    NSColor *fg = nil;
    BOOL hi = _enabled && (_hovered || _pressed);

    switch (_pillStyle) {
        case ErhaiPillStyleCard:
            fill = bentoCardFillColor(hi);
            stroke = bentoHairlineColor();
            fg = _enabled ? [NSColor labelColor] : [NSColor tertiaryLabelColor];
            break;
        case ErhaiPillStyleAccentSolid:
            fill = [[NSColor controlAccentColor] colorWithAlphaComponent:(_pressed ? 0.82 : (hi ? 0.92 : 1.0))];
            fg = [NSColor whiteColor];
            break;
        case ErhaiPillStyleAccentSubtle:
            fill = [[NSColor controlAccentColor] colorWithAlphaComponent:(_pressed ? 0.26 : (hi ? 0.20 : 0.13))];
            stroke = [[NSColor controlAccentColor] colorWithAlphaComponent:0.25];
            fg = [NSColor controlAccentColor];
            break;
        case ErhaiPillStyleFastCharge: {
            NSAppearance *app = [NSAppearance currentDrawingAppearance] ?: [NSApp effectiveAppearance];
            BOOL dark = isDarkAppearance(app);
            NSColor *fastBase = dark ? [NSColor systemMintColor] : [NSColor systemTealColor];
            fill = [fastBase colorWithAlphaComponent:0.16];
            stroke = [fastBase colorWithAlphaComponent:0.34];
            fg = fastBase;
            break;
        }
        case ErhaiPillStyleNeutral:
        default:
            fill = [[NSColor labelColor] colorWithAlphaComponent:(_pressed ? 0.14 : (hi ? 0.10 : 0.065))];
            stroke = [[NSColor separatorColor] colorWithAlphaComponent:0.35];
            fg = _enabled ? [NSColor labelColor] : [NSColor tertiaryLabelColor];
            break;
    }

    if (fill) { [fill setFill]; [p fill]; }
    if (stroke) { p.lineWidth = 0.5; [stroke setStroke]; [p stroke]; }

    NSMutableParagraphStyle *ps = [[NSMutableParagraphStyle alloc] init];
    ps.lineBreakMode = NSLineBreakByTruncatingTail;
    NSDictionary<NSAttributedStringKey, id> *attrs = @{
        NSFontAttributeName: _font,
        NSForegroundColorAttributeName: fg,
        NSParagraphStyleAttributeName: ps,
    };
    NSSize textSz = [_text sizeWithAttributes:attrs];
    CGFloat symW = 0.0;
    NSImage *symImg = nil;
    if (_symbolName.length > 0) {
        NSImageSymbolConfiguration *cfg =
            [NSImageSymbolConfiguration configurationWithPointSize:_font.pointSize - 0.5 weight:NSFontWeightSemibold];
        symImg = [[NSImage imageWithSystemSymbolName:_symbolName accessibilityDescription:nil]
                  imageWithSymbolConfiguration:cfg];
        if (symImg) symW = symImg.size.width + 3.5;
    }

    CGFloat availW = MAX(4.0, self.bounds.size.width - _horizontalPadding * 2.0);
    CGFloat maxTextW = MAX(2.0, availW - symW);
    CGFloat drawTextW = MIN(ceil(textSz.width), maxTextW);
    CGFloat contentW = symW + drawTextW;
    CGFloat startX = _horizontalPadding + (availW - contentW) * 0.5;

    if (symImg) {
        NSSize isz = symImg.size;
        NSRect ir = NSMakeRect(startX, (self.bounds.size.height - isz.height) * 0.5, isz.width, isz.height);
        NSImage *tinted = [NSImage imageWithSize:isz flipped:NO drawingHandler:^BOOL(NSRect dst) {
            [symImg drawInRect:dst fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
            [fg setFill];
            NSRectFillUsingOperation(dst, NSCompositingOperationSourceAtop);
            return YES;
        }];
        [tinted drawInRect:ir];
        startX += symW;
    }
    CGFloat ty = (self.bounds.size.height - textSz.height) * 0.5;
    [_text drawInRect:NSMakeRect(startX, ty, drawTextW, ceil(textSz.height)) withAttributes:attrs];
}

@end

#pragma mark - Smooth CoreGraphics Area Sparkline View

@interface ErhaiSparklineView : NSView
@property (nonatomic, strong) NSColor *primaryColor;
@property (nonatomic, strong, nullable) NSColor *secondaryColor;
- (void)setPrimarySamples:(const double *)samples count:(unsigned)count maxScale:(double)maxScale;
- (void)setPrimarySamples:(const double *)primary
                secondary:(const double *)secondary
                    count:(unsigned)count
                 maxScale:(double)maxScale;
@end

@implementation ErhaiSparklineView {
    double _primary[kErhaiSparklineCap];
    double _secondary[kErhaiSparklineCap];
    unsigned _count;
    BOOL _hasSecondary;
    double _maxScale;
}

- (instancetype)initWithFrame:(NSRect)frameRect {
    self = [super initWithFrame:frameRect];
    if (!self) return nil;
    _primaryColor = [NSColor controlAccentColor];
    _maxScale = 100.0;
    return self;
}

- (void)setPrimarySamples:(const double *)samples count:(unsigned)count maxScale:(double)maxScale {
    _hasSecondary = NO;
    _count = count > kErhaiSparklineCap ? kErhaiSparklineCap : count;
    if (samples && _count > 0) {
        memcpy(_primary, samples, (size_t)_count * sizeof(double));
    }
    _maxScale = (isfinite(maxScale) && maxScale > 1.0) ? maxScale : 100.0;
    [self setNeedsDisplay:YES];
}

- (void)setPrimarySamples:(const double *)primary
                secondary:(const double *)secondary
                    count:(unsigned)count
                 maxScale:(double)maxScale {
    _hasSecondary = (secondary != NULL);
    _count = count > kErhaiSparklineCap ? kErhaiSparklineCap : count;
    if (primary && _count > 0) {
        memcpy(_primary, primary, (size_t)_count * sizeof(double));
    }
    if (secondary && _count > 0) {
        memcpy(_secondary, secondary, (size_t)_count * sizeof(double));
    }
    _maxScale = (isfinite(maxScale) && maxScale > 1.0) ? maxScale : 65536.0;
    [self setNeedsDisplay:YES];
}

static void buildNormalizedPoints(const double *src, unsigned count, double maxScale,
                                  NSRect plotRect, CGPoint outPts[kErhaiSparklineCap]) {
    double lead = (count > 0) ? src[0] : 0.0;
    unsigned padCount = kErhaiSparklineCap - count;
    for (unsigned i = 0; i < kErhaiSparklineCap; ++i) {
        double v = (i < padCount) ? lead : src[i - padCount];
        if (!isfinite(v) || v < 0.0) v = 0.0;
        double norm = maxScale > 0.0 ? (v / maxScale) : 0.0;
        if (norm < 0.0) norm = 0.0;
        if (norm > 1.0) norm = 1.0;
        CGFloat x = plotRect.origin.x + ((CGFloat)i / (CGFloat)(kErhaiSparklineCap - 1)) * plotRect.size.width;
        CGFloat y = plotRect.origin.y + (CGFloat)norm * plotRect.size.height;
        outPts[i] = CGPointMake(x, y);
    }
}

static void appendSmoothCurve(CGContextRef ctx, const CGPoint pts[kErhaiSparklineCap]) {
    CGContextMoveToPoint(ctx, pts[0].x, pts[0].y);
    for (unsigned i = 1; i + 1 < kErhaiSparklineCap; ++i) {
        CGFloat midX = (pts[i].x + pts[i + 1].x) * 0.5;
        CGFloat midY = (pts[i].y + pts[i + 1].y) * 0.5;
        CGContextAddQuadCurveToPoint(ctx, pts[i].x, pts[i].y, midX, midY);
    }
    CGPoint prev = pts[kErhaiSparklineCap - 2];
    CGPoint last = pts[kErhaiSparklineCap - 1];
    CGContextAddQuadCurveToPoint(ctx, prev.x, prev.y, last.x, last.y);
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    NSBezierPath *track = [NSBezierPath bezierPathWithRoundedRect:b xRadius:4.5 yRadius:4.5];
    [[[NSColor labelColor] colorWithAlphaComponent:0.038] setFill];
    [track fill];

    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    if (!ctx) return;

    CGContextSaveGState(ctx);
    [track addClip];

    // Subtle 50% horizontal reference hairline.
    [[[NSColor separatorColor] colorWithAlphaComponent:0.20] setStroke];
    NSBezierPath *midLine = [NSBezierPath bezierPath];
    CGFloat midY = floor(b.size.height * 0.5) + 0.5;
    [midLine moveToPoint:NSMakePoint(2.0, midY)];
    [midLine lineToPoint:NSMakePoint(b.size.width - 2.0, midY)];
    midLine.lineWidth = 0.5;
    [midLine stroke];

    NSRect plot = NSMakeRect(2.5, 2.5, b.size.width - 5.5, b.size.height - 5.5);
    if (plot.size.width <= 4.0 || plot.size.height <= 4.0) {
        CGContextRestoreGState(ctx);
        return;
    }

    if (_hasSecondary && _secondaryColor) {
        CGPoint secPts[kErhaiSparklineCap];
        buildNormalizedPoints(_secondary, _count, _maxScale, plot, secPts);
        CGContextSaveGState(ctx);
        CGContextBeginPath(ctx);
        appendSmoothCurve(ctx, secPts);
        CGContextSetStrokeColorWithColor(ctx, [[_secondaryColor colorWithAlphaComponent:0.78] CGColor]);
        CGContextSetLineWidth(ctx, 1.25);
        CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextSetLineJoin(ctx, kCGLineJoinRound);
        CGContextStrokePath(ctx);
        CGContextRestoreGState(ctx);
    }

    CGPoint pts[kErhaiSparklineCap];
    buildNormalizedPoints(_primary, _count, _maxScale, plot, pts);
    NSColor *pColor = _primaryColor ?: [NSColor controlAccentColor];

    // Area gradient fill under primary curve.
    CGContextSaveGState(ctx);
    CGContextBeginPath(ctx);
    appendSmoothCurve(ctx, pts);
    CGContextAddLineToPoint(ctx, pts[kErhaiSparklineCap - 1].x, 0.0);
    CGContextAddLineToPoint(ctx, pts[0].x, 0.0);
    CGContextClosePath(ctx);
    CGContextClip(ctx);

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    NSColor *topC = [[pColor colorWithAlphaComponent:0.25] colorUsingColorSpace:[NSColorSpace deviceRGBColorSpace]]
        ?: [NSColor colorWithDeviceRed:0.2 green:0.5 blue:1.0 alpha:0.25];
    NSColor *botC = [[pColor colorWithAlphaComponent:0.02] colorUsingColorSpace:[NSColorSpace deviceRGBColorSpace]]
        ?: [NSColor colorWithDeviceRed:0.2 green:0.5 blue:1.0 alpha:0.02];
    const void *vals[2] = { topC.CGColor, botC.CGColor };
    CFArrayRef colors = CFArrayCreate(kCFAllocatorDefault, vals, 2, &kCFTypeArrayCallBacks);
    const CGFloat locs[2] = { 0.0, 1.0 };
    CGGradientRef grad = CGGradientCreateWithColors(cs, colors, locs);
    if (grad) {
        CGContextDrawLinearGradient(ctx, grad, CGPointMake(0, b.size.height), CGPointMake(0, 0), 0);
        CGGradientRelease(grad);
    }
    if (colors) CFRelease(colors);
    CGColorSpaceRelease(cs);
    CGContextRestoreGState(ctx);

    // Crisp 1.5 pt primary curve stroke + live endpoint dot.
    CGContextBeginPath(ctx);
    appendSmoothCurve(ctx, pts);
    CGContextSetStrokeColorWithColor(ctx, pColor.CGColor);
    CGContextSetLineWidth(ctx, 1.5);
    CGContextSetLineCap(ctx, kCGLineCapRound);
    CGContextSetLineJoin(ctx, kCGLineJoinRound);
    CGContextStrokePath(ctx);

    CGPoint last = pts[kErhaiSparklineCap - 1];
    CGContextSetFillColorWithColor(ctx, pColor.CGColor);
    CGContextFillEllipseInRect(ctx, CGRectMake(last.x - 2.0, last.y - 2.0, 4.0, 4.0));

    CGContextRestoreGState(ctx);
}

@end

#pragma mark - Capsule Progress Bar Views (Memory & Battery)

@interface ErhaiCapsuleBarView : NSView
@property (nonatomic, assign) double primaryFraction;
@property (nonatomic, assign) double secondaryFraction;
@property (nonatomic, strong) NSColor *barColor;
@end

@implementation ErhaiCapsuleBarView

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    CGFloat r = b.size.height * 0.5;
    NSBezierPath *capsule = [NSBezierPath bezierPathWithRoundedRect:b xRadius:r yRadius:r];
    [subtleTrackColor() setFill];
    [capsule fill];

    double p = _primaryFraction;
    double s = _secondaryFraction;
    if (!isfinite(p) || p < 0.0) p = 0.0;
    if (!isfinite(s) || s < 0.0) s = 0.0;
    if (p > 1.0) p = 1.0;
    if (p + s > 1.0) s = 1.0 - p;
    if (p <= 0.0 && s <= 0.0) return;

    [NSGraphicsContext saveGraphicsState];
    [capsule addClip];
    NSColor *c = _barColor ?: [NSColor systemGreenColor];
    CGFloat totalW = (CGFloat)(p + s) * b.size.width;
    if (totalW > 0.0 && totalW < b.size.height) totalW = b.size.height;
    CGFloat primW = (CGFloat)p * b.size.width;
    if (s > 0.002) {
        [[c colorWithAlphaComponent:0.45] setFill];
        NSRectFillUsingOperation(NSMakeRect(0, 0, totalW, b.size.height), NSCompositingOperationSourceOver);
    }
    if (p > 0.0) {
        CGFloat drawW = s > 0.002 ? primW : totalW;
        [c setFill];
        NSRectFillUsingOperation(NSMakeRect(0, 0, drawW, b.size.height), NSCompositingOperationSourceOver);
    }
    [NSGraphicsContext restoreGraphicsState];
}

@end

#pragma mark - ErhaiStatusPopoverController

@implementation ErhaiStatusPopoverController {
    NSString *_appVersion;
    NSString *_macOSLabel;
    NSString *_commitShort;
    ErhaiStatusPrefs _prefs;

    BOOL _haveLinux;
    BOOL _haveAndroid;
    NSString *_pendingNext;
    ErhaiUpdateState _updateState;
    NSString *_latestVersion;

    NSVisualEffectView *_effectView;
    ErhaiFlippedView *_container;

    // Top Header
    ErhaiFlippedView *_headerRow;
    NSTextField *_titleLabel;
    ErhaiPillView *_versionPill;
    NSTextField *_macOSField;
    ErhaiPillView *_authorPill;
    ErhaiCircleIconButton *_expandHeaderBtn;
    ErhaiCircleIconButton *_customizeBtn;
    ErhaiCircleIconButton *_moreBtn;

    // Dashboard Mode views
    ErhaiFlippedView *_dashboardGroup;
    ErhaiBentoCardView *_emptyHintCard;

    ErhaiFlippedView *_computeRow;
    ErhaiBentoCardView *_cpuCard;
    NSTextField *_cpuPctLabel;
    ErhaiSparklineView *_cpuSparkView;
    NSTextField *_cpuFreqLabel;
    ErhaiFlippedView *_cpuDetailGroup;
    NSTextField *_cpuKvLoadVal;
    NSTextField *_cpuKvSplitVal;
    NSTextField *_cpuKvPrimeVal;
    NSTextField *_cpuKvPerfVal;

    ErhaiBentoCardView *_memCard;
    NSImageView *_memSymbolView;
    NSTextField *_memPctLabel;
    ErhaiCapsuleBarView *_memBarView;
    NSTextField *_memUsedLabel;
    ErhaiDotView *_memPressureDot;
    NSTextField *_memPressureLabel;
    ErhaiFlippedView *_memDetailGroup;
    NSTextField *_memKvAppVal;
    NSTextField *_memKvWiredVal;
    NSTextField *_memKvCompVal;
    NSTextField *_memKvAvailSwapVal;

    ErhaiBentoCardView *_netCard;
    NSImageView *_netSymbolView;
    NSTextField *_netTitleLabel;
    ErhaiPillView *_netKindPill;
    NSTextField *_netSessionLabel;
    NSTextField *_netDownValueLabel;
    NSTextField *_netUpValueLabel;
    ErhaiSparklineView *_netSparkView;
    ErhaiFlippedView *_netDetailGroup;
    NSTextField *_netKvIfaceVal;
    NSTextField *_netKvPacketsVal;

    ErhaiBentoCardView *_powerCard;
    NSImageView *_powerSymbolView;
    NSTextField *_powerStateLabel;
    ErhaiPillView *_powerBadgePill;
    ErhaiCapsuleBarView *_powerBarView;
    NSTextField *_powerTimeLabel;
    ErhaiDotView *_thermalDot;
    NSTextField *_thermalLabel;
    ErhaiFlippedView *_powerDetailGroup;
    NSTextField *_powerKvInKey;
    NSTextField *_powerKvInVal;
    NSTextField *_powerKvBattSysVal;
    NSTextField *_powerKvThermVal;

    // Hardware & System Card (revealed when expandAllDetails == YES)
    ErhaiBentoCardView *_hwCard;
    NSTextField *_hwCommitLabel;
    NSTextField *_hwKvGfxVal;
    NSTextField *_hwKvUfsVal;
    NSTextField *_hwKvSysVal;

    // Prominent Expand / Collapse Toggle Button
    ErhaiPillView *_expandToggleBtn;

    ErhaiBentoCardView *_switchCard;
    ErhaiFlippedView *_pendingBanner;
    NSTextField *_pendingLabel;
    ErhaiPillView *_pendingCancelPill;
    ErhaiPillView *_ubuntuBtn;
    ErhaiPillView *_androidBtn;
    ErhaiPillView *_fastbootBtn;

    // Customize Mode views
    ErhaiFlippedView *_customizeGroup;
    NSButton *_chkBarCpu;
    NSButton *_chkBarMem;
    NSButton *_chkBarNetwork;
    NSButton *_chkBarPower;
    NSButton *_chkBarPowerBatt;
    NSSegmentedControl *_segNetStyle;

    NSButton *_chkPanelCompute;
    NSButton *_chkPanelNetwork;
    NSButton *_chkPanelPower;
    NSButton *_chkPanelSwitch;
    NSButton *_chkPanelExpandDefault;

    NSSegmentedControl *_segRefresh;
}

- (instancetype)initWithAppVersion:(NSString *)appVersion
                        macOSLabel:(NSString *)macOSLabel
                       commitShort:(NSString *)commitShort
                             prefs:(ErhaiStatusPrefs)prefs {
    self = [super initWithNibName:nil bundle:nil];
    if (!self) return nil;
    _appVersion = [appVersion copy] ?: @"0.0.0";
    _macOSLabel = [macOSLabel copy] ?: @"macOS";
    _commitShort = [commitShort copy];
    _prefs = prefs;
    _expandAllDetails = prefs.expandAllDetails;
    _haveLinux = YES;
    return self;
}

- (void)loadView {
    NSRect initRect = NSMakeRect(0, 0, kPopoverWidth, 430.0);
    _effectView = [[NSVisualEffectView alloc] initWithFrame:initRect];
    _effectView.material = NSVisualEffectMaterialPopover;
    _effectView.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    _effectView.state = NSVisualEffectStateActive;

    _container = [[ErhaiFlippedView alloc] initWithFrame:initRect];
    _container.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [_effectView addSubview:_container];

    [self buildHeaderRow];
    [self buildDashboardViews];
    [self buildCustomizeViews];
    [self syncCustomizeControlsFromPrefs];
    [self refreshHeaderLayout];
    [self refreshVersionPill];

    self.view = _effectView;
    [self relayoutPopover];
}

#pragma mark - UI Construction

- (void)buildHeaderRow {
    _headerRow = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(kPadX, 12.0, kInnerWidth, 38.0)];
    [_container addSubview:_headerRow];

    ErhaiSquircleIconView *squircle =
        [[ErhaiSquircleIconView alloc] initWithFrame:NSMakeRect(0, 2.0, 34.0, 34.0)
                                          symbolName:@"ipad.landscape"];
    [_headerRow addSubview:squircle];

    _titleLabel = makeLabel([NSFont systemFontOfSize:13.5 weight:NSFontWeightSemibold],
                            [NSColor labelColor], NSTextAlignmentLeft);
    _titleLabel.stringValue = @"OnePlus Pad 2 Pro";
    [_titleLabel sizeToFit];
    [_headerRow addSubview:_titleLabel];

    __weak typeof(self) weakSelf = self;

    _versionPill = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(0, 0, 50.0, 16.0)];
    _versionPill.font = [NSFont monospacedSystemFontOfSize:10.0 weight:NSFontWeightMedium];
    _versionPill.cornerRadius = 5.5;
    _versionPill.horizontalPadding = 6.0;
    _versionPill.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestShowChangelog];
    };
    [_headerRow addSubview:_versionPill];

    _macOSField = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular],
                            [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _macOSField.stringValue = [NSString stringWithFormat:@"%@ ·", _macOSLabel];
    [_macOSField sizeToFit];
    [_headerRow addSubview:_macOSField];

    _authorPill = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(0, 0, 74.0, 16.0)];
    _authorPill.text = @"@yzddmr6";
    _authorPill.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium];
    _authorPill.pillStyle = ErhaiPillStyleAccentSubtle;
    _authorPill.cornerRadius = 5.5;
    _authorPill.horizontalPadding = 6.0;
    _authorPill.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestOpenProjectURL];
    };
    [_headerRow addSubview:_authorPill];

    _expandHeaderBtn = [[ErhaiCircleIconButton alloc] initWithFrame:NSMakeRect(kInnerWidth - 86.0, 6.0, 26.0, 26.0)
                                                          symbolName:@"arrow.up.left.and.arrow.down.right"
                                                           pointSize:11.5];
    _expandHeaderBtn.toolTip = LPop(@"header.expand.tip");
    _expandHeaderBtn.activeHighlight = _expandAllDetails;
    _expandHeaderBtn.onAction = ^(NSView *sender) {
        (void)sender;
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.expandAllDetails = !s.expandAllDetails;
    };
    [_headerRow addSubview:_expandHeaderBtn];

    _customizeBtn = [[ErhaiCircleIconButton alloc] initWithFrame:NSMakeRect(kInnerWidth - 56.0, 6.0, 26.0, 26.0)
                                                      symbolName:@"slider.horizontal.3"
                                                       pointSize:12.5];
    _customizeBtn.toolTip = LPop(@"header.customize.tip");
    _customizeBtn.activeHighlight = _customizeMode;
    _customizeBtn.onAction = ^(NSView *sender) {
        (void)sender;
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.customizeMode = !s.customizeMode;
    };
    [_headerRow addSubview:_customizeBtn];

    _moreBtn = [[ErhaiCircleIconButton alloc] initWithFrame:NSMakeRect(kInnerWidth - 26.0, 6.0, 26.0, 26.0)
                                                 symbolName:@"ellipsis.circle"
                                                  pointSize:13.5];
    _moreBtn.toolTip = LPop(@"header.more.tip");
    _moreBtn.onAction = ^(NSView *sender) {
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestShowAdminMenuFromView:sender];
    };
    [_headerRow addSubview:_moreBtn];
}

- (void)buildDashboardViews {
    _dashboardGroup = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(kPadX, 60.0, kInnerWidth, 340.0)];
    [_container addSubview:_dashboardGroup];

    __weak typeof(self) weakSelf = self;

    // Empty fallback card when user unchecks all panel modules.
    _emptyHintCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 58.0)];
    NSTextField *emptyLbl = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular],
                                      [NSColor secondaryLabelColor], NSTextAlignmentCenter);
    emptyLbl.stringValue = LPop(@"panel.empty.hint");
    emptyLbl.frame = NSMakeRect(12.0, 20.0, kInnerWidth - 24.0, 18.0);
    [_emptyHintCard addSubview:emptyLbl];
    _emptyHintCard.onClick = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.customizeMode = YES;
    };
    [_dashboardGroup addSubview:_emptyHintCard];

    // 1. Compute Dual-Tile Row (CPU + Memory)
    _computeRow = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 88.0)];
    [_dashboardGroup addSubview:_computeRow];

    _cpuCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kTileWidth, 88.0)];
    [_computeRow addSubview:_cpuCard];

    NSImageView *cpuSym = makeSymbolView(@"cpu", 12.0, NSFontWeightMedium, [NSColor controlAccentColor]);
    cpuSym.frame = NSMakeRect(11.0, 11.0, 15.0, 15.0);
    [_cpuCard addSubview:cpuSym];

    NSTextField *cpuTitle = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                                      [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    cpuTitle.stringValue = LPop(@"panel.cpu.title");
    cpuTitle.frame = NSMakeRect(29.0, 10.0, 66.0, 16.0);
    [_cpuCard addSubview:cpuTitle];

    _cpuPctLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:16.5 weight:NSFontWeightBold],
                             [NSColor labelColor], NSTextAlignmentRight);
    _cpuPctLabel.stringValue = @"--";
    _cpuPctLabel.frame = NSMakeRect(96.0, 7.0, 57.0, 21.0);
    [_cpuCard addSubview:_cpuPctLabel];

    _cpuSparkView = [[ErhaiSparklineView alloc] initWithFrame:NSMakeRect(11.0, 33.0, 142.0, 26.0)];
    _cpuSparkView.primaryColor = [NSColor controlAccentColor];
    [_cpuCard addSubview:_cpuSparkView];

    _cpuFreqLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightRegular],
                              [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _cpuFreqLabel.frame = NSMakeRect(11.0, 64.0, 142.0, 15.0);
    [_cpuCard addSubview:_cpuFreqLabel];

    _cpuDetailGroup = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(0, 86.0, kTileWidth, 74.0)];
    ErhaiHairlineView *cpuSep = [[ErhaiHairlineView alloc] initWithFrame:NSMakeRect(11.0, 0, kTileWidth - 22.0, 1.0)];
    [_cpuDetailGroup addSubview:cpuSep];
    addKvRow(_cpuDetailGroup, 6.0,  11.0, 26.0, kTileWidth - 22.0, 10.0, LPop(@"panel.cpu.kv.load"),  &_cpuKvLoadVal);
    addKvRow(_cpuDetailGroup, 23.0, 11.0, 26.0, kTileWidth - 22.0, 10.0, LPop(@"panel.cpu.kv.split"), &_cpuKvSplitVal);
    addKvRow(_cpuDetailGroup, 40.0, 11.0, 48.0, kTileWidth - 22.0, 10.0, LPop(@"panel.cpu.kv.prime"), &_cpuKvPrimeVal);
    addKvRow(_cpuDetailGroup, 57.0, 11.0, 48.0, kTileWidth - 22.0, 10.0, LPop(@"panel.cpu.kv.perf"),  &_cpuKvPerfVal);
    [_cpuCard addSubview:_cpuDetailGroup];

    // Memory Tile
    _memCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(kTileWidth + kTileGap, 0, kTileWidth, 88.0)];
    [_computeRow addSubview:_memCard];

    _memSymbolView = makeSymbolView(@"square.stack.3d.up", 12.0, NSFontWeightMedium, [NSColor systemGreenColor]);
    _memSymbolView.frame = NSMakeRect(11.0, 11.0, 15.0, 15.0);
    [_memCard addSubview:_memSymbolView];

    NSTextField *memTitle = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                                      [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    memTitle.stringValue = LPop(@"panel.mem.title");
    memTitle.frame = NSMakeRect(29.0, 10.0, 66.0, 16.0);
    [_memCard addSubview:memTitle];

    _memPctLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:16.5 weight:NSFontWeightBold],
                             [NSColor labelColor], NSTextAlignmentRight);
    _memPctLabel.stringValue = @"--";
    _memPctLabel.frame = NSMakeRect(96.0, 7.0, 57.0, 21.0);
    [_memCard addSubview:_memPctLabel];

    _memBarView = [[ErhaiCapsuleBarView alloc] initWithFrame:NSMakeRect(11.0, 42.5, 142.0, 7.0)];
    _memBarView.barColor = [NSColor systemGreenColor];
    [_memCard addSubview:_memBarView];

    _memUsedLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightRegular],
                              [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _memUsedLabel.frame = NSMakeRect(11.0, 64.0, 88.0, 15.0);
    [_memCard addSubview:_memUsedLabel];

    _memPressureDot = [[ErhaiDotView alloc] initWithFrame:NSMakeRect(102.0, 68.0, 6.5, 6.5)];
    _memPressureDot.dotColor = [NSColor systemGreenColor];
    [_memCard addSubview:_memPressureDot];

    _memPressureLabel = makeLabel([NSFont systemFontOfSize:10.5 weight:NSFontWeightRegular],
                                  [NSColor secondaryLabelColor], NSTextAlignmentRight);
    _memPressureLabel.frame = NSMakeRect(104.0, 64.0, 49.0, 15.0);
    [_memCard addSubview:_memPressureLabel];

    _memDetailGroup = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(0, 86.0, kTileWidth, 74.0)];
    ErhaiHairlineView *memSep = [[ErhaiHairlineView alloc] initWithFrame:NSMakeRect(11.0, 0, kTileWidth - 22.0, 1.0)];
    [_memDetailGroup addSubview:memSep];
    addKvRow(_memDetailGroup, 6.0,  11.0, 56.0, kTileWidth - 22.0, 10.0, LPop(@"panel.mem.kv.app"),       &_memKvAppVal);
    addKvRow(_memDetailGroup, 23.0, 11.0, 56.0, kTileWidth - 22.0, 10.0, LPop(@"panel.mem.kv.wired"),     &_memKvWiredVal);
    addKvRow(_memDetailGroup, 40.0, 11.0, 56.0, kTileWidth - 22.0, 10.0, LPop(@"panel.mem.kv.comp"),      &_memKvCompVal);
    addKvRow(_memDetailGroup, 57.0, 11.0, 60.0, kTileWidth - 22.0, 10.0, LPop(@"panel.mem.kv.availSwap"), &_memKvAvailSwapVal);
    [_memCard addSubview:_memDetailGroup];

    // 2. Live Network Card (336 x 78 collapsed / 120 expanded)
    _netCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 78.0)];
    [_dashboardGroup addSubview:_netCard];

    _netSymbolView = makeSymbolView(@"wifi", 12.0, NSFontWeightMedium, [NSColor controlAccentColor]);
    _netSymbolView.frame = NSMakeRect(12.0, 11.0, 15.0, 15.0);
    [_netCard addSubview:_netSymbolView];

    _netTitleLabel = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                               [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _netTitleLabel.stringValue = LPop(@"panel.net.title");
    [_netTitleLabel sizeToFit];
    _netTitleLabel.frame = NSMakeRect(30.0, 10.0, _netTitleLabel.frame.size.width + 2.0, 16.0);
    [_netCard addSubview:_netTitleLabel];

    _netKindPill = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(NSMaxX(_netTitleLabel.frame) + 6.0, 10.0, 42.0, 15.0)];
    _netKindPill.font = [NSFont systemFontOfSize:9.5 weight:NSFontWeightMedium];
    _netKindPill.cornerRadius = 4.5;
    _netKindPill.horizontalPadding = 5.5;
    [_netCard addSubview:_netKindPill];

    _netSessionLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.0 weight:NSFontWeightRegular],
                                 [NSColor tertiaryLabelColor], NSTextAlignmentRight);
    _netSessionLabel.frame = NSMakeRect(146.0, 11.0, 178.0, 14.0);
    [_netCard addSubview:_netSessionLabel];

    NSTextField *dnArrow = makeLabel([NSFont systemFontOfSize:13.0 weight:NSFontWeightBold],
                                     [NSColor systemCyanColor], NSTextAlignmentLeft);
    dnArrow.stringValue = @"↓";
    dnArrow.frame = NSMakeRect(12.0, 41.0, 13.0, 18.0);
    [_netCard addSubview:dnArrow];

    _netDownValueLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:14.5 weight:NSFontWeightBold],
                                   [NSColor labelColor], NSTextAlignmentLeft);
    _netDownValueLabel.stringValue = @"0 KB/s";
    _netDownValueLabel.frame = NSMakeRect(26.0, 40.0, 96.0, 20.0);
    [_netCard addSubview:_netDownValueLabel];

    NSTextField *upArrow = makeLabel([NSFont systemFontOfSize:13.0 weight:NSFontWeightBold],
                                     [NSColor systemGreenColor], NSTextAlignmentLeft);
    upArrow.stringValue = @"↑";
    upArrow.frame = NSMakeRect(124.0, 41.0, 13.0, 18.0);
    [_netCard addSubview:upArrow];

    _netUpValueLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:14.5 weight:NSFontWeightBold],
                                 [NSColor labelColor], NSTextAlignmentLeft);
    _netUpValueLabel.stringValue = @"0 KB/s";
    _netUpValueLabel.frame = NSMakeRect(138.0, 40.0, 92.0, 20.0);
    [_netCard addSubview:_netUpValueLabel];

    _netSparkView = [[ErhaiSparklineView alloc] initWithFrame:NSMakeRect(234.0, 36.0, 90.0, 28.0)];
    _netSparkView.primaryColor = [NSColor systemCyanColor];
    _netSparkView.secondaryColor = [NSColor systemGreenColor];
    [_netCard addSubview:_netSparkView];

    _netDetailGroup = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(0, 78.0, kInnerWidth, 42.0)];
    ErhaiHairlineView *netSep = [[ErhaiHairlineView alloc] initWithFrame:NSMakeRect(12.0, 0, kInnerWidth - 24.0, 1.0)];
    [_netDetailGroup addSubview:netSep];
    addKvRow(_netDetailGroup, 6.0,  12.0, 68.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.net.kv.iface"),   &_netKvIfaceVal);
    addKvRow(_netDetailGroup, 23.0, 12.0, 68.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.net.kv.packets"), &_netKvPacketsVal);
    [_netCard addSubview:_netDetailGroup];

    // 3. Power, Fast-Charge & Thermal Card (336 x 80 collapsed / 136 expanded)
    _powerCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 80.0)];
    [_dashboardGroup addSubview:_powerCard];

    _powerSymbolView = makeSymbolView(@"battery.100percent.bolt", 13.0, NSFontWeightMedium, [NSColor systemGreenColor]);
    _powerSymbolView.frame = NSMakeRect(12.0, 10.0, 18.0, 18.0);
    [_powerCard addSubview:_powerSymbolView];

    _powerStateLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:13.0 weight:NSFontWeightSemibold],
                                 [NSColor labelColor], NSTextAlignmentLeft);
    _powerStateLabel.frame = NSMakeRect(34.0, 10.0, 146.0, 18.0);
    [_powerCard addSubview:_powerStateLabel];

    _powerBadgePill = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(184.0, 10.0, 140.0, 18.0)];
    _powerBadgePill.font = [NSFont monospacedDigitSystemFontOfSize:10.0 weight:NSFontWeightSemibold];
    _powerBadgePill.cornerRadius = 6.0;
    _powerBadgePill.horizontalPadding = 6.5;
    [_powerCard addSubview:_powerBadgePill];

    _powerBarView = [[ErhaiCapsuleBarView alloc] initWithFrame:NSMakeRect(12.0, 38.0, kInnerWidth - 24.0, 6.0)];
    _powerBarView.barColor = [NSColor systemGreenColor];
    [_powerCard addSubview:_powerBarView];

    _powerTimeLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:11.0 weight:NSFontWeightRegular],
                                [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _powerTimeLabel.frame = NSMakeRect(12.0, 53.0, 158.0, 16.0);
    [_powerCard addSubview:_powerTimeLabel];

    _thermalDot = [[ErhaiDotView alloc] initWithFrame:NSMakeRect(175.0, 57.5, 6.5, 6.5)];
    _thermalDot.dotColor = [NSColor systemGreenColor];
    [_powerCard addSubview:_thermalDot];

    _thermalLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:11.0 weight:NSFontWeightRegular],
                              [NSColor secondaryLabelColor], NSTextAlignmentRight);
    _thermalLabel.frame = NSMakeRect(182.0, 53.0, 142.0, 16.0);
    [_powerCard addSubview:_thermalLabel];

    _powerDetailGroup = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(0, 78.0, kInnerWidth, 58.0)];
    ErhaiHairlineView *pwrSep = [[ErhaiHairlineView alloc] initWithFrame:NSMakeRect(12.0, 0, kInnerWidth - 24.0, 1.0)];
    [_powerDetailGroup addSubview:pwrSep];

    _powerKvInKey = makeLabel([NSFont systemFontOfSize:10.5 weight:NSFontWeightRegular],
                              [NSColor tertiaryLabelColor], NSTextAlignmentLeft);
    _powerKvInKey.stringValue = LPop(@"panel.power.kv.input");
    _powerKvInKey.frame = NSMakeRect(12.0, 6.0, 74.0, 14.0);
    [_powerDetailGroup addSubview:_powerKvInKey];

    _powerKvInVal = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium],
                              [NSColor secondaryLabelColor], NSTextAlignmentRight);
    _powerKvInVal.stringValue = @"--";
    _powerKvInVal.frame = NSMakeRect(88.0, 6.0, kInnerWidth - 100.0, 14.0);
    [_powerDetailGroup addSubview:_powerKvInVal];

    addKvRow(_powerDetailGroup, 23.0, 12.0, 74.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.power.kv.battSys"), &_powerKvBattSysVal);
    addKvRow(_powerDetailGroup, 40.0, 12.0, 74.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.power.kv.thermal"), &_powerKvThermVal);
    [_powerCard addSubview:_powerDetailGroup];

    // 4. Hardware & System Telemetry Card (revealed when _expandAllDetails == YES)
    _hwCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 94.0)];
    [_dashboardGroup addSubview:_hwCard];

    NSImageView *hwSym = makeSymbolView(@"desktopcomputer", 12.0, NSFontWeightMedium, [NSColor controlAccentColor]);
    hwSym.frame = NSMakeRect(12.0, 10.0, 15.0, 15.0);
    [_hwCard addSubview:hwSym];

    NSTextField *hwTitle = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                                     [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    hwTitle.stringValue = LPop(@"panel.hw.title");
    hwTitle.frame = NSMakeRect(30.0, 10.0, 120.0, 16.0);
    [_hwCard addSubview:hwTitle];

    _hwCommitLabel = makeLabel([NSFont monospacedSystemFontOfSize:10.0 weight:NSFontWeightRegular],
                               [NSColor tertiaryLabelColor], NSTextAlignmentRight);
    _hwCommitLabel.frame = NSMakeRect(156.0, 10.0, 168.0, 15.0);
    _hwCommitLabel.stringValue = _commitShort.length > 0
        ? [NSString stringWithFormat:@"v%@ · %@", _appVersion, _commitShort]
        : [NSString stringWithFormat:@"v%@", _appVersion];
    [_hwCard addSubview:_hwCommitLabel];

    ErhaiHairlineView *hwSep = [[ErhaiHairlineView alloc] initWithFrame:NSMakeRect(12.0, 31.0, kInnerWidth - 24.0, 1.0)];
    [_hwCard addSubview:hwSep];
    addKvRow(_hwCard, 37.0, 12.0, 72.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.hw.kv.gfx"), &_hwKvGfxVal);
    addKvRow(_hwCard, 54.0, 12.0, 72.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.hw.kv.ufs"), &_hwKvUfsVal);
    addKvRow(_hwCard, 71.0, 12.0, 72.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.hw.kv.sys"), &_hwKvSysVal);

    // Prominent Expand / Collapse Toggle Button
    _expandToggleBtn = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 28.0)];
    _expandToggleBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _expandToggleBtn.pillStyle = ErhaiPillStyleCard;
    _expandToggleBtn.cornerRadius = 9.0;
    _expandToggleBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.expandAllDetails = !s.expandAllDetails;
    };
    [_dashboardGroup addSubview:_expandToggleBtn];

    // 5. Multi-OS Quick Switch Bar
    _switchCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 48.0)];
    [_dashboardGroup addSubview:_switchCard];

    _pendingBanner = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(12.0, 8.0, kInnerWidth - 24.0, 24.0)];
    _pendingLabel = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                              [NSColor controlAccentColor], NSTextAlignmentLeft);
    _pendingLabel.frame = NSMakeRect(2.0, 4.0, 236.0, 16.0);
    [_pendingBanner addSubview:_pendingLabel];

    _pendingCancelPill = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(254.0, 2.0, 58.0, 20.0)];
    _pendingCancelPill.text = LPop(@"panel.switch.cancel");
    _pendingCancelPill.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium];
    _pendingCancelPill.pillStyle = ErhaiPillStyleAccentSubtle;
    _pendingCancelPill.cornerRadius = 6.0;
    _pendingCancelPill.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestCancelPendingSwitch];
    };
    [_pendingBanner addSubview:_pendingCancelPill];
    [_switchCard addSubview:_pendingBanner];

    _ubuntuBtn = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(12.0, 9.0, 152.0, 30.0)];
    _ubuntuBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _ubuntuBtn.cornerRadius = 8.0;
    _ubuntuBtn.symbolName = @"arrow.clockwise.circle";
    _ubuntuBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestSwitchOS:@"linux"];
    };
    [_switchCard addSubview:_ubuntuBtn];

    _androidBtn = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(172.0, 9.0, 152.0, 30.0)];
    _androidBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _androidBtn.cornerRadius = 8.0;
    _androidBtn.symbolName = @"power.circle";
    _androidBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestSwitchOS:@"android"];
    };
    [_switchCard addSubview:_androidBtn];

    _fastbootBtn = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(12.0, 47.0, 312.0, 30.0)];
    _fastbootBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _fastbootBtn.cornerRadius = 8.0;
    _fastbootBtn.symbolName = @"wrench.and.screwdriver";
    _fastbootBtn.text = LPop(@"panel.switch.fastboot");
    _fastbootBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestSwitchOS:@"fastboot"];
    };
    [_switchCard addSubview:_fastbootBtn];

    [self refreshBootSwitchCard];
}

- (NSButton *)makePrefCheckbox:(NSString *)title frame:(NSRect)frame action:(SEL)action {
    NSButton *btn = [NSButton checkboxWithTitle:title target:self action:action];
    btn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular];
    btn.frame = frame;
    return btn;
}

- (void)buildCustomizeViews {
    _customizeGroup = [[ErhaiFlippedView alloc] initWithFrame:NSMakeRect(kPadX, 60.0, kInnerWidth, 354.0)];
    _customizeGroup.hidden = YES;
    [_container addSubview:_customizeGroup];

    NSFont *secFont = [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold];

    // Card 1: Menu Bar (height 134) — no identity/signature checkboxes per owner spec
    ErhaiBentoCardView *barCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 134.0)];
    [_customizeGroup addSubview:barCard];

    NSTextField *barSecLbl = makeLabel(secFont, [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    barSecLbl.stringValue = LPop(@"cust.bar.section");
    barSecLbl.frame = NSMakeRect(12.0, 9.0, kInnerWidth - 24.0, 16.0);
    [barCard addSubview:barSecLbl];

    _chkBarCpu = [self makePrefCheckbox:LPop(@"cust.bar.cpu")
                                  frame:NSMakeRect(12.0, 30.0, 154.0, 18.0)
                                 action:@selector(onCustomizeControlChanged:)];
    _chkBarMem = [self makePrefCheckbox:LPop(@"cust.bar.memory")
                                  frame:NSMakeRect(172.0, 30.0, 152.0, 18.0)
                                 action:@selector(onCustomizeControlChanged:)];
    _chkBarNetwork = [self makePrefCheckbox:LPop(@"cust.bar.network")
                                      frame:NSMakeRect(12.0, 52.0, 154.0, 18.0)
                                     action:@selector(onCustomizeControlChanged:)];
    _chkBarPower = [self makePrefCheckbox:LPop(@"cust.bar.power")
                                    frame:NSMakeRect(172.0, 52.0, 152.0, 18.0)
                                   action:@selector(onCustomizeControlChanged:)];
    _chkBarPowerBatt = [self makePrefCheckbox:LPop(@"cust.bar.powerBattery")
                                        frame:NSMakeRect(12.0, 74.0, kInnerWidth - 24.0, 18.0)
                                       action:@selector(onCustomizeControlChanged:)];
    [barCard addSubview:_chkBarCpu];
    [barCard addSubview:_chkBarMem];
    [barCard addSubview:_chkBarNetwork];
    [barCard addSubview:_chkBarPower];
    [barCard addSubview:_chkBarPowerBatt];

    ErhaiHairlineView *barSep = [[ErhaiHairlineView alloc] initWithFrame:NSMakeRect(12.0, 98.0, kInnerWidth - 24.0, 1.0)];
    [barCard addSubview:barSep];

    NSTextField *styleLbl = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular],
                                      [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    styleLbl.stringValue = LPop(@"cust.bar.netStyle");
    styleLbl.frame = NSMakeRect(12.0, 107.0, 88.0, 17.0);
    [barCard addSubview:styleLbl];

    _segNetStyle = [NSSegmentedControl segmentedControlWithLabels:@[
        LPop(@"cust.bar.netSingle"),
        LPop(@"cust.bar.netDual"),
    ] trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(onCustomizeControlChanged:)];
    _segNetStyle.controlSize = NSControlSizeSmall;
    _segNetStyle.font = [NSFont systemFontOfSize:11.0 weight:NSFontWeightRegular];
    _segNetStyle.frame = NSMakeRect(106.0, 104.0, 218.0, 22.0);
    [_segNetStyle setWidth:106.0 forSegment:0];
    [_segNetStyle setWidth:106.0 forSegment:1];
    [barCard addSubview:_segNetStyle];

    // Card 2: Panel Modules (height 102, y = 142)
    ErhaiBentoCardView *panelCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 142.0, kInnerWidth, 102.0)];
    [_customizeGroup addSubview:panelCard];

    NSTextField *panelSecLbl = makeLabel(secFont, [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    panelSecLbl.stringValue = LPop(@"cust.panel.section");
    panelSecLbl.frame = NSMakeRect(12.0, 9.0, kInnerWidth - 24.0, 16.0);
    [panelCard addSubview:panelSecLbl];

    _chkPanelCompute = [self makePrefCheckbox:LPop(@"cust.panel.compute")
                                        frame:NSMakeRect(12.0, 30.0, 154.0, 18.0)
                                       action:@selector(onCustomizeControlChanged:)];
    _chkPanelNetwork = [self makePrefCheckbox:LPop(@"cust.panel.network")
                                        frame:NSMakeRect(172.0, 30.0, 152.0, 18.0)
                                       action:@selector(onCustomizeControlChanged:)];
    _chkPanelPower = [self makePrefCheckbox:LPop(@"cust.panel.power")
                                      frame:NSMakeRect(12.0, 52.0, 154.0, 18.0)
                                     action:@selector(onCustomizeControlChanged:)];
    _chkPanelSwitch = [self makePrefCheckbox:LPop(@"cust.panel.switch")
                                       frame:NSMakeRect(172.0, 52.0, 152.0, 18.0)
                                      action:@selector(onCustomizeControlChanged:)];
    _chkPanelExpandDefault = [self makePrefCheckbox:LPop(@"cust.panel.expandDefault")
                                              frame:NSMakeRect(12.0, 74.0, kInnerWidth - 24.0, 18.0)
                                             action:@selector(onCustomizeControlChanged:)];
    [panelCard addSubview:_chkPanelCompute];
    [panelCard addSubview:_chkPanelNetwork];
    [panelCard addSubview:_chkPanelPower];
    [panelCard addSubview:_chkPanelSwitch];
    [panelCard addSubview:_chkPanelExpandDefault];

    // Card 3: Refresh Interval (height 64, y = 252)
    ErhaiBentoCardView *refCard = [[ErhaiBentoCardView alloc] initWithFrame:NSMakeRect(0, 252.0, kInnerWidth, 64.0)];
    [_customizeGroup addSubview:refCard];

    NSTextField *refSecLbl = makeLabel(secFont, [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    refSecLbl.stringValue = LPop(@"cust.refresh.section");
    refSecLbl.frame = NSMakeRect(12.0, 8.0, kInnerWidth - 24.0, 16.0);
    [refCard addSubview:refSecLbl];

    _segRefresh = [NSSegmentedControl segmentedControlWithLabels:@[
        LPop(@"cust.refresh.1s"),
        LPop(@"cust.refresh.2s"),
        LPop(@"cust.refresh.5s"),
        LPop(@"cust.refresh.10s"),
    ] trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(onCustomizeControlChanged:)];
    _segRefresh.controlSize = NSControlSizeSmall;
    _segRefresh.font = [NSFont systemFontOfSize:11.0 weight:NSFontWeightRegular];
    _segRefresh.frame = NSMakeRect(12.0, 31.0, kInnerWidth - 24.0, 24.0);
    for (NSInteger s = 0; s < 4; ++s) {
        [_segRefresh setWidth:75.0 forSegment:s];
    }
    [refCard addSubview:_segRefresh];

    // Footer Row (Reset Defaults + Done, y = 326, height 28)
    __weak typeof(self) weakSelf = self;

    ErhaiPillView *resetBtn = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(0, 326.0, 102.0, 28.0)];
    resetBtn.text = LPop(@"cust.reset");
    resetBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    resetBtn.pillStyle = ErhaiPillStyleCard;
    resetBtn.cornerRadius = 8.0;
    resetBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverDidResetDefaultPrefs];
    };
    [_customizeGroup addSubview:resetBtn];

    ErhaiPillView *doneBtn = [[ErhaiPillView alloc] initWithFrame:NSMakeRect(kInnerWidth - 94.0, 326.0, 94.0, 28.0)];
    doneBtn.text = LPop(@"cust.done");
    doneBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold];
    doneBtn.pillStyle = ErhaiPillStyleAccentSolid;
    doneBtn.cornerRadius = 8.0;
    doneBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.customizeMode = NO;
    };
    [_customizeGroup addSubview:doneBtn];
}

#pragma mark - Layout & Mode Switching

- (void)setCustomizeMode:(BOOL)customizeMode {
    if (_customizeMode == customizeMode) return;
    _customizeMode = customizeMode;
    _customizeBtn.activeHighlight = customizeMode;
    [self syncCustomizeControlsFromPrefs];
    [self relayoutPopover];
}

- (void)setExpandAllDetails:(BOOL)expandAllDetails {
    if (_expandAllDetails == expandAllDetails) return;
    _expandAllDetails = expandAllDetails;
    if (self.isViewLoaded) {
        _expandHeaderBtn.activeHighlight = expandAllDetails;
        [self relayoutPopover];
    }
}

- (void)setPrefs:(ErhaiStatusPrefs)prefs {
    _prefs = prefs;
    _expandAllDetails = prefs.expandAllDetails;
    if (!self.isViewLoaded) return;
    _expandHeaderBtn.activeHighlight = _expandAllDetails;
    [self syncCustomizeControlsFromPrefs];
    [self refreshHeaderLayout];
    [self relayoutPopover];
}

- (void)syncCustomizeControlsFromPrefs {
    if (!_chkBarCpu) return;
    _chkBarCpu.state = _prefs.showCpu ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarMem.state = _prefs.showMemory ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarNetwork.state = _prefs.showBarNetwork ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarPower.state = _prefs.showPower ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarPowerBatt.state = _prefs.showPowerOnBattery ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarPowerBatt.enabled = _prefs.showPower;
    _segNetStyle.selectedSegment = _prefs.barNetDualStacked ? 1 : 0;

    _chkPanelCompute.state = _prefs.showPanelCompute ? NSControlStateValueOn : NSControlStateValueOff;
    _chkPanelNetwork.state = _prefs.showPanelNetwork ? NSControlStateValueOn : NSControlStateValueOff;
    _chkPanelPower.state = _prefs.showPanelPower ? NSControlStateValueOn : NSControlStateValueOff;
    _chkPanelSwitch.state = _prefs.showPanelBootSwitch ? NSControlStateValueOn : NSControlStateValueOff;
    _chkPanelExpandDefault.state = _prefs.expandAllDetails ? NSControlStateValueOn : NSControlStateValueOff;

    double iv = erhai_clamp_refresh_interval(_prefs.refreshIntervalSec);
    NSInteger idx = 1;
    if (iv <= 1.2) idx = 0;
    else if (iv <= 3.0) idx = 1;
    else if (iv <= 7.0) idx = 2;
    else idx = 3;
    _segRefresh.selectedSegment = idx;
}

- (void)onCustomizeControlChanged:(id)sender {
    (void)sender;
    _prefs.showCpu = (_chkBarCpu.state == NSControlStateValueOn);
    _prefs.showMemory = (_chkBarMem.state == NSControlStateValueOn);
    _prefs.showBarNetwork = (_chkBarNetwork.state == NSControlStateValueOn);
    _prefs.showPower = (_chkBarPower.state == NSControlStateValueOn);
    _prefs.showPowerOnBattery = (_chkBarPowerBatt.state == NSControlStateValueOn);
    _chkBarPowerBatt.enabled = _prefs.showPower;
    _prefs.barNetDualStacked = (_segNetStyle.selectedSegment == 1);

    _prefs.showPanelCompute = (_chkPanelCompute.state == NSControlStateValueOn);
    _prefs.showPanelNetwork = (_chkPanelNetwork.state == NSControlStateValueOn);
    _prefs.showPanelPower = (_chkPanelPower.state == NSControlStateValueOn);
    _prefs.showPanelBootSwitch = (_chkPanelSwitch.state == NSControlStateValueOn);
    BOOL newExpand = (_chkPanelExpandDefault.state == NSControlStateValueOn);
    if (_prefs.expandAllDetails != newExpand) {
        _prefs.expandAllDetails = newExpand;
        _expandAllDetails = newExpand;
        _expandHeaderBtn.activeHighlight = newExpand;
    }

    static const double kRefreshChoices[4] = { 1.0, 2.0, 5.0, 10.0 };
    NSInteger rIdx = _segRefresh.selectedSegment;
    if (rIdx < 0 || rIdx >= 4) rIdx = 1;
    _prefs.refreshIntervalSec = kRefreshChoices[rIdx];

    [self refreshHeaderLayout];
    [self relayoutPopover];
    [self.delegate popoverDidUpdatePrefs:_prefs];
}

- (void)refreshHeaderLayout {
    if (!_headerRow) return;
    [_titleLabel sizeToFit];
    _titleLabel.frame = NSMakeRect(44.0, 1.0, _titleLabel.frame.size.width, 18.0);

    CGFloat pillX = NSMaxX(_titleLabel.frame) + 6.0;
    CGFloat maxRight = kInnerWidth - 94.0;
    CGFloat maxVW = MAX(28.0, maxRight - pillX);
    CGFloat vW = MIN([_versionPill fittedWidth], maxVW);
    _versionPill.frame = NSMakeRect(pillX, 2.0, vW, 16.0);
    [_versionPill setNeedsDisplay:YES];

    _macOSField.hidden = NO;
    _authorPill.hidden = NO;
    [_macOSField sizeToFit];
    _macOSField.frame = NSMakeRect(44.0, 20.0, _macOSField.frame.size.width, 16.0);
    CGFloat aW = [_authorPill fittedWidth];
    _authorPill.frame = NSMakeRect(NSMaxX(_macOSField.frame) + 4.0, 20.0, aW, 16.0);
    [_authorPill setNeedsDisplay:YES];
}

- (void)refreshVersionPill {
    if (!_versionPill) return;
    if (_updateState == ErhaiUpdateStateAvailable && _latestVersion.length > 0) {
        _versionPill.text = [NSString stringWithFormat:@"↑ v%@", _latestVersion];
        _versionPill.pillStyle = ErhaiPillStyleAccentSolid;
    } else {
        _versionPill.text = [NSString stringWithFormat:@"v%@", _appVersion];
        _versionPill.pillStyle = ErhaiPillStyleNeutral;
    }
    [self refreshHeaderLayout];
}

- (void)relayoutPopover {
    if (!_container) return;
    const CGFloat contentTop = 60.0;
    CGFloat bodyH = 0.0;

    if (_customizeMode) {
        _dashboardGroup.hidden = YES;
        _customizeGroup.hidden = NO;
        bodyH = 354.0;
        _customizeGroup.frame = NSMakeRect(kPadX, contentTop, kInnerWidth, bodyH);
    } else {
        _customizeGroup.hidden = YES;
        _dashboardGroup.hidden = NO;

        CGFloat y = 0.0;
        unsigned visibleSections = 0;

        _computeRow.hidden = !_prefs.showPanelCompute;
        if (_prefs.showPanelCompute) {
            CGFloat computeH = _expandAllDetails ? 162.0 : 88.0;
            _cpuDetailGroup.hidden = !_expandAllDetails;
            _memDetailGroup.hidden = !_expandAllDetails;
            _computeRow.frame = NSMakeRect(0, y, kInnerWidth, computeH);
            _cpuCard.frame = NSMakeRect(0, 0, kTileWidth, computeH);
            _memCard.frame = NSMakeRect(kTileWidth + kTileGap, 0, kTileWidth, computeH);
            y += computeH;
            ++visibleSections;
        }

        _netCard.hidden = !_prefs.showPanelNetwork;
        if (_prefs.showPanelNetwork) {
            if (visibleSections++) y += 8.0;
            CGFloat netH = _expandAllDetails ? 120.0 : 78.0;
            _netDetailGroup.hidden = !_expandAllDetails;
            _netCard.frame = NSMakeRect(0, y, kInnerWidth, netH);
            y += netH;
        }

        _powerCard.hidden = !_prefs.showPanelPower;
        if (_prefs.showPanelPower) {
            if (visibleSections++) y += 8.0;
            CGFloat pwrH = _expandAllDetails ? 136.0 : 80.0;
            _powerDetailGroup.hidden = !_expandAllDetails;
            _powerCard.frame = NSMakeRect(0, y, kInnerWidth, pwrH);
            y += pwrH;
        }

        _hwCard.hidden = !_expandAllDetails;
        if (_expandAllDetails) {
            if (visibleSections++) y += 8.0;
            _hwCard.frame = NSMakeRect(0, y, kInnerWidth, 94.0);
            y += 94.0;
        }

        if (visibleSections++) y += 8.0;
        _expandToggleBtn.hidden = NO;
        _expandToggleBtn.text = LPop(_expandAllDetails ? @"panel.expand.less" : @"panel.expand.more");
        _expandToggleBtn.symbolName = _expandAllDetails ? @"chevron.up" : @"chevron.down";
        _expandToggleBtn.frame = NSMakeRect(0, y, kInnerWidth, 28.0);
        [_expandToggleBtn setNeedsDisplay:YES];
        y += 28.0;

        BOOL hasPending = (_pendingNext.length > 0);
        ErhaiSwitchCardLayout swLayout = erhai_compute_switch_layout(_haveLinux, _haveAndroid, hasPending);
        BOOL showSwitchCard = _prefs.showPanelBootSwitch && swLayout.show_card;
        _switchCard.hidden = !showSwitchCard;
        if (showSwitchCard) {
            if (visibleSections++) y += 8.0;
            _pendingBanner.hidden = !hasPending;
            _ubuntuBtn.hidden = !swLayout.show_linux;
            if (swLayout.show_linux) {
                _ubuntuBtn.frame = NSMakeRect(swLayout.linux_x, swLayout.linux_y, swLayout.linux_w, 30.0);
            }
            _androidBtn.hidden = !swLayout.show_android;
            if (swLayout.show_android) {
                _androidBtn.frame = NSMakeRect(swLayout.android_x, swLayout.android_y, swLayout.android_w, 30.0);
            }
            _fastbootBtn.hidden = !swLayout.show_fastboot;
            if (swLayout.show_fastboot) {
                _fastbootBtn.frame = NSMakeRect(swLayout.fastboot_x, swLayout.fastboot_y, swLayout.fastboot_w, 30.0);
            }
            _switchCard.frame = NSMakeRect(0, y, kInnerWidth, swLayout.card_height);
            y += swLayout.card_height;
        }

        _emptyHintCard.hidden = (visibleSections > 1 || _expandAllDetails || showSwitchCard);
        if (!_emptyHintCard.hidden) {
            _emptyHintCard.frame = NSMakeRect(0, y + 8.0, kInnerWidth, 58.0);
            y += 66.0;
        }

        bodyH = y;
        _dashboardGroup.frame = NSMakeRect(kPadX, contentTop, kInnerWidth, bodyH);
    }

    CGFloat totalH = contentTop + bodyH + 12.0;
    NSSize targetSize = NSMakeSize(kPopoverWidth, totalH);
    // NSPopover positions the controller's view within its window.
    [_effectView setFrameSize:targetSize];
    self.preferredContentSize = targetSize;
    if (self.owningPopover) {
        self.owningPopover.contentSize = targetSize;
    }
}

#pragma mark - Live Telemetry Updates

- (void)updateReleaseState:(ErhaiUpdateState)state latestVersion:(NSString *)latestVersion {
    _updateState = state;
    _latestVersion = [latestVersion copy];
    if (self.isViewLoaded) {
        [self refreshVersionPill];
    }
}

- (void)updateBootSwitchHaveLinux:(BOOL)haveLinux
                      haveAndroid:(BOOL)haveAndroid
                      pendingNext:(NSString *)pendingNext {
    BOOL inventoryChanged = (_haveLinux != haveLinux || _haveAndroid != haveAndroid);
    BOOL pendingChanged = ((_pendingNext ?: @"") != (pendingNext ?: @"")) &&
                          ![(_pendingNext ?: @"") isEqualToString:(pendingNext ?: @"")];
    _haveLinux = haveLinux;
    _haveAndroid = haveAndroid;
    _pendingNext = [pendingNext copy];
    if (!self.isViewLoaded) return;
    [self refreshBootSwitchCard];
    if (inventoryChanged || pendingChanged) {
        [self relayoutPopover];
    }
}

- (void)refreshBootSwitchCard {
    if (!_switchCard) return;
    if (_pendingNext.length > 0) {
        _pendingLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.switch.pending"),
                                     localizedBootTargetName(_pendingNext)];
        CGFloat cancelW = MAX(52.0, [_pendingCancelPill fittedWidth]);
        _pendingCancelPill.frame = NSMakeRect((kInnerWidth - 24.0) - cancelW, 2.0, cancelW, 20.0);
        [_pendingCancelPill setNeedsDisplay:YES];
    }

    _ubuntuBtn.enabled = _haveLinux;
    _ubuntuBtn.text = LPop(@"panel.switch.ubuntu");
    [_ubuntuBtn setNeedsDisplay:YES];

    _androidBtn.enabled = _haveAndroid;
    _androidBtn.text = LPop(@"panel.switch.android");
    [_androidBtn setNeedsDisplay:YES];
}

- (void)updateWithCpu:(ErhaiCpuSample)cpu
         cpuSparkline:(const double *)cpuHistory
             cpuCount:(unsigned)cpuCount
               memory:(ErhaiMemSample)mem
              details:(ErhaiMenuDetails)details
              network:(ErhaiNetSample)net
          rxSparkline:(const double *)rxHistory
          txSparkline:(const double *)txHistory
             netCount:(unsigned)netCount
                power:(ErhaiPowerSample)power
         thermalState:(NSProcessInfoThermalState)thermalState {
    if (!self.isViewLoaded) return;

    // 1. CPU Tile + Expanded Telemetry
    if (cpu.valid) {
        _cpuPctLabel.stringValue = [NSString stringWithFormat:@"%d%%",
                                    (int)llround(erhai_clamp_percent(cpu.totalPercent))];
    } else {
        _cpuPctLabel.stringValue = @"--";
    }
    [_cpuSparkView setPrimarySamples:cpuHistory count:cpuCount maxScale:100.0];

    NSMutableArray<NSString *> *ghzParts = [NSMutableArray arrayWithCapacity:kErhaiMaxClusters];
    for (unsigned i = 0; i < details.clusterCount; ++i) {
        if (!details.clusters[i].valid) continue;
        double ghz = (double)details.clusters[i].currentKhz / 1000000.0;
        [ghzParts addObject:[NSString stringWithFormat:@"%.2f", ghz]];
    }
    NSString *cpuFooter = nil;
    if (ghzParts.count > 0) {
        cpuFooter = [NSString stringWithFormat:@"%@ GHz", [ghzParts componentsJoinedByString:@" / "]];
    } else if (cpu.valid) {
        cpuFooter = [NSString stringWithFormat:LPop(@"panel.cpu.userSys"),
                     (int)llround(cpu.userPercent), (int)llround(cpu.systemPercent)];
    }
    if (details.cpuTempValid) {
        NSString *tempStr = [NSString stringWithFormat:@"%.0f°C", details.cpuTempC];
        cpuFooter = cpuFooter.length > 0
            ? [NSString stringWithFormat:@"%@ · %@", cpuFooter, tempStr]
            : tempStr;
    }
    _cpuFreqLabel.stringValue = cpuFooter ?: @"--";

    if (details.loadValid) {
        BOOL highLoad = (details.load1m >= 10.0 || details.load5m >= 10.0 || details.load15m >= 10.0);
        _cpuKvLoadVal.stringValue = [NSString stringWithFormat:(highLoad ? @"%.1f / %.1f / %.1f" : @"%.2f / %.2f / %.2f"),
                                     details.load1m, details.load5m, details.load15m];
    } else {
        _cpuKvLoadVal.stringValue = @"--";
    }
    if (cpu.valid) {
        _cpuKvSplitVal.stringValue = [NSString stringWithFormat:LPop(@"panel.cpu.userSys"),
                                      (int)llround(cpu.userPercent), (int)llround(cpu.systemPercent)];
    } else {
        _cpuKvSplitVal.stringValue = @"--";
    }
    if (details.clusterCount >= 1 && details.clusters[0].valid) {
        double cur = (double)details.clusters[0].currentKhz / 1000000.0;
        double ceil = (double)(details.clusters[0].ceilingKhz ?: details.clusters[0].maxKhz) / 1000000.0;
        _cpuKvPrimeVal.stringValue = [NSString stringWithFormat:@"%.2f / %.2f GHz", cur, ceil];
    } else {
        _cpuKvPrimeVal.stringValue = @"--";
    }
    if (details.clusterCount >= 2 && details.clusters[1].valid) {
        double cur = (double)details.clusters[1].currentKhz / 1000000.0;
        double ceil = (double)(details.clusters[1].ceilingKhz ?: details.clusters[1].maxKhz) / 1000000.0;
        _cpuKvPerfVal.stringValue = [NSString stringWithFormat:@"%.2f / %.2f GHz", cur, ceil];
    } else {
        _cpuKvPerfVal.stringValue = @"--";
    }

    // 2. Memory Tile + Expanded Breakdown
    int pLevel = details.pressureValid ? details.pressureLevel : 1;
    NSColor *pColor = pressureColorForLevel(pLevel);
    _memSymbolView.contentTintColor = pColor;
    _memPressureDot.dotColor = pColor;
    _memBarView.barColor = pColor;

    BOOL showSwap = details.swapValid && details.swapUsedBytes >= (64ULL * 1024ULL * 1024ULL);
    NSString *pText = localizedPressureShort(pLevel);
    if (mem.valid && mem.totalBytes > 0) {
        _memPctLabel.stringValue = [NSString stringWithFormat:@"%d%%",
                                    (int)llround(erhai_clamp_percent(mem.usedPercent))];
        uint64_t activeUsed = mem.usedBytes > mem.compressedBytes ? (mem.usedBytes - mem.compressedBytes) : 0;
        _memBarView.primaryFraction = (double)activeUsed / (double)mem.totalBytes;
        _memBarView.secondaryFraction = (double)mem.compressedBytes / (double)mem.totalBytes;
        [_memBarView setNeedsDisplay:YES];

        _memPressureLabel.stringValue = showSwap
            ? [NSString stringWithFormat:@"%@ · %@", pText, formatBytesCompact(details.swapUsedBytes)]
            : pText;
    } else {
        _memPctLabel.stringValue = @"--";
        _memPressureLabel.stringValue = localizedPressureShort(1);
    }

    CGFloat pRight = 153.0;
    CGFloat pW = MIN(88.0, ceil([_memPressureLabel sizeThatFits:NSMakeSize(CGFLOAT_MAX, 20.0)].width) + 2.0);
    _memPressureLabel.frame = NSMakeRect(pRight - pW, 64.0, pW, 15.0);
    _memPressureDot.frame = NSMakeRect(NSMinX(_memPressureLabel.frame) - 8.5, 68.0, 6.5, 6.5);
    CGFloat availUsedW = MAX(52.0, NSMinX(_memPressureDot.frame) - 13.0);
    _memUsedLabel.frame = NSMakeRect(11.0, 64.0, availUsedW, 15.0);

    if (mem.valid && mem.totalBytes > 0) {
        if (showSwap) {
            _memUsedLabel.stringValue = [NSString stringWithFormat:@"%@/%@G",
                                         formatGiBValue(mem.usedBytes), formatGiBValue(mem.totalBytes)];
        } else if (availUsedW < 78.0) {
            _memUsedLabel.stringValue = [NSString stringWithFormat:@"%@/%@ GB",
                                         formatGiBValue(mem.usedBytes), formatGiBValue(mem.totalBytes)];
        } else {
            _memUsedLabel.stringValue = [NSString stringWithFormat:@"%@ / %@ GB",
                                         formatGiBValue(mem.usedBytes), formatGiBValue(mem.totalBytes)];
        }
        _memKvAppVal.stringValue = formatBytesCompact(mem.appBytes);
        _memKvWiredVal.stringValue = formatBytesCompact(mem.wiredBytes);
        _memKvCompVal.stringValue = formatBytesCompact(mem.compressedBytes);
        NSString *swapStr = (details.swapValid && details.swapUsedBytes > 0)
            ? formatBytesCompact(details.swapUsedBytes)
            : @"0 MB";
        _memKvAvailSwapVal.stringValue = [NSString stringWithFormat:@"%@ / %@",
                                          formatBytesCompact(mem.availableBytes), swapStr];
    } else {
        _memUsedLabel.stringValue = @"--";
        _memKvAppVal.stringValue = @"--";
        _memKvWiredVal.stringValue = @"--";
        _memKvCompVal.stringValue = @"--";
        _memKvAvailSwapVal.stringValue = @"--";
    }

    // 3. Live Network Card + Expanded Interface/Packet Rows
    char rxBuf[24] = "0 KB/s";
    char txBuf[24] = "0 KB/s";
    if (net.valid) {
        erhai_format_net_rate(net.rxBytesPerSec, rxBuf, sizeof(rxBuf));
        erhai_format_net_rate(net.txBytesPerSec, txBuf, sizeof(txBuf));
    }
    _netDownValueLabel.stringValue = [NSString stringWithUTF8String:rxBuf];
    _netUpValueLabel.stringValue = [NSString stringWithUTF8String:txBuf];

    NSString *symName = @"network";
    NSString *kindText = LPop(@"panel.net.offline");
    if (net.activeLink) {
        switch (net.primaryKind) {
            case ErhaiNetLinkWiFi:
                symName = @"wifi";
                kindText = LPop(@"panel.net.wifi");
                break;
            case ErhaiNetLinkCellular:
                symName = @"antenna.radiowaves.left.and.right";
                kindText = LPop(@"panel.net.cellular");
                break;
            case ErhaiNetLinkEthernet:
            default:
                symName = @"network";
                kindText = LPop(@"panel.net.usb");
                break;
        }
    }
    NSImageSymbolConfiguration *netSymCfg =
        [NSImageSymbolConfiguration configurationWithPointSize:12.0 weight:NSFontWeightMedium];
    NSImage *netImg = [[NSImage imageWithSystemSymbolName:symName accessibilityDescription:nil]
                       imageWithSymbolConfiguration:netSymCfg];
    netImg.template = YES;
    _netSymbolView.image = netImg;
    _netSymbolView.contentTintColor = net.activeLink ? [NSColor controlAccentColor] : [NSColor tertiaryLabelColor];

    _netKindPill.text = kindText;
    _netKindPill.pillStyle = net.activeLink ? ErhaiPillStyleAccentSubtle : ErhaiPillStyleNeutral;
    CGFloat kindW = [_netKindPill fittedWidth];
    _netKindPill.frame = NSMakeRect(NSMaxX(_netTitleLabel.frame) + 6.0, 10.0, kindW, 15.0);
    [_netKindPill setNeedsDisplay:YES];

    _netSessionLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.net.session"),
                                    formatBytesCompact(net.sessionRxBytes),
                                    formatBytesCompact(net.sessionTxBytes)];

    double rxPeak = erhai_sparkline_peak(rxHistory, netCount, 65536.0);
    double txPeak = erhai_sparkline_peak(txHistory, netCount, 65536.0);
    [_netSparkView setPrimarySamples:rxHistory
                           secondary:txHistory
                              count:netCount
                           maxScale:(rxPeak >= txPeak ? rxPeak : txPeak)];

    NSString *ifText = details.activeIfList[0] != '\0'
        ? [NSString stringWithUTF8String:details.activeIfList] : nil;
    NSString *ipText = details.primaryIpv4[0] != '\0'
        ? [NSString stringWithUTF8String:details.primaryIpv4] : nil;
    if (net.primaryInterface[0] != '\0' && ipText.length > 0) {
        _netKvIfaceVal.stringValue = [NSString stringWithFormat:@"%s · %@", net.primaryInterface, ipText];
    } else if (ifText.length > 0) {
        _netKvIfaceVal.stringValue = ifText;
    } else {
        _netKvIfaceVal.stringValue = @"--";
    }
    _netKvPacketsVal.stringValue = [NSString stringWithFormat:LPop(@"panel.net.packets.val"),
                                    formatPacketCount(net.totalRxPackets),
                                    formatPacketCount(net.totalTxPackets),
                                    formatPacketCount(net.totalErrors)];

    // 4. Power, Fast-Charge & Thermal Card
    [self refreshPowerCardWithPower:power details:details thermalState:thermalState];

    // 5. Hardware & System Card
    [self refreshHardwareCardWithDetails:details];
}

- (void)refreshHardwareCardWithDetails:(ErhaiMenuDetails)details {
    if (details.gpuValid) {
        NSString *gpuStr = (details.gpuMaxMhz > 0 && details.gpuCeilingMhz > 0 && details.gpuCeilingMhz < details.gpuMaxMhz)
            ? [NSString stringWithFormat:@"Adreno 830 · %u/%u MHz", details.gpuCeilingMhz, details.gpuMaxMhz]
            : [NSString stringWithFormat:@"Adreno 830 · %u MHz", details.gpuCeilingMhz ?: details.gpuMaxMhz];
        if (details.gpuIrqActive) {
            gpuStr = [gpuStr stringByAppendingString:@" · IRQ"];
        }
        _hwKvGfxVal.stringValue = gpuStr;
    } else {
        _hwKvGfxVal.stringValue = @"Adreno 830";
    }

    NSMutableArray<NSString *> *ufsParts = [NSMutableArray arrayWithCapacity:3];
    if (details.displayValid) {
        if (details.displayRefreshHz > 0) {
            [ufsParts addObject:[NSString stringWithFormat:@"%u×%u@%uHz",
                                 details.displayWidthPx, details.displayHeightPx, details.displayRefreshHz]];
        } else {
            [ufsParts addObject:[NSString stringWithFormat:@"%u×%u",
                                 details.displayWidthPx, details.displayHeightPx]];
        }
    }
    if (details.backlightValid) {
        [ufsParts addObject:[NSString stringWithFormat:@"%d%%", details.backlightPct]];
    }
    if (details.storageValid && details.storageTotalBytes > 0) {
        [ufsParts addObject:[NSString stringWithFormat:@"%@/%@",
                             formatBytesCompact(details.storageUsedBytes),
                             formatBytesCompact(details.storageTotalBytes)]];
    }
    _hwKvUfsVal.stringValue = ufsParts.count > 0 ? [ufsParts componentsJoinedByString:@" · "] : @"--";

    if (details.uptimeValid) {
        char upBuf[48] = "";
        NSString *fmt = LPop(@"panel.hw.uptimeFmt");
        BOOL zh = ([fmt rangeOfString:@"已运行"].location != NSNotFound);
        if (zh) {
            erhai_format_uptime_zh(details.uptimeSeconds, upBuf, sizeof(upBuf));
        } else {
            erhai_format_uptime_en(details.uptimeSeconds, upBuf, sizeof(upBuf));
        }
        const char *rel = details.kernelRelease[0] != '\0' ? details.kernelRelease : "?";
        NSString *upStr = [NSString stringWithUTF8String:upBuf] ?: @"--";
        NSString *relStr = [NSString stringWithUTF8String:rel] ?: @"?";
        _hwKvSysVal.stringValue = [NSString stringWithFormat:fmt, upStr, relStr];
    } else {
        _hwKvSysVal.stringValue = @"--";
    }
    if (details.lastResetUsbStep) {
        // The step number and whether the kernel panicked: what a report of the reset needs (the log has the whole line).
        NSString *reset = [NSString stringWithFormat:LPop((details.lastResetUsbStep & 0x80) ? @"panel.hw.usbResetPanicFmt"
                                                                                            : @"panel.hw.usbResetFmt"),
                           details.lastResetUsbStep & 0x3f];
        _hwKvSysVal.stringValue = [NSString stringWithFormat:@"%@ · %@", _hwKvSysVal.stringValue, reset];
    }
}

- (void)refreshPowerCardWithPower:(ErhaiPowerSample)power
                          details:(ErhaiMenuDetails)details
                     thermalState:(NSProcessInfoThermalState)thermalState {
    _thermalDot.dotColor = thermalDotColor(thermalState);
    NSString *thStateText = localizedThermalLabel(thermalState);
    if (power.temperatureValid) {
        _thermalLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.thermal.withTemp"),
                                     thStateText, power.temperatureC];
    } else {
        _thermalLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.thermal.only"), thStateText];
    }
    CGFloat rightEdge = kInnerWidth - 12.0;
    CGFloat thW = MIN(184.0, ceil([_thermalLabel sizeThatFits:NSMakeSize(CGFLOAT_MAX, 20.0)].width) + 2.0);
    _thermalLabel.frame = NSMakeRect(rightEdge - thW, 53.0, thW, 16.0);
    _thermalDot.frame = NSMakeRect(NSMinX(_thermalLabel.frame) - 9.0, 57.5, 6.5, 6.5);
    _powerTimeLabel.frame = NSMakeRect(12.0, 53.0, MAX(104.0, NSMinX(_thermalDot.frame) - 16.0), 16.0);

    NSString *thermText = details.cpuTempValid
        ? [NSString stringWithFormat:LPop(@"panel.power.val.therm"),
           details.cpuTempC,
           details.speedLimitValid ? details.cpuSpeedLimitPct : 100u,
           thStateText]
        : thStateText;
    _powerKvThermVal.stringValue = thermText;

    if (!power.valid) {
        _powerStateLabel.stringValue = LPop(@"panel.power.unavailable");
        _powerBadgePill.hidden = YES;
        _powerBarView.primaryFraction = 0.0;
        _powerBarView.secondaryFraction = 0.0;
        [_powerBarView setNeedsDisplay:YES];
        _powerTimeLabel.stringValue = @"--";
        _powerKvInVal.stringValue = @"--";
        _powerKvBattSysVal.stringValue = @"--";
        return;
    }

    _powerBadgePill.hidden = NO;
    double inW = (double)power.systemPowerInMw / 1000.0;
    if (inW <= 0.05 && power.online && power.batteryPowerMw > 0) {
        inW = (double)power.batteryPowerMw / 1000.0;
    }
    double loadW = power.systemLoadMw > 0
        ? (double)power.systemLoadMw / 1000.0
        : fabs((double)power.batteryPowerMw) / 1000.0;

    NSString *rawDesc = power.adapterDescription[0] != '\0'
        ? [NSString stringWithUTF8String:power.adapterDescription] : @"";
    BOOL isVooc = ([rawDesc rangeOfString:@"VOOC" options:NSCaseInsensitiveSearch].location != NSNotFound);
    BOOL isFast = power.online && (isVooc || inW >= 18.0 || power.adapterWatts >= 18);

    NSString *battSym = @"battery.100percent";
    NSColor *gaugeColor = [NSColor systemGreenColor];
    if (power.charging) {
        battSym = @"battery.100percent.bolt";
        gaugeColor = isFast ? [NSColor systemMintColor] : [NSColor systemGreenColor];
    } else if (power.online) {
        battSym = @"powerplug";
        gaugeColor = [NSColor systemGreenColor];
    } else {
        if (power.percent < 15) {
            battSym = @"battery.0percent";
            gaugeColor = [NSColor systemRedColor];
        } else if (power.percent < 25) {
            battSym = @"battery.25percent";
            gaugeColor = [NSColor systemOrangeColor];
        } else if (power.percent < 60) {
            battSym = @"battery.50percent";
        } else if (power.percent < 85) {
            battSym = @"battery.75percent";
        }
    }
    NSImageSymbolConfiguration *bCfg =
        [NSImageSymbolConfiguration configurationWithPointSize:13.0 weight:NSFontWeightMedium];
    NSImage *bImg = [[NSImage imageWithSystemSymbolName:battSym accessibilityDescription:nil]
                     imageWithSymbolConfiguration:bCfg];
    bImg.template = YES;
    _powerSymbolView.image = bImg;
    _powerSymbolView.contentTintColor = gaugeColor;

    if (power.charging) {
        _powerStateLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.power.charging"), power.percent];
    } else if (power.online && power.fullyCharged) {
        _powerStateLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.power.full"), power.percent];
    } else if (power.online) {
        _powerStateLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.power.external"), power.percent];
    } else {
        _powerStateLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.power.battery"), power.percent];
    }

    if (power.online) {
        NSString *tag = rawDesc.length > 0
            ? rawDesc
            : (isFast ? LPop(@"panel.power.fastTag") : LPop(@"panel.power.usbTag"));
        tag = truncateComposedString(tag, 10);
        double displayW = inW > 0.05 ? inW : (double)power.adapterWatts;
        NSString *wStr = displayW >= 10.0
            ? [NSString stringWithFormat:@"%.0f W", displayW]
            : [NSString stringWithFormat:@"%.1f W", displayW];
        _powerBadgePill.symbolName = @"bolt.fill";
        _powerBadgePill.text = [NSString stringWithFormat:@"%@ · %@", tag, wStr];
        _powerBadgePill.pillStyle = isFast ? ErhaiPillStyleFastCharge : ErhaiPillStyleNeutral;
    } else {
        NSString *wStr = loadW >= 10.0
            ? [NSString stringWithFormat:@"%.0f W", loadW]
            : [NSString stringWithFormat:@"%.1f W", loadW];
        _powerBadgePill.symbolName = nil;
        _powerBadgePill.text = [NSString stringWithFormat:LPop(@"panel.power.drawBadge"), wStr];
        _powerBadgePill.pillStyle = ErhaiPillStyleNeutral;
    }
    CGFloat badgeW = MIN(148.0, [_powerBadgePill fittedWidth]);
    _powerBadgePill.frame = NSMakeRect(rightEdge - badgeW, 10.0, badgeW, 18.0);
    [_powerBadgePill setNeedsDisplay:YES];
    _powerStateLabel.frame = NSMakeRect(34.0, 10.0, MAX(108.0, NSMinX(_powerBadgePill.frame) - 38.0), 18.0);

    _powerBarView.barColor = gaugeColor;
    _powerBarView.primaryFraction = erhai_clamp_percent((double)power.percent) / 100.0;
    _powerBarView.secondaryFraction = 0.0;
    [_powerBarView setNeedsDisplay:YES];

    NSString *timeStr = nil;
    if (power.charging) {
        timeStr = formatTimeRemaining(power.timeToFullMin, YES) ?: LPop(@"panel.power.chargingSub");
    } else if (power.online) {
        timeStr = LPop(@"panel.power.externalSub");
    } else {
        timeStr = formatTimeRemaining(power.timeToEmptyMin, NO) ?: LPop(@"panel.power.batterySub");
    }
    _powerTimeLabel.stringValue = timeStr;

    if (power.online) {
        double v = (double)power.systemVoltageInMv / 1000.0;
        double a = (double)power.systemCurrentInMa / 1000.0;
        _powerKvInKey.stringValue = LPop(@"panel.power.kv.input");
        _powerKvInVal.stringValue = [NSString stringWithFormat:@"%.2f V · %.2f A", v, a];
    } else {
        double v = (double)power.voltageMv / 1000.0;
        double a = fabs((double)power.amperageMa) / 1000.0;
        _powerKvInKey.stringValue = LPop(@"panel.power.kv.cell");
        _powerKvInVal.stringValue = [NSString stringWithFormat:@"%.2f V · %.2f A", v, a];
    }
    double battW = (double)power.batteryPowerMw / 1000.0;
    NSString *sign = battW > 0.05 ? @"+" : (battW < -0.05 ? @"-" : @"");
    _powerKvBattSysVal.stringValue = [NSString stringWithFormat:LPop(@"panel.power.val.battSys"),
                                      sign, fabs(battW), loadW];
}

@end
