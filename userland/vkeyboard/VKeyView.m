// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "VKeyView.h"
#import <QuartzCore/QuartzCore.h>

@interface VKeyTouchRec : NSObject
@property (nonatomic) int keyIndex;
@property (nonatomic) VKeySpec spec;
@property (nonatomic) NSRect keyRect;
@property (nonatomic) NSPoint startPt;
@property (nonatomic) NSPoint lastPt;
@property (nonatomic) NSPoint lastScreenPt;
@property (nonatomic) NSTimeInterval startTime;
@property (nonatomic) BOOL flicked;
@property (nonatomic) NSUInteger layoutGen;
@property (nonatomic) BOOL isDraggingWindow;
@property (nonatomic) VKeyResizeEdge resizeEdges;
@property (nonatomic) BOOL trackpadMode;
@property (nonatomic) CGFloat accumX;
@property (nonatomic) CGFloat accumY;
@property (nonatomic, strong, nullable) NSTimer *repeatTimer;
@property (nonatomic, strong, nullable) NSTimer *holdTimer;
@end

@implementation VKeyTouchRec
- (void)invalidateTimers {
    [self.repeatTimer invalidate];
    self.repeatTimer = nil;
    [self.holdTimer invalidate];
    self.holdTimer = nil;
}
- (void)dealloc {
    [self invalidateTimers];
}
@end

@interface VKeyView () {
    VKeyLayout _layout;
    NSMutableDictionary<id<NSCopying>, VKeyTouchRec *> *_touches;
    NSTimeInterval _lastDirectTouchTime;
    BOOL _anyTrackpadMode;
    NSUInteger _layoutGen;
}
@end

static NSString *const kMouseTouchKey = @"__mouse__";

@implementation VKeyView

- (instancetype)initWithFrame:(NSRect)frameRect {
    self = [super initWithFrame:frameRect];
    if (self) {
        _touches = [NSMutableDictionary dictionary];
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        self.wantsRestingTouches = NO;
        self.wantsLayer = YES;
        self.layer.backgroundColor = NSColor.clearColor.CGColor;
    }
    return self;
}

- (BOOL)isFlipped {
    return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    (void)event;
    return YES;
}

- (void)setFrameSize:(NSSize)newSize {
    [super setFrameSize:newSize];
    [self rebuildLayout];
}

- (void)rebuildLayout {
    NSRect b = self.bounds;
    float w = (float)b.size.width;
    float h = (float)(b.size.height - self.handleHeight);
    if (h < 20.0f) h = 20.0f;
    float padX = self.mode == VKeyModeDocked ? 10.0f : (self.mode == VKeyModeFloating ? 11.0f : 7.0f);
    float padY = self.mode == VKeyModeDocked ? 8.0f : (self.mode == VKeyModeFloating ? 10.0f : 6.0f);
    float gapX = self.mode == VKeyModeDocked ? 6.0f : 4.5f;
    float gapY = self.mode == VKeyModeDocked ? 6.5f : 5.0f;
    vkey_build_layout(self.mode, self.side, self.layerKind, self.shortcutPage,
                      w, h, padX, padY, gapX, gapY, &_layout);
    for (size_t i = 0; i < _layout.count; ++i) {
        _layout.items[i].y += (float)self.handleHeight;
    }
    _layoutGen++;
    [self setNeedsDisplay:YES];
}

- (BOOL)isKeyPressed:(int)index {
    for (VKeyTouchRec *rec in _touches.allValues) {
        if (!rec.isDraggingWindow && rec.resizeEdges == VKeyResizeEdgeNone &&
            rec.keyIndex == index && rec.layoutGen == _layoutGen) return YES;
    }
    return NO;
}

- (BOOL)isKeyFlicked:(int)index {
    for (VKeyTouchRec *rec in _touches.allValues) {
        if (!rec.isDraggingWindow && rec.keyIndex == index &&
            rec.layoutGen == _layoutGen && rec.flicked) return YES;
    }
    return NO;
}

- (BOOL)isShiftActive:(uint8_t)mods {
    (void)mods;
    return [self.delegate vkeyShiftHeld] || [self.delegate vkeyShiftState] != VKeyShiftOff;
}

- (nullable VKeyTouchRec *)calloutTouch {
    VKeyTouchRec *best = nil;
    for (VKeyTouchRec *rec in _touches.allValues) {
        if (rec.isDraggingWindow || rec.resizeEdges != VKeyResizeEdgeNone ||
            rec.trackpadMode || rec.keyIndex < 0 || rec.spec.kind != VKeyKindChar ||
            rec.layoutGen != _layoutGen) continue;
        if (!rec.spec.label && !rec.spec.shiftLabel && !rec.spec.flickLabel) continue;
        if (!best || rec.startTime > best.startTime) best = rec;
    }
    return best;
}

