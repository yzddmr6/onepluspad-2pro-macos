# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Tests for macOS host build support (native APFS, ld-classic bridge, LZFSE, deb extraction)."""
import ctypes
import io
import json
import lzma
from pathlib import Path
import errno
import os
import plistlib
import runpy
import shutil
import stat
from unittest import mock
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'image'))
sys.path.insert(0, str(REPO / 'tools'))
sys.path.insert(0, str(REPO / 'tools/build-support'))


def _make_ar(members):
    buf = bytearray(b'!<arch>\n')
    for name, data in members:
        header = (f'{name:<16}{0:<12}{0:<6}{0:<6}{100644:<8}{len(data):<10}`\n').encode('ascii')
        assert len(header) == 60
        buf += header + data
        if len(data) & 1:
            buf += b'\n'
    return bytes(buf)


class DebExtractTest(unittest.TestCase):
    def test_dpkg_extracts_directly_when_available(self):
        import deb_extract
        with tempfile.TemporaryDirectory() as tmp, \
             mock.patch.object(shutil, 'which', return_value='/usr/bin/dpkg-deb'), \
             mock.patch.object(subprocess, 'run') as run:
            root = Path(tmp)
            deb_extract.extract(root / 'fixture.deb', root)
            run.assert_called_once_with(['/usr/bin/dpkg-deb', '-x', root / 'fixture.deb', root], check=True)

    def test_extracts_ar_deb_without_dpkg_deb(self):
        import deb_extract
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            tar_buf = io.BytesIO()
            with tarfile.open(fileobj=tar_buf, mode='w') as tar:
                payload = b'erhai-deb-test\n'
                info = tarfile.TarInfo('usr/share/erhai/test.txt')
                info.size = len(payload)
                info.mode = 0o644
                tar.addfile(info, io.BytesIO(payload))
            data_xz = lzma.compress(tar_buf.getvalue())
            deb = tmp / 'sample.deb'
            deb.write_bytes(_make_ar([
                ('debian-binary', b'2.0\n'),
                ('control.tar.xz', lzma.compress(b'')),
                ('data.tar.xz', data_xz),
            ]))
            dest = tmp / 'out'
            with mock.patch.object(deb_extract.shutil, 'which', return_value=None):
                deb_extract.extract(deb, dest)
            self.assertEqual((dest / 'usr/share/erhai/test.txt').read_bytes(), b'erhai-deb-test\n')


class TrustGateVirtioFSTest(unittest.TestCase):
    def test_root_matches_across_darwin_virtiofs_mount(self):
        import trust_gate
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / 'root.img'
            root.write_bytes(b'SHNGROOT' + b'\x01' * 4089)
            st = trust_gate.root_stat(root)
            digest = trust_gate.file_sha256(root)
            inv = {'root_stat': st, 'root_platform': 'darwin', 'root_sha256': digest}
            self.assertTrue(trust_gate.root_matches(inv, root))
            with mock.patch.object(trust_gate.sys, 'platform', 'linux'):
                self.assertFalse(trust_gate.root_matches({**inv, 'root_sha256': '0' * 64}, root))
            # Simulated VirtioFS mount in a Linux container changes st_dev/st_ino only.
            virtio_stat = [999, 13731, st[2], st[3]]
            with mock.patch.object(trust_gate, 'root_stat', return_value=virtio_stat), \
                 mock.patch.object(trust_gate.sys, 'platform', 'linux'):
                self.assertTrue(trust_gate.root_matches(inv, root))
                # Any size, mtime, header or platform mismatch must still be rejected.
                self.assertFalse(trust_gate.root_matches({**inv, 'root_platform': 'linux'}, root))
                self.assertFalse(trust_gate.root_matches({**inv, 'root_sha256': '0' * 64}, root))
                self.assertFalse(trust_gate.root_matches({**inv, 'root_sha256': ''}, root))
                self.assertFalse(trust_gate.root_matches({**inv, 'root_stat': [st[0], st[1], st[2] + 1, st[3]]}, root))
                self.assertFalse(trust_gate.root_matches({**inv, 'root_stat': [st[0], st[1], st[2], st[3] + 1]}, root))
                with root.open('r+b') as changed:
                    changed.seek(4096)
                    changed.write(b'X')
                self.assertFalse(trust_gate.root_matches(inv, root))
            # On darwin itself, synthetic dev/ino differences must never be accepted.
            with mock.patch.object(trust_gate, 'root_stat', return_value=virtio_stat), \
                 mock.patch.object(trust_gate.sys, 'platform', 'darwin'):
                self.assertFalse(trust_gate.root_matches(inv, root))


