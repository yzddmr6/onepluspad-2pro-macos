#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests for the shared product cache, scoped board keys, userland stamps and root.sparse reuse."""
import fcntl
import hashlib
import io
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
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
sys.path.insert(0, str(REPO / 'tools/build-support'))
sys.path.insert(0, str(REPO / 'image'))
import product_cache
import root_inputs
import sparse


def cloned_repo(base, copy_dirs):
    """Create a lightweight repository copy where only copy_dirs are real copies and siblings are symlinks."""
    dest = Path(base) / 'repo'
    dest.mkdir()
    copy_set = set(copy_dirs)
    for entry in REPO.iterdir():
        if entry.name == '.git':
            continue
        target = dest / entry.name
        if entry.name in copy_set:
            if entry.is_dir():
                shutil.copytree(entry, target, ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
            else:
                shutil.copyfile(entry, target)
        else:
            target.symlink_to(entry, target_is_directory=entry.is_dir())
    return dest


class ProductCacheTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_resolve_is_always_inputs_products(self):
        inputs = self.root / 'inputs'
        inputs.mkdir()
        self.assertEqual(product_cache.resolve(inputs), (inputs / 'products').resolve())

    def test_store_restore_isolation_hardlinks_and_corruption_eviction(self):
        cache = self.root / 'cache'
        src = self.root / 'src'
        (src / 'tree/sub').mkdir(parents=True)
        (src / 'tree/sub/tool').write_bytes(b'binary')
        (src / 'tree/sub/tool').chmod(0o755)
        (src / 'tree/link').symlink_to('sub/tool')
        (src / 'tree/dirlink').symlink_to('sub')
        (src / 'tree/dangling').symlink_to('does/not/exist')
        big = src / 'big.img'
        with big.open('wb') as stream:
            stream.write(b'head')
            stream.seek(8 * 1024 * 1024)
            stream.write(b'tail')
        items = [('tree', src / 'tree'), ('big.img', big)]
        key = 'a' * 64
        self.assertTrue(product_cache.store_tree(
            cache, 'sample', key, items, metadata={'tag': 1},
            hardlink_items=('big.img',), sparse_items=('big.img',), private=True,
        ))
        # Second store for the same key is a no-op.
        self.assertTrue(product_cache.store_tree(
            cache, 'sample', key, items, metadata={'tag': 2}, hardlink_items=('big.img',), private=True,
        ))
        # Hardlinked cached artifact is read-only.
        self.assertEqual(big.stat().st_mode & 0o777, 0o400)
        with self.assertRaises(PermissionError):
            big.open('r+b')

        dst = self.root / 'dst'
        meta = product_cache.restore_tree(
            cache, 'sample', key, [('tree', dst / 'tree'), ('big.img', dst / 'big.img')],
            hardlink_items=('big.img',), sparse_items=('big.img',), private=True,
        )
        self.assertEqual(meta, {'tag': 1})
        self.assertEqual((dst / 'big.img').stat().st_ino, big.stat().st_ino)
        self.assertEqual(os.readlink(dst / 'tree/link'), 'sub/tool')
        self.assertEqual(os.readlink(dst / 'tree/dirlink'), 'sub')
        self.assertEqual(os.readlink(dst / 'tree/dangling'), 'does/not/exist')
        self.assertTrue((dst / 'tree/sub/tool').stat().st_mode & 0o100)
        # Copied files are independent and writable: mutating the restored copy must not affect the cache.
        self.assertNotEqual((dst / 'tree/sub/tool').stat().st_ino, (cache / 'sample' / key / 'tree/sub/tool').stat().st_ino)
        (dst / 'tree/sub/tool').write_bytes(b'mutated')
        self.assertEqual((cache / 'sample' / key / 'tree/sub/tool').read_bytes(), b'binary')

        # Corrupt entry (missing payload file with .complete still present): restore misses AND deletes it,
        # allowing a subsequent store_tree to republish cleanly instead of staying a miss forever.
        entry = cache / 'sample' / key
        (entry / 'tree/sub/tool').unlink()
        self.assertIsNone(product_cache.restore_tree(cache, 'sample', key, [('tree', dst / 't2'), ('big.img', dst / 'b2')]))
        self.assertFalse(entry.exists())
        self.assertTrue(product_cache.store_tree(cache, 'sample', key, items, metadata={'tag': 3}, private=True))
        self.assertEqual(product_cache.restore_tree(cache, 'sample', key, [('big.img', dst / 'b3')], private=True), {'tag': 3})

        # Existing entry without .complete must not make a later store_tree raise; it is replaced cleanly.
        (entry / '.complete').unlink()
        self.assertTrue(product_cache.store_tree(cache, 'sample', key, items, metadata={'tag': 4}, private=True))
        self.assertEqual(product_cache.restore_tree(cache, 'sample', key, [('big.img', dst / 'b4')], private=True), {'tag': 4})

    def test_store_tree_is_best_effort_on_oserror(self):
        cache = self.root / 'ro-cache'
        cache.mkdir()
        src = self.root / 'file.bin'
        src.write_bytes(b'payload')
        key = 'b' * 64
        # Unwritable cache root: returns False, does not raise.
        cache.chmod(0o500)
        self.addCleanup(lambda: cache.chmod(0o700))
        self.assertFalse(product_cache.store_tree(cache, 'sample', key, [('file.bin', src)]))
        # Simulated ENOSPC during copy: returns False and leaves no .tmp-* behind.
        cache.chmod(0o700)
        with patch.object(product_cache.shutil, 'copyfile', side_effect=OSError(28, 'No space left on device')):
            self.assertFalse(product_cache.store_tree(cache, 'sample', key, [('file.bin', src)]))
        self.assertFalse(list((cache / 'sample').glob('.tmp-*')))

    def test_prune_keeps_newest_two_per_category_and_cleans_stale_tmp(self):
        cache = self.root / 'cache'
        src = self.root / 'item.bin'
        src.write_bytes(b'x')

        def put(cat, k, mtime):
            self.assertTrue(product_cache.store_tree(cache, cat, k, [('item.bin', src)]))
            os.utime(cache / cat / k / '.complete', (mtime, mtime))

        k1, k2, k3 = '1' * 64, '2' * 64, '3' * 64
        # Flat category: k1 oldest, k2 middle, k3 newest -> touching k1 via restore_tree makes k1 newest!
        put('root', k1, 1000)
        put('root', k2, 2000)
        put('root', k3, 3000)
        self.assertIsNotNone(product_cache.restore_tree(cache, 'root', k1, [('item.bin', self.root / 'hit.bin')]))
        # Nested categories under drivers/ must be pruned per leaf category, never deleting sibling driver categories.
        put('drivers/gpu', k1, 1000)
        put('drivers/gpu', k2, 2000)
        put('drivers/gpu', k3, 3000)
        put('drivers/thermal', k1, 1000)
        put('drivers/thermal', k2, 2000)
        put('drivers/thermal', k3, 3000)
        # Incomplete entry (no .complete) and dead .tmp-* dir should be removed; flock-held .tmp-* must survive.
        incomplete = cache / 'root' / ('4' * 64)
        incomplete.mkdir(parents=True)
        dead_tmp = cache / 'root' / '.tmp-dead-1234'
        dead_tmp.mkdir(parents=True)
        live_tmp = cache / 'root' / '.tmp-live-5678'
        live_tmp.mkdir(parents=True)
        fd = os.open(live_tmp, os.O_RDONLY)
        self.addCleanup(os.close, fd)
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)

        product_cache.prune(cache, keep=2)

        # In root: k1 (touched by hit) and k3 (newest) survive; k2, incomplete, and dead_tmp are gone; live_tmp stays.
        self.assertTrue((cache / 'root' / k1).is_dir())
        self.assertTrue((cache / 'root' / k3).is_dir())
        self.assertFalse((cache / 'root' / k2).exists())
        self.assertFalse(incomplete.exists())
        self.assertFalse(dead_tmp.exists())
        self.assertTrue(live_tmp.is_dir())
        # Both nested driver categories kept their own 2 newest entries.
        self.assertEqual(sorted(p.name for p in (cache / 'drivers/gpu').iterdir()), [k2, k3])
        self.assertEqual(sorted(p.name for p in (cache / 'drivers/thermal').iterdir()), [k2, k3])


class RootSparseReuseTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.pack = runpy.run_path(str(REPO / 'tools/installer-pack'))

    def test_single_pass_sparse_digest_matches_file_digest(self):
        raw = self.root / 'root.img'
        with raw.open('wb') as stream:
            stream.write(b'\xaa' * 4096 + bytes(4 * 1024 * 1024 - 4096))  # non-zero 4 MiB chunk
            stream.write(bytes(4 * 1024 * 1024))                         # all-zero 4 MiB FILL chunk
            stream.write(b'\x55' * 8192)                                 # partial tail chunk
        out1 = self.root / 'a.sparse'
        out2 = self.root / 'b.sparse'
        root_sha_1 = sparse.encode(raw, out1)
        root_sha_2, sparse_sha_2 = sparse.encode(raw, out2, return_sparse_sha256=True)
        self.assertEqual(root_sha_1, root_sha_2)
        self.assertEqual(out1.read_bytes(), out2.read_bytes())
        self.assertEqual(sparse_sha_2, hashlib.sha256(out2.read_bytes()).hexdigest())
        self.assertEqual(sparse.logical_size(out2), raw.stat().st_size)

    def test_root_sparse_reused_by_content_verifies_digest_and_evicts_corrupt(self):
        cache = self.root / 'products'
        vol = self.root / 'volumes'
        vol.mkdir()
        raw = vol / 'root.img'
        raw.write_bytes(b'\x11' * 4096 + bytes(4096))
        root_sha = hashlib.sha256(raw.read_bytes()).hexdigest()
        stamp = vol / 'root-inputs.json'
        stamp.write_text(json.dumps({'root_inputs_sha256': '1' * 64, 'root_sha256': root_sha}) + '\n')

        first = self.root / 'bundle1/root.sparse'
        first.parent.mkdir()
        self.assertIsNone(self.pack['reuse_root_sparse'](cache, raw, stamp, first))
        enc_root_sha, enc_sparse_sha = sparse.encode(raw, first, return_sparse_sha256=True)
        self.assertEqual(enc_root_sha, root_sha)
        self.pack['store_root_sparse'](cache, raw, first, enc_root_sha, enc_sparse_sha)
        # No .verified sidecar is written beside root.img.
        self.assertFalse(raw.with_name('root.img.verified').exists())

        second = self.root / 'bundle2/root.sparse'
        second.parent.mkdir()
        reused = self.pack['reuse_root_sparse'](cache, raw, stamp, second)
        self.assertEqual(reused, (root_sha, enc_sparse_sha))
        self.assertEqual(second.stat().st_ino, first.stat().st_ino)
        self.assertEqual(hashlib.sha256(second.read_bytes()).hexdigest(), enc_sparse_sha)

        # Replacing root.img content is ALWAYS caught even if root-inputs.json still claims the old digest.
        raw.write_bytes(b'\x22' * 4096 + bytes(4096))
        new_sha = hashlib.sha256(raw.read_bytes()).hexdigest()
        third = self.root / 'bundle3/root.sparse'
        third.parent.mkdir()
        self.assertIsNone(self.pack['reuse_root_sparse'](cache, raw, stamp, third))
        # Updated root-inputs.json for new content -> miss (new content key not cached yet).
        stamp.write_text(json.dumps({'root_inputs_sha256': '2' * 64, 'root_sha256': new_sha}) + '\n')
        self.assertIsNone(self.pack['reuse_root_sparse'](cache, raw, stamp, third))


class ScopedKeysAndInputVerificationTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_linker_changes_invalidate_local_and_shared_graphics(self):
        repo = cloned_repo(self.root, ['tools'])
        build = runpy.run_path(str(repo / 'tools/build'))
        ld = self.root / 'toolchain/bin/ld-classic'
        ld.parent.mkdir(parents=True)
        ld.write_bytes(b'linker one')
        out = self.root / 'out'
        out.mkdir()
        artifact = out / 'linked'
        artifact.write_bytes(b'linked')
        items = [('linked', artifact)]
        cache = self.root / 'cache'
        with patch.object(sys, 'platform', 'linux'):
            linux = build['graphics_versions']()
        with patch.object(sys, 'platform', 'darwin'), \
             patch.object(subprocess, 'run', return_value=subprocess.CompletedProcess([], 0, str(ld))), \
             patch.object(subprocess, 'check_output', return_value=b'CLT'):
            initial = build['graphics_versions']()
            ld.write_bytes(b'linker two')
            upgraded = build['graphics_versions']()
            bridge = repo / 'tools/build-support/darling_macos.py'
            bridge.write_text(bridge.read_text() + '\n')
            changed = build['graphics_versions']()
            for name in ('turnip', 'graphics'):
                self.assertEqual(len({keys[name] for keys in (linux, initial, upgraded, changed)}), 4)
                stamp = out / f'{name}.inputs.sha256'
                for stale in (linux[name], initial[name], upgraded[name]):
                    stamp.write_text(stale)
                    product_cache.store_tree(cache, name, stale, items)
                    self.assertFalse(build['graphics_current'](out, name))
                    self.assertIsNone(product_cache.restore_tree(cache, name, changed[name], items))

    def test_docker_vm_limits_requested_jobs(self):
        build = runpy.run_path(str(REPO / 'tools/build'))
        with patch.object(sys, 'platform', 'darwin'), patch.dict(os.environ, ERHAI_BUILD_JOBS='16'), \
             patch.object(subprocess, 'check_output', return_value='8'):
            self.assertEqual(build['build_jobs'](), '8')
            self.assertEqual(build['build_jobs'](16), '8')
            self.assertEqual(build['build_jobs'](4), '4')

    def test_board_toml_scoping_for_turnip_torch_dp_camera_touch(self):
        repo = cloned_repo(self.root, ['boards', 'image', 'tools'])
        board_path = repo / 'boards/erhai/board.toml'
        original = board_path.read_text()
        build_mod = runpy.run_path(str(repo / 'tools/build'))

        def snap():
            return {
                'turnip': build_mod['graphics_versions']()['turnip'],
                'metal': build_mod['graphics_versions']()['metal'],
                'graphics': build_mod['graphics_versions']()['graphics'],
                'torch': build_mod['extra_version']('torch'),
                'dp': build_mod['extra_version']('dp'),
                'camera': build_mod['extra_version']('camera'),
                'thermal': build_mod['thermal_version'](),
                'backlight': build_mod['backlight_version'](),
                'touch': build_mod['touch_version'](),
            }

        base = snap()

        # 1. Changing [thermal] affects only thermal, not turnip/torch/dp/camera/touch.
        board_path.write_text(original.replace('settle_us = 200', 'settle_us = 250'))
        s = snap()
        self.assertNotEqual(s['thermal'], base['thermal'])
        for k in ('turnip', 'metal', 'graphics', 'torch', 'dp', 'camera', 'backlight', 'touch'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [thermal] edit')

        # 2. Changing [display.backlight] affects backlight, NOT turnip or touch.
        board_path.write_text(original.replace('default_level = 913', 'default_level = 900'))
        s = snap()
        self.assertNotEqual(s['backlight'], base['backlight'])
        for k in ('turnip', 'metal', 'graphics', 'torch', 'dp', 'camera', 'touch'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [display.backlight] edit')

        # 3. Changing [display.panel] active affects turnip, graphics and touch, not metal/torch/dp/camera.
        board_path.write_text(original.replace('active = [3392, 2400]', 'active = [3200, 2000]'))
        s = snap()
        self.assertNotEqual(s['turnip'], base['turnip'])
        self.assertNotEqual(s['graphics'], base['graphics'])
        self.assertNotEqual(s['touch'], base['touch'])
        for k in ('metal', 'torch', 'dp', 'camera'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [display.panel] active edit')

        # 4. Changing [camera] affects camera only, not turnip/torch/dp/touch.
        board_path.write_text(original.replace('rear_link_hz = 600000000', 'rear_link_hz = 500000000'))
        s = snap()
        self.assertNotEqual(s['camera'], base['camera'])
        for k in ('turnip', 'metal', 'graphics', 'torch', 'dp', 'thermal', 'touch'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [camera] edit')

        # 5. Changing [desktop] keyboard types rebuilds the Data seed, which carries them.
        desktop_mod = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        profile = self.root / 'profile.toml'
        profile.write_text('[settings]\nuser = "erhai"\n')
        board_path.write_text(original)
        base_data = desktop_mod['_recipe_volume_digests'](profile)['Data']
        board_path.write_text(original.replace('"14441-8921-0" = 40', '"14441-8921-0" = 41'))
        self.assertNotEqual(desktop_mod['_recipe_volume_digests'](profile)['Data'], base_data)

        # 6. Changing [display.hidpi] affects backlight and the project image's display override, not the Data seed.
        desktop_mod = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        profile = self.root / 'profile.toml'

        def recipe_digests():
            source, path = desktop_mod['display_override'](self.root)
            profile.write_text('[settings]\nuser = "erhai"\n\n[[file]]\n'
                               f'source = {json.dumps(str(source))}\npath = {json.dumps(path)}\nvolume = "Project"\n')
            return desktop_mod['_recipe_volume_digests'](profile)

        board_path.write_text(original)
        base_digests = recipe_digests()
        modes = plistlib.loads((self.root / 'display-override.plist').read_bytes())['scale-resolutions']
        self.assertEqual([struct.unpack('>II', m) for m in modes],
                         [(4522, 3200), (3876, 2742), (3392, 2400), (3016, 2134), (2714, 1920)])
        board_path.write_text(original.replace('scales_percent = [150, 175, 200, 225, 250]',
                                               'scales_percent = [150, 200, 250]'))
        s = snap()
        digests = recipe_digests()
        self.assertNotEqual(s['backlight'], base['backlight'])
        self.assertNotEqual(digests['Project'], base_digests['Project'])
        self.assertEqual(digests['Data'], base_digests['Data'])
        for k in ('turnip', 'metal', 'graphics', 'torch', 'dp', 'camera', 'thermal', 'touch'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [display.hidpi] edit')

    def test_root_cache_key_hashes_whole_build_volumes_without_changing_root_identity(self):
        repo = cloned_repo(self.root, ['image', 'tools', 'pins'])
        vol_mod = runpy.run_path(str(repo / 'tools/build-support/volumes.py'))
        tools = tomllib.loads((repo / 'pins/image-tools.lock.toml').read_text())
        with patch.object(root_inputs, 'REPO', repo):
            id0 = root_inputs.identity('s' * 64)
            key0 = vol_mod['root_cache_key'](id0, tools)
            bv = repo / 'image/build_volumes.py'
            bv.write_text(bv.read_text().replace('default_mib = 16384', 'default_mib = 17408'))
            id1 = root_inputs.identity('s' * 64)
            key1 = vol_mod['root_cache_key'](id1, tools)
        # root_identity stays untouched (upgrade compatibility), while root_cache_key changes!
        self.assertEqual(id0, id1)
        self.assertNotEqual(key0, key1)

    def test_native_data_helper_does_not_change_root_inputs(self):
        repo = cloned_repo(self.root, ['image', 'tools'])
        desktop = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        profile = self.root / 'profile.toml'
        profile.write_text('')
        with patch.object(root_inputs, 'REPO', repo), patch.object(sys, 'platform', 'darwin'):
            before = desktop['_recipe_volume_digests'](profile)
            identity = root_inputs.identity(before['SystemOS'])
            helper = repo / 'image/apfs_macos.py'
            helper.write_text(helper.read_text().replace("localized = 'English.lproj'", "localized = 'French.lproj'"))
            after = desktop['_recipe_volume_digests'](profile)
            self.assertNotEqual(before['Data'], after['Data'])
            self.assertEqual(identity, root_inputs.identity(after['SystemOS']))
            # Documentation and the inactive Linux recipe have no effect on the native layout.
            root_key = runpy.run_path(str(repo / 'tools/build-support/volumes.py'))['root_cache_key']
            tools = tomllib.loads((repo / 'pins/image-tools.lock.toml').read_text())
            cache_before = root_key(identity, tools)
            original = helper.read_text()
            self.assertIn('"""Copy file contents and metadata', original)
            helper.write_text(original.replace('"""Copy file contents and metadata', '"""Copy archive members'))
            self.assertEqual(identity, root_inputs.identity(after['SystemOS']))
            self.assertNotEqual(cache_before, root_key(identity, tools))
            script = repo / 'image/system-template.sh'
            script.write_text(script.read_text() + '# another Linux recipe comment\n')
            self.assertEqual(identity, root_inputs.identity(after['SystemOS']))
            recipe = repo / 'image/system-macos.toml'
            original = recipe.read_text()
            for old, new in [('nobrowse,owners', 'nobrowse,noowners'), ('.Trashes', '.Changed'),
                             ('"--xattrs"', '"--no-xattrs"'), ('"-p", ', ''),
                             ('0x00188081', '0x00008000'), ('sbin/mount.real', 'sbin/mount.saved')]:
                with self.subTest(old=old):
                    recipe.write_text(original.replace(old, new))
                    self.assertNotEqual(identity, root_inputs.identity(after['SystemOS']))

    def test_kernel_toolchain_change_disallows_incremental_build(self):
        repo = cloned_repo(self.root, ['tools', 'pins', 'kernel'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        out = self.root / 'out'
        builder = out / 'builder'
        (builder / 'toolchains/linux').mkdir(parents=True)
        (builder / 'out/k27/xnu/.git').mkdir(parents=True)
        mach = builder / 'out/x12377/build/xnu/native-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf'
        mach.parent.mkdir(parents=True)
        mach.write_bytes(b'mach')
        # Without toolchain stamp -> not eligible for incremental build.
        self.assertFalse(build_mod['has_local_kernel_tree'](out))
        tc_stamp = builder / 'out/k27/kernel.toolchain.sha256'
        tc_stamp.write_text(build_mod['kernel_toolchain_version']())
        self.assertTrue(build_mod['has_local_kernel_tree'](out))
        # Bumping [kdk] changes kernel_toolchain_version() -> forces fresh build instead of incremental.
        build_mod['PIN']['kdk']['sha256'] = '0' * 64
        self.assertFalse(build_mod['has_local_kernel_tree'](out))

    def test_ensure_mac_sdk_and_rcodesign_restage_on_pin_change(self):
        build_mod = runpy.run_path(str(REPO / 'tools/build'))
        inputs = self.root / 'inputs'
        out = self.root / 'out'
        inputs.mkdir()
        out.mkdir()

        # 1. ensure_mac_sdk restages when settings_sha256 changes even if directory name stays the same.
        sdk_in = inputs / 'MacOSX26.1.sdk'
        sdk_in.mkdir()
        (sdk_in / 'SDKSettings.json').write_bytes(b'v1')
        (sdk_in / 'marker.txt').write_text('v1')
        build_mod['PIN']['mac_sdk'] = {
            'directory': 'MacOSX26.1.sdk',
            'settings_sha256': hashlib.sha256(b'v1').hexdigest(),
        }
        staged_sdk = build_mod['ensure_mac_sdk'](out, inputs)
        self.assertEqual((staged_sdk / 'marker.txt').read_text(), 'v1')
        # Now update SDK in inputs and bump pin: ensure_mac_sdk must replace the staged SDK.
        (sdk_in / 'SDKSettings.json').write_bytes(b'v2')
        (sdk_in / 'marker.txt').write_text('v2')
        build_mod['PIN']['mac_sdk']['settings_sha256'] = hashlib.sha256(b'v2').hexdigest()
        staged_sdk2 = build_mod['ensure_mac_sdk'](out, inputs)
        self.assertEqual((staged_sdk2 / 'marker.txt').read_text(), 'v2')

        # 2. ensure_rcodesign restages when signer pin sha256 changes.
        def make_tar(filename, body):
            path = inputs / filename
            with tarfile.open(path, 'w:gz') as tar:
                info = tarfile.TarInfo('apple-codesign/rcodesign')
                info.size = len(body)
                info.mode = 0o755
                tar.addfile(info, io.BytesIO(body))
            return hashlib.sha256(path.read_bytes()).hexdigest()

        sha1 = make_tar('signer-v1.tar.gz', b'rcodesign-v1')
        build_mod['PIN']['signer'] = {'filename': 'signer-v1.tar.gz', 'sha256': sha1, 'url': 'file:///unused'}
        tool = build_mod['ensure_rcodesign'](out, inputs)
        self.assertEqual(tool.read_bytes(), b'rcodesign-v1')

        sha2 = make_tar('signer-v2.tar.gz', b'rcodesign-v2')
        build_mod['PIN']['signer'] = {'filename': 'signer-v2.tar.gz', 'sha256': sha2, 'url': 'file:///unused'}
        tool2 = build_mod['ensure_rcodesign'](out, inputs)
        self.assertEqual(tool2.read_bytes(), b'rcodesign-v2')

    def test_ensure_native_checkout_checks_head_when_git_exists(self):
        build_mod = runpy.run_path(str(REPO / 'tools/build'))
        out = self.root / 'out'
        native = out / 'driver-inputs/native'
        native.mkdir(parents=True)
        subprocess.run(['git', 'init', '-q', native], check=True)
        (native / 'a.txt').write_text('wrong-commit')
        subprocess.run(['git', '-C', native, 'add', 'a.txt'], check=True)
        subprocess.run(['git', '-C', native, '-c', 'user.name=t', '-c', 'user.email=t@t',
                        'commit', '-q', '-m', 'wrong'], check=True)
        with self.assertRaises(SystemExit) as ctx:
            build_mod['ensure_native_checkout'](out, self.root / 'inputs')
        self.assertIn('expected', str(ctx.exception))

    def test_drivers_py_drops_removed_legacy_cli_and_groups(self):
        source = (REPO / 'tools/build-support/drivers.py').read_text()
        for removed in ('--gpu-only', '--storage-only', '--sdk-headers-only', '--persistent-data',
                        'def main(', "'sdk-headers'", "'display-abi'"):
            self.assertNotIn(removed, source, f'drivers.py still contains removed code {removed!r}')

    def test_usb_key_tracks_new_patches_and_host_patches(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        u0 = build_mod['usb_version']()
        for rel in (
            'drivers/soc/usb/patches/usb-acm-rx.patch',
            'drivers/soc/usb/patches/usb-smmu-dram.patch',
            'drivers/soc/usb/host/handoff-cancel.patch',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(build_mod['usb_version'](), u0, f'{rel} did not invalidate usb_version()')
            p.write_text(orig)
        self.assertEqual(build_mod['usb_version'](), u0)

    def test_touch_key_tracks_board_header_script(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        t0 = build_mod['touch_version']()
        p = repo / 'drivers/board/erhai/touch/board-header.py'
        p.write_text(p.read_text() + '\n# touch test\n')
        self.assertNotEqual(build_mod['touch_version'](), t0)

    def test_sensors_key_tracks_patches(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        s0 = build_mod['sensors_version']()
        p = repo / 'drivers/soc/sensors/erhai-sensors.patch'
        p.write_text(p.read_text() + '\n')
        self.assertNotEqual(build_mod['sensors_version'](), s0)

    def test_smmu_header_invalidates_driver_keys(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        u0 = build_mod['usb_version']()
        st0 = build_mod['storage_version']()
        p = repo / 'drivers/common/smmu/DramStage1.h'
        p.write_text(p.read_text() + '\n// smmu test\n')
        self.assertNotEqual(build_mod['usb_version'](), u0)
        self.assertNotEqual(build_mod['storage_version'](), st0)

    def test_bluetooth_key_tracks_hci_shim_and_patch(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'pins'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        b0 = build_mod['bluetooth_version']()
        for rel in (
            'drivers/soc/bluetooth/ErhaiBtHciShim.h',
            'drivers/soc/bluetooth/erhai-bluetooth.patch',
            'pins/bluetooth.lock.toml',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(build_mod['bluetooth_version'](), b0, f'{rel} did not invalidate bluetooth_version()')
            p.write_text(orig)
        self.assertEqual(build_mod['bluetooth_version'](), b0)

    def test_userland_keys_track_their_inputs(self):
        repo = cloned_repo(self.root, ['boards', 'tools', 'userland', 'drivers', 'VERSION'])
        self.assertFalse((repo / 'tools/build-support/bluetooth.py').exists())
        for script in [repo / 'tools/build', *sorted((repo / 'tools/build-support').glob('*.py'))]:
            self.assertNotIn('bluetooth-user', script.read_text(), f'{script.name} still references bluetooth-user')
        util = runpy.run_path(str(repo / 'tools/build-support/utilities.py'))
        wifi = runpy.run_path(str(repo / 'tools/build-support/wifi.py'))
        rot = runpy.run_path(str(repo / 'tools/build-support/rotate.py'))

        u0 = util['version']()
        w0 = wifi['artifacts_version']()
        r0 = rot['version']()
        self.assertEqual(len(u0), 64)
        self.assertEqual(len(w0), 64)
        self.assertEqual(len(r0), 64)
        self.assertIn('usr/local/libexec/erhai-osk', util['REQUIRED'])
        self.assertIn('Library/LaunchAgents/org.erhai.osk.plist', util['REQUIRED'])
        self.assertIn('usr/local/bin/erhai-bt-probe', util['DEV_BINARIES'])
        self.assertIn('usr/local/bin/erhai-bt-probe', util['REQUIRED'])
        self.assertNotIn('usr/local/bin/erhai-bt-probe', util['BINARIES'])

        # Utilities track userland sources (including usb-shell patch, osk and bt-probe), camera ABI headers, and VERSION.
        for rel in (
            'userland/torch/piano-torch.c',
            'userland/usb-shell/nonblocking-relay.patch',
            'userland/osk/erhai-osk.m',
            'userland/bt-probe/erhai-bt-probe.m',
            'userland/bt-probe/build.py',
            'drivers/soc/camera/PianoCameraABI.h',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(util['version'](), u0, f'{rel} did not invalidate utilities.version()')
            p.write_text(orig)
        self.assertEqual(util['version'](), u0)

        # Wi-Fi userland tracks wifi-services and [wifi.firmware], ignores unrelated [thermal].
        board_path = repo / 'boards/erhai/board.toml'
        orig_board = board_path.read_text()
        board_path.write_text(orig_board.replace('settle_us = 200', 'settle_us = 250'))
        self.assertEqual(wifi['artifacts_version'](), w0)
        board_path.write_text(orig_board)
        (repo / 'userland/wifi-services/firmware.c').write_text(
            (repo / 'userland/wifi-services/firmware.c').read_text() + '\n/* test */\n')
        self.assertNotEqual(wifi['artifacts_version'](), w0)

        # Rotate tracks erhai-rotated.patch.
        patch_file = repo / 'drivers/soc/sensors/erhai-rotated.patch'
        patch_file.write_text(patch_file.read_text() + '\n')
        self.assertNotEqual(rot['version'](), r0)

    def test_project_identity_version_is_date_stable(self):
        identity = runpy.run_path(str(REPO / 'tools/project_identity.py'))
        d1 = self.root / 'id1'
        d2 = self.root / 'id2'
        v1 = (identity['stage'](d1) / 'VERSION').read_text()
        v2 = (identity['stage'](d2) / 'VERSION').read_text()
        self.assertEqual(v1, v2)
        self.assertRegex(v1, r'built=\d{4}-\d{2}-\d{2}\n$')

    def test_storage_key_tracks_platform_keystore(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'pins'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        st0 = build_mod['storage_version']()
        for rel in (
            'drivers/common/platform/KeyStoreStandIn.cpp',
            'drivers/common/platform/ARMPlatformStandIn.json',
            'pins/keystore.lock.toml',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(build_mod['storage_version'](), st0, f'{rel} did not invalidate storage_version()')
            p.write_text(orig)
        self.assertEqual(build_mod['storage_version'](), st0)

    def test_boot_manager_firmware_and_mailbox_keys_track_inputs(self):
        repo = cloned_repo(self.root, ['boards', 'boot', 'drivers', 'firmware', 'image', 'pins', 'tools'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        util_mod = runpy.run_path(str(repo / 'tools/build-support/utilities.py'))
        col_mod = runpy.run_path(str(repo / 'tools/build-support/collection.py'))
        desk_mod = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        vol_mod = runpy.run_path(str(repo / 'tools/build-support/volumes.py'))
        kc_mod = runpy.run_path(str(repo / 'tools/boot-build-kc.py'))
        mem = self.root / 'erhai-memory.json'
        mem.write_text('{"banks": [[2147483648, 4294967296]], "main": [[2147483648, 4294967296]]}\n')

        fw0_ram = build_mod['firmware_version'](False, mem)
        fw0_esp = build_mod['firmware_version'](True, mem)
        st0 = build_mod['storage_version']()
        u0 = util_mod['version']()
        self.assertNotEqual(fw0_ram, fw0_esp)
        self.assertIn('ErhaiBootMailbox', col_mod['MODULES'])
        self.assertIn('usr/local/bin/boot-switch', util_mod['BINARIES'])
        self.assertIn('usr/local/bin/boot-switch', util_mod['REQUIRED'])
        for persistent in (False, True):
            art_names = [rel for rel, _ in build_mod['_driver_artifacts'](self.root / 'out', 'storage', persistent)]
            self.assertIn('native-kexts/ErhaiBootMailbox', art_names)
            self.assertIn('native-kexts/ErhaiBootMailbox.json', art_names)

        shared_fw_files = [
            'pins/firmware.lock.toml',
            'boot/stage0/handoff.h',
            'boot/darwin/Handoff.h',
            'boot/darwin/DarwinLoader.c',
            'boot/darwin/DarwinLoader.inf',
            'boot/darwin/DarwinBundle.c',
            'boot/darwin/DarwinBundle.h',
            'firmware/erhai/RtPropertiesLib.c',
            'firmware/erhai/RtPropertiesLib.inf',
            'tools/fw-prepare-diagnostic.py',
            'tools/boot-stage-darwin.py',
            'tools/fw-compile-diagnostic.sh',
            'tools/erhai-memory.py',
            *(p.relative_to(repo).as_posix() for p in sorted((repo / 'firmware/boot-manager').iterdir())
              if p.is_file() and p.suffix in ('.c', '.h', '.inf', '.patch')),
        ]
        for rel in shared_fw_files:
            p = repo / rel
            orig = p.read_bytes()
            p.write_bytes(orig + b'\n')
            self.assertNotEqual(build_mod['firmware_version'](False, mem), fw0_ram, f'{rel} missed in RAM firmware key')
            self.assertNotEqual(build_mod['firmware_version'](True, mem), fw0_esp, f'{rel} missed in ESP firmware key')
            p.write_bytes(orig)

        esp_only_files = [
            'tools/uefi-ufs-stage.py',
            *(p.relative_to(repo).as_posix() for p in sorted((repo / 'firmware/ufs-loader').iterdir())
              if p.is_file() and p.suffix in ('.c', '.cpp', '.h', '.inf')),
        ]
        for rel in esp_only_files:
            p = repo / rel
            orig = p.read_bytes()
            p.write_bytes(orig + b'\n')
            self.assertEqual(build_mod['firmware_version'](False, mem), fw0_ram, f'{rel} unexpectedly changed RAM key')
            self.assertNotEqual(build_mod['firmware_version'](True, mem), fw0_esp, f'{rel} missed in ESP firmware key')
            p.write_bytes(orig)

        # Partition label changes in tools/installer/layout.py invalidate the corresponding firmware and utilities keys.
        layout_file = repo / 'tools/installer/layout.py'
        orig_layout = layout_file.read_text()
        self.assertIn("LINUX_ROOTFS_NAME = 'linux_rootfs'", orig_layout)
        layout_file.write_text(orig_layout.replace("LINUX_ROOTFS_NAME = 'linux_rootfs'", "LINUX_ROOTFS_NAME = 'linux_alt'"))
        self.assertEqual(build_mod['firmware_version'](False, mem), fw0_ram)
        self.assertNotEqual(build_mod['firmware_version'](True, mem), fw0_esp)
        layout_file.write_text(orig_layout.replace("ESP_NAME = 'macos_esp'", "ESP_NAME = 'alt_esp'"))
        self.assertNotEqual(util_mod['version'](), u0)
        layout_file.write_text(orig_layout)

        # Scoped board.toml: [boot.stage0] mailbox_base invalidates firmware + utilities and feeds ADT /chosen/erhai-boot;
        # unrelated [thermal] invalidates neither.
        board_file = repo / 'boards/erhai/board.toml'
        orig_board = board_file.read_text()
        self.assertNotIn('erhai-boot', orig_board)
        id_out = self.root / 'board-identity.toml'
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            kc_mod['write_identity_with_tail'](board_file, id_out, None, persistent=True)
        id_cfg = tomllib.loads(id_out.read_text())
        self.assertEqual(id_cfg['adt']['chosen']['erhai-boot']['u64'],
                         {'mailbox-base': 0x9cb00000, 'mailbox-size': 0x1000})

        board_file.write_text(orig_board.replace('settle_us = 200', 'settle_us = 250'))
        self.assertEqual(build_mod['firmware_version'](True, mem), fw0_esp)
        self.assertEqual(util_mod['version'](), u0)
        board_file.write_text(orig_board.replace('mailbox_base = 0x9cb00000', 'mailbox_base = 0x9cb01000'))
        self.assertNotEqual(build_mod['firmware_version'](False, mem), fw0_ram)
        self.assertNotEqual(build_mod['firmware_version'](True, mem), fw0_esp)
        self.assertNotEqual(util_mod['version'](), u0)
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            kc_mod['write_identity_with_tail'](board_file, id_out, None, persistent=False)
        self.assertEqual(tomllib.loads(id_out.read_text())['adt']['chosen']['erhai-boot']['u64']['mailbox-base'], 0x9cb01000)
        board_file.write_text(orig_board + '\n[adt.chosen.erhai-boot.u64]\nmailbox-base = 0x9cb00000\n')
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}), \
                self.assertRaisesRegex(ValueError, 'derived from \\[boot.stage0\\] mailbox_base'):
            kc_mod['write_identity_with_tail'](board_file, id_out, None, persistent=False)
        board_file.write_text(orig_board)

        # Boot-mailbox kext and boot-switch utility inputs invalidate storage_version() / utilities.version().
        col0 = build_mod['collection_link_version'](False, '0' * 64, build_mod['driver_versions']())
        for rel in (
            'boot/stage0/handoff.h',
            'drivers/common/boot-mailbox/ErhaiBootMailbox.cpp',
            'drivers/common/boot-mailbox/ErhaiBootMailbox.json',
            'drivers/common/boot-mailbox/compile.py',
        ):
            p = repo / rel
            orig = p.read_bytes()
            p.write_bytes(orig + b'\n')
            self.assertNotEqual(build_mod['storage_version'](), st0, f'{rel} did not invalidate storage_version()')
            if rel.endswith('.json'):
                p.write_text(orig.decode().replace('"1.0.0"', '"1.0.1"'))
                self.assertNotEqual(
                    build_mod['collection_link_version'](False, '0' * 64, build_mod['driver_versions']()), col0)
            p.write_bytes(orig)

        for rel in ('boot/stage0/handoff.h', 'tools/boot-switch/boot-switch.c', 'tools/boot-switch/build.py'):
            p = repo / rel
            orig = p.read_bytes()
            p.write_bytes(orig + b'\n')
            self.assertNotEqual(util_mod['version'](), u0, f'{rel} did not invalidate utilities.version()')
            p.write_bytes(orig)

        # LaunchAgent plist is staged into the Project volume and invalidates project_cache_key.
        fake_out = self.root / 'desk-out'
        for sub in ('wifi/install', 'rotate/install', 'utilities/install', 'graphics/NativeAdrenoMetal.bundle'):
            (fake_out / sub).mkdir(parents=True)
        for mod_name, sub in (('wifi.py', 'wifi/install'), ('rotate.py', 'rotate/install')):
            for entry_path, _ in runpy.run_path(str(repo / 'tools/build-support' / mod_name))['install_entries'](fake_out / sub):
                entry_path.parent.mkdir(parents=True, exist_ok=True)
                entry_path.write_bytes(b'stub')
        (fake_out / 'graphics/NativeAdrenoMetal.bundle/Info.plist').write_bytes(b'plist')
        for helper in ('adreno-firmware', 'erhai-metal-probe'):
            (fake_out / 'graphics' / helper).write_bytes(b'bin')
        tools_lock = tomllib.loads((repo / 'pins/image-tools.lock.toml').read_text())
        plist = repo / 'image/org.erhai.boot-healthy.plist'
        orig_plist = plist.read_text()
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            prof0 = desk_mod['desktop_recipe'](fake_out, None, self.root / 'desk-w0')
        self.assertIn('System/Library/LaunchAgents/org.erhai.boot-healthy.plist', prof0.read_text())
        pk0 = vol_mod['project_cache_key'](desk_mod['_recipe_volume_digests'](prof0)['Project'], tools_lock)
        plist.write_text(orig_plist + '<!-- changed -->\n')
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            prof1 = desk_mod['desktop_recipe'](fake_out, None, self.root / 'desk-w1')
        pk1 = vol_mod['project_cache_key'](desk_mod['_recipe_volume_digests'](prof1)['Project'], tools_lock)
        self.assertNotEqual(pk0, pk1)
        plist.write_text(orig_plist)

        # ESP firmware cache hit restores erhai-esp.fd, UniXNU.efi and Ext4Dxe.efi together.
        inputs = self.root / 'inputs'
        seed = self.root / 'seed'
        seed.mkdir()
        items = []
        for name in ('erhai-esp.fd', 'UniXNU.efi', 'Ext4Dxe.efi'):
            src = seed / name
            src.write_bytes(name.encode())
            items.append((name, src))
        self.assertTrue(product_cache.store_tree(product_cache.resolve(inputs), 'firmware', fw0_esp, items))
        fresh_out = self.root / 'fresh-fw'
        with patch('sys.stdout', new=io.StringIO()):
            build_mod['firmware'](fresh_out, inputs, esp=True, memory_map=mem)
        for name in ('erhai-esp.fd', 'UniXNU.efi', 'Ext4Dxe.efi'):
            self.assertEqual((fresh_out / name).read_bytes(), name.encode())
        self.assertEqual((fresh_out / 'erhai-esp.inputs.sha256').read_text(), fw0_esp)

    def test_kernel_tools_kdk_keys_and_reset_checkout(self):
        repo = cloned_repo(self.root, ['tools', 'pins', 'kernel'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        t0 = build_mod['kernel_tools_version']()
        k0 = build_mod['kernel_kdk_version']()

        # Editing an XNU patch must NOT invalidate kernel-tools or kernel-kdk keys.
        patch_file = sorted((repo / 'kernel/patches/xnu-12377.121.6').rglob('*.patch'))[0]
        orig_patch = patch_file.read_bytes()
        patch_file.write_bytes(orig_patch + b'\n')
        self.assertEqual(build_mod['kernel_tools_version'](), t0)
        self.assertEqual(build_mod['kernel_kdk_version'](), k0)
        patch_file.write_bytes(orig_patch)

        # Editing kernel.py invalidates kernel-tools; editing kdk-headers.py invalidates kernel-kdk.
        kp = repo / 'tools/build-support/kernel.py'
        kp.write_bytes(kp.read_bytes() + b'\n')
        self.assertNotEqual(build_mod['kernel_tools_version'](), t0)
        self.assertEqual(build_mod['kernel_kdk_version'](), k0)
        kh = repo / 'tools/build-support/kdk-headers.py'
        kh.write_bytes(kh.read_bytes() + b'\n')
        self.assertNotEqual(build_mod['kernel_kdk_version'](), k0)

        # reset_checkout restores tracked files, drops untracked files, preserves excluded dirs,
        # and cleanly replaces a non-git directory.
        origin = self.root / 'origin'
        origin.mkdir()
        subprocess.run(['git', 'init', '-q', origin], check=True)
        (origin / 'a.txt').write_text('clean\n')
        subprocess.run(['git', '-C', origin, 'add', 'a.txt'], check=True)
        subprocess.run(['git', '-C', origin, '-c', 'user.name=t', '-c', 'user.email=t@t',
                        'commit', '-q', '-m', 'init'], check=True)
        commit = subprocess.check_output(['git', '-C', origin, 'rev-parse', 'HEAD'], text=True).strip()
        dest = self.root / 'work'
        dest.mkdir()
        (dest / 'partial').write_text('from-cache')
        pin = {'url': str(origin), 'commit': commit}
        build_mod['reset_checkout']('sample', pin, self.root / 'inputs', dest, clean_excludes=('keep',))
        self.assertEqual((dest / 'a.txt').read_text(), 'clean\n')
        self.assertFalse((dest / 'partial').exists())

        (dest / 'a.txt').write_text('dirty\n')
        (dest / 'junk.tmp').write_text('remove-me')
        (dest / 'keep').mkdir()
        (dest / 'keep/cached').write_text('stay')
        build_mod['reset_checkout']('sample', pin, self.root / 'inputs', dest, clean_excludes=('keep',))
        self.assertEqual((dest / 'a.txt').read_text(), 'clean\n')
        self.assertFalse((dest / 'junk.tmp').exists())
        self.assertEqual((dest / 'keep/cached').read_text(), 'stay')


if __name__ == '__main__':
    unittest.main()
