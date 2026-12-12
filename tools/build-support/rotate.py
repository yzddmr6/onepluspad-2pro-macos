#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and stage the native automatic display rotation LaunchAgent."""
import hashlib
import io
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tarfile
import tomllib

PROJECT = Path(__file__).resolve().parents[2]
NAME = 'piano-rotated'
JOB = 'com.unixnu.piano-rotated.plist'


def install_entries(directory):
    return [(directory / 'usr/local/libexec' / NAME, 0o755),
            (directory / 'Library/LaunchAgents' / JOB, 0o644)]


def version():
    """Content key covering every source, patch, pin and tool that builds piano-rotated."""
    pin = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
    meta = {
        'builder': pin['builder'],
        'container': pin['container'],
        'mac_sdk': pin['mac_sdk'],
        'signer': pin['signer'],
        'cltools': pin['cltools'],
        'darling': pin['darling'],
    }
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    paths = [
        PROJECT / 'pins/sensors.lock.toml',
        PROJECT / 'tools/build-support/rotate.py',
        PROJECT / 'tools/build-support/darwin-ld',
        PROJECT / 'tools/build-support/darling.py',
        PROJECT / 'drivers/soc/sensors/erhai-rotated.patch',
    ]
    if sys.platform == 'darwin':
        paths.append(PROJECT / 'tools/build-support/darling_macos.py')
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    pc['hash_paths'](state, PROJECT, paths)
    return state.hexdigest()


def _container_compile():
    work = Path('/build/rotate')
    pkg = work / 'package'
    auto = pkg / 'PianoAuto'
    sensors = pkg / 'PianoSensors'
    sdk = os.environ['MACOS_SDK']
    objects = []
    for source in [auto / 'daemon/piano-rotated.m', auto / 'AutoRotate.c',
                   *(sensors / n for n in ('SensorsPolicy.c', 'SensorsOrient.c', 'SensorsFixed.c'))]:
        obj = work / (source.stem + '.o')
        flags = ['-fobjc-arc', '-fblocks'] if source.suffix == '.m' else []
        subprocess.run(['/usr/bin/ccache', '/usr/lib/llvm-21/bin/clang', '-target', 'arm64e-apple-macos14.0',
                        '-isysroot', sdk, '-Wall', '-Wextra', '-Werror', '-O2', *flags,
                        '-I', auto, '-I', sensors, '-I', pkg / 'include', '-c', source, '-o', obj], check=True)
        objects.append(obj)
    binary = work / NAME
    subprocess.run([PROJECT / 'tools/build-support/darwin-ld', '-arch', 'arm64e', '-platform_version',
                    'macos', '14.0', '26.1', '-syslibroot', sdk, '-o', binary, *objects,
                    '-framework', 'Foundation', '-framework', 'CoreFoundation', '-framework', 'CoreGraphics',
                    '-framework', 'IOKit', '-lobjc', '-lSystem'], check=True)
    subprocess.run(['/build/graphics-tools/rcodesign', 'sign', '--config-file', '/dev/null',
                    '--binary-identifier', 'com.unixnu.piano-rotated', binary], check=True)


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
    build['ensure_rcodesign'](output, inputs)
    shutil.rmtree(work / 'package', ignore_errors=True)
    shutil.rmtree(root, ignore_errors=True)
    pin = tomllib.loads((PROJECT / 'pins/sensors.lock.toml').read_text())['source']
    tree = output / 'sensors-upstream'
    build['checkout']('sensors', pin, inputs, tree, objects_only=True)
    archive = subprocess.check_output(['git', '-C', tree, 'archive', pin['commit'],
                                       'package/PianoAuto', 'package/PianoSensors', 'package/include'])
    with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
        tar.extractall(work, filter='data')
    subprocess.run(['patch', '--batch', '--fuzz=0', '-p1', '-i',
                    PROJECT / 'drivers/soc/sensors/erhai-rotated.patch'], cwd=work, check=True)
    build['graphics_compile'](output, inputs, 'rotate.py', build['container_image'](inputs, output))
    temp = work / 'install.tar.tmp'
    with tarfile.open(temp, 'w') as tar:
        for (path, mode), src in zip(install_entries(root), (work / NAME, work / 'package/PianoAuto/daemon' / JOB)):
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
    tooling = output / 'driver-inputs/native/tooling/k27'
    sys.path[:0] = [str(tooling), str(PROJECT / 'image')]
    os.environ['PIANO_K27_TREE'] = str(output)
    stage = runpy.run_path(str(tooling / 'stage-soft-metal.py'))
    binary, _ = install_entries(output / 'rotate/install')[0]
    digest = stage['cdhash'](binary)
    if not digest or len(digest) != 20:
        raise ValueError('Missing rotation agent CDHash')
    result = stage['trust_bundle']([digest], base_trustcache)
    count, = struct.unpack_from('<I', base_trustcache)
    if not count:
        return result
    first, second = struct.unpack_from('<II', result, 4)
    module = result[first:second]
    offsets = struct.unpack_from(f'<{count}I', base_trustcache, 4)
    for start, end in zip(offsets, (*offsets[1:], len(base_trustcache))):
        if base_trustcache[start:end] == module:
            return base_trustcache
    return result


if __name__ == '__main__':
    _container_compile()
