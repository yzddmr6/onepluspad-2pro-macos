// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only OS presence checks, ErhaiBootMailbox one-shot request writes, and
// loginwindow kAERestart for ErhaiStatus (shared by menu actions and --switch).
#import <Foundation/Foundation.h>

BOOL erhaiHaveLinux(void);
BOOL erhaiHaveAndroid(void);
NSString * _Nullable erhaiPendingNext(void);

// target: "linux", "ubuntu", "android", "fastboot", or "none".
// When restart is YES and target is not "none", sends kAERestart to loginwindow.
BOOL erhaiPerformSwitch(NSString * _Nonnull target, BOOL restart, NSString * _Nullable * _Nullable errorOut);
