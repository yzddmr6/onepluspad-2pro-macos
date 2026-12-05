#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the OS/SystemOS root container, the packed APFS Data and the packed project image on Linux."""
import errno
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib

REPO = Path(__file__).resolve().parents[2]
IMAGE = REPO / 'image'
COMPONENTS = {'OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS', 'StaticTrustCache',
              'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache'}
TRUST_COMPONENTS = {'StaticTrustCache', 'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache'}


def _image_tools_digest(tools):
    state = hashlib.sha256()
    meta = {
        'apfsprogs': tools['apfsprogs']['commit'],
        'linux-apfs-rw': tools['linux-apfs-rw']['commit'],
        'guest': [tools['guest']['release'], *(deb['sha256'] for deb in tools['guest']['debs'])],
    }
    state.update(json.dumps(meta, sort_keys=True).encode())
    files = ['image/apfs_vm.py', 'image/packed_ramdisk.py']
    if sys.platform == 'darwin':
        files.extend(('image/apfs_macos.py', 'image/system-macos.toml'))
    files += ['image/' + p for name in ('apfsprogs', 'linux-apfs-rw') for p in tools[name].get('patches', [])]
    for rel in files:
        state.update(rel.encode() + b'\0' + (REPO / rel).read_bytes() + b'\0')
    return state.hexdigest()


def root_cache_key(root_identity, tools):
    state = hashlib.sha256(root_identity.encode() + b'\0' + _image_tools_digest(tools).encode() + b'\0')
    if sys.platform == 'darwin':
        state.update((IMAGE / 'assemble_root.py').read_bytes() + b'\0')
    state.update((IMAGE / 'build_volumes.py').read_bytes() + b'\0')
    state.update((REPO / 'tools/build-support/volumes.py').read_bytes())
    return state.hexdigest()


def data_cache_key(data_digest, size_mib, os_sha256, tools):
    board = tomllib.loads((REPO / 'boards/erhai/board.toml').read_text())
    meta = {
        'data_digest': data_digest,
        'size_mib': size_mib,
        'os_sha256': os_sha256,
        'keyboard_types': board['desktop']['keyboard_types'],
        'root_uuid': board['payload']['adt']['root_match_volume_uuid'],
        'systemos_uuid': board['adt']['chosen']['string']['owner-systemos-uuid'],
        'tools': _image_tools_digest(tools),
    }
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    state.update((IMAGE / 'bringup/offline-services.sh').read_bytes())
    return state.hexdigest()


def project_cache_key(project_digest, tools):
    meta = {'project_digest': project_digest, 'tools': _image_tools_digest(tools)}
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    state.update((IMAGE / 'build_volumes.py').read_bytes())
    return state.hexdigest()


def apple_trustcache_key(version, digests):
    state = hashlib.sha256('\0'.join([version, *sorted(digests)]).encode())
    state.update((IMAGE / 'apple_trust.py').read_bytes())
    return state.hexdigest()


def stage_encrypted(source, target, member):
    archive = source / member['file']
    saved = target / member['file']
    if archive.is_file() and not (saved.is_file() and not saved.is_symlink() and saved.samefile(archive)):
        with tempfile.TemporaryDirectory(dir=target) as temp:
            staged = Path(temp) / archive.name
            try:
                os.link(archive.resolve(), staged)
            except OSError as error:
                if error.errno not in (errno.EXDEV, errno.EPERM, errno.EACCES, errno.EOPNOTSUPP, errno.EMLINK):
                    raise
                shutil.copyfile(archive, staged)
            os.replace(staged, saved)
    key = Path('keys') / (member['file'] + '.fcs.pem')
    if (source / key).is_file():
        pem = (source / key).read_bytes()
        if hashlib.sha256(pem).hexdigest() != member['fcs_key_sha256']:
            raise ValueError(f'Wrong FCS key digest: {source / key}')
        (target / key.parent).mkdir(exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=target / key.parent, delete=False) as tmp:
            tmp.write(pem)
        os.replace(tmp.name, target / key)


def verify_apple_file(path, want, message):
    """Verify a pinned Apple input once per (dev, ino, size, mtime_ns) identity."""
    path = Path(path)
    stamp = path.with_name(path.name + '.verified')
    st = path.stat()
    seen = f'{st.st_dev} {st.st_ino} {st.st_size} {st.st_mtime_ns} {want}\n'
    if not stamp.is_file() or stamp.read_text() != seen:
        with path.open('rb') as stream:
            if hashlib.file_digest(stream, 'sha256').hexdigest() != want:
                raise ValueError(message)
        stamp.write_text(seen)


