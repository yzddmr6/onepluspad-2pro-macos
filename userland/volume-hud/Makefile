# SPDX-License-Identifier: BSD-2-Clause-Patent
OUT ?= build
CC ?= clang
WARN = -Wall -Wextra -Werror
FRAMEWORKS = -framework AppKit -framework IOKit -framework CoreGraphics \
             -framework AudioToolbox -framework CoreAudio -framework QuartzCore

all: $(OUT)/ErhaiVolumeHUD

$(OUT)/ErhaiVolumeHUD: ErhaiVolumeHUD.m PanelAudio.h PanelKeys.h PanelMapping.h VolumeHUD.h VolumePanel.h
	mkdir -p "$(OUT)"
	$(CC) -O2 -fobjc-arc -fblocks -mmacosx-version-min=26.0 $(WARN) $(FRAMEWORKS) $< -o "$@"

.PHONY: check
check:
	mkdir -p "$(OUT)"
	$(CC) -std=c11 $(WARN) -fsanitize=address,undefined -fno-sanitize-recover=all test-hud.c -lm -o "$(OUT)/test-hud"
	"$(OUT)/test-hud"
