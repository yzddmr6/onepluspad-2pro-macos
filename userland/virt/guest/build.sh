#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Builds the acceptance guest, a Debian 12 kernel and root disk, in Docker: build.sh <new output directory>
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mkdir "${1:?new output directory}"
out=$(cd "$1" && pwd)
docker run --rm --platform linux/arm64 -v "$here:/src:ro" -v "$out:/out" debian:bookworm bash -euc '
    apt-get update -q
    DEBIAN_FRONTEND=noninteractive apt-get install -yq --no-install-recommends \
        linux-source-6.1 build-essential bc flex bison libssl-dev libelf-dev cpio xz-utils python3 \
        busybox-static e2fsprogs dash wget ca-certificates fio sysbench
    cd /usr/src
    tar xf linux-source-6.1.tar.xz
    (cd linux-source-6.1 && bash /src/kernel.sh)
    bash /src/disk.sh
    dpkg-query -W linux-source-6.1 fio sysbench > /out/versions
    cd /out
    sha256sum Image root.img
'
