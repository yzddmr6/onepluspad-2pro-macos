#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and stage the native automatic display rotation LaunchAgent."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tarfile
import tomllib

PROJECT = Path(__file__).resolve().parents[2]
NAME = 'sm8750-rotated'
JOB = 'org.erhai.sm8750-rotated.plist'
SENSORS = PROJECT / 'drivers/soc/sensors'
AUTO = SENSORS / 'Sm8750Rotate'
POLICY = SENSORS / 'Sm8750Sensors'
SOURCES = [AUTO / 'daemon/sm8750-rotated.m', AUTO / 'AutoRotate.c',
           *(POLICY / n for n in ('SensorsPolicy.c', 'SensorsOrient.c', 'SensorsFixed.c'))]
INCLUDES = [AUTO, POLICY, PROJECT / 'drivers/common/include']


def install_entries(directory):
    return [(directory / 'usr/local/libexec' / NAME, 0o755),
            (directory / 'Library/LaunchAgents' / JOB, 0o644)]


def version():
    """Content key covering every source, patch, pin and tool that builds sm8750-rotated."""
    pin = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
    meta = {
        'container': pin['container'],
        'mac_sdk': pin['mac_sdk'],
    }
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    board = runpy.run_path(str(PROJECT / 'tools/board.py'))['CONFIG']['sensors']
    state.update(json.dumps(board, sort_keys=True).encode())
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    paths = [
        PROJECT / 'tools/build-support/rotate.py',
        PROJECT / 'tools/build-support/darwin_ld.py',
        PROJECT / 'tools/build-support/compiler_rt.py',
        PROJECT / 'pins/metal-compiler.lock.toml',
        SENSORS / 'board-header.py',
        AUTO / 'daemon' / JOB,
        *SOURCES,
        *(p for d in INCLUDES for p in pc['sources'](d, '*.h', recursive=False)),
    ]
    pc['hash_paths'](state, PROJECT, paths)
    return state.hexdigest()


def _container_compile():
    work = Path('/build/rotate')
    sdk = os.environ['MACOS_SDK']
    includes = [arg for d in (*INCLUDES, work) for arg in ('-I', d)]
    objects = []
    for source in SOURCES:
        obj = work / (source.stem + '.o')
        flags = ['-fobjc-arc', '-fblocks'] if source.suffix == '.m' else []
        subprocess.run(['/usr/bin/ccache', '/usr/lib/llvm-21/bin/clang', '-target', 'arm64e-apple-macos14.0',
                        '-isysroot', sdk, '-Wall', '-Wextra', '-Werror', '-O2', *flags,
                        *includes, '-c', source, '-o', obj], check=True)
        objects.append(obj)
    binary = work / NAME
    subprocess.run(['/project/tools/build-support/darwin_ld.py', '-arch', 'arm64e', '-platform_version',
                    'macos', '14.0', '26.1', '-syslibroot', sdk, '-o', binary, *objects,
                    '-framework', 'Foundation', '-framework', 'CoreFoundation', '-framework', 'CoreGraphics',
                    '-framework', 'IOKit', '-lobjc', '-lSystem'], check=True)
    subprocess.run(['/usr/local/bin/rcodesign', 'sign', '--config-file', '/dev/null',
                    '--binary-identifier', 'org.erhai.sm8750-rotated', binary], check=True)


def artifacts(output, inputs, build):
    work = output / 'rotate'
    work.mkdir(exist_ok=True)
    root = work / 'install'
    stamp = work / '.rotate-version'
    key = version()
    if (stamp.is_file() and stamp.read_text() == key and (work / 'install.tar').is_file()
            and all(p.is_file() for p, _ in install_entries(root))):
        return root
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    cache_root = pc['resolve'](inputs)
    if pc['restore_tree'](cache_root, 'rotate', key,
                          [('install', root), ('install.tar', work / 'install.tar')]) is not None:
        if all(p.is_file() for p, _ in install_entries(root)):
            stamp.write_text(key)
            return root
        pc['evict'](cache_root, 'rotate', key)
    shutil.rmtree(root, ignore_errors=True)
    subprocess.run([sys.executable, SENSORS / 'board-header.py', runpy.run_path(str(PROJECT / 'tools/board.py'))['TOML'],
                    work / 'ErhaiSensorsBoard.h'], check=True)
    build['userland_compile'](output, inputs, 'rotate.py')
    temp = work / 'install.tar.tmp'
    with tarfile.open(temp, 'w') as tar:
        for (path, mode), src in zip(install_entries(root), (work / NAME, AUTO / 'daemon' / JOB)):
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, path)
            path.chmod(mode)
            info = tarfile.TarInfo(path.relative_to(root).as_posix())
            info.mode, info.size = mode, path.stat().st_size
            info.uname, info.gname = 'root', 'wheel'
            with path.open('rb') as stream:
                tar.addfile(info, stream)
    temp.replace(work / 'install.tar')
    stamp.write_text(key)
    pc['store_tree'](cache_root, 'rotate', key, [('install', root), ('install.tar', work / 'install.tar')])
    return root


def trust(output, base_trustcache):
    tc = runpy.run_path(str(PROJECT / 'tools/build-support/trustcache.py'))
    binary, _ = install_entries(output / 'rotate/install')[0]
    digest = tc['cdhash'](binary)
    if not digest or len(digest) != 20:
        raise ValueError('Missing rotation agent CDHash')
    return tc['trust_bundle']([digest], base_trustcache, namespace='org.erhai.rotate')


if __name__ == '__main__':
    _container_compile()
