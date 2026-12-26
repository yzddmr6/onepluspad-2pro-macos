#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage the pinned WCN7860 userland sources, build the macOS services and installable Data overlay."""
import hashlib
import json
import os
from pathlib import Path
import plistlib
import runpy
import shutil
import subprocess
import sys
import tarfile
import tomllib

PROJECT = Path(__file__).resolve().parents[2]
SERVICES = PROJECT / 'userland/wifi-services'
BIN = ('wcn7860-firmware', 'sm8750-wifi-controls', 'sm8750-wifi-supplicant', 'sm8750-wifi-join')
KEXT = PROJECT / 'drivers/soc/wifi'


def board():
    return runpy.run_path(str(PROJECT / 'tools/board.py'))


def firmware(model=None):
    """The Wi-Fi files MODEL loads, each with its PATH under WCN7860 of the board's vendor firmware: the board's, with the model's
    own in place of those it names. The service is built once for every model, so a model's file keeps the size."""
    config = board()['CONFIG']
    files = {f['name']: dict(f, path=f['name']) for f in config['wifi']['firmware']}
    variants = {v['name']: v for v in config['variants']}
    for own in variants[model].get('wifi_firmware', []) if model else []:
        if own['name'] not in files or own['size'] != files[own['name']]['size']:
            raise ValueError(f'{model} Wi-Fi file {own["name"]}: a model replaces a board file of the same size')
        files[own['name']] = own
    return list(files.values())


def place_firmware(root, model=None):
    fw = root / 'Library/Firmware/WCN7860'
    fw.mkdir(parents=True, exist_ok=True)
    for f in firmware(model):
        src = board()['FIRMWARE'] / 'WCN7860' / f['path']
        data = src.read_bytes()
        if len(data) != f['size'] or hashlib.sha256(data).hexdigest() != f['sha256']:
            raise ValueError(f'Bundled Wi-Fi firmware differs from the board manifest: {src}')
        (fw / f['name']).write_bytes(data)


def kext_version():
    digest = hashlib.sha256()
    digest.update(runpy.run_path(str(PROJECT / 'tools/build-support/audio.py'))['compiler_inputs']('wifi'))
    config = board()['CONFIG']
    own = [f for v in config['variants'] for f in v.get('wifi_firmware', [])]
    digest.update(json.dumps([config['wifi'], own], sort_keys=True).encode())
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    return pc['hash_paths'](digest, PROJECT, [PROJECT / 'tools/build-support/wifi-kexts.py', KEXT,
                                              PROJECT / 'drivers/common/include']).hexdigest()


def artifacts_version():
    """Content key covering every input to the WCN7860 userland services."""
    pin = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
    fw_spec = board()['CONFIG']['wifi']['firmware']
    meta = {'container': pin['container'], 'mac_sdk': pin['mac_sdk'], 'firmware': fw_spec}
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    paths = [
        PROJECT / 'tools/build-support/wifi.py',
        PROJECT / 'tools/build-support/darwin_ld.py',
        PROJECT / 'tools/build-support/compiler_rt.py',
        PROJECT / 'pins/metal-compiler.lock.toml',
        KEXT / 'Sm8750Wifi/Sm8750WifiNet.h',
        KEXT / 'Sm8750Wifi/WifiProfile.h',
        SERVICES,
    ]
    pc['hash_paths'](state, PROJECT, paths)
    return state.hexdigest()


def link_service(cc, sdk, obj, frameworks, output):
    from darwin_ld import link
    link('-target', 'arm64-apple-macos14.0', '-isysroot', sdk, '-fuse-ld=lld', '-Wl,-adhoc_codesign',
         obj, *(v for f in frameworks for v in ('-framework', f)), '-o', output, clang=cc)


