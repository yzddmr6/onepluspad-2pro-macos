#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Validate the Turnip pack build input, source identity, and cache flow."""
import contextlib
import hashlib
import importlib.machinery
import importlib.util
import io
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
SOURCE_ID = '10' * 32
IMAGE_ID = 'sha256:' + '11' * 32


def load_module(name, path):
    loader = importlib.machinery.SourceFileLoader(name, str(path))
    spec = importlib.util.spec_from_loader(name, loader)
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)
    return mod


TURNIP = load_module('turnip_build_support', REPO / 'tools/build-support/turnip.py')
BUILD = load_module('tools_build_mod', REPO / 'tools/build')
RECORDS = (b'one', b'two!') + (b'record',) * (TURNIP.BUILTIN_PACK_RECORDS - 2)


def with_digest(body):
    return body + TURNIP.blake3(body)


def pack_body(source_id=SOURCE_ID, *, magic=b'TUBUILT1', version=1, records=RECORDS):
    body = bytearray(struct.pack('<8sII64sI4xQQ7I4xQ', magic, version, len(records),
                                 source_id.encode('ascii'), 830, 0, 0, 1, 2, 3, 4, 0, 0, 0, 0))
    for index, record in enumerate(records):
        body.extend(b'\0' * (-len(body) % 4))
        body.extend(struct.pack('<II', index, len(record)))
        body.extend(record)
    return bytes(body)


def embedded_bytes(header_path):
    text = header_path.read_text()
    body = text.split('{', 1)[1].rsplit('}', 1)[0]
    return bytes(int(tok.strip(), 16) for tok in body.split(',') if tok.strip())


