// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "VolumeHUD.h"
#import "VolumePanel.h"
#import "PanelAudio.h"
#import "PanelMapping.h"
#include <signal.h>
#include <sys/file.h>
#include <unistd.h>
#include <fcntl.h>

@interface PanelSession : NSObject {
    PanelKeys *source;
    PanelMapping *mapping;
    VolumePanel *hud;
    Press press;
    NSTimer *repeat;
    AudioDeviceID heldDevice;
    BOOL local, suspended, audioFailed, listening, outputObserved;
    AudioObjectPropertyListenerBlock onOutput;
}
- (void)reconcile;
- (void)start;
- (void)stop;
@end

@implementation PanelSession
- (void)endRepeat {
    [repeat invalidate];
    repeat=nil;
    press.repeat=0;
    heldDevice=0;
}
- (void)deactivate {
    [self endRepeat];
    [hud hideImmediately];
    press=(Press){0};
    local=NO;
    [mapping restore];
}
- (void)reconcile {
    if (suspended || !activeConsole()) { [self deactivate]; return; }
    if (press.held) return;
    int angle=angleForScreen(panelScreen());
    Output out;
    BOOL eligible=hudAngle(angle) && listening && outputObserved && !audioFailed && readOutput(&out);
    local=eligible && [mapping acquire];
    if (!local) {
        [self endRepeat];
        [hud hideImmediately];
        [mapping restore];
    }
}
- (void)reopen {
    [self deactivate];
    [source close];
    source=[PanelKeys new];
    __weak PanelSession *weakSelf=self;
    listening=[source open:^(unsigned usage,BOOL down){
        [weakSelf input:usage down:down];
    }];
    if (!listening) [source close];
    audioFailed=NO;
    suspended=NO;
    [self reconcile];
}
- (void)step:(unsigned)usage repeated:(BOOL)again {
    if (!local || !activeConsole()) { [self deactivate]; return; }
    Output out;
    const int direction=deltaForUsage(usage);
    if (![mapping ownsRules] || !adjustOutput(&out,direction,again?heldDevice:0)) {
        audioFailed=YES;
        [self deactivate];
        return;
    }
    heldDevice=out.device;
    NSScreen *screen=panelScreen();
    [hud showLevel:out.level muted:out.muted on:screen angle:angleForScreen(screen)];
    if ((direction>0 && out.level>=1) || (direction<0 && out.level<=0)) [self endRepeat];
}
- (void)input:(unsigned)usage down:(BOOL)down {
    if (suspended) return;
    if (!local) {
        if (!down) [self reconcile];
        return;
    }
    Edge edge=handleEdge(&press,usage,down);
    if (edge==Ignore) return;
    [repeat invalidate];
    repeat=nil;
    if (edge!=First) {
        if (edge==Clear) [self reconcile];
        return;
    }
    [self step:usage repeated:NO];
    if (!press.repeat || !local) return;
    __weak PanelSession *weakSelf=self;
    repeat=[NSTimer timerWithTimeInterval:NSEvent.keyRepeatInterval repeats:YES block:^(NSTimer *timer) {
        PanelSession *current=weakSelf;
        if (!current || current->press.repeat!=usage || ![current->source stillHeld:usage]) {
            [timer invalidate];
            if (current) [current endRepeat];
            return;
        }
        [current step:usage repeated:YES];
    }];
    repeat.fireDate=[NSDate dateWithTimeIntervalSinceNow:NSEvent.keyRepeatDelay];
    [[NSRunLoop mainRunLoop] addTimer:repeat forMode:NSRunLoopCommonModes];
}
- (void)start {
    mapping=[PanelMapping new];
    hud=[VolumePanel new];
    __weak PanelSession *weakSelf=self;
    onOutput=^(UInt32 count,const AudioObjectPropertyAddress *items) {
        (void)count; (void)items;
        PanelSession *s=weakSelf;
        if (!s || s->suspended)return;
        [s endRepeat];
        s->audioFailed=NO;
        [s reconcile];
    };
    outputObserved=AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject,&outputAddress,
                         dispatch_get_main_queue(),onOutput)==noErr;
    NSNotificationCenter *workspace=NSWorkspace.sharedWorkspace.notificationCenter;
    for (NSString *name in @[NSWorkspaceWillSleepNotification,NSWorkspaceSessionDidResignActiveNotification,
         NSWorkspaceScreensDidSleepNotification]) {
        [workspace addObserverForName:name object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n){
            (void)n;
            self->suspended=YES;
            [self deactivate];
        }];
    }
    for (NSString *name in @[NSWorkspaceDidWakeNotification,NSWorkspaceSessionDidBecomeActiveNotification,
                              NSWorkspaceScreensDidWakeNotification]) {
        [workspace addObserverForName:name object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n){
            (void)n;
            [self reopen];
        }];
    }
    [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidChangeScreenParametersNotification
        object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n){
            (void)n;
            [self->hud hideImmediately];
            [self reconcile];
        }];
    NSDistributedNotificationCenter *lockCenter=NSDistributedNotificationCenter.defaultCenter;
    [lockCenter addObserverForName:@"com.apple.screenIsLocked" object:nil queue:NSOperationQueue.mainQueue
        usingBlock:^(NSNotification *n){
            (void)n;
            self->suspended=YES;
            [self deactivate];
        }];
    [lockCenter addObserverForName:@"com.apple.screenIsUnlocked" object:nil queue:NSOperationQueue.mainQueue
        usingBlock:^(NSNotification *n){
            (void)n;
            [self reopen];
        }];
    [self reopen];
}
- (void)stop {
    suspended=YES;
    [self deactivate];
    [source close];
    if (outputObserved) AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject,&outputAddress,
                            dispatch_get_main_queue(),onOutput);
}
@end

static int watch(void)
{
    NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:@"org.erhai.volume-hud.lock"];
    int fd = open(path.fileSystemRepresentation, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0 || flock(fd, LOCK_NB | LOCK_EX)) return 2;
    PanelSession *session = [PanelSession new];
    NSMutableArray *signals = [NSMutableArray new];
    for (NSNumber *number in @[@(SIGINT), @(SIGTERM), @(SIGHUP)]) {
        signal(number.intValue, SIG_IGN);
        dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, number.intValue, 0,
                                                          dispatch_get_main_queue());
        dispatch_source_set_event_handler(source, ^{
            [session stop];
            exit(0);
        });
        [signals addObject:source];
        dispatch_resume(source);
    }
    [session start];
    [NSApp run];
    [session stop];
    for (dispatch_source_t item in signals) dispatch_source_cancel(item);
    close(fd);
    return 0;
}

int main(int argc, const char **argv)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        [NSApp finishLaunching];
        NSArray *args = NSProcessInfo.processInfo.arguments;
        if ([args containsObject:@"--watch"]) return watch();
        if (argc > 1 && strcmp(argv[1], "--preview")) {
            fprintf(stderr, "Usage: ErhaiVolumeHUD [--preview | --watch] [-ButtonCenter fraction]\n");
            return 64;
        }
        NSScreen *screen = panelScreen();
        Output out;
        int angle = angleForScreen(screen);
        if (!hudAngle(angle) || !readOutput(&out)) return 1;
        __attribute__((objc_precise_lifetime)) VolumePanel *panel = [VolumePanel new];
        [panel showLevel:out.level muted:out.muted on:screen angle:angle];
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.5, false);
        return panel.visible ? 1 : 0;
    }
}