- (VKeyResizeEdge)resizeEdgesAtPoint:(NSPoint)pt {
    if (self.mode != VKeyModeFloating) return VKeyResizeEdgeNone;
    NSRect b = self.bounds;
    const CGFloat edge = 10.0;
    const CGFloat corner = 18.0;
    BOOL nearL = pt.x <= edge;
    BOOL nearR = pt.x >= b.size.width - edge;
    BOOL nearT = pt.y <= edge;
    BOOL nearB = pt.y >= b.size.height - edge;
    // Generous bottom-left / bottom-right / top-left / top-right corner targets.
    if (pt.x <= corner && pt.y >= b.size.height - corner) return VKeyResizeEdgeLeft | VKeyResizeEdgeBottom;
    if (pt.x >= b.size.width - corner && pt.y >= b.size.height - corner) return VKeyResizeEdgeRight | VKeyResizeEdgeBottom;
    if (pt.x <= corner && pt.y <= corner) return VKeyResizeEdgeLeft | VKeyResizeEdgeTop;
    if (pt.x >= b.size.width - corner && pt.y <= corner) return VKeyResizeEdgeRight | VKeyResizeEdgeTop;
    VKeyResizeEdge e = VKeyResizeEdgeNone;
    if (nearL) e |= VKeyResizeEdgeLeft;
    if (nearR) e |= VKeyResizeEdgeRight;
    if (nearB) e |= VKeyResizeEdgeBottom;
    // Keep top center reserved for dragging the floating panel; only the very top 6pt rim resizes.
    if (nearT && pt.y <= 5.0 && (pt.x < b.size.width * 0.25 || pt.x > b.size.width * 0.75)) {
        e |= VKeyResizeEdgeTop;
    }
    return e;
}

- (void)beginContact:(id<NSCopying>)cid at:(NSPoint)pt {
    if (_touches[cid]) {
        // A digitizer slot can be recycled before its previous end event is
        // delivered.  Discard the stale record instead of reusing its key.
        [self endContact:cid cancelled:YES];
    }
    VKeyTouchRec *rec = [VKeyTouchRec new];
    rec.layoutGen = _layoutGen;
    rec.startPt = pt;
    rec.lastPt = pt;
    rec.startTime = CACurrentMediaTime();
    rec.keyIndex = -1;

    VKeyResizeEdge edges = [self resizeEdgesAtPoint:pt];
    if (edges != VKeyResizeEdgeNone) {
        rec.resizeEdges = edges;
        rec.lastScreenPt = self.window ? [self.window convertPointToScreen:[self convertPoint:pt toView:nil]] : pt;
        _touches[cid] = rec;
        [self setNeedsDisplay:YES];
        return;
    }

    if (self.handleHeight > 0 && pt.y <= self.handleHeight + 2.0) {
        rec.isDraggingWindow = YES;
        rec.lastScreenPt = self.window ? [self.window convertPointToScreen:[self convertPoint:pt toView:nil]] : pt;
        _touches[cid] = rec;
        [self setNeedsDisplay:YES];
        return;
    }

    int idx = vkey_hit_test(&_layout, (float)pt.x, (float)pt.y);
    if (idx < 0 || (size_t)idx >= _layout.count) return;
    rec.keyIndex = idx;
    rec.spec = _layout.items[idx].spec;
    rec.keyRect = NSMakeRect(_layout.items[idx].x, _layout.items[idx].y,
                             _layout.items[idx].w, _layout.items[idx].h);
    _touches[cid] = rec;

    const VKeySpec spec = rec.spec;
    // Keys with flick-up delay their keyDown until lift or flick trigger so
    // swiping up doesn't emit the base letter first.
    BOOL hasFlick = (spec.kind == VKeyKindChar && spec.flickHid != VHID_NONE);
    if (spec.kind == VKeyKindSpace) {
        __weak typeof(self) weakSelf = self;
        __weak VKeyTouchRec *weakRec = rec;
        rec.holdTimer = [NSTimer scheduledTimerWithTimeInterval:0.35
                                                        repeats:NO
                                                          block:^(NSTimer * _Nonnull t) {
            (void)t;
            __strong typeof(weakSelf) s = weakSelf;
            __strong VKeyTouchRec *r = weakRec;
            if (!s || !r) return;
            r.trackpadMode = YES;
            s->_anyTrackpadMode = YES;
            [s setNeedsDisplay:YES];
        }];
    } else if (!hasFlick) {
        [self.delegate vkeyView:self keyDown:spec flicked:NO];
        if (spec.repeatable) {
            __weak typeof(self) weakSelf = self;
            __weak VKeyTouchRec *weakRec = rec;
            rec.holdTimer = [NSTimer scheduledTimerWithTimeInterval:0.42
                                                            repeats:NO
                                                              block:^(NSTimer * _Nonnull t) {
                (void)t;
                __strong typeof(weakSelf) s = weakSelf;
                __strong VKeyTouchRec *r = weakRec;
                if (!s || !r) return;
                r.repeatTimer = [NSTimer scheduledTimerWithTimeInterval:0.055
                                                                repeats:YES
                                                                  block:^(NSTimer * _Nonnull rt) {
                    (void)rt;
                    __strong typeof(weakSelf) s2 = weakSelf;
                    if (!s2) return;
                    [s2.delegate vkeyView:s2 keyUp:spec flicked:NO heldDuration:0.05];
                    [s2.delegate vkeyView:s2 keyDown:spec flicked:NO];
                }];
            }];
        }
    }

    [self setNeedsDisplay:YES];
}

