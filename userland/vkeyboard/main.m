// SPDX-License-Identifier: BSD-2-Clause-Patent
// ErhaiVKeyboard entry point and menu bar controller.
#import <AppKit/AppKit.h>
#import "VKeyHidBridge.h"
#import "VKeyPanelController.h"

@interface VKeyAppDelegate : NSObject <NSApplicationDelegate, NSMenuDelegate>
@end

@implementation VKeyAppDelegate {
    VKeyHidBridge *_bridge;
    VKeyPanelController *_panels;
    NSStatusItem *_statusItem;
    NSMenu *_menu;
    BOOL _autoPopup;
    BOOL _silenceOnExternal;
    id _screenObserver;
    id _themeObserver;
    id _appActivateObserver;
    id _spaceObserver;
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    NSUserDefaults *ud = NSUserDefaults.standardUserDefaults;
    _autoPopup = [ud objectForKey:@"VKeyAutoPopup"] ? [ud boolForKey:@"VKeyAutoPopup"] : YES;
    _silenceOnExternal = [ud objectForKey:@"VKeySilenceExternal"] ? [ud boolForKey:@"VKeySilenceExternal"] : YES;

    _bridge = [VKeyHidBridge new];
    _panels = [[VKeyPanelController alloc] initWithBridge:_bridge];

    __weak typeof(self) weakSelf = self;
    _bridge.onStateChanged = ^{
        [weakSelf rebuildMenu];
    };
    _bridge.onExternalKeyboardChanged = ^(BOOL connected) {
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s->_panels handleExternalKeyboard:connected silenceEnabled:s->_silenceOnExternal];
    };
    _bridge.onEditableFocusChanged = ^(BOOL editable, BOOL secure) {
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s->_panels handleEditableFocus:editable secure:secure autoPopupEnabled:s->_autoPopup];
    };
    _bridge.onInputSourceChanged = ^(NSString *badge) {
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s->_panels updateInputBadge:badge];
    };
    _panels.onSettingsChanged = ^{
        [weakSelf rebuildMenu];
    };

    [_bridge start];
    [_panels handleExternalKeyboard:_bridge.hasExternalKeyboard silenceEnabled:_silenceOnExternal];

    if (_autoPopup && !_bridge.accessibilityTrusted && ![ud boolForKey:@"VKeyPromptedAX"]) {
        [ud setBool:YES forKey:@"VKeyPromptedAX"];
        [_bridge requestAccessibilityPermission];
    }

    _statusItem = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    NSStatusBarButton *btn = _statusItem.button;
    if (btn) {
        NSImage *img = [NSImage imageWithSystemSymbolName:@"keyboard" accessibilityDescription:@"虚拟键盘"];
        if (img) {
            img.template = YES;
            btn.image = img;
        } else {
            btn.title = @"KB";
        }
    }
    _menu = [[NSMenu alloc] initWithTitle:@"ErhaiVKeyboard"];
    _menu.delegate = self;
    _statusItem.menu = _menu;
    [self rebuildMenu];

    _screenObserver = [NSNotificationCenter.defaultCenter
        addObserverForName:NSApplicationDidChangeScreenParametersNotification
                    object:nil
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification * _Nonnull n) {
        (void)n;
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s->_panels handleScreenParametersChanged];
    }];

    _themeObserver = [NSDistributedNotificationCenter.defaultCenter
        addObserverForName:@"AppleInterfaceThemeChangedNotification"
                    object:nil
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification * _Nonnull n) {
        (void)n;
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s->_panels handleScreenParametersChanged];
    }];

    NSNotificationCenter *wsNC = NSWorkspace.sharedWorkspace.notificationCenter;
    _appActivateObserver = [wsNC addObserverForName:NSWorkspaceDidActivateApplicationNotification
                                             object:nil
                                              queue:[NSOperationQueue mainQueue]
                                         usingBlock:^(NSNotification * _Nonnull n) {
        (void)n;
        __strong typeof(weakSelf) s = weakSelf;
        if (!s) return;
        [s->_panels raiseIfVisible];
        [s->_bridge refreshFrontmostApp];
    }];
    _spaceObserver = [wsNC addObserverForName:NSWorkspaceActiveSpaceDidChangeNotification
                                       object:nil
                                        queue:[NSOperationQueue mainQueue]
                                   usingBlock:^(NSNotification * _Nonnull n) {
        (void)n;
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s->_panels raiseIfVisible];
    }];

    fprintf(stderr, "ErhaiVKeyboard: started (%s)\n", _bridge.statusSummary.UTF8String);
}

- (void)applicationWillTerminate:(NSNotification *)note {
    (void)note;
    if (_screenObserver) [NSNotificationCenter.defaultCenter removeObserver:_screenObserver];
    if (_themeObserver) [NSDistributedNotificationCenter.defaultCenter removeObserver:_themeObserver];
    NSNotificationCenter *wsNC = NSWorkspace.sharedWorkspace.notificationCenter;
    if (_appActivateObserver) [wsNC removeObserver:_appActivateObserver];
    if (_spaceObserver) [wsNC removeObserver:_spaceObserver];
    [_panels teardown];
    [_bridge stop];
}