def compile_services():
    work = Path('/build/wifi')
    root = work / 'install'
    output = root / 'usr/local/libexec'
    plists = root / 'Library/LaunchDaemons'
    plists.mkdir(parents=True, exist_ok=True)
    output.mkdir(parents=True, exist_ok=True)
    (work / 'WifiFiles.inc').write_text(''.join(f'{{"{f["name"]}", {f["size"]}}},\n' for f in board()['CONFIG']['wifi']['firmware']))
    sdk = Path(os.environ['MACOS_SDK'])
    cc = '/usr/lib/llvm-21/bin/clang'
    frameworks = {'wcn7860-firmware': ['CoreFoundation', 'IOKit'],
                  'sm8750-wifi-supplicant': [], 'sm8750-wifi-controls': ['CoreFoundation', 'SystemConfiguration', 'IOKit'],
                  'sm8750-wifi-join': ['Foundation', 'CoreWLAN', 'Security', 'CoreLocation', 'IOKit', 'CoreFoundation']}
    for name in BIN:
        folder = SERVICES / name
        objc = name == 'sm8750-wifi-join'
        code = SERVICES / 'firmware.c' if name == BIN[0] else folder / (name + ('.m' if objc else '.c'))
        flags = ['-fobjc-arc'] if objc else []
        obj = work / (name + '.o')
        subprocess.run(['/usr/bin/ccache', cc, '-target', 'arm64-apple-macos14.0', '-isysroot', sdk, '-O2',
                        '-Wall', '-Wextra', '-I', SERVICES, '-I', work, *flags, '-c', code, '-o', obj], check=True)
        link_service(cc, sdk, obj, frameworks[name], output / name)
        if name == BIN[0]:
            job = dict(Label='org.erhai.wcn7860-firmware', ProgramArguments=['/usr/local/libexec/' + name],
                       RunAtLoad=True, KeepAlive=dict(SuccessfulExit=False))
            (plists / (job['Label'] + '.plist')).write_bytes(plistlib.dumps(job))
        else:
            job, = folder.glob('*.plist')
            shutil.copyfile(job, plists / job.name)
    kick = SERVICES / 'sm8750-airportd-kick'
    script = output / 'sm8750-airportd-kick'
    shutil.copyfile(kick / (script.name + '.sh'), script)
    script.chmod(0o755)
    job, = kick.glob('*.plist')
    shutil.copyfile(job, plists / job.name)


def install_entries(root):
    entries = [(root / 'usr/local/libexec' / name, 0o755) for name in (*BIN, 'sm8750-airportd-kick')]
    entries.extend((root / 'Library/Firmware/WCN7860' / f['name'], 0o644) for f in board()['CONFIG']['wifi']['firmware'])
    labels = ['org.erhai.wcn7860-firmware', *('org.erhai.' + name for name in (*BIN[1:], 'sm8750-airportd-kick'))]
    entries.extend((root / 'Library/LaunchDaemons' / (label + '.plist'), 0o644) for label in labels)
    return sorted(entries)


def trust(output, original):
    tc = runpy.run_path(str(PROJECT / 'tools/build-support/trustcache.py'))
    root = output / 'wifi/install/usr/local/libexec'
    hashes = sorted({tc['cdhash'](root / name) for name in BIN})
    if len(hashes) != len(BIN) or any(len(h) != 20 for h in hashes):
        raise ValueError('Missing or duplicate Wi-Fi executable CDHash')
    return tc['trust_bundle'](hashes, original, namespace='org.erhai.wifi')


def artifacts(output, inputs, build, model=None):
    """The Wi-Fi services, built once (the product cache keeps them), and MODEL's firmware beside them."""
    work = output / 'wifi'
    work.mkdir(exist_ok=True)
    root = work / 'install'
    stamp = work / '.artifacts-version'
    key = artifacts_version()
    services = lambda: all(p.is_file() for p, _ in install_entries(root) if 'Firmware' not in p.parts)
    if not (stamp.is_file() and stamp.read_text() == key and services()):
        pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
        cache_root = pc['resolve'](inputs)
        if pc['restore_tree'](cache_root, 'wifi-user', key, [('install', root)]) is None or not services():
            pc['evict'](cache_root, 'wifi-user', key)
            shutil.rmtree(root, ignore_errors=True)
            build['userland_compile'](output, inputs, 'wifi.py')
            pc['store_tree'](cache_root, 'wifi-user', key, [('install', root)])
        stamp.write_text(key)
    place_firmware(root, model)
    with tarfile.open(work / 'install.tar.tmp', 'w') as tar:
        for path, mode in install_entries(root):
            info = tar.gettarinfo(str(path), arcname=str(path.relative_to(root)))
            info.uid = info.gid = info.mtime = 0
            info.uname, info.gname = 'root', 'wheel'
            info.mode = mode
            with path.open('rb') as data:
                tar.addfile(info, data)
    (work / 'install.tar.tmp').replace(work / 'install.tar')
    return root


if __name__ == '__main__':
    compile_services()