def prepare_guest(work, inputs, guest):
    base = work / 'tools'
    base.mkdir(exist_ok=True)
    root = base / ('guest-' + guest['release'])
    expected = hashlib.sha256(json.dumps([guest['release'], *(d['sha256'] for d in guest['debs'])]).encode()).hexdigest()
    stamp = root / '.debs.sha256'
    if root.is_dir() and stamp.is_file() and stamp.read_text() == expected:
        return root
    stage_file = runpy.run_path(str(REPO / 'tools/build'))['stage_file']
    with tempfile.TemporaryDirectory(dir=base) as temp:
        extracted = Path(temp) / 'root'
        for pin in guest['debs']:
            deb = Path(temp) / pin['filename']
            try:
                stage_file(pin, inputs, deb)
            except SystemExit:
                if (inputs / pin['filename']).is_file():
                    raise
                print(f"Trying Ubuntu's Launchpad copy of {pin['filename']}", file=sys.stderr)
                stage_file(dict(pin, url=pin['mirror']), inputs, deb)
            subprocess.run(['dpkg-deb', '-x', deb, extracted], check=True)
        (extracted / '.debs.sha256').write_text(expected)
        if root.exists():
            shutil.rmtree(root, ignore_errors=True)
        try:
            extracted.rename(root)
        except OSError as error:
            if error.errno not in (errno.EEXIST, errno.ENOTEMPTY) or not (root / '.debs.sha256').is_file():
                raise
    return root