- (void)moveContact:(id<NSCopying>)cid to:(NSPoint)pt {
    VKeyTouchRec *rec = _touches[cid];
    if (!rec) return;
    CGFloat dx = pt.x - rec.lastPt.x;
    CGFloat dy = pt.y - rec.lastPt.y;
    rec.lastPt = pt;

    if (rec.resizeEdges != VKeyResizeEdgeNone) {
        if (self.window) {
            NSPoint scrPt = [self.window convertPointToScreen:[self convertPoint:pt toView:nil]];
            NSPoint d = NSMakePoint(scrPt.x - rec.lastScreenPt.x, scrPt.y - rec.lastScreenPt.y);
            rec.lastScreenPt = scrPt;
            [self.delegate vkeyView:self didResizeEdges:rec.resizeEdges by:d];
        }
        return;
    }

    if (rec.isDraggingWindow) {
        if (self.window) {
            NSPoint scrPt = [self.window convertPointToScreen:[self convertPoint:pt toView:nil]];
            NSPoint d = NSMakePoint(scrPt.x - rec.lastScreenPt.x, scrPt.y - rec.lastScreenPt.y);
            rec.lastScreenPt = scrPt;
            [self.delegate vkeyView:self didDragWindowBy:d];
        }
        return;
    }

    if (rec.trackpadMode) {
        rec.accumX += dx;
        rec.accumY += dy;
        const CGFloat stepX = 14.0;
        const CGFloat stepY = 20.0;
        int sx = 0, sy = 0;
        while (rec.accumX >= stepX) { sx++; rec.accumX -= stepX; }
        while (rec.accumX <= -stepX) { sx--; rec.accumX += stepX; }
        while (rec.accumY >= stepY) { sy++; rec.accumY -= stepY; }
        while (rec.accumY <= -stepY) { sy--; rec.accumY += stepY; }
        if (sx != 0 || sy != 0) {
            [self.delegate vkeyView:self cursorDeltaStepsX:sx stepsY:sy];
        }
        return;
    }

    if (rec.keyIndex >= 0) {
        const VKeySpec spec = rec.spec;
        if (spec.kind == VKeyKindSpace) {
            if (hypot(pt.x - rec.startPt.x, pt.y - rec.startPt.y) > 12.0) {
                [rec.holdTimer invalidate];
                rec.holdTimer = nil;
            }
        } else if (spec.kind == VKeyKindChar && spec.flickHid != VHID_NONE) {
            // Require a deliberate upward flick (vertical > horizontal, >= 24 pt)
            // so fast horizontal rollover typing does not flash the flick symbol.
            CGFloat adx = fabs(pt.x - rec.startPt.x);
            CGFloat ady = fabs(pt.y - rec.startPt.y);
            BOOL wantFlick = (pt.y - rec.startPt.y) < -24.0 && ady > adx * 1.15;
            if (wantFlick != rec.flicked) {
                rec.flicked = wantFlick;
                [self setNeedsDisplay:YES];
            }
        }
    }
}

