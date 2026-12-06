#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail

CC_BIN="${CC:-cc}"
CXX_BIN="${CXX:-c++}"
WARN="-Wall -Wextra -Werror"
SAN="${SAN_FLAGS--fsanitize=address,undefined -fno-sanitize-recover=all}"
FLAGS="$WARN $SAN"

mkdir -p "$OUT/src/tooling/native/gop-shot"
native_commit=$(python3 -c 'import tomllib; print([o["commit"] for o in tomllib.load(open("pins/kernel.lock.toml", "rb"))["origin"] if o["name"] == "native"][0])')
git -C "$BUILD/driver-inputs/native" archive "$native_commit" \
  package/NativeGopDisplay package/PianoDpu package/common/PianoIrq.h package/PianoDp/DpFake.h \
  package/include package/PianoBacklight/PianoBacklightClient.h package/PianoTouch/PianoTouchClient.h | tar -x -C "$OUT/src"

patch -s --batch --forward --fuzz=0 -p1 -d "$OUT/src" -i "$PWD/drivers/soc/display/gop-brightness.patch"
cp "$PWD/userland/gop-shot/GopShot.h" "$OUT/src/package/NativeGopDisplay/GopShot.h"
cp "$PWD/userland/gop-shot/GopShot.h" "$OUT/src/tooling/native/gop-shot/GopShot.h"
cp "$PWD/userland/gop-shot/Pixels.h" "$OUT/src/tooling/native/gop-shot/Pixels.h"

cam_commit=$(sed -n 's/^commit = "\(.*\)"$/\1/p' pins/camera.lock.toml | head -n1)
git -C "$BUILD/camera-upstream" show "$cam_commit:package/include/PianoGpuQualificationDisplay.h" > "$OUT/src/package/include/PianoGpuQualificationDisplay.h"
git -C "$BUILD/camera-upstream" show "$cam_commit:package/PianoTouch/PianoTouchClient.h" > "$OUT/src/package/PianoTouch/PianoTouchClient.h"

for p in \
  dpu/erhai-dpu.patch \
  display-smoothness.patch \
  gop-native-scaling.patch \
  hidpi-board-limits.patch \
  hidpi-cpu-fallback.patch \
  hidpi-gop-shot.patch \
  frame-trace.patch \
  flip-no-black-flash.patch
do
  if [ -f "drivers/soc/display/$p" ]; then
    patch -s --batch --forward --fuzz=0 -p1 -d "$OUT/src" -i "$PWD/drivers/soc/display/$p"
  fi
done

python3 drivers/soc/display/dpu/board-header.py boards/erhai/board.toml "$OUT/ErhaiDpuBoard.h"

if [ -f "drivers/soc/display/tests/board-limits.py" ]; then
  python3 drivers/soc/display/tests/board-limits.py "$OUT/ErhaiDpuBoard.h"
fi

$CXX_BIN -std=c++20 -O1 $FLAGS -I"$OUT/src/package/NativeGopDisplay" \
  drivers/soc/display/tests/density.cpp -o "$OUT/density"
"$OUT/density"

$CXX_BIN -std=c++20 -O1 $FLAGS -I"$OUT" -I"$OUT/src/package/PianoDpu" \
  drivers/soc/display/tests/scaling.cpp -o "$OUT/scaling"
"$OUT/scaling"

$CXX_BIN -std=c++20 -O1 $FLAGS -I"$OUT" -I"$OUT/src/package/PianoDpu" \
  drivers/soc/display/tests/scanout-state.cpp -o "$OUT/scanout-state"
"$OUT/scanout-state"

if [ -f "drivers/soc/display/tests/scale-policy.cpp" ]; then
  $CXX_BIN -std=c++20 -O1 $FLAGS -I"$OUT/src/package/NativeGopDisplay" \
    drivers/soc/display/tests/scale-policy.cpp -o "$OUT/scale-policy"
  "$OUT/scale-policy"
fi

if [ -f "drivers/soc/display/tests/flip-boot-back.cpp" ]; then
  $CXX_BIN -std=c++20 -O1 $FLAGS -I"$OUT/src/package/NativeGopDisplay" \
    drivers/soc/display/tests/flip-boot-back.cpp -o "$OUT/flip-boot-back"
  "$OUT/flip-boot-back"
fi

$CXX_BIN -std=c++20 -O2 $FLAGS -I"$OUT" -I"$OUT/src/package/PianoDpu" \
  "$OUT/src/package/PianoDpu/tests/dpu_flip_host.cpp" -o "$OUT/dpu_flip_host"
ASAN_OPTIONS=detect_leaks=0 "$OUT/dpu_flip_host"

$CXX_BIN -std=c++20 -O2 $FLAGS -I"$OUT/src/package/NativeGopDisplay" \
  "$OUT/src/package/NativeGopDisplay/tests/gop_host.cpp" -o "$OUT/gop_host"
"$OUT/gop_host"

$CC_BIN -std=c11 -O1 $FLAGS -I"$OUT/src/tooling/native/gop-shot" \
  "$OUT/src/package/NativeGopDisplay/tests/gop_shot_host.c" -o "$OUT/gop_shot_host"
"$OUT/gop_shot_host"