@unittest.skipUnless(sys.platform == 'darwin', 'macOS host tests')
class MacOSHostSupportTest(unittest.TestCase):
    def test_lzfse_uses_native_libcompression(self):
        import types
        injected = {}
        try:
            import apple_aea
        except ModuleNotFoundError as exc:
            if exc.name != 'cryptography':
                raise
            # Stub cryptography submodules so _Lzfse can be tested before cryptography is installed.
            for mod in (
                'cryptography',
                'cryptography.hazmat',
                'cryptography.hazmat.primitives',
                'cryptography.hazmat.primitives.serialization',
                'cryptography.hazmat.primitives.asymmetric',
                'cryptography.hazmat.primitives.asymmetric.ec',
                'cryptography.hazmat.primitives.ciphers',
                'cryptography.hazmat.primitives.ciphers.aead',
            ):
                injected[mod] = sys.modules.get(mod)
                m = types.ModuleType(mod)
                if mod.endswith('.primitives'):
                    m.serialization = object()
                elif mod.endswith('.asymmetric'):
                    m.ec = object()
                elif mod.endswith('.ciphers'):
                    m.Cipher = m.algorithms = m.modes = object()
                elif mod.endswith('.aead'):
                    m.AESGCM = object()
                sys.modules[mod] = m
            import apple_aea
        try:
            lib = ctypes.CDLL('/usr/lib/libcompression.dylib')
            enc = lib.compression_encode_buffer
            enc.restype = ctypes.c_size_t
            enc.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p,
                            ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
            sample = b'OnePlus Pad 2 Pro native macOS build! ' * 512
            out = ctypes.create_string_buffer(len(sample) + 4096)
            packed_len = enc(out, len(out), sample, len(sample), None, 0x801)
            self.assertGreater(packed_len, 0)
            decoder = apple_aea._Lzfse()
            self.assertEqual(decoder(out.raw[:packed_len], len(sample)), sample)
        finally:
            if injected:
                sys.modules.pop('apple_aea', None)
                for mod, old in injected.items():
                    if old is None:
                        sys.modules.pop(mod, None)
                    else:
                        sys.modules[mod] = old

    def test_link_with_quoted_relative_response_file(self):
        import darling_macos as native
        ld = native.find_ld_classic()
        with tempfile.TemporaryDirectory(prefix='build space ') as tmp:
            output = Path(tmp).resolve()
            work = output / 'compile'
            work.mkdir()
            obj = work / 'hello world.o'
            subprocess.run(['cc', '-arch', 'arm64', '-x', 'c', '-c', '-o', obj, '-'],
                           input=b'int main(void) { return 0; }', check=True)
            sdk = Path(subprocess.check_output(['xcrun', '--show-sdk-path'], text=True).strip())
            lib = work / 'sdk/usr/lib'
            lib.mkdir(parents=True)
            shutil.copyfile(sdk / 'usr/lib/libSystem.tbd', lib / 'libSystem.tbd')
            shutil.copytree(sdk / 'usr/lib/system', lib / 'system', symlinks=True)
            (work / 'objects.rsp').write_text('"hello world.o"')
            roots = {'/build': output, '/project': REPO}
            cwd = '/build/compile'
            (work / 'escaped.rsp').write_text(r'hello\ world.o')
            self.assertEqual(list(native.expand_responses(['@escaped.rsp'], cwd, roots)), ['hello world.o'])
            args = ['-arch', 'arm64', '-platform_version', 'macos', '14.0', '14.0',
                    '-syslibroot', 'sdk', '-o', 'hello', '@objects.rsp', '-lSystem']
            status, report = native.link(ld, output, REPO, cwd, native.expand_responses(args, cwd, roots))
            self.assertEqual(status, 0, report)
            self.assertEqual((work / 'hello').read_bytes()[:4], bytes.fromhex('cffaedfe'))

    def test_native_archive_flags_on_remounted_apfs(self):
        import apfs_macos as apfs
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            disk = tmp / 'flags.img'
            with disk.open('wb') as stream:
                stream.truncate(64 << 20)
            with apfs.attach_raw(disk, readonly=False) as (raw, _, _):
                subprocess.run(['newfs_apfs', '-v', 'Flags', '-U', str(os.getuid()),
                                '-G', str(os.getgid()), raw], check=True, stdout=subprocess.DEVNULL)
            source = tmp / 'source'
            source.mkdir()
            required = stat.UF_HIDDEN | stat.UF_NODUMP
            os.chflags(source, stat.UF_HIDDEN)
            (source / 'file').write_bytes(b'flagged')
            os.chflags(source / 'file', required)
            subprocess.run(['xattr', '-w', 'org.erhai.test', 'ordinary xattr', source / 'file'], check=True)
            (source / 'linked').symlink_to('file')
            (source / 'exclude').touch()
            with apfs.mount_apfs_image(disk, tmp / 'm', readonly=False) as mnt:
                apfs._copy_tar(source, mnt / 'copy', '.', excludes=['exclude'])
                apfs._copy_tar(source, mnt, 'file', rename_to='renamed')
                self.assertFalse((mnt / 'copy/exclude').exists())
                self.assertEqual(os.readlink(mnt / 'copy/linked'), 'file')
                protected = Path('/sbin/mount')
                policy = protected.stat().st_flags & apfs.ARCHIVE['flags_mask']
                protected_copied = False
                try:
                    apfs._copy_tar(protected.parent, mnt, 'mount', rename_to='mount.real')
                except RuntimeError as exc:
                    # SIP may refuse SF_RESTRICTED even for root. The production call must report it.
                    self.assertIsInstance(exc.__cause__, PermissionError)
                    self.assertIn(f'cannot set required APFS flags {policy:#x}', str(exc))
                    self.assertNotEqual((mnt / 'mount.real').stat().st_flags & apfs.ARCHIVE['flags_mask'], policy)
                else:
                    protected_copied = True
            with apfs.mount_apfs_image(disk, tmp / 'm') as mnt:
                if protected_copied:
                    self.assertEqual((mnt / 'mount.real').stat().st_flags & apfs.ARCHIVE['flags_mask'], policy)
                self.assertEqual((mnt / 'copy').stat().st_flags & stat.UF_HIDDEN, stat.UF_HIDDEN)
                for rel in ('copy/file', 'renamed'):
                    self.assertEqual((mnt / rel).stat().st_flags & apfs.ARCHIVE['flags_mask'], required)
                    self.assertEqual(subprocess.check_output(['xattr', '-p', 'org.erhai.test', mnt / rel]),
                                     b'ordinary xattr\n')

    def test_apfs_format_check_and_section_scan(self):
        import apfs_macos
        import trust_gate
        target_uuid = '8846FE78-2910-4297-AF97-D59BB6F8FC16'
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            vol = tmp / 'systemos.img'
            with vol.open('wb') as f:
                f.truncate(64 << 20)
            apfs_macos.format_volume(vol, 'SystemOS', target_uuid)
            apfs_macos.check_volume(vol)
            # Embed raw APFS container at 1 MiB offset (SHNGROOT window layout) and scan unprivileged.
            root = tmp / 'root.img'
            raw = vol.read_bytes()
            with root.open('wb') as f:
                f.truncate((1 << 20) + len(raw))
                f.seek(1 << 20)
                f.write(raw)
            # Exercise the same fixed scanner and mount path under the test user's privileges.
            with mock.patch.object(apfs_macos, '_helper_command', side_effect=lambda cmd, *args:
                                   [sys.executable, '-I', apfs_macos.__file__, cmd, *map(str, args)]):
                inv_out = tmp / 'SystemOS.inventory'
                apfs_macos.scan_images([(root, (1 << 20, len(raw)), 'SystemOS')],
                                       [inv_out], tmp / 'scan.log')
            records = trust_gate.inventory_records(inv_out)
            self.assertEqual(records, [])