- (void)endContact:(id<NSCopying>)cid cancelled:(BOOL)cancelled {
    VKeyTouchRec *rec = _touches[cid];
    if (!rec) return;
    [rec invalidateTimers];
    [_touches removeObjectForKey:cid];

    if (rec.trackpadMode) {
        BOOL stillTrackpad = NO;
        for (VKeyTouchRec *other in _touches.allValues) {
            if (other.trackpadMode) { stillTrackpad = YES; break; }
        }
        _anyTrackpadMode = stillTrackpad;
    } else if (!rec.isDraggingWindow && rec.resizeEdges == VKeyResizeEdgeNone && rec.keyIndex >= 0) {
        const VKeySpec spec = rec.spec;
        NSTimeInterval dur = CACurrentMediaTime() - rec.startTime;
        BOOL hasFlick = (spec.kind == VKeyKindChar && spec.flickHid != VHID_NONE);
        if (spec.kind == VKeyKindSpace) {
            if (!cancelled) {
                [self.delegate vkeyView:self keyDown:spec flicked:NO];
                [self.delegate vkeyView:self keyUp:spec flicked:NO heldDuration:dur];
            }
        } else if (hasFlick) {
            if (!cancelled) {
                [self.delegate vkeyView:self keyDown:spec flicked:rec.flicked];
                [self.delegate vkeyView:self keyUp:spec flicked:rec.flicked heldDuration:dur];
            }
        } else {
            [self.delegate vkeyView:self keyUp:spec flicked:NO heldDuration:dur];
        }
    }

    [self setNeedsDisplay:YES];
}

- (void)cancelAllTouches {
    NSArray *keys = [_touches.allKeys copy];
    for (id<NSCopying> k in keys) {
        [self endContact:k cancelled:YES];
    }
    _anyTrackpadMode = NO;
    [self setNeedsDisplay:YES];
}

#pragma mark - Direct Multi-Touch (NSTouch)

- (void)finishTouchesInEvent:(NSEvent *)event {
    NSSet<NSTouch *> *ended = [event touchesMatchingPhase:(NSTouchPhaseEnded | NSTouchPhaseCancelled)
                                                    inView:self];
    for (NSTouch *t in ended) {
        if (t.type != NSTouchTypeDirect || !t.identity) continue;
        id<NSCopying> cid = (id<NSCopying>)t.identity;
        if (_touches[cid]) {
            [self endContact:cid cancelled:(t.phase & NSTouchPhaseCancelled) != 0];
        }
    }
}

- (void)handleTouchesEvent:(NSEvent *)event {
    _lastDirectTouchTime = CACurrentMediaTime();
    // Process all phases present in the event.  Fast typing can deliver an
    // ended touch together with a new began touch; handling only one phase per
    // callback would leave a stale record and a stuck callout.
    [self finishTouchesInEvent:event];
    NSSet<NSTouch *> *began = [event touchesMatchingPhase:NSTouchPhaseBegan inView:self];
    for (NSTouch *t in began) {
        if (t.type != NSTouchTypeDirect || !t.identity) continue;
        [self beginContact:(id<NSCopying>)t.identity at:[t locationInView:self]];
    }
    NSSet<NSTouch *> *moved = [event touchesMatchingPhase:NSTouchPhaseMoved inView:self];
    for (NSTouch *t in moved) {
        if (t.type != NSTouchTypeDirect || !t.identity) continue;
        [self moveContact:(id<NSCopying>)t.identity to:[t locationInView:self]];
    }
}

- (void)touchesBeganWithEvent:(NSEvent *)event { [self handleTouchesEvent:event]; }
- (void)touchesMovedWithEvent:(NSEvent *)event { [self handleTouchesEvent:event]; }
- (void)touchesEndedWithEvent:(NSEvent *)event { [self handleTouchesEvent:event]; }
- (void)touchesCancelledWithEvent:(NSEvent *)event { [self handleTouchesEvent:event]; }

#pragma mark - Mouse Fallback

- (void)mouseDown:(NSEvent *)event {
    if (_touches.count > 0 || (CACurrentMediaTime() - _lastDirectTouchTime) < 0.25) return;
    NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    [self beginContact:kMouseTouchKey at:pt];
}

- (void)mouseDragged:(NSEvent *)event {
    if (!_touches[kMouseTouchKey]) return;
    NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    [self moveContact:kMouseTouchKey to:pt];
}

- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (!_touches[kMouseTouchKey]) return;
    [self endContact:kMouseTouchKey cancelled:NO];
}

#pragma mark - Rendering