def build(output, inputs, recipe, size, *, digests=None, root_identity=None):
    """size: the Data capacity in MiB, or a function of the assembled root.img that returns it."""
    source_lock = REPO / 'pins/apple.lock.toml'
    lock = tomllib.loads(source_lock.read_text())
    build_pin = tomllib.loads((REPO / 'pins/kernel-build.lock.toml').read_text())
    version = build_pin['desktop_collection']['build']
    work = output / 'volumes'
    work.mkdir(parents=True, exist_ok=True)
    cache = work / 'apple' / version
    cache.mkdir(parents=True, exist_ok=True)
    pc = runpy.run_path(str(REPO / 'tools/build-support/product_cache.py'))
    cache_root = pc['resolve'](inputs)
    members = {m['component']: m for m in lock['member']
               if m['source'] == version and m['component'] in COMPONENTS}
    apple_digests = [m.get('plain_sha256', m['sha256']) for m in members.values()]
    os_sha256 = members['OS'].get('plain_sha256', members['OS']['sha256'])
    images = {}
    fetch_lock = work / 'apple.lock.toml'

    def ensure_apple(needed):
        for comp in sorted(needed):
            if comp in images:
                continue
            m = members[comp]
            name = m.get('plain', m['file'])
            local = inputs / 'apple' / version / name
            if (cache / name).is_file():
                pass
            elif local.is_file():
                (cache / name).symlink_to(local.resolve())
            else:
                # fetch-inputs records verified digests. Keep that mutable state beside the output.
                if not fetch_lock.is_file():
                    shutil.copyfile(source_lock, fetch_lock)
                if m.get('plain'):
                    stage_encrypted(inputs / 'apple' / version, cache, m)
                subprocess.run([sys.executable, REPO / 'tools/fetch-inputs.py', 'fetch', '--lock', fetch_lock, '--cache', cache.parent,
                                '--source', version, '--only', m['file']], check=True)
            path = cache / name
            want = m.get('plain_sha256', m['sha256'])
            verify_apple_file(path, want, f'Wrong {name} digest; supply the pinned input at {local}')
            images[comp] = path

    env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
    tools = tomllib.loads((REPO / 'pins/image-tools.lock.toml').read_text())
    for name in ('apfsprogs', 'linux-apfs-rw'):
        pin = tools[name]
        archive = inputs / (name + '-' + pin['commit'][:8] + '.tar.gz')
        if archive.is_file():
            env[pin['archive_env']] = str(archive)

    def run_volume(volume, extra_args=()):
        if sys.platform != 'darwin':
            env['APFS_GUEST_ROOT'] = str(prepare_guest(work, inputs, tools['guest']))
        command = [sys.executable, IMAGE / 'build_volumes.py', volume, cache, work]
        if recipe:
            command += ['--recipe', recipe.resolve()]
        command += list(extra_args)
        subprocess.run(command, check=True, env=env)

    # 1. System root image (root.img + root.json)
    if not all((work / name).is_file() for name in ('root.img', 'root.json')):
        restored_root = False
        if root_identity:
            rkey = root_cache_key(root_identity, tools)
            if pc['restore_tree'](cache_root, 'root', rkey,
                                  [('root.img', work / 'root.img'), ('root.json', work / 'root.json')],
                                  hardlink_items=('root.img',), sparse_items=('root.img',), private=True) is not None:
                restored_root = True
        if not restored_root:
            ensure_apple({'OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS'})
            if not (work / 'systemos.img').is_file():
                run_volume('SystemOS')
            subprocess.run([sys.executable, IMAGE / 'assemble_root.py', images['OS'], work / 'systemos.img', work],
                           check=True, env=env)
            if root_identity:
                pc['store_tree'](cache_root, 'root', root_cache_key(root_identity, tools),
                                 [('root.img', work / 'root.img'), ('root.json', work / 'root.json')],
                                 hardlink_items=('root.img',), sparse_items=('root.img',), private=True)

    # 2. Data volume (data.img + scratch-data.img)
    mib = size(work / 'root.img') if callable(size) else size
    if (work / 'data.img').is_file() and (work / 'data.img').stat().st_size != mib << 20:
        for stale in ('data.img', 'scratch-data.img'):
            (work / stale).unlink(missing_ok=True)
    if not all((work / name).is_file() for name in ('data.img', 'scratch-data.img')):
        dkey = data_cache_key(digests['Data'], mib, os_sha256, tools) if digests and 'Data' in digests else None
        restored_data = (dkey is not None and pc['restore_tree'](
            cache_root, 'data', dkey,
            [('data.img', work / 'data.img'), ('scratch-data.img', work / 'scratch-data.img')],
            hardlink_items=('data.img', 'scratch-data.img'), sparse_items=('data.img',), private=True) is not None)
        if not restored_data:
            ensure_apple({'OS'})
            run_volume('Data', ['--size-mib', str(mib)])
            if dkey is not None:
                pc['store_tree'](
                    cache_root, 'data', dkey,
                    [('data.img', work / 'data.img'), ('scratch-data.img', work / 'scratch-data.img')],
                    hardlink_items=('data.img', 'scratch-data.img'), sparse_items=('data.img',), private=True)

    # 3. Project volume (project.img + scratch-project.img)
    if recipe and not all((work / name).is_file() for name in ('project.img', 'scratch-project.img')):
        pkey = project_cache_key(digests['Project'], tools) if digests and 'Project' in digests else None
        restored_project = (pkey is not None and pc['restore_tree'](
            cache_root, 'project', pkey,
            [('project.img', work / 'project.img'), ('scratch-project.img', work / 'scratch-project.img')],
            hardlink_items=('project.img', 'scratch-project.img'), sparse_items=('project.img',), private=True) is not None)
        if not restored_project:
            run_volume('Project')
            if pkey is not None:
                pc['store_tree'](
                    cache_root, 'project', pkey,
                    [('project.img', work / 'project.img'), ('scratch-project.img', work / 'scratch-project.img')],
                    hardlink_items=('project.img', 'scratch-project.img'), sparse_items=('project.img',), private=True)

    # The Apple trust cache is cut from the pinned members: a new pin or tool change makes it again.
    stamp = work / 'apple.trustcache.sha256'
    tkey = apple_trustcache_key(version, apple_digests)
    if not (work / 'apple.trustcache').is_file() or not stamp.is_file() or stamp.read_text().strip() != tkey:
        if pc['restore_tree'](cache_root, 'apple-trustcache', tkey,
                              [('apple.trustcache', work / 'apple.trustcache')], private=True) is not None:
            stamp.write_text(tkey + '\n')
        else:
            ensure_apple(TRUST_COMPONENTS)
            (work / 'apple.trustcache').unlink(missing_ok=True)
            subprocess.run([sys.executable, IMAGE / 'apple_trust.py', cache, work / 'apple.trustcache'],
                           check=True, env=env)
            stamp.write_text(tkey + '\n')
            pc['store_tree'](cache_root, 'apple-trustcache', tkey,
                             [('apple.trustcache', work / 'apple.trustcache')], private=True)
    print(f'{work / "root.img"}\n{work / "scratch-data.img"}\n{work / "apple.trustcache"}')
    if (work / 'scratch-project.img').is_file():
        print(work / 'scratch-project.img')
