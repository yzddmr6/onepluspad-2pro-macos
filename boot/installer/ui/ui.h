/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ERHAI_INSTALLER_UI_H
#define ERHAI_INSTALLER_UI_H

#include "lvgl.h"
#include "cJSON.h"

int ui_init(lv_display_t *disp, const char *font_path, int english,
            const char *prod_zh, const char *prod_en, const char *repo);
/* Draws the screen named by msg's "screen"; takes ownership of msg. */
void ui_show(cJSON *msg);
/* Writes one action line to stdout; takes ownership of msg. */
void ui_send(cJSON *msg);

/* Centre of the first label showing s, for headless test runs. */
int ui_locate(const char *s, lv_point_t *pt);

#endif