static BOOL drawSfSymbol(NSString *name, NSRect rect, CGFloat ptSize, NSFontWeight weight, NSColor *color) {
    NSImage *img = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
    if (!img) return NO;
    NSImageSymbolConfiguration *cfg = [NSImageSymbolConfiguration configurationWithPointSize:ptSize weight:weight];
    cfg = [cfg configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithHierarchicalColor:color]];
    NSImage *styled = [img imageWithSymbolConfiguration:cfg] ?: img;
    NSSize sz = styled.size;
    if (sz.width <= 0 || sz.height <= 0) return NO;
    CGFloat maxW = rect.size.width * 0.72;
    CGFloat maxH = rect.size.height * 0.68;
    CGFloat scale = MIN(1.0, MIN(maxW / sz.width, maxH / sz.height));
    NSSize dstSz = NSMakeSize(sz.width * scale, sz.height * scale);
    NSRect dst = NSMakeRect(NSMidX(rect) - dstSz.width * 0.5,
                            NSMidY(rect) - dstSz.height * 0.5,
                            dstSz.width, dstSz.height);
    [styled drawInRect:dst
              fromRect:NSZeroRect
             operation:NSCompositingOperationSourceOver
              fraction:1.0
        respectFlipped:YES
                 hints:nil];
    return YES;
}

