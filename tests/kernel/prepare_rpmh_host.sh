#!/bin/sh
# SPDX-License-Identifier: APSL-2.0
set -eu
git init -q "$OUT/xnu"
series=kernel/patches/xnu-12377.121.6
while read -r patch; do
  case "$patch" in ""|\#*) continue;; esac
  git -C "$OUT/xnu" apply --allow-empty --whitespace=nowarn \
    --include=osfmk/arm64/piano_pm.c --include=osfmk/arm64/piano_rpmh.h --include='osfmk/arm64/sm8750_bw*.h' "$PWD/$series/$patch"
done < "$series/series"
