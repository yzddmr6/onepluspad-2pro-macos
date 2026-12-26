# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 yzddMr6
# The macOS build host: Ubuntu 26.04 from a fixed archive snapshot with LLVM 21, GCC 13,
# rustup, rcodesign, and the open-source Apple cross-toolchain (apple-libtapi,
# apple-libdispatch, cctools-port ld64-957.1, bootstrap_cmds mig, openstep_parser).

FROM ubuntu@sha256:c098726dd9b9733f3e885f8de0ef375206a311b0a317eadc40d347b1115fb944 AS base
ARG SNAPSHOT=20261119T000000Z
RUN sed -i "s#http://archive.ubuntu.com/ubuntu/#https://snapshot.ubuntu.com/ubuntu/${SNAPSHOT}/#; s#http://security.ubuntu.com/ubuntu/#https://snapshot.ubuntu.com/ubuntu/${SNAPSHOT}/#" /etc/apt/sources.list.d/ubuntu.sources \
 && printf 'Package: *\nPin: origin snapshot.ubuntu.com\nPin-Priority: 1001\n' >/etc/apt/preferences.d/snapshot \
 && apt-get -o Acquire::https::Verify-Peer=false update -qq \
 && DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::https::Verify-Peer=false install -y -qq --no-install-recommends ca-certificates >/dev/null \
 && DEBIAN_FRONTEND=noninteractive apt-get dist-upgrade -y -qq --allow-downgrades >/dev/null \
 && rm -f /etc/apt/preferences.d/snapshot \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    acpica-tools autoconf automake bison build-essential ccache clang-21 cmake cpio curl \
    device-tree-compiler docker-cli file flex gcc-13 g++-13 gcc-13-aarch64-linux-gnu \
    gcc-aarch64-linux-gnu git glslang-tools libbsd-dev libc6-dev-arm64-cross libelf1t64 libfdt1 liblzfse1 libssl-dev \
    libtool llvm-21 llvm-21-dev lld-21 m4 meson mtools ninja-build patch pax pkg-config \
    python3 python3-cryptography python3-mako python3-packaging python3-yaml rsync \
    sccache tcsh unifdef uuid-dev xz-utils zlib1g-dev zstd 7zip >/dev/null \
 && rm -rf /var/lib/apt/lists/*
# GCC 13 for EDK II BaseTools and DarwinBoot.efi.
RUN for t in gcc:gcc-13 g++:g++-13 cc:gcc-13 c++:g++-13 cpp:cpp-13 \
      aarch64-linux-gnu-gcc:aarch64-linux-gnu-gcc-13 aarch64-linux-gnu-cpp:aarch64-linux-gnu-cpp-13; do \
      ln -s "/usr/bin/${t#*:}" "/usr/local/bin/${t%%:*}"; done \
 && ln -sf /usr/bin/ccache /usr/lib/ccache/clang \
 && ln -sf /usr/bin/ccache /usr/lib/ccache/clang++

FROM base AS toolchain-builder
ARG JOBS=8
ARG LIBTAPI_COMMIT=2a5705470a92691520fa2ff589482ea6c4039740
ARG LIBDISPATCH_COMMIT=75d416fbffb9ef05e94559d193917ffb007c6f0d
ARG CCTOOLS_COMMIT=7c795a0577400813459beed403ac1399197cd9a5
ARG BOOTSTRAP_CMDS_COMMIT=f337e600741638896fb6056ce87c6479f74b89a3
ARG RCODESIGN_URL=https://github.com/indygreg/apple-platform-rs/releases/download/apple-codesign%2F0.29.0/apple-codesign-0.29.0-x86_64-unknown-linux-musl.tar.gz
ARG RCODESIGN_SHA256=dbe85cedd8ee4217b64e9a0e4c2aef92ab8bcaaa41f20bde99781ff02e600002
ARG OPENSTEP_URL=https://files.pythonhosted.org/packages/b5/29/c8212e5b3f7e0f164b425e19f0b58780751d744773805dc35c5b16487a30/openstep_parser-2.0.3-py3-none-any.whl
ARG OPENSTEP_SHA256=f219954501e92ced2d3589781201786a930e9a8738128f193b4a425bbee517be
ARG RUSTUP=1.28.2
ARG RUSTUP_SHA256=20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c

RUN set -eu; \
    mkdir -p /tmp/src /opt/apple-toolchain/bin /opt/apple-toolchain/cctools-dev/lib /opt/apple-toolchain/python-deps; \
    fetch() { git init -q "$1" && git -C "$1" remote add origin "$2" && git -C "$1" fetch -q --depth 1 origin "$3" && git -C "$1" checkout -q FETCH_HEAD; }; \
    fetch /tmp/src/apple-libtapi https://github.com/tpoechtrager/apple-libtapi.git "${LIBTAPI_COMMIT}"; \
    cmake -G Ninja -S /tmp/src/apple-libtapi/src/llvm -B /tmp/build-tapi \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=/usr/lib/llvm-21/bin/clang \
      -DCMAKE_CXX_COMPILER=/usr/lib/llvm-21/bin/clang++ \
      -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF \
      -DLLVM_TARGETS_TO_BUILD=AArch64 -DLLVM_ENABLE_PROJECTS="tapi;clang" \
      -DCMAKE_INSTALL_PREFIX=/opt/apple-toolchain \
      -DTAPI_REPOSITORY_STRING=1600.0.11.8 -DTAPI_FULL_VERSION=1600.0.11.8; \
    ninja -C /tmp/build-tapi -j"${JOBS}" clangBasic vt_gen; \
    ninja -C /tmp/build-tapi -j"${JOBS}" libtapi; \
    ninja -C /tmp/build-tapi -j"${JOBS}" install-libtapi install-tapi-headers; \
    install -Dm644 /tmp/src/apple-libtapi/src/llvm/LICENSE.TXT /opt/apple-toolchain/share/doc/apple-libtapi/LICENSE.TXT; \
    rm -rf /tmp/src/apple-libtapi /tmp/build-tapi

RUN set -eu; \
    fetch() { git init -q "$1" && git -C "$1" remote add origin "$2" && git -C "$1" fetch -q --depth 1 origin "$3" && git -C "$1" checkout -q FETCH_HEAD; }; \
    fetch /tmp/src/apple-libdispatch https://github.com/tpoechtrager/apple-libdispatch.git "${LIBDISPATCH_COMMIT}"; \
    cmake -G Ninja -S /tmp/src/apple-libdispatch -B /tmp/build-dispatch \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=/usr/lib/llvm-21/bin/clang \
      -DCMAKE_CXX_COMPILER=/usr/lib/llvm-21/bin/clang++ \
      -DCMAKE_INSTALL_PREFIX=/opt/apple-toolchain -DENABLE_TESTING=OFF; \
    ninja -C /tmp/build-dispatch -j"${JOBS}" install; \
    install -Dm644 /tmp/src/apple-libdispatch/LICENSE /opt/apple-toolchain/share/doc/apple-libdispatch/LICENSE; \
    fetch /tmp/src/cctools-port https://github.com/tpoechtrager/cctools-port.git "${CCTOOLS_COMMIT}"; \
    mkdir -p /tmp/build-cctools && cd /tmp/build-cctools; \
    /tmp/src/cctools-port/cctools/configure \
      --prefix=/opt/apple-toolchain --target=aarch64-apple-darwin \
      --with-libtapi=/opt/apple-toolchain --with-libdispatch=/opt/apple-toolchain \
      --with-libblocksruntime=/opt/apple-toolchain \
      --with-llvm-config=/usr/lib/llvm-21/bin/llvm-config \
      CC=/usr/lib/llvm-21/bin/clang CXX=/usr/lib/llvm-21/bin/clang++; \
    make -j"${JOBS}" && make install; \
    cp -a /tmp/src/cctools-port/cctools/include /opt/apple-toolchain/cctools-dev/include; \
    cp -a /tmp/build-cctools/libmacho/.libs/libmacho.a /opt/apple-toolchain/cctools-dev/lib/; \
    cp -a /tmp/build-cctools/libstuff/.libs/libstuff.a /opt/apple-toolchain/cctools-dev/lib/; \
    install -Dm644 /tmp/src/cctools-port/cctools/APPLE_LICENSE /opt/apple-toolchain/share/doc/cctools-port/APPLE_LICENSE; \
    fetch /tmp/src/bootstrap_cmds https://github.com/markmentovai/bootstrap_cmds.git "${BOOTSTRAP_CMDS_COMMIT}"; \
    cd /tmp/src/bootstrap_cmds && autoreconf --install && ./configure --prefix=/opt/apple-toolchain; \
    make -j"${JOBS}" && make install; \
    install -Dm644 /tmp/src/bootstrap_cmds/APPLE_LICENSE /opt/apple-toolchain/share/doc/bootstrap_cmds/APPLE_LICENSE; \
    rm -rf /tmp/src /tmp/build-dispatch /tmp/build-cctools

RUN set -eu; \
    mkdir -p /opt/apple-toolchain/share/doc/apple-codesign; \
    curl -sSfL -o /tmp/rcodesign.tar.gz "${RCODESIGN_URL}"; \
    echo "${RCODESIGN_SHA256}  /tmp/rcodesign.tar.gz" | sha256sum -c -; \
    tar -xzf /tmp/rcodesign.tar.gz --wildcards --strip-components=1 -C /opt/apple-toolchain/bin '*/rcodesign'; \
    tar -xzf /tmp/rcodesign.tar.gz --wildcards --strip-components=1 -C /opt/apple-toolchain/share/doc/apple-codesign '*/COPYING'; \
    chmod 755 /opt/apple-toolchain/bin/rcodesign; \
    curl -sSfL -o /tmp/openstep_parser.whl "${OPENSTEP_URL}"; \
    echo "${OPENSTEP_SHA256}  /tmp/openstep_parser.whl" | sha256sum -c -; \
    python3 -c 'import zipfile; zipfile.ZipFile("/tmp/openstep_parser.whl").extractall("/opt/apple-toolchain/python-deps")'; \
    curl -sSfL -o /opt/apple-toolchain/bin/rustup-init \
      "https://static.rust-lang.org/rustup/archive/${RUSTUP}/x86_64-unknown-linux-gnu/rustup-init"; \
    echo "${RUSTUP_SHA256}  /opt/apple-toolchain/bin/rustup-init" | sha256sum -c -; \
    chmod 755 /opt/apple-toolchain/bin/rustup-init; \
    rm -f /tmp/rcodesign.tar.gz /tmp/openstep_parser.whl

FROM base
COPY --from=toolchain-builder /opt/apple-toolchain /opt/apple-toolchain
RUN ln -sf /opt/apple-toolchain/bin/rcodesign /usr/local/bin/rcodesign \
 && ln -sf /opt/apple-toolchain/bin/rustup-init /usr/local/bin/rustup-init \
 && echo /opt/apple-toolchain/lib >/etc/ld.so.conf.d/apple-toolchain.conf && ldconfig
ENV PATH=/opt/apple-toolchain/bin:/usr/lib/llvm-21/bin:$PATH