- (void)drawCalloutInBounds:(NSRect)bounds dark:(BOOL)dark {
    VKeyTouchRec *rec = [self calloutTouch];
    if (!rec) return;
    BOOL shiftHeld = [self.delegate vkeyShiftHeld];
    VKeyShiftState shiftState = [self.delegate vkeyShiftState];
    BOOL capsLocked = (shiftState == VKeyShiftLocked);
    BOOL useShift = (shiftHeld || shiftState != VKeyShiftOff) &&
                    (!capsLocked || shiftHeld || vkey_is_letter(rec.spec.hid));
    const char *txt = rec.flicked && rec.spec.flickLabel ? rec.spec.flickLabel
                    : (useShift && rec.spec.shiftLabel ? rec.spec.shiftLabel : rec.spec.label);
    if (!txt || !*txt) return;

    const NSRect keyR = rec.keyRect;
    const CGFloat cw = 84.0, ch = 64.0, marginX = 20.0, marginY = 8.0;
    CGFloat x = NSMidX(keyR) - cw * 0.5;
    CGFloat maxX = bounds.size.width - cw - marginX;
    x = maxX >= marginX ? MIN(MAX(x, marginX), maxX) : (bounds.size.width - cw) * 0.5;

    CGFloat y = keyR.origin.y - ch - 6.0;
    CGFloat maxY = bounds.size.height - ch - marginY;
    if (maxY < marginY) {
        y = MAX(0.0, floor((bounds.size.height - ch) * 0.5));
    } else {
        y = MIN(MAX(y, marginY), maxY);
    }
    NSRect bubble = NSMakeRect(round(x), round(y), cw, ch);

    // Only draw a pointer when the bubble genuinely sits above the key.
    if (NSMaxY(bubble) <= keyR.origin.y - 2.0) {
        CGFloat tipX = MIN(MAX(NSMidX(keyR), NSMinX(bubble) + 16.0), NSMaxX(bubble) - 16.0);
        CGFloat baseCx = MIN(MAX(tipX, NSMinX(bubble) + 14.0), NSMaxX(bubble) - 14.0);
        NSBezierPath *tail = [NSBezierPath bezierPath];
        [tail moveToPoint:NSMakePoint(baseCx - 8.0, NSMaxY(bubble) - 1.0)];
        [tail lineToPoint:NSMakePoint(tipX, keyR.origin.y - 1.0)];
        [tail lineToPoint:NSMakePoint(baseCx + 8.0, NSMaxY(bubble) - 1.0)];
        [tail closePath];
        NSColor *tailBg = dark ? [NSColor colorWithWhite:0.20 alpha:0.97]
                               : [NSColor colorWithWhite:0.99 alpha:0.97];
        [tailBg setFill];
        [tail fill];
    }

    NSColor *bg = dark ? [NSColor colorWithWhite:0.20 alpha:0.97]
                       : [NSColor colorWithWhite:0.99 alpha:0.97];
    NSColor *border = dark ? [NSColor colorWithWhite:1.0 alpha:0.34]
                           : [NSColor colorWithWhite:0.0 alpha:0.15];
    NSColor *fg = dark ? [NSColor colorWithWhite:0.99 alpha:0.99]
                       : [NSColor colorWithWhite:0.06 alpha:0.98];
    NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(bubble, 1.0, 1.0)
                                                        xRadius:13.0 yRadius:13.0];
    [bg setFill];
    [path fill];
    [border setStroke];
    path.lineWidth = 1.4;
    [path stroke];

    NSString *str = [NSString stringWithUTF8String:txt];
    NSMutableParagraphStyle *para = [[NSMutableParagraphStyle alloc] init];
    para.alignment = NSTextAlignmentCenter;
    para.lineBreakMode = NSLineBreakByClipping;
    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:28.0 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: fg,
        NSParagraphStyleAttributeName: para,
    };
    NSSize sz = [str sizeWithAttributes:attrs];
    NSRect tr = NSMakeRect(NSMinX(bubble), floor(NSMinY(bubble) + (ch - sz.height) * 0.5),
                           cw, ceil(sz.height) + 2.0);
    [str drawInRect:tr withAttributes:attrs];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    BOOL dark = [self.delegate vkeyIsDark];
    uint8_t mods = [self.delegate vkeyEffectiveModifiers];
    VKeyShiftState shiftState = [self.delegate vkeyShiftState];
    BOOL shiftHeld = [self.delegate vkeyShiftHeld];
    BOOL shiftVisual = shiftHeld || shiftState != VKeyShiftOff;
    BOOL capsLocked = (shiftState == VKeyShiftLocked);
    NSString *badge = [self.delegate vkeyInputBadge] ?: @"EN";

    // Draw top drag handle pill for Floating and Split modes.
    if (self.handleHeight > 0) {
        CGFloat pw = self.mode == VKeyModeFloating ? 46.0 : 34.0;
        CGFloat ph = 4.0;
        NSRect pill = NSMakeRect((self.bounds.size.width - pw) * 0.5,
                                 (self.handleHeight - ph) * 0.5 + 1.0, pw, ph);
        NSColor *pillCol = dark ? [NSColor colorWithWhite:1.0 alpha:0.32]
                                : [NSColor colorWithWhite:0.15 alpha:0.28];
        [pillCol setFill];
        [[NSBezierPath bezierPathWithRoundedRect:pill xRadius:2.0 yRadius:2.0] fill];
    }

    // Draw subtle bottom-corner resize grips concentric with the panel's 20 pt cornerRadius.
    if (self.mode == VKeyModeFloating) {
        NSColor *gripCol = dark ? [NSColor colorWithWhite:1.0 alpha:0.28]
                                : [NSColor colorWithWhite:0.15 alpha:0.24];
        [gripCol setStroke];
        const CGFloat bw = self.bounds.size.width;
        const CGFloat bh = self.bounds.size.height;
        const CGFloat outerR = 20.0;
        const CGFloat inset = 4.5;
        const CGFloat innerR = outerR - inset;
        NSBezierPath *br = [NSBezierPath bezierPath];
        br.lineWidth = 1.8;
        br.lineCapStyle = NSLineCapStyleRound;
        [br appendBezierPathWithArcWithCenter:NSMakePoint(bw - outerR, bh - outerR)
                                       radius:innerR
                                   startAngle:18.0
                                     endAngle:72.0
                                    clockwise:NO];
        [br stroke];
        NSBezierPath *bl = [NSBezierPath bezierPath];
        bl.lineWidth = 1.8;
        bl.lineCapStyle = NSLineCapStyleRound;
        [bl appendBezierPathWithArcWithCenter:NSMakePoint(outerR, bh - outerR)
                                       radius:innerR
                                   startAngle:108.0
                                     endAngle:162.0
                                    clockwise:NO];
        [bl stroke];
    }

    NSColor *charBg = dark ? [NSColor colorWithWhite:1.0 alpha:0.18]
                           : [NSColor colorWithWhite:1.0 alpha:0.78];
    NSColor *actBg = dark ? [NSColor colorWithWhite:1.0 alpha:0.10]
                          : [NSColor colorWithWhite:0.86 alpha:0.62];
    NSColor *scBg = dark ? [NSColor colorWithWhite:1.0 alpha:0.08]
                         : [NSColor colorWithWhite:0.92 alpha:0.55];
    NSColor *pressBg = dark ? [NSColor colorWithWhite:1.0 alpha:0.40]
                            : [NSColor colorWithWhite:0.72 alpha:0.90];
    NSColor *activeBg = [NSColor controlAccentColor];
    NSColor *retBg = [[NSColor controlAccentColor] colorWithAlphaComponent:dark ? 0.78 : 0.88];
    NSColor *borderCol = dark ? [NSColor colorWithWhite:1.0 alpha:0.14]
                              : [NSColor colorWithWhite:0.0 alpha:0.09];
    NSColor *shadowCol = dark ? [NSColor colorWithWhite:0.0 alpha:0.38]
                              : [NSColor colorWithWhite:0.0 alpha:0.16];
    NSColor *textCol = dark ? [NSColor colorWithWhite:0.98 alpha:0.96]
                            : [NSColor colorWithWhite:0.08 alpha:0.94];
    NSColor *subCol = dark ? [NSColor colorWithWhite:0.85 alpha:0.52]
                           : [NSColor colorWithWhite:0.25 alpha:0.50];

    CGFloat corner = self.mode == VKeyModeDocked ? 9.0 : 7.5;

    for (size_t i = 0; i < _layout.count; ++i) {
        const VKeyItem *it = &_layout.items[i];
        const VKeySpec *sp = &it->spec;
        if (sp->kind == VKeyKindSpacer) continue;

        NSRect r = NSMakeRect(it->x, it->y, it->w, it->h);
        BOOL pressed = [self isKeyPressed:(int)i];
        BOOL flicked = [self isKeyFlicked:(int)i];
        BOOL isShiftKey = (sp->kind == VKeyKindModifier && (sp->tag & (VKEY_MOD_LSHIFT | VKEY_MOD_RSHIFT)) != 0);
        BOOL isCapsKey = (sp->kind == VKeyKindCaps);
        BOOL shiftOnceBg = (isShiftKey && !capsLocked && (shiftHeld || shiftState == VKeyShiftOnce));
        BOOL modLockedBg = (isShiftKey && capsLocked) ||
                           (isCapsKey && capsLocked) ||
                           (sp->kind == VKeyKindModifier && !isShiftKey && (mods & sp->tag) != 0);
        BOOL isReturn = (sp->kind == VKeyKindAction && sp->hid == VHID_RETURN);
        BOOL isShortcut = (sp->kind == VKeyKindShortcut || sp->kind == VKeyKindPage ||
                           sp->kind == VKeyKindMode || sp->kind == VKeyKindDismiss ||
                           (sp->kind == VKeyKindGlobe && r.size.height < 38.0));
        CGFloat rad = isShortcut ? MIN(r.size.height * 0.42, 10.0) : corner;

        if (_anyTrackpadMode && sp->kind != VKeyKindSpace) {
            NSRect sr = NSOffsetRect(r, 0, 0.8);
            [shadowCol setFill];
            [[NSBezierPath bezierPathWithRoundedRect:sr xRadius:rad yRadius:rad] fill];
            [actBg setFill];
            [[NSBezierPath bezierPathWithRoundedRect:r xRadius:rad yRadius:rad] fill];
            continue;
        }

        // Subtle 1pt bottom keycap shadow.
        if (!pressed) {
            NSRect sr = NSOffsetRect(r, 0, 1.0);
            [shadowCol setFill];
            [[NSBezierPath bezierPathWithRoundedRect:sr xRadius:rad yRadius:rad] fill];
        }

        NSColor *bg = charBg;
        if (pressed) bg = pressBg;
        else if (modLockedBg) bg = activeBg;
        else if (shiftOnceBg) bg = dark ? [NSColor colorWithWhite:0.95 alpha:0.92]
                                        : [NSColor colorWithWhite:0.20 alpha:0.86];
        else if (isReturn) bg = retBg;
        else if (isShortcut) bg = scBg;
        else if (sp->kind != VKeyKindChar && sp->kind != VKeyKindSpace) bg = actBg;

        NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:r xRadius:rad yRadius:rad];
        [bg setFill];
        [path fill];
        [borderCol setStroke];
        path.lineWidth = 0.75;
        [path stroke];

        NSColor *fg = (modLockedBg || isReturn) ? NSColor.whiteColor
                    : shiftOnceBg ? (dark ? NSColor.blackColor : NSColor.whiteColor)
                    : textCol;

        // Secondary flick-up hint in top-right corner of char keys.
        if (sp->kind == VKeyKindChar && sp->flickLabel && !flicked && r.size.height >= 36.0) {
            NSString *fl = [NSString stringWithUTF8String:sp->flickLabel];
            CGFloat fSize = self.mode == VKeyModeDocked ? 10.5 : 8.5;
            NSDictionary *fAttrs = @{
                NSFontAttributeName: [NSFont systemFontOfSize:fSize weight:NSFontWeightMedium],
                NSForegroundColorAttributeName: subCol,
            };
            NSSize fsz = [fl sizeWithAttributes:fAttrs];
            [fl drawAtPoint:NSMakePoint(NSMaxX(r) - fsz.width - 5.0, NSMinY(r) + 2.5) withAttributes:fAttrs];
        }

        // Globe / input-source key: SF Symbol 'globe' + compact language badge.
        if (sp->kind == VKeyKindGlobe) {
            CGFloat iconPt = isShortcut ? 13.5 : (self.mode == VKeyModeDocked ? 16.0 : 14.0);
            CGFloat badgePt = isShortcut ? 10.5 : 10.0;
            NSDictionary *bAttrs = @{
                NSFontAttributeName: [NSFont systemFontOfSize:badgePt weight:NSFontWeightSemibold],
                NSForegroundColorAttributeName: fg,
            };
            NSSize bsz = [badge sizeWithAttributes:bAttrs];
            CGFloat totalW = iconPt + 3.5 + bsz.width;
            BOOL drewIcon = NO;
            if (totalW <= r.size.width - 8.0) {
                CGFloat sx = NSMidX(r) - totalW * 0.5;
                drewIcon = drawSfSymbol(@"globe", NSMakeRect(sx, NSMinY(r), iconPt, r.size.height),
                                        iconPt, NSFontWeightMedium, fg);
                if (drewIcon) {
                    [badge drawAtPoint:NSMakePoint(sx + iconPt + 3.5, NSMidY(r) - bsz.height * 0.5)
                        withAttributes:bAttrs];
                } else {
                    [badge drawAtPoint:NSMakePoint(NSMidX(r) - bsz.width * 0.5, NSMidY(r) - bsz.height * 0.5)
                        withAttributes:bAttrs];
                }
            } else {
                drewIcon = drawSfSymbol(@"globe", r, iconPt, NSFontWeightMedium, fg);
                if (!drewIcon) {
                    [badge drawAtPoint:NSMakePoint(NSMidX(r) - bsz.width * 0.5, NSMidY(r) - bsz.height * 0.5)
                        withAttributes:bAttrs];
                }
            }
            continue;
        }

        // Spacebar in 2D trackpad cursor mode.
        if (sp->kind == VKeyKindSpace && _anyTrackpadMode) {
            drawSfSymbol(@"arrow.up.and.down.and.arrow.left.and.right", r,
                         16.0, NSFontWeightMedium, fg);
            continue;
        }

        // Dynamic SF Symbol selection for Shift / Caps / Backspace / static sfSymbol.
        NSString *symName = nil;
        if (isShiftKey) {
            symName = capsLocked ? @"capslock.fill"
                    : (shiftHeld || shiftState == VKeyShiftOnce) ? @"shift.fill"
                    : @"shift";
        } else if (isCapsKey) {
            symName = capsLocked ? @"capslock.fill" : @"capslock";
        } else if (sp->kind == VKeyKindAction && sp->hid == VHID_BACKSPACE) {
            symName = pressed ? @"delete.left.fill" : @"delete.left";
        } else if (sp->sfSymbol) {
            symName = [NSString stringWithUTF8String:sp->sfSymbol];
        }

        if (symName) {
            CGFloat pt = self.mode == VKeyModeDocked ? 16.5 : 14.0;
            if (isShortcut) pt = self.mode == VKeyModeDocked ? 13.5 : 12.0;
            if (drawSfSymbol(symName, r, pt, NSFontWeightMedium, fg)) continue;
        }

        NSString *mainStr = nil;
        if (sp->kind == VKeyKindChar && flicked && sp->flickLabel) {
            mainStr = [NSString stringWithUTF8String:sp->flickLabel];
        } else if (sp->kind == VKeyKindChar && shiftVisual && sp->shiftLabel &&
                   (!capsLocked || shiftHeld || vkey_is_letter(sp->hid))) {
            mainStr = [NSString stringWithUTF8String:sp->shiftLabel];
        } else if (sp->label) {
            mainStr = [NSString stringWithUTF8String:sp->label];
        }

        if (mainStr) {
            CGFloat fontSize = self.mode == VKeyModeDocked ? 20.0 : 15.5;
            NSFontWeight weight = NSFontWeightRegular;
            if (isShortcut) {
                fontSize = self.mode == VKeyModeDocked ? 12.5 : 10.5;
                weight = NSFontWeightMedium;
            } else if (sp->kind != VKeyKindChar || mainStr.length > 1) {
                fontSize = self.mode == VKeyModeDocked ? 14.0 : 11.5;
                weight = NSFontWeightMedium;
            }
            NSDictionary *attrs = @{
                NSFontAttributeName: [NSFont systemFontOfSize:fontSize weight:weight],
                NSForegroundColorAttributeName: fg,
            };
            NSSize tsz = [mainStr sizeWithAttributes:attrs];
            CGFloat ty = NSMidY(r) - tsz.height * 0.5;
            if (sp->kind == VKeyKindChar && sp->flickLabel && !flicked && r.size.height >= 36.0) {
                ty += 3.0;
            }
            [mainStr drawAtPoint:NSMakePoint(NSMidX(r) - tsz.width * 0.5, ty) withAttributes:attrs];
        }
    }

    // Draw the callout inline in the same view/window as the keys so fast
    // typing never lags behind a separately moved overlay window.
    [self drawCalloutInBounds:self.bounds dark:dark];
}

@end