class BuildBoundariesTest(unittest.TestCase):
    def test_original_settings_escalates_and_requires_group_plists(self):
        import base64
        from contextlib import contextmanager
        import apfs_macos
        import seed_settings as seed
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            # Missing admin/staff plists must fail loudly instead of silently producing a non-admin account.
            empty_mnt = tmp / 'empty'
            (empty_mnt / 'System/Library/Templates/Data').mkdir(parents=True)

            @contextmanager
            def fake_mount(img, mountpoint, readonly=True, section=None):
                yield empty_mnt

            with mock.patch.object(apfs_macos, 'mount_apfs_image', side_effect=fake_mount):
                with self.assertRaisesRegex(RuntimeError, 'missing required template group plists'):
                    apfs_macos._read_original_settings(tmp / 'os.dmg')

            template = empty_mnt / 'System/Library/Templates/Data'
            for rel in (seed.STAFF, seed.ADMIN):
                (template / rel).parent.mkdir(parents=True, exist_ok=True)
                (template / rel).write_bytes(plistlib.dumps({}))
            users = template / seed.USERS
            users.mkdir()
            with mock.patch.object(apfs_macos, 'mount_apfs_image', side_effect=fake_mount):
                for name, uid in [('alice', '502'), ('someone', '501')]:
                    (users / 'existing.plist').write_bytes(plistlib.dumps(dict(name=[name], uid=[uid])))
                    originals = apfs_macos._read_original_settings(tmp / 'os.dmg')
                    with self.assertRaisesRegex(ValueError, 'user name or UID already present'):
                        list(seed.files({'user': 'alice', 'password': 'pw'}, originals))

            payload = {seed.STAFF: base64.b64encode(b'staff').decode()}
            with mock.patch.object(apfs_macos.os, 'geteuid', return_value=501), \
                 mock.patch.object(apfs_macos, '_run', return_value=subprocess.CompletedProcess(
                         [], 0, json.dumps(payload).encode())) as run:
                self.assertEqual(apfs_macos.original_settings(tmp / 'os.dmg'), {seed.STAFF: b'staff'})
            self.assertEqual(run.call_args.args[0][:5], ['sudo', sys.executable, '-I', apfs_macos.__file__, 'prefs'])

    def test_pack_boot_gates_before_replacing_esp_pair(self):
        import trust_gate
        build = runpy.run_path(str(REPO / 'tools/build'))
        pack = build['pack_boot']
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            root = out / 'root.img'
            root.write_bytes(b'root')
            data = out / 'seed'
            data.write_bytes(b'seed')
            trust = out / 'trustcache'
            trust.write_bytes(struct.pack('<III16sI', 1, 8, 2, bytes(16), 0))
            inventories = out / 'desktop/volumes'
            inventories.mkdir(parents=True)
            inv = dict(root_stat=trust_gate.root_stat(root), root_platform='darwin',
                       root_sha256=trust_gate.file_sha256(root), seed_sha256=trust_gate.file_sha256(data),
                       records=[])
            (inventories / 'inventory.json').write_text(json.dumps(inv))
            dtc = out / 'boot-inputs/tools'
            (dtc / 'usr/bin').mkdir(parents=True)
            (dtc / 'usr/bin/dtc').touch()
            (dtc / '.dtc-inputs.sha256').write_text(build['PIN']['dtc']['sha256'] + build['PIN']['libfdt']['sha256'])
            boot = out / 'boot-esp-persistent.img'
            payload = out / 'BOOT.BIN'
            boot.write_bytes(b'previous boot')
            payload.write_bytes(b'previous payload')
            fields = [b'kc', b'adt', data.read_bytes(), trust.read_bytes()]
            candidate = struct.pack('<4I1024s', *map(len, fields), b'') + b''.join(fields)

            def finish_container(*command):
                mounts = {}
                for i, arg in enumerate(command):
                    if arg == '-v':
                        host, container, *_ = command[i + 1].split(':')
                        mounts[container] = Path(host)
                for option, contents in [('--output', b'new boot'), ('--esp-bundle', candidate)]:
                    path = Path(command[command.index(option) + 1])
                    (mounts[str(path.parent)] / path.name).write_bytes(contents)
                if fail_gate:
                    os.utime(root, ns=(root.stat().st_atime_ns, inv['root_stat'][3] + 1000000000))

            with mock.patch.dict(pack.__globals__, ensure_native_checkout=mock.Mock(),
                                 linux_release=lambda *_: {'dtb': b'dtb'}, build_jobs=lambda: '1',
                                 wifi_country=lambda *_: '00', run=finish_container), \
                 mock.patch.dict(os.environ, PROJECT_REVISION='test'), mock.patch.object(sys, 'platform', 'darwin'):
                fail_gate = True
                with self.assertRaisesRegex(ValueError, 'Root image changed after signing inventory'):
                    pack(out, out, data, trust, persistent=True, esp=True, memory_map=out / 'map', root_image=root)
                self.assertEqual(boot.read_bytes(), b'previous boot')
                self.assertEqual(payload.read_bytes(), b'previous payload')
                self.assertEqual(list(out.glob('.pack-boot-*')), [])
                fail_gate = False
                os.utime(root, ns=(root.stat().st_atime_ns, inv['root_stat'][3]))
                pack(out, out, data, trust, persistent=True, esp=True, memory_map=out / 'map', root_image=root)
                self.assertEqual(boot.read_bytes(), b'new boot')
                self.assertEqual(payload.read_bytes(), candidate)

    def test_failed_boot_rename_restores_published_payload(self):
        publish = runpy.run_path(str(REPO / 'tools/build'))['publish_boot']
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            (out / 'boot-inputs').mkdir()
            stage = out / 'stage'
            stage.mkdir()
            payload = out / 'BOOT.BIN'
            payload.write_bytes(b'previous payload')
            boot = out / 'boot.img'
            boot.write_bytes(b'previous boot')
            (stage / 'BOOT.BIN').write_bytes(b'candidate payload')
            with self.assertRaises(FileNotFoundError):
                publish(stage, out, boot.name, esp=True)
            self.assertEqual(payload.read_bytes(), b'previous payload')
            self.assertEqual(boot.read_bytes(), b'previous boot')

    def test_native_scanner_command(self):
        import apfs_macos
        import trust_gate
        with mock.patch.object(sys, 'platform', 'darwin'), self.assertRaisesRegex(ValueError, '--scanner'):
            trust_gate.scan(None, None, None, '/build/scanner')
        from contextlib import nullcontext
        with mock.patch.object(apfs_macos, '_run') as run, \
             mock.patch.object(apfs_macos, 'mount_apfs_image', return_value=nullcontext()):
            apfs_macos._scan_volume(Path('root.img'), None, 'Data')
        compiler, scan = run.call_args_list
        self.assertEqual(compiler.args[0][0:3], ['/usr/bin/cc', '-O2', REPO / 'image/macho_inventory.c'])
        self.assertEqual(scan.args[0][0], compiler.args[0][-1])

    def test_restrict_link_paths_and_response_arguments(self):
        import darling_macos as native
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'out'
            out.mkdir()
            (out / 'source').symlink_to(REPO)
            roots = {'/build': out, '/project': REPO}
            for args in (['-o', '/project/new'], ['-o', 'source/new'], ['-o', '../new'],
                         ['/etc/passwd'], ['-lto_library', '/build/library'], ['-map', '/tmp/map'], ['-o', '/tmp/result']):
                with self.subTest(args=args), self.assertRaises(ValueError):
                    native.link_args(args, '/build', roots)
            (out / 'objects.rsp').write_text('-o /project/new')
            with self.assertRaises(ValueError):
                native.link_args(native.expand_responses(['@objects.rsp'], '/build', roots), '/build', roots)
            with self.assertRaises(ValueError):
                list(native.expand_responses(['@../elsewhere.rsp'], '/build', roots))

    def test_cleanup_failure_still_unmounts_and_detaches(self):
        import apfs_macos as apfs
        info = plistlib.dumps({'system-entities': [{'dev-entry': '/dev/diskA'},
            {'dev-entry': '/dev/diskB', 'content-hint': apfs.APFS_VOLUME_HINT}]})
        def run(command):
            if 'detach' in command:
                raise OSError('detach failed')
        with tempfile.TemporaryDirectory() as tmp, \
             mock.patch.object(subprocess, 'check_output', return_value=info), \
             mock.patch.object(apfs, '_run', side_effect=run) as calls, \
             mock.patch.object(apfs, '_cleanup_daemon_clutter', side_effect=OSError('dotfile')):
            with self.assertRaisesRegex(OSError, 'dotfile') as exc:
                with apfs.mount_apfs_image('fixture', Path(tmp) / 'm', readonly=False):
                    pass
            self.assertEqual([c.args[0][0] for c in calls.call_args_list], ['mount_apfs', 'umount', 'hdiutil'])
            self.assertIn('detach failed', str(exc.exception.__notes__))

    def test_seek_data_propagates_io_error(self):
        import apfs_macos
        with tempfile.NamedTemporaryFile() as disk:
            disk.truncate(4096)
            with mock.patch.object(os, 'lseek', side_effect=OSError(errno.EIO, 'read error')):
                with self.assertRaises(OSError) as error:
                    apfs_macos._patch_volume_uuid(disk.name, '8846FE78-2910-4297-AF97-D59BB6F8FC16')
                self.assertEqual(error.exception.errno, errno.EIO)


if __name__ == '__main__':
    unittest.main()
