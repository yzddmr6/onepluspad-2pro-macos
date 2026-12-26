// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>

static int angleForScreen(NSScreen *screen) {
    if (!screen) return -1;
    CGDirectDisplayID ident=[screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    double a=CGDisplayRotation(ident);
    return (a==0 || a==90 || a==180 || a==270) ? (int)a : -1;
}
static NSScreen *panelScreen(void) {
    for(NSScreen *s in NSScreen.screens)
        if (CGDisplayIsBuiltin([s.deviceDescription[@"NSScreenNumber"] unsignedIntValue])) return s;
    return nil;
}

static NSRect panelFrame(NSRect screen, NSRect visible, int angle, CGFloat fraction) {
    HUDRect r = hudFrame((HUDRect){screen.origin.x,screen.origin.y,screen.size.width,screen.size.height},
                         (HUDRect){visible.origin.x,visible.origin.y,visible.size.width,visible.size.height},
                         angle,fraction);
    return NSMakeRect(r.x,r.y,r.w,r.h);
}

@interface VolumePanel : NSPanel
@property(nonatomic,strong) NSImageView *speaker;
@property(nonatomic,strong) CALayer *track;
@property(nonatomic,strong) CALayer *bar;
@property(nonatomic,strong) NSGlassEffectView *glass;
@property(nonatomic) NSUInteger sequence;
@property(nonatomic) BOOL vertical;
- (void)showLevel:(float)value muted:(BOOL)muted on:(NSScreen *)screen angle:(int)angle;
- (void)hideImmediately;
@end

@implementation VolumePanel
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
- (instancetype)init {
    self=[super initWithContentRect:NSMakeRect(0,0,178,36)
         styleMask:NSWindowStyleMaskBorderless|NSWindowStyleMaskNonactivatingPanel
         backing:NSBackingStoreBuffered defer:NO];
    if (!self) return nil;
    self.title=@"Erhai Volume";
    self.releasedWhenClosed=NO;
    self.animationBehavior=NSWindowAnimationBehaviorNone;
    self.opaque=NO;
    self.backgroundColor=NSColor.clearColor;
    self.ignoresMouseEvents=YES;
    self.hidesOnDeactivate=NO;
    self.hasShadow=YES;
    self.level=NSStatusWindowLevel;
    self.collectionBehavior=NSWindowCollectionBehaviorCanJoinAllSpaces |
        NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle |
        NSWindowCollectionBehaviorFullScreenAuxiliary;
    self.appearance=[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    _glass=[[NSGlassEffectView alloc] initWithFrame:self.contentView.bounds];
    _glass.style=NSGlassEffectViewStyleRegular;
    _glass.cornerRadius=18;
    _glass.tintColor=[NSColor colorWithWhite:0.08 alpha:.25];
    NSView *inner=[[NSView alloc] initWithFrame:_glass.bounds];
    inner.wantsLayer=YES;
    _glass.contentView=inner;
    self.contentView=_glass;
    _speaker=[[NSImageView alloc] initWithFrame:NSZeroRect];
    _speaker.imageScaling=NSImageScaleProportionallyDown;
    _speaker.contentTintColor=NSColor.whiteColor;
    [inner addSubview:_speaker];
    _track=[CALayer layer];
    _track.cornerRadius=3.5;
    _track.masksToBounds=YES;
    _track.backgroundColor=[NSColor colorWithWhite:1 alpha:.24].CGColor;
    _bar=[CALayer layer];
    _bar.backgroundColor=NSColor.whiteColor.CGColor;
    _bar.cornerRadius=3.5;
    [_track addSublayer:_bar];
    [inner.layer addSublayer:_track];
    return self;
}
- (void)hideImmediately {
    ++_sequence;
    [self orderOut:nil];
    self.alphaValue=0;
}
- (void)showLevel:(float)value muted:(BOOL)muted on:(NSScreen *)screen angle:(int)angle {
    if (!screen || angle<0) return;
    NSUInteger seq=++_sequence;
    BOOL vertical=angle==90 || angle==270;
    BOOL move=!self.visible || _vertical!=vertical;
    BOOL animate=!NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
    _vertical=vertical;
    CGFloat center = hudPosition([NSUserDefaults.standardUserDefaults doubleForKey:@"ButtonCenter"]);
    NSRect frame=panelFrame(screen.frame,screen.visibleFrame,angle,center);
    NSRect start=frame;
    if (move && animate) {
        if (vertical) start.origin.x+=angle==90?8:-8;
        else start.origin.y+=angle==0?8:-8;
    }
    if(move)self.alphaValue=0;
    [self setFrame:start display:NO];
    [_glass layoutSubtreeIfNeeded];
    float level=muted?0:fmaxf(0,fminf(value,1));
    NSString *name=level<=0?@"speaker.slash.fill":level<=.333?@"speaker.wave.1.fill":
        level<=.667?@"speaker.wave.2.fill":@"speaker.wave.3.fill";
    _speaker.image=[[NSImage imageWithSystemSymbolName:name accessibilityDescription:@"Volume"]
        imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:14 weight:NSFontWeightMedium]];
    _speaker.frame=vertical ? NSMakeRect(7,9,22,20) : NSMakeRect(10,8,22,20);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _track.frame=vertical ? CGRectMake(14.5,39,7,125) : CGRectMake(39,14.5,125,7);
    _bar.anchorPoint=CGPointZero;
    _bar.position=CGPointZero;
    CGRect old=(_bar.presentationLayer ?: _bar).bounds;
    _bar.bounds=vertical ? CGRectMake(0,0,7,125*level) : CGRectMake(0,0,125*level,7);
    [_bar removeAnimationForKey:@"change"];
    if (!move && animate && !CGRectEqualToRect(old,_bar.bounds)) {
        CABasicAnimation *a=[CABasicAnimation animationWithKeyPath:@"bounds"];
        a.fromValue=[NSValue valueWithRect:old];
        a.toValue=[NSValue valueWithRect:_bar.bounds];
        a.duration=.095;
        a.timingFunction=[CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut];
        [_bar addAnimation:a forKey:@"change"];
    }
    [CATransaction commit];
    [self orderFrontRegardless];
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *context){
        context.duration=animate?.13:0;
        context.timingFunction=[CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut];
        self.animator.alphaValue=1;
        if(move) [self.animator setFrame:frame display:YES];
    } completionHandler:nil];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC),dispatch_get_main_queue(),^{
        if(self.sequence!=seq)return;
        [NSAnimationContext runAnimationGroup:^(NSAnimationContext *context){
            context.duration=animate?.22:0;
            self.animator.alphaValue=0;
        } completionHandler:^{
            if(self.sequence==seq)[self orderOut:nil];
        }];
    });
}
@end