class BuiltinShaderPackTest(unittest.TestCase):
    def test_blake3_vectors(self):
        # BLAKE3-team/BLAKE3 test_vectors.json uses the input byte at offset i modulo 251.
        vectors = {
            0: 'af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262',
            64: '4eed7141ea4a5cd4b788606bd23f46e212af9cacebacdc7d1f4c6dc7f2511b98',
            65: 'de1e5fa0be70df6d2be8fffd0e99ceaa8eb6e8c93a63f2d8d1c30ecb6b263dee',
            1024: '42214739f095a406f3fc83deb889744ac00df831c10daa55189b5d121c855af7',
            1025: 'd00278ae47eb27b34faecf67b4fe263f82d5412916c1ffd97c8cb7fb814b8444',
            2048: 'e776b6028c7cd22a4d0ba182a8bf62205d2ef576467e838ed6f2529b85fba24a',
            2049: '5f4d72f40d7a5f82b15ca2b2e44b1de3c2ef86c426c95c1af0b6879522563030',
            3073: '7124b49501012f81cc7f11ca069ec9226cecb8a2c850cfe644e327d22d3e1cd3',
            4097: '9b4052b38f1c5fc8b1f9ff7ac7b27cd242487b3d890d15c96a1c25b8aa0fb995',
        }
        for length, digest in vectors.items():
            with self.subTest(length=length):
                self.assertEqual(TURNIP.blake3(bytes(i % 251 for i in range(length))).hex(), digest)
        self.assertEqual(TURNIP.blake3(b'abc').hex(),
                         '6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85')

    def test_source_id_is_sensitive_to_actual_clang_and_sdk(self):
        with tempfile.TemporaryDirectory() as tmp:
            sdk = Path(tmp)
            settings = sdk / 'SDKSettings.json'
            settings.write_bytes(b'{"Version":"26.1"}')
            abi = sdk / 'abi'
            abi.mkdir()
            header = abi / 'NativeAdrenoABI.v2.h'
            header.write_bytes(b'abi v2')
            with (mock.patch.object(TURNIP.subprocess, 'check_output', return_value=b'clang 21.1.8') as clang,
                  mock.patch.object(TURNIP, 'ROOT', sdk),
                  mock.patch.dict(os.environ, {'TU_BUILTIN_IMAGE_ID': 'sha256:' + '22' * 32})):
                args = ('a' * 40, 'cross-v1', ['buildtype=release'], sdk)
                base = TURNIP.builtin_source_id(*args)
                self.assertRegex(base, r'^[0-9a-f]{64}$')
                clang.assert_called_with([TURNIP.LLVM / 'clang', '--version'])
                self.assertNotEqual(base, TURNIP.builtin_source_id('b' * 40, *args[1:]))
                self.assertNotEqual(base, TURNIP.builtin_source_id(args[0], 'cross-v2', *args[2:]))
                self.assertNotEqual(base, TURNIP.builtin_source_id(*args[:2], ['buildtype=debug'], sdk))
                settings.write_bytes(b'{"Version":"26.2"}')
                self.assertNotEqual(base, TURNIP.builtin_source_id(*args))
                settings.write_bytes(b'{"Version":"26.1"}')
                with mock.patch.dict(os.environ, {'TU_BUILTIN_IMAGE_ID': IMAGE_ID}):
                    self.assertNotEqual(base, TURNIP.builtin_source_id(*args))
                header.write_bytes(b'abi v3')
                self.assertNotEqual(base, TURNIP.builtin_source_id(*args))
                header.write_bytes(b'abi v2')
                clang.return_value = b'clang 21.1.9'
                self.assertNotEqual(base, TURNIP.builtin_source_id(*args))

    def test_valid_pack_preserves_every_byte(self):
        pack = with_digest(pack_body())
        with tempfile.TemporaryDirectory() as tmp:
            header = Path(tmp) / 'tu_builtin_pack.generated.h'
            second = Path(tmp) / 'second.generated.h'
            TURNIP.generate_builtin_pack_header(pack, SOURCE_ID, header)
            TURNIP.generate_builtin_pack_header(pack, SOURCE_ID, second)
            self.assertEqual(header.read_bytes(), second.read_bytes())
            self.assertEqual(embedded_bytes(header), pack)

    def test_stale_pack_selects_jit_and_corrupt_stale_pack_fails(self):
        pack = with_digest(pack_body('20' * 32))
        with tempfile.TemporaryDirectory() as tmp:
            header = Path(tmp) / 'obsolete.h'
            self.assertEqual(TURNIP.generate_builtin_pack_header(pack, SOURCE_ID, header), '')
            with mock.patch.object(TURNIP, 'BUILTIN_PACK_RECORDS', 24):
                self.assertEqual(TURNIP.generate_builtin_pack_header(pack, SOURCE_ID, header), '')
            self.assertFalse(header.exists())
            with self.assertRaisesRegex(ValueError, 'BLAKE3 digest mismatch'):
                TURNIP.generate_builtin_pack_header(pack[:-1] + bytes([pack[-1] ^ 1]), SOURCE_ID, header)

    def test_rejects_malformed_pack_before_writing_header(self):
        body = pack_body()
        good = with_digest(body)
        cases = [
            ('invalid size', b'short'),
            ('invalid size', b'\0' * (TURNIP.BUILTIN_PACK_MAX_BYTES + 1)),
            ('missing', with_digest(pack_body(magic=b'NOTPACK1'))),
            ('unsupported version', with_digest(pack_body(version=2))),
            ('invalid source ID', with_digest(pack_body('xx' * 32))),
            ('expected 23 variants, got 0', with_digest(pack_body(records=()))),
            ('expected 23 variants, got 2', with_digest(pack_body(records=RECORDS[:2]))),
            ('expected 23 variants, got 24', with_digest(pack_body(records=RECORDS + (b'extra',)))),
            ('identity padding', with_digest(body[:84] + b'\1' + body[85:])),
            ('invalid record header for variant 0', with_digest(body[:148])),
            ('invalid record header for variant 1', with_digest(body[:155])),
            ('invalid record header for variant 1', with_digest(body[:155] + b'\1' + body[156:])),
            ('invalid record for variant 0', with_digest(body[:144] + struct.pack('<I', 1) + body[148:])),
            ('invalid record for variant 0', with_digest(pack_body(records=(b'',) + RECORDS[1:]))),
            ('invalid record for variant 0', with_digest(pack_body(records=(b'a' * (TURNIP.BUILTIN_VARIANT_MAX_BYTES + 1),) + RECORDS[1:]))),
            ('invalid record for variant 22', with_digest(body[:-1])),
            ('invalid record for variant 22', good[:-1]),
            ('bytes after final variant', with_digest(body + b'\0')),
            ('BLAKE3 digest mismatch', body[:152] + b'x' + good[153:]),
            ('BLAKE3 digest mismatch', good[:-1] + bytes([good[-1] ^ 1])),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            header = Path(tmp) / 'out.h'
            header.write_text('existing header\n')
            for i, (message, data) in enumerate(cases):
                with self.subTest(case=i), self.assertRaisesRegex(ValueError, message):
                    TURNIP.generate_builtin_pack_header(data, SOURCE_ID, header)
                self.assertEqual(header.read_text(), 'existing header\n')

    def test_container_build_selects_meson_header_for_valid_stale_and_corrupt_input(self):
        body = pack_body()
        good = with_digest(body)
        stale = '20' * 32
        cases = [(good, ''), (with_digest(pack_body(stale)),
                              f'source ID mismatch (expected {SOURCE_ID[:12]}, got {stale[:12]}); using the shader compiler'),
                 (good[:-1] + bytes([good[-1] ^ 1]), 'digest mismatch'),
                 (with_digest(pack_body(version=2)), 'unsupported version'),
                 (with_digest(body[:-1]), 'invalid record')]
        cases = [(data, diagnostic, None) for data, diagnostic in cases]
        cases.append((good, 'staged pack does not match its SHA-256 name', 'builtin-pack.' + '0' * 64 + '.bin'))
        for data, diagnostic, name in cases:
            with self.subTest(diagnostic=diagnostic, packed=data == good), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                staged = root / (name or f'builtin-pack.{hashlib.sha256(data).hexdigest()}.bin')
                staged.write_bytes(data)
                embedded = data == good and name is None
                build = root / 'compile'
                (root / 'build-id').write_text('a' * 40)
                stderr = io.StringIO()

                def run(args, *, check):
                    if args[0] == 'meson':
                        build.mkdir()
                        option = next(s for s in args if str(s).startswith('-Dtu-builtin-pack-header='))
                        header = option.split('=', 1)[1]
                        if embedded:
                            self.assertEqual(embedded_bytes(Path(header)), good)
                        else:
                            self.assertEqual(header, '')
                    elif args[0] == 'ninja':
                        product = build / args[-1]
                        product.parent.mkdir(parents=True)
                        product.write_bytes(b'fixture')

                with (mock.patch.multiple(TURNIP, ROOT=root, BUILD=build, BOARD=REPO / 'boards/erhai/board.toml',
                                          builtin_source_id=mock.Mock(return_value=SOURCE_ID)),
                      mock.patch.dict(os.environ, {'MACOS_SDK': tmp}),
                      mock.patch.object(sys, 'argv', ['turnip.py', f'--builtin-pack={staged}']),
                      mock.patch.object(TURNIP.subprocess, 'run', side_effect=run),
                      contextlib.redirect_stderr(stderr)):
                    TURNIP.main()
                self.assertEqual((root / 'tu-builtin-source-id').read_text().strip(), SOURCE_ID)
                if diagnostic:
                    self.assertIn(diagnostic, stderr.getvalue())
                else:
                    self.assertEqual(stderr.getvalue(), '')

    def test_requested_empty_pack_is_distinct_and_read_is_bounded(self):
        with tempfile.TemporaryDirectory() as tmp:
            pack_path = Path(tmp) / 'pack'
            pack_path.write_bytes(b'')
            with mock.patch.dict(os.environ, {'TU_BUILTIN_PACK': str(pack_path)}):
                self.assertEqual(BUILD.read_builtin_pack(), b'')
                with pack_path.open('wb') as stream:
                    stream.truncate(TURNIP.BUILTIN_PACK_MAX_BYTES * 2)
                self.assertEqual(len(BUILD.read_builtin_pack()), TURNIP.BUILTIN_PACK_MAX_BYTES + 1)
            self.assertNotEqual(BUILD.graphics_versions()['turnip'], BUILD.graphics_versions(b'')['turnip'])

    def test_graphics_keeps_snapshot_after_input_replacement(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)
            pack_path = output / 'pack'
            pack = with_digest(pack_body())
            replacement = with_digest(pack_body(records=(b'changed',) + RECORDS[1:]))
            pack_path.write_bytes(pack)
            expected = BUILD.graphics_versions(pack, image=IMAGE_ID)
            self.assertNotEqual(expected['turnip'], BUILD.graphics_versions(replacement, image=IMAGE_ID)['turnip'])
            self.assertNotEqual(expected['graphics'], BUILD.graphics_versions(replacement, image=IMAGE_ID)['graphics'])
            header = output / 'embedded.h'

            def restore_tree(_cache, name, key, _items, *, hardlink_items):
                self.assertEqual(key, expected[name])
                if name == 'graphics':
                    updated = output / 'replacement'
                    updated.write_bytes(replacement)
                    updated.replace(pack_path)
                return None

            def compile_graphics(_out, _inputs, script, image, *, builtin_pack=None):
                self.assertEqual(image, IMAGE_ID)
                if script == 'turnip.py':
                    TURNIP.generate_builtin_pack_header(builtin_pack, SOURCE_ID, header)
                else:
                    self.assertIsNone(builtin_pack)

            cache = {'resolve': lambda _: output, 'restore_tree': restore_tree, 'store_tree': mock.Mock()}
            with (mock.patch.dict(os.environ, {'TU_BUILTIN_PACK': str(pack_path)}),
                  mock.patch.object(BUILD, 'read_builtin_pack', wraps=BUILD.read_builtin_pack) as read,
                  mock.patch.multiple(BUILD, product_cache_tools=mock.Mock(return_value=cache), metal=mock.Mock(),
                                      turnip_sources=mock.Mock(), ensure_rcodesign=mock.Mock(),
                                      graphics_image=mock.Mock(return_value=IMAGE_ID),
                                      graphics_compile=mock.Mock(side_effect=compile_graphics))):
                BUILD.graphics(output, output)
            read.assert_called_once_with()
            self.assertEqual(pack_path.read_bytes(), replacement)
            self.assertEqual(embedded_bytes(header), pack)
            for name in ('turnip', 'graphics'):
                self.assertEqual((output / f'{name}.inputs.sha256').read_text(),
                                 f'{expected[name]}\n{IMAGE_ID}')

    def test_same_docker_tag_with_new_image_id_changes_product_keys(self):
        image_ids = [IMAGE_ID, 'sha256:' + '22' * 32]
        tag = 'example:fixed'
        with mock.patch.object(BUILD.subprocess, 'check_output',
                               side_effect=[image + '\n' for image in image_ids]) as inspect:
            versions = [BUILD.graphics_versions(image=BUILD.graphics_image(tag)) for _ in image_ids]
        self.assertEqual(inspect.call_args_list, [
            mock.call(['docker', 'image', 'ls', '--all', '--no-trunc', '--format', '{{.ID}}', tag],
                      text=True, stderr=subprocess.DEVNULL)
        ] * 2)
        self.assertNotEqual(versions[0]['turnip'], versions[1]['turnip'])
        self.assertNotEqual(versions[0]['graphics'], versions[1]['graphics'])
        self.assertNotEqual(versions[0]['metal'], versions[1]['metal'])

    def test_docker_unavailable_reuses_local_stamps(self):
        versions = BUILD.graphics_versions(image=IMAGE_ID)
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / 'output'
            inputs = Path(tmp) / 'inputs'
            turnip = output / 'turnip'
            turnip.mkdir(parents=True)
            (turnip / 'libvulkan_freedreno.dylib').write_bytes(b'cached dylib')
            (turnip / 'tu-builtin-source-id').write_text(SOURCE_ID + '\n')
            for name, path in BUILD._graphics_cache_items(output):
                if name.endswith('.bundle'):
                    path.mkdir(parents=True)
                else:
                    path.write_bytes(b'cached')
            for name in ('turnip', 'graphics'):
                (output / f'{name}.inputs.sha256').write_text(f'{versions[name]}\n{IMAGE_ID}')

            for error in (FileNotFoundError('docker'), subprocess.CalledProcessError(1, 'docker')):
                with (self.subTest(error=type(error).__name__),
                      mock.patch.object(BUILD.subprocess, 'check_output', side_effect=error) as inspect,
                      mock.patch.multiple(BUILD, container_image=mock.DEFAULT, graphics_compile=mock.DEFAULT,
                                          read_builtin_pack=mock.Mock(return_value=None)) as patched):
                    BUILD.turnip(output, inputs, None)
                    BUILD.graphics(output, inputs)
                    self.assertEqual(inspect.call_count, 2)
                    patched['container_image'].assert_not_called()
                    patched['graphics_compile'].assert_not_called()
                    self.assertFalse((inputs / 'products').exists())

    def test_turnip_cli_switches_pack_and_restores_matched_pairs_without_docker(self):
        pack = with_digest(pack_body())

        def compile_turnip(output, _inputs, script, image, *, builtin_pack):
            self.assertEqual((script, image), ('turnip.py', IMAGE_ID))
            directory = output / 'turnip'
            directory.mkdir(parents=True, exist_ok=True)
            (directory / 'libvulkan_freedreno.dylib').write_bytes(builtin_pack or b'JIT')
            (directory / 'tu-builtin-source-id').write_text(SOURCE_ID + '\n')

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            inputs, original, restored = root / 'inputs', root / 'original', root / 'restored'
            pack_path = root / 'pack'
            pack_path.write_bytes(pack)
            cmd = [str(REPO / 'tools/build'), 'turnip', '--inputs', str(inputs), '--output']
            for filename, payload in (('', b'JIT'), (str(pack_path), pack)):
                with (mock.patch.dict(os.environ, {'TU_BUILTIN_PACK': filename}),
                      mock.patch.object(sys, 'argv', [*cmd, str(original)]),
                      mock.patch.multiple(BUILD, graphics_image=mock.Mock(return_value=IMAGE_ID),
                                          turnip_sources=mock.DEFAULT,
                                          graphics_compile=mock.Mock(side_effect=compile_turnip))):
                    BUILD.main()
                self.assertEqual((original / 'turnip/libvulkan_freedreno.dylib').read_bytes(), payload)
            # A new process has neither the staged source nor Docker. Switch a reused output
            # between packed and JIT to catch missing pack keys and missing source-id sidecars.
            for filename, payload in ((str(pack_path), pack), ('', b'JIT')):
                env = dict(os.environ, TU_BUILTIN_PACK=filename, PATH='')
                subprocess.run([sys.executable, *cmd, str(restored)], env=env, check=True, capture_output=True)
                self.assertEqual((restored / 'turnip/libvulkan_freedreno.dylib').read_bytes(), payload)
                self.assertEqual((restored / 'turnip/tu-builtin-source-id').read_text(), SOURCE_ID + '\n')
                (restored / 'turnip/tu-builtin-source-id').unlink()

    def test_shared_cache_restores_offline_and_uses_active_docker_image(self):
        new_image = 'sha256:' + '22' * 32
        missing_tag_image = 'sha256:' + '33' * 32

        def run_target(target, output, inputs):
            with mock.patch.object(sys, 'argv', ['tools/build', target, '--output', str(output), '--inputs', str(inputs)]):
                BUILD.main()

        def compile_metal(output, _inputs, image):
            for name, path in BUILD._metal_cache_items(output):
                if name == 'frameworks':
                    path.mkdir(parents=True, exist_ok=True)
                else:
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.unlink(missing_ok=True)
                    path.write_text(image)

        def compile_product(output, _inputs, script, image, *, builtin_pack=None):
            if script == 'turnip.py':
                directory = output / 'turnip'
                directory.mkdir(exist_ok=True)
                (directory / 'libvulkan_freedreno.dylib').write_text(image)
                (directory / 'tu-builtin-source-id').write_text(SOURCE_ID + '\n')
            else:
                for name, path in BUILD._graphics_cache_items(output):
                    if name.endswith('.bundle'):
                        path.mkdir(parents=True)
                        (path / 'driver').write_text(image)
                    else:
                        path.write_text(image)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            inputs = root / 'inputs'
            original = root / 'original'
            original.mkdir()
            with (mock.patch.object(BUILD.subprocess, 'check_output', return_value=IMAGE_ID + '\n') as docker,
                  mock.patch.multiple(BUILD, container_image=mock.Mock(return_value='fixed:tag'),
                                      graphics_compile=mock.Mock(side_effect=compile_product),
                                      compile_metal=mock.Mock(side_effect=compile_metal),
                                      turnip_sources=mock.Mock(), ensure_rcodesign=mock.Mock(),
                                      read_builtin_pack=mock.Mock(return_value=None))):
                standalone = root / 'standalone-metal'
                run_target('metal', standalone, inputs)
                run_target('graphics', original, inputs)
                BUILD.compile_metal.assert_called_once_with(standalone, inputs, IMAGE_ID)
                self.assertEqual((original / 'metal.inputs.sha256').read_text(),
                                 (standalone / 'metal.inputs.sha256').read_text())
                archive = 'metal/builder/out/metal/bridge/libnative_metal_bridge.a'
                self.assertTrue((original / archive).samefile(standalone / archive))
                BUILD.graphics_compile.reset_mock()

                docker.side_effect = FileNotFoundError('docker')
                offline_versions = BUILD.graphics_versions(image=IMAGE_ID)
                for name in ('metal', 'turnip', 'graphics'):
                    with self.subTest(product=name):
                        fresh = root / f'offline-{name}'
                        fresh.mkdir()
                        if name == 'metal':
                            run_target('metal', fresh, inputs)
                            self.assertEqual((fresh / 'metal/plugin.o').read_text(), IMAGE_ID)
                        elif name == 'turnip':
                            BUILD.turnip(fresh, inputs, None)
                            self.assertEqual((fresh / 'turnip/libvulkan_freedreno.dylib').read_text(), IMAGE_ID)
                            self.assertEqual((fresh / 'turnip/tu-builtin-source-id').read_text(), SOURCE_ID + '\n')
                        else:
                            BUILD.graphics(fresh, inputs)
                            for rel, path in BUILD._graphics_cache_items(fresh):
                                artifact = path / 'driver' if rel.endswith('.bundle') else path
                                self.assertEqual(artifact.read_text(), IMAGE_ID)
                        self.assertEqual((fresh / f'{name}.inputs.sha256').read_text(),
                                         f'{offline_versions[name]}\n{IMAGE_ID}')
                BUILD.compile_metal.assert_called_once_with(standalone, inputs, IMAGE_ID)
                BUILD.container_image.assert_not_called()
                BUILD.graphics_compile.assert_not_called()

                output = root / 'offline-graphics'
                for image, inspection in ((new_image, [new_image + '\n']),
                                          (missing_tag_image, ['', missing_tag_image + '\n'])):
                    with self.subTest(active_image=image):
                        docker.side_effect = inspection
                        BUILD.graphics_compile.reset_mock()
                        BUILD.graphics(output, inputs)
                        self.assertEqual([call.args[2:4] for call in BUILD.graphics_compile.call_args_list],
                                         [('turnip.py', image), ('graphics.py', image)])
                        BUILD.compile_metal.assert_called_with(output, inputs, image)
                        versions = BUILD.graphics_versions(image=image)
                        for name in ('metal', 'turnip', 'graphics'):
                            self.assertEqual((output / f'{name}.inputs.sha256').read_text(),
                                             f'{versions[name]}\n{image}')
                BUILD.container_image.assert_called_once_with(inputs, output)

    def test_compile_stages_snapshot_in_the_build_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)
            pack = with_digest(pack_body())
            service = {'linker': lambda *_: contextlib.nullcontext(output / 'link-service')}
            with (mock.patch.object(BUILD.runpy, 'run_path', return_value=service),
                  mock.patch.multiple(BUILD, checkout=mock.Mock(),
                                      ensure_mac_sdk=mock.Mock(return_value=output / 'sdk'),
                                      compile_cache_args=mock.Mock(return_value=[]), run=mock.DEFAULT) as patched):
                BUILD.graphics_compile(output, output, 'turnip.py', IMAGE_ID, builtin_pack=pack)
            args, kwargs = patched['run'].call_args
            name = f'builtin-pack.{hashlib.sha256(pack).hexdigest()}.bin'
            self.assertNotIn('-i', args)
            self.assertNotIn('input', kwargs)
            self.assertIn(f'TU_BUILTIN_IMAGE_ID={IMAGE_ID}', args)
            self.assertEqual(args[-4], IMAGE_ID)
            self.assertEqual(args[-1], f'--builtin-pack=/build/turnip/{name}')
            self.assertEqual((output / 'turnip' / name).read_bytes(), pack)


    def test_apple_host_compile_passes_the_staged_pack(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)
            pack = with_digest(pack_body())
            native = {'pinned_linker': mock.Mock(return_value=output / 'ld'), 'compile': mock.Mock()}
            with (mock.patch.object(BUILD.sys, 'platform', 'darwin'),
                  mock.patch.object(BUILD.runpy, 'run_path',
                                    side_effect=lambda path: native if path.endswith('darling_macos.py') else {}),
                  mock.patch.multiple(BUILD, checkout=mock.Mock(), stage_file=mock.Mock(),
                                      build_jobs=mock.Mock(return_value='4'),
                                      ensure_mac_sdk=mock.Mock(return_value=output / 'sdk'),
                                      compile_cache_args=mock.Mock(return_value=[]), run=mock.DEFAULT) as patched):
                BUILD.graphics_compile(output, output, 'turnip.py', IMAGE_ID, builtin_pack=pack)
            patched['run'].assert_not_called()
            docker, image, command, out, _, ld = native['compile'].call_args.args
            name = f'builtin-pack.{hashlib.sha256(pack).hexdigest()}.bin'
            self.assertEqual((image, out, ld), (IMAGE_ID, output, output / 'ld'))
            self.assertIn(f'TU_BUILTIN_IMAGE_ID={IMAGE_ID}', docker)
            self.assertEqual(command[-1], f'--builtin-pack=/build/turnip/{name}')
            self.assertEqual((output / 'turnip' / name).read_bytes(), pack)


if __name__ == '__main__':
    unittest.main()
