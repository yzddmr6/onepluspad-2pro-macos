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
import struct
import subprocess
import sys
import tarfile
import tempfile
import tomllib

PROJECT = Path(__file__).resolve().parents[2]
LOCK = tomllib.loads((PROJECT / 'pins/wifi.lock.toml').read_text())
SERVICES = PROJECT / 'userland/wifi-services'
BIN = ('wcn7860-firmware', 'piano-wifi-controls', 'piano-wifi-supplicant', 'piano-wifi-join')
KEXT = PROJECT / 'drivers/soc/wifi'


def source(output, inputs, checkout):
    tree = output / 'wifi-upstream'
    checkout('wifi', LOCK['source'], inputs, tree)
    return tree


def stage(output, tree):
    work = output / 'wifi'
    work.mkdir(exist_ok=True)
    destination = work / 'user-source'
    patches = [SERVICES / 'erhai-interface.patch']
    shared_header = KEXT / 'PianoWifi/PianoWifiNet.h'
    version = LOCK['source']['commit'] + ''.join(hashlib.sha256(p.read_bytes()).hexdigest()
                                                for p in (*patches, shared_header))
    stamp = destination / '.source-version'
    if stamp.is_file() and stamp.read_text() == version:
        return destination
    paths = ['package/PianoWifi', 'package/include', *('tooling/native/' + n for n in BIN[1:]),
             'tooling/userland/piano-airportd-kick']
    with tempfile.TemporaryDirectory(dir=work) as temp:
        root = Path(temp) / 'source'
        root.mkdir()
        with subprocess.Popen(['git', '-C', tree, 'archive', LOCK['source']['commit'], *paths],
                              stdout=subprocess.PIPE) as git:
            subprocess.run(['tar', '-xf', '-', '-C', root], stdin=git.stdout, check=True)
            if git.wait():
                raise RuntimeError('Exporting the pinned Wi-Fi source failed')
        for patch in patches:
            subprocess.run(['patch', '--batch', '--fuzz=0', '-p1', '-i', patch], cwd=root, check=True)
        shutil.copyfile(shared_header, root / 'package/PianoWifi/PianoWifiNet.h')
        (root / '.source-version').write_text(version)
        if destination.exists():
            shutil.rmtree(destination)
        root.rename(destination)
    return destination


def board():
    return tomllib.loads((PROJECT / 'boards/erhai/board.toml').read_text())['wifi']


def kext_version():
    digest = hashlib.sha256()
    digest.update(runpy.run_path(str(PROJECT / 'tools/build-support/audio.py'))['compiler_inputs']('wifi'))
    digest.update(artifacts_version().encode())
    shared = PROJECT / 'drivers/soc/power/include'
    for path in [PROJECT / 'tools/build-support/wifi-kexts.py',
                 *sorted(p for p in KEXT.rglob('*') if p.is_file() and 'tests' not in p.relative_to(KEXT).parts),
                 *sorted(p for p in shared.rglob('*') if p.is_file() and 'tests' not in p.relative_to(shared).parts)]:
        digest.update(path.relative_to(PROJECT).as_posix().encode() + b'\0' + path.read_bytes() + b'\0')
    digest.update(json.dumps(board(), sort_keys=True).encode())
    return digest.hexdigest()


def artifacts_version():
    """Content key covering every input to the WCN7860 userland services and firmware overlay."""
    pin = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
    fw_spec = board()['firmware']
    meta = {'container': pin['container'], 'mac_sdk': pin['mac_sdk'], 'firmware': fw_spec}
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    paths = [
        PROJECT / 'pins/wifi.lock.toml',
        PROJECT / 'tools/build-support/wifi.py',
        KEXT / 'PianoWifi/PianoWifiNet.h',
        *sorted(p for p in SERVICES.rglob('*') if p.is_file() and p.suffix != '.license'),
        *(PROJECT / 'firmware/vendor/erhai/WCN7860' / f['name'] for f in fw_spec),
    ]
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    pc['hash_paths'](state, PROJECT, paths)
    return state.hexdigest()


def compile_services():
    work = Path('/build/wifi')
    src = work / 'user-source/tooling'
    root = work / 'install'
    output = root / 'usr/local/libexec'
    plists = root / 'Library/LaunchDaemons'
    plists.mkdir(parents=True, exist_ok=True)
    output.mkdir(parents=True, exist_ok=True)
    (work / 'WifiFiles.inc').write_text(''.join(f'{{"{f["name"]}", {f["size"]}}},\n' for f in board()['firmware']))
    sdk = Path('/sdk')
    cc = '/usr/lib/llvm-21/bin/clang'
    frameworks = {'wcn7860-firmware': ['CoreFoundation', 'IOKit'],
                  'piano-wifi-supplicant': [], 'piano-wifi-controls': ['CoreFoundation', 'SystemConfiguration', 'IOKit'],
                  'piano-wifi-join': ['Foundation', 'CoreWLAN', 'Security', 'CoreLocation', 'IOKit', 'CoreFoundation']}
    for name in BIN:
        folder = src / 'native' / name
        objc = name == 'piano-wifi-join'
        code = SERVICES / 'firmware.c' if name == BIN[0] else folder / (name + ('.m' if objc else '.c'))
        flags = ['-fobjc-arc'] if objc else []
        obj = work / (name + '.o')
        subprocess.run(['/usr/bin/ccache', cc, '-target', 'arm64-apple-macos14.0', '-isysroot', sdk, '-O2',
                        '-Wall', '-Wextra', '-I', SERVICES, '-I', work, *flags, '-c', code, '-o', obj], check=True)
        subprocess.run([cc, '-target', 'arm64-apple-macos14.0', '-isysroot', sdk, '-fuse-ld=lld',
                        '-Wl,-adhoc_codesign', obj, *(v for f in frameworks[name] for v in ('-framework', f)),
                        '-o', output / name], check=True)
        if name == BIN[0]:
            job = dict(Label='org.erhai.wcn7860-firmware', ProgramArguments=['/usr/local/libexec/' + name],
                       RunAtLoad=True, KeepAlive=dict(SuccessfulExit=False))
            (plists / (job['Label'] + '.plist')).write_bytes(plistlib.dumps(job))
        else:
            job, = folder.glob('*.plist')
            shutil.copyfile(job, plists / job.name)
    kick = src / 'userland/piano-airportd-kick'
    script = output / 'piano-airportd-kick'
    shutil.copyfile(kick / (script.name + '.sh'), script)
    script.chmod(0o755)
    job, = kick.glob('*.plist')
    shutil.copyfile(job, plists / job.name)


