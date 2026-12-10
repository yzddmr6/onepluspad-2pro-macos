# SPDX-License-Identifier: BSD-2-Clause-Patent
# OUT is an external build directory; PACKAGE is the pinned upstream package tree.
CXX ?= c++
OUT ?= build
BOARD ?= ../../../boards/erhai/board.toml
PACKAGE ?= package
CPPFLAGS += -I. -I$(OUT) -I$(PACKAGE)/PianoKeyboard
CXXFLAGS += -std=c++20 -O2 -Wall -Wextra -Werror
HEADERS := $(wildcard *.h)
.PHONY: test
$(OUT)/ErhaiCameraBoard.h: board-header.py $(BOARD)
	python3 board-header.py $(BOARD) $@
$(OUT)/plan-worker-source.inc: Sm8750Camera.cpp | $(OUT)/ErhaiCameraBoard.h
	sed -n -e '/^struct Args {/,/^Args gArgs;/p' \
	  -e '/^void recordWithdrawals(/,/^}/p' -e '/ finishCameraWithdrawals()$$/,/^}/p' \
	  -e '/^template <class Result>$$/,/^}/p' -e '/^char gResult\[/,/^\/\/ Level 5: the last capture/p' \
	  -e '/^template <class T>$$/,/^Work gWork;/p' -e '/^bool Sm8750Camera::sequence(/,/^}/p' $< > $@
$(OUT)/camera_host: tests/camera_host.cpp tests/plan-worker.inc $(HEADERS) $(OUT)/ErhaiCameraBoard.h $(OUT)/plan-worker-source.inc
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@
$(OUT)/camera_sensor_host: tests/camera_sensor_host.cpp $(HEADERS) $(OUT)/ErhaiCameraBoard.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@
test: $(OUT)/camera_host $(OUT)/camera_sensor_host
	$(OUT)/camera_sensor_host
	$(OUT)/camera_host
	python3 tests/check-readonly.py
