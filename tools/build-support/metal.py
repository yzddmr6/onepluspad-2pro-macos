#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the native desktop Metal frontend, plugin objects and Rust bridge from source."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shutil
import subprocess

PROJECT = Path('/project')
GFX = Path('/build/metal')
BUILDER = GFX / 'builder'
METAL = BUILDER / 'sources/UniXNU/drivers/NativeMetal'
NATIVE = GFX / 'native'
SDK = BUILDER / 'toolchains/sdks/MacOSX26.1.sdk'


def run(*args, **kwargs):
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def _link_sdk():
    mounted = Path('/macos-sdk')
    if not mounted.is_dir():
        return
    SDK.parent.mkdir(parents=True, exist_ok=True)
    if SDK.is_symlink():
        if os.readlink(SDK) == str(mounted):
            return
        SDK.unlink()
    elif SDK.is_dir():
        shutil.rmtree(SDK)
    SDK.symlink_to(mounted)


def _prepare_cargo_home(cargo_home):
    cargo_ro = Path('/cargo-ro')
    if not cargo_ro.is_dir():
        return
    cargo_home.mkdir(parents=True, exist_ok=True)
    for name in ('bin', 'registry'):
        src = cargo_ro / name
        dst = cargo_home / name
        if not src.exists():
            continue
        if dst.is_symlink():
            if os.readlink(dst) == str(src):
                continue
            dst.unlink()
        elif dst.is_dir():
            shutil.rmtree(dst)
        dst.symlink_to(src)


def _compile_objc(item):
    name, src = item
    run('/usr/bin/ccache', '/usr/lib/llvm-21/bin/clang++', '-target', 'arm64e-apple-macos14.0', '-isysroot', SDK,
        '-fobjc-arc', '-O2', '-std=c++17', '-Wno-deprecated-declarations', '-c', '-x', 'objective-c++',
        '-I', METAL, src, '-o', GFX / (name + '.o'))


def main():
    _link_sdk()
    for base, name in ((METAL, 'metal-native-display'), (METAL, 'metal-cache-argument'),
                       (METAL, 'metal-optional-shader-cache'), (METAL, 'metal-encode-thread-handshake'),
                       (METAL, 'metal-compiler-arguments'), (METAL, 'metal-function-reflection'),
                       (METAL, 'metal-browser-gpu-family'), (BUILDER, 'metal-device-startup'),
                       (METAL, 'metal-command-buffer-monitor-deadlock'), (METAL, 'metal-compositor-worker-scheduling'),
                       (METAL, 'metal-compositor-worker-adapt'), (BUILDER, 'metal-runtime-worker-start')):
        run('patch', '--batch', '--fuzz=0', '-p1', '-d', base, '-i', PROJECT / f'userland/metal/patches/{name}.patch')
    units = [('plugin', BUILDER / 'overlay/metal/NativeAdrenoMetalPlugin.mm'),
             ('frontend', METAL / 'NativeBridgeMetalFrontend.mm'),
             ('reporter', NATIVE / 'tooling/metal/turnip-a830/abort_reporter.mm')]
    jobs = max(1, int(os.environ.get('JOBS', '8')))
    with ThreadPoolExecutor(max_workers=min(jobs, len(units))) as pool:
        list(pool.map(_compile_objc, units))

    lock = json.loads((BUILDER / 'configs/env.lock.json').read_text())
    rust = lock['host']['rust']['toolchain']
    cargo_home = GFX / 'cargo'
    _prepare_cargo_home(cargo_home)
    rustup_home = Path('/rustup') if Path('/rustup').is_dir() else (GFX / 'rustup')
    os.environ.update(CARGO_HOME=str(cargo_home), RUSTUP_HOME=str(rustup_home),
                      MACOS_RUST_TOOLCHAIN=rust, CARGO_BUILD_JOBS=str(jobs),
                      RUSTC_WRAPPER='/usr/bin/sccache')
    os.environ['PATH'] = str(cargo_home / 'bin') + ':' + os.environ['PATH']
    if not (cargo_home / 'bin/rustup').is_file():
        run('/usr/local/bin/rustup-init', '-y', '--no-modify-path', '--profile', 'minimal',
            '--default-toolchain', rust, '--component', 'rust-src')
    run('rustup', 'component', 'list', '--toolchain', rust, '--installed')
    try:
        run('python3', BUILDER / 'scripts/build-metal-bridge-macos.py')
    finally:
        stats = subprocess.run(['/usr/bin/sccache', '--show-stats'], capture_output=True, text=True)
        if stats.returncode == 0 and (BUILDER / 'out/metal/bridge').is_dir():
            (BUILDER / 'out/metal/bridge/sccache-stats.txt').write_text(stats.stdout)
        subprocess.run(['/usr/bin/sccache', '--stop-server'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


if __name__ == '__main__':
    main()