- (void)menuNeedsUpdate:(NSMenu *)menu {
    (void)menu;
    [self rebuildMenu];
}

- (NSMenuItem *)item:(NSString *)title action:(nullable SEL)sel tag:(NSInteger)tag state:(BOOL)on {
    NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:title action:sel keyEquivalent:@""];
    it.target = sel ? self : nil;
    it.tag = tag;
    it.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    it.enabled = (sel != NULL);
    return it;
}

- (void)rebuildMenu {
    [_menu removeAllItems];
    [_menu addItem:[self item:(_panels.visible ? @"隐藏虚拟键盘" : @"显示虚拟键盘")
                       action:@selector(toggleKeyboard:) tag:0 state:NO]];
    [_menu addItem:[NSMenuItem separatorItem]];

    [_menu addItem:[self item:@"停靠全宽 (Docked)" action:@selector(selectMode:)
                          tag:VKeyModeDocked state:(_panels.mode == VKeyModeDocked)]];
    [_menu addItem:[self item:@"悬浮迷你 (Floating)" action:@selector(selectMode:)
                          tag:VKeyModeFloating state:(_panels.mode == VKeyModeFloating)]];
    [_menu addItem:[self item:@"分隔键盘 (Split)" action:@selector(selectMode:)
                          tag:VKeyModeSplit state:(_panels.mode == VKeyModeSplit)]];
    [_menu addItem:[NSMenuItem separatorItem]];

    [_menu addItem:[self item:@"外观：跟随系统" action:@selector(selectTheme:)
                          tag:VKeyThemeAuto state:(_panels.theme == VKeyThemeAuto)]];
    [_menu addItem:[self item:@"外观：浅色玻璃" action:@selector(selectTheme:)
                          tag:VKeyThemeLight state:(_panels.theme == VKeyThemeLight)]];
    [_menu addItem:[self item:@"外观：深色玻璃" action:@selector(selectTheme:)
                          tag:VKeyThemeDark state:(_panels.theme == VKeyThemeDark)]];
    [_menu addItem:[NSMenuItem separatorItem]];

    [_menu addItem:[self item:@"输入时自动弹出" action:@selector(toggleAutoPopup:) tag:0 state:_autoPopup]];
    if (!_bridge.accessibilityTrusted) {
        [_menu addItem:[self item:@"授权辅助功能（开启自动弹出）…" action:@selector(requestAX:) tag:0 state:NO]];
    }
    [_menu addItem:[self item:@"隐藏时显示右下角呼出胶囊" action:@selector(toggleCapsule:)
                          tag:0 state:_panels.showCapsuleWhenHidden]];
    [_menu addItem:[self item:@"连接实体键盘时自动关闭" action:@selector(toggleSilence:)
                          tag:0 state:_silenceOnExternal]];
    [_menu addItem:[NSMenuItem separatorItem]];

    [_menu addItem:[self item:_bridge.statusSummary action:NULL tag:0 state:NO]];
    [_menu addItem:[self item:(_bridge.hasExternalKeyboard ? @"实体键盘：已连接" : @"实体键盘：未连接")
                       action:NULL tag:0 state:NO]];
    if (_bridge.accessibilityTrusted) {
        [_menu addItem:[self item:@"辅助功能：已授权" action:NULL tag:0 state:NO]];
    }
    [_menu addItem:[self item:@"重置卡键" action:@selector(clearKeys:) tag:0 state:NO]];
    [_menu addItem:[NSMenuItem separatorItem]];
    [_menu addItem:[self item:@"退出 ErhaiVKeyboard" action:@selector(terminateApp:) tag:0 state:NO]];
}

- (void)toggleKeyboard:(id)sender { (void)sender; [_panels toggle]; }
- (void)selectMode:(NSMenuItem *)sender { _panels.mode = (VKeyMode)sender.tag; }
- (void)selectTheme:(NSMenuItem *)sender { _panels.theme = (VKeyTheme)sender.tag; }
- (void)toggleAutoPopup:(id)sender {
    (void)sender;
    _autoPopup = !_autoPopup;
    [NSUserDefaults.standardUserDefaults setBool:_autoPopup forKey:@"VKeyAutoPopup"];
}
- (void)toggleCapsule:(id)sender {
    (void)sender;
    _panels.showCapsuleWhenHidden = !_panels.showCapsuleWhenHidden;
}
- (void)toggleSilence:(id)sender {
    (void)sender;
    _silenceOnExternal = !_silenceOnExternal;
    [NSUserDefaults.standardUserDefaults setBool:_silenceOnExternal forKey:@"VKeySilenceExternal"];
    [_panels handleExternalKeyboard:_bridge.hasExternalKeyboard silenceEnabled:_silenceOnExternal];
}
- (void)requestAX:(id)sender { (void)sender; [_bridge requestAccessibilityPermission]; }
- (void)clearKeys:(id)sender { (void)sender; [_bridge clearAllKeys]; }
- (void)terminateApp:(id)sender { (void)sender; [NSApp terminate:nil]; }

@end

int main(int argc, const char *argv[]) {
    (void)argc; (void)argv;
    @autoreleasepool {
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        VKeyAppDelegate *delegate = [VKeyAppDelegate new];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
