// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "CameraClient.h"
#include <stdatomic.h>
@interface CameraApp : NSObject <NSApplicationDelegate>
@end
@implementation CameraApp {
    NSWindow *_window; NSImageView *_view; NSTextField *_status;
    NSPopUpButton *_sensor; NSBitmapImageRep *_latest;
    dispatch_queue_t _queue;
    atomic_uint _generation;
}
- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    _queue = dispatch_queue_create("org.unixnu.erhai-camera.capture", DISPATCH_QUEUE_SERIAL);
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,960,760)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable|NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    _window.title = @"Erhai Camera";
    _view = [[NSImageView alloc] initWithFrame:NSMakeRect(0,50,960,710)];
    _view.imageScaling = NSImageScaleProportionallyUpOrDown;
    _view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [_window.contentView addSubview:_view];
    _sensor = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(16,12,140,28) pullsDown:NO];
    [_sensor addItemsWithTitles:@[@"Rear camera", @"Front camera"]];
    _sensor.target=self; _sensor.action=@selector(switchCamera:);
    [_window.contentView addSubview:_sensor];
    NSButton *photo = [NSButton buttonWithTitle:@"Take photo" target:self action:@selector(takePhoto:)];
    photo.frame=NSMakeRect(170,12,110,28); [_window.contentView addSubview:photo];
    _status=[NSTextField labelWithString:@"Starting camera…"]; _status.frame=NSMakeRect(300,14,640,24);
    _status.autoresizingMask=NSViewWidthSizable; [_window.contentView addSubview:_status];
    NSMenu *menu=[NSMenu new]; NSMenuItem *app=[NSMenuItem new]; [menu addItem:app];
    app.submenu=[NSMenu new]; [app.submenu addItemWithTitle:@"Quit Erhai Camera" action:@selector(terminate:) keyEquivalent:@"q"];
    NSApp.mainMenu=menu;
    [_window center]; [_window makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES];
    [self switchCamera:nil];
}
- (void)switchCamera:(id)sender {
    (void)sender;
    unsigned generation=atomic_fetch_add(&_generation,1)+1;
    unsigned sensor=(unsigned)_sensor.indexOfSelectedItem+1;
    _latest=nil; _view.image=nil; _status.stringValue=@"Starting camera…";
    dispatch_async(_queue, ^{
        @autoreleasepool {
            CameraClient *client=[CameraClient new];
            BOOL ready=[client open] && [client start:sensor];
            NSDate *deadline=[NSDate dateWithTimeIntervalSinceNow:10];
            BOOL previewShown=NO;
            while (ready && generation==atomic_load(&self->_generation)) {
                @autoreleasepool {
                    NSBitmapImageRep *frame=[client frame];
                    if (!frame) {
                        if (client.lastError==kIOReturnTimeout && [deadline timeIntervalSinceNow]>0) continue;
                        break;
                    }
                    deadline=[NSDate dateWithTimeIntervalSinceNow:10];
                    const BOOL updateStatus=!previewShown;
                    previewShown=YES;
                    // Synchronous delivery bounds queued images to one; capture
                    // and demosaic remain off the main thread.
                    dispatch_sync(dispatch_get_main_queue(), ^{
                        if (generation!=atomic_load(&self->_generation)) return;
                        self->_latest=frame;
                        NSImage *image=[[NSImage alloc] initWithSize:NSMakeSize(frame.pixelsWide,frame.pixelsHigh)];
                        [image addRepresentation:frame]; self->_view.image=image;
                        if (updateStatus) self->_status.stringValue=@"Preview";
                    });
                }
            }
            unsigned error=client.lastError; [client close];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (generation==atomic_load(&self->_generation))
                    self->_status.stringValue=[NSString stringWithFormat:@"Camera unavailable (0x%x)",error];
            });
        }
    });
}
- (void)takePhoto:(id)sender {
    (void)sender;
    if (!_latest) return;
    NSString *dir=[NSHomeDirectory() stringByAppendingPathComponent:@"Pictures"];
    NSError *error=nil;
    if (![[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:&error]) {
        _status.stringValue=error.localizedDescription; return;
    }
    NSString *file=[dir stringByAppendingPathComponent:[NSString stringWithFormat:@"Erhai-%@.png",NSUUID.UUID.UUIDString]];
    NSData *data=[_latest representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    _status.stringValue=data && [data writeToFile:file options:NSDataWritingAtomic error:&error] ? file : error.localizedDescription ?: @"PNG encoding failed";
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app { (void)app; return YES; }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    (void)app; atomic_fetch_add(&_generation,1);
    dispatch_async(_queue, ^{ dispatch_async(dispatch_get_main_queue(), ^{ [NSApp replyToApplicationShouldTerminate:YES]; }); });
    return NSTerminateLater;
}
@end
int main(void) { @autoreleasepool {
    NSApplication *app=NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    CameraApp *delegate=[CameraApp new]; app.delegate=delegate; [app run];
} return 0; }