def install_entries(root):
    entries = [(root / 'usr/local/libexec' / name, 0o755) for name in (*BIN, 'piano-airportd-kick')]
    entries.extend((root / 'Library/Firmware/WCN7860' / f['name'], 0o644) for f in board()['firmware'])
    labels = ['org.erhai.wcn7860-firmware', *('com.unixnu.' + name for name in (*BIN[1:], 'piano-airportd-kick'))]
    entries.extend((root / 'Library/LaunchDaemons' / (label + '.plist'), 0o644) for label in labels)
    return sorted(entries)


def trust(output, original):
    sys.path[:0] = [str(output / 'wifi-upstream/tooling/k27'), str(PROJECT / 'image')]
    os.environ['PIANO_K27_TREE'] = str(output)
    stage = runpy.run_path(str(output / 'wifi-upstream/tooling/k27/stage-soft-metal.py'))
    root = output / 'wifi/install/usr/local/libexec'
    hashes = [stage['cdhash'](root / name) for name in BIN]
    if not all(hashes) or len(set(hashes)) != len(BIN):
        raise ValueError('Missing or duplicate Wi-Fi executable CDHash')
    def modules(data):
        count, = struct.unpack_from('<I', data)
        offsets = struct.unpack_from(f'<{count}I', data, 4)
        return [data[a:b] for a, b in zip(offsets, (*offsets[1:], len(data)))]
    result = stage['trust_bundle'](hashes, original)
    return original if modules(result)[0] in modules(original) else result


def artifacts(output, inputs, build):
    work = output / 'wifi'
    work.mkdir(exist_ok=True)
    root = work / 'install'
    stamp = work / '.artifacts-version'
    key = artifacts_version()
    if (stamp.is_file() and stamp.read_text() == key and (work / 'install.tar').is_file()
            and all(p.is_file() for p, _ in install_entries(root))):
        return root
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    cache_root = pc['resolve'](inputs)
    if pc['restore_tree'](cache_root, 'wifi-user', key,
                          [('install', root), ('install.tar', work / 'install.tar')]) is not None:
        if all(p.is_file() for p, _ in install_entries(root)):
            stamp.write_text(key)
            return root
        pc['evict'](cache_root, 'wifi-user', key)
    shutil.rmtree(root, ignore_errors=True)
    tree = source(output, inputs, build['checkout'])
    stage(output, tree)
    sdk_pin = build['PIN']['mac_sdk']
    sdk = (inputs / sdk_pin['directory']).resolve()
    if not sdk.is_dir() or build['digest'](sdk / 'SDKSettings.json') != sdk_pin['settings_sha256']:
        raise ValueError(f'Supply the pinned macOS SDK at {sdk}')
    image = build['container_image'](inputs, work)
    jobs = build['build_jobs']()
    subprocess.run(['docker', 'run', '--rm', '--platform', 'linux/amd64', '--network=none',
                    '--memory', '14g', '--memory-swap', '20g', '--cpus', jobs, '--user', f'{os.getuid()}:{os.getgid()}',
                    '-v', f'{output}:/build', '-v', f'{PROJECT}:/project:ro', '-v', f'{sdk}:/sdk:ro',
                    *build['compile_cache_args'](inputs),
                    '-e', 'PYTHONDONTWRITEBYTECODE=1', '-e', f'JOBS={jobs}', image,
                    'python3', '/project/tools/build-support/wifi.py'], check=True)
    fw = root / 'Library/Firmware/WCN7860'
    fw.mkdir(parents=True, exist_ok=True)
    for f in board()['firmware']:
        src = PROJECT / 'firmware/vendor/erhai/WCN7860' / f['name']
        data = src.read_bytes()
        if len(data) != f['size'] or hashlib.sha256(data).hexdigest() != f['sha256']:
            raise ValueError(f'Bundled Wi-Fi firmware differs from the board manifest: {src}')
        (fw / f['name']).write_bytes(data)
    with tarfile.open(work / 'install.tar.tmp', 'w') as tar:
        for path, mode in install_entries(root):
            info = tar.gettarinfo(str(path), arcname=str(path.relative_to(root)))
            info.uid = info.gid = info.mtime = 0
            info.uname, info.gname = 'root', 'wheel'
            info.mode = mode
            with path.open('rb') as data:
                tar.addfile(info, data)
    (work / 'install.tar.tmp').replace(work / 'install.tar')
    stamp.write_text(key)
    pc['store_tree'](cache_root, 'wifi-user', key, [('install', root), ('install.tar', work / 'install.tar')])
    return root


if __name__ == '__main__':
    compile_services()
