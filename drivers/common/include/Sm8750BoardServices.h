// SPDX-License-Identifier: BSD-2-Clause-Patent
// The names a board's own drivers give their services (setName before registerService). Shared drivers and daemons find the
// services by these names (nameMatching), whatever the board's classes are called.
#ifndef SM8750_BOARD_SERVICES_H
#define SM8750_BOARD_SERVICES_H

#define SM8750_BACKLIGHT_SERVICE "sm8750-backlight"
#define SM8750_TOUCH_SERVICE "sm8750-touch"
#define SM8750_TOUCH_PANEL_SLEEP "Sm8750TouchPanelSleep"
#define SM8750_KEYBOARD_SERVICE "sm8750-keyboard"

#endif
