#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline: compose v2 ESP-loader images, seal AVB footers, hook Stage 0 (--android and --no-android),
and enforce splash_region DTB reservation invariants via tools/boot-hook.py."""
from pathlib import Path
import runpy
import struct
import tempfile
import unittest
import zlib

REPO = Path(__file__).resolve().parents[2]
TOOL = REPO / 'tools/boot-hook.py'
AVBTOOL = REPO / 'tools/build-support/avbtool.py'
H = runpy.run_path(str(TOOL))
PAGE = 4096
BOARD = dict(
    kernel_load=0xA8000000,
    initrd_top=0xB7FFF000,
    dtb_window=0x201000,
    splash_base=0xFC800000,
    splash_size=0x2B00000,
    boot_bytes=4 << 20,
)


def pad4(data):
    return data + bytes(-len(data) % 4)


def arm64_image(text=b'linux', size=PAGE, image_size=None, efi_stub=True):
    image = bytearray(size)
    code0 = 0xFA405A4D if efi_stub else 0xD503201F
    struct.pack_into('<IIQQQ', image, 0, code0, 0x14000000 | (64 - 4) // 4, 0, image_size or (2 * size), 0x0A)
    if efi_stub:
        image[:2] = b'MZ'
    image[56:60] = b'ARMd'
    image[64:64 + len(text)] = text
    return bytes(image)


def fdt(*children):
    # / { reserved-memory { #address-cells = <2>; #size-cells = <2>; ranges; CHILDREN }; };
    strings = bytearray()

    def prop(name, value):
        key = name.encode() + b'\0'
        if key not in strings:
            strings.extend(key)
        return struct.pack('>III', 3, len(value), strings.index(key)) + pad4(value)

    struct_block = struct.pack('>I', 1) + bytes(4) + struct.pack('>I', 1) + pad4(b'reserved-memory\0')
    struct_block += prop('#address-cells', struct.pack('>I', 2)) + prop('#size-cells', struct.pack('>I', 2))
    struct_block += prop('ranges', b'')
    for name, properties in children:
        struct_block += struct.pack('>I', 1) + pad4(name.encode() + b'\0')
        struct_block += b''.join(prop(key, value) for key, value in properties.items()) + struct.pack('>I', 2)
    struct_block += struct.pack('>III', 2, 2, 9)
    strings = bytes(strings)
    off_struct = 40 + 16
    header = struct.pack('>10I', 0xD00DFEED, off_struct + len(struct_block) + len(strings), off_struct,
                         off_struct + len(struct_block), 40, 17, 16, 0, len(strings), len(struct_block))
    return header + bytes(16) + struct_block + strings


def gzip_blob(data):
    compressor = zlib.compressobj(level=6, wbits=31)
    return compressor.compress(data) + compressor.flush()


def make_v4_boot(kernel, ramdisk=b'generic-ramdisk', cmdline=b'console=ttynull'):
    header = bytearray(PAGE)
    struct.pack_into('<8sIIII', header, 0, b'ANDROID!', len(kernel), len(ramdisk), 0x1E0001A7, 1584)
    struct.pack_into('<I', header, 40, 4)
    header[44:44 + len(cmdline)] = cmdline
    body = bytes(header) + kernel + bytes(-len(kernel) % PAGE)
    if ramdisk:
        body += ramdisk + bytes(-len(ramdisk) % PAGE)
    return body


class Compose(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.stage0 = self.root / 'stage0.bin'
        self.stage0.write_bytes(
            b'\x1f\x20\x03\xd5' * 4 + H['STAGE0_META_MAGIC'] + bytes(H['STAGE0_META_BYTES'] - 16 + H['STAGE0_STACK_BYTES'])
        )
        base_board = (REPO / 'boards/erhai/board.toml').read_text(encoding='utf-8')
        self.board = self.root / 'board.toml'
        self.board.write_text(
            base_board.replace('boot_bytes = 0x6000000', f'boot_bytes = {BOARD["boot_bytes"]:#x}'),
            encoding='utf-8',
        )
        self.gop = REPO / 'boards/erhai/gop.toml'

    def test_v2_boot_and_avb_seal_round_trip(self):
        kernel = arm64_image(b'bootshim-payload')
        ramdisk = b'vendor-ramdisk-payload'
        dtb = H['ensure_splash_dtb'](fdt(), BOARD['splash_base'], BOARD['splash_size'])
        addresses = (BOARD['kernel_load'], 0xB7000000, BOARD['kernel_load'] + 0x100000, 0)

        raw = H['write_v2_boot'](kernel, ramdisk, dtb, b'rdinit=/init erhai.root=x', 0x1E0001A7, addresses)
        parts = H['read_v2_boot'](raw)
        self.assertFalse(parts['compressed'])
        self.assertEqual(parts['kernel'], kernel)
        self.assertEqual((parts['ramdisk'], parts['dtb']), (ramdisk, dtb))
        self.assertEqual((parts['cmdline'], parts['version'], parts['addresses']),
                         (b'rdinit=/init erhai.root=x', 0x1E0001A7, addresses))

        packed = H['write_v2_boot'](gzip_blob(kernel) + dtb, ramdisk, b'', b'rdinit=/init', 0x1E0001A7, addresses)
        unpacked = H['read_v2_boot'](packed)
        self.assertTrue(unpacked['compressed'])
        self.assertEqual(unpacked['kernel'], kernel)
        self.assertEqual(unpacked['dtb'], dtb)
        self.assertEqual(unpacked['ramdisk'], ramdisk)

        sealed_path = self.root / 'sealed.img'
        avb_meta = dict(rollback_index=3, rollback_index_location=0, flags=0,
                        props={'com.android.build.boot.os_version': '15'})
        H['seal_boot_image'](raw, BOARD['boot_bytes'], avb_meta, AVBTOOL, sealed_path)
        sealed = sealed_path.read_bytes()
        self.assertEqual(len(sealed), BOARD['boot_bytes'])
        footer = H['parse_avb_footer'](sealed)
        self.assertIsNotNone(footer)
        self.assertEqual(footer['rollback_index'], 3)
        self.assertEqual(footer['props'], {'com.android.build.boot.os_version': '15'})
        tampered = bytearray(sealed)
        tampered[PAGE] ^= 0xFF
        with self.assertRaisesRegex(ValueError, 'AVB payload digest mismatch'):
            H['parse_avb_footer'](bytes(tampered))
        with self.assertRaisesRegex(ValueError, 'insufficient room in boot_a'):
            H['seal_boot_image'](bytes(BOARD['boot_bytes']), BOARD['boot_bytes'], None, AVBTOOL, self.root / 'over.img')
        self.assertFalse((self.root / 'over.img').exists())

    def test_matches_stage0_and_uefi(self):
        linux = arm64_image(b'android-gki-kernel', size=2 * PAGE)
        dtb = H['ensure_splash_dtb'](fdt(), BOARD['splash_base'], BOARD['splash_size'])
        shim = arm64_image(b'uefi-bootshim', size=PAGE, image_size=PAGE, efi_stub=False)
        uefi_path = self.root / 'uefi-esp.img'
        uefi_path.write_bytes(H['write_v2_boot'](shim, b'', dtb, b'', 0, (BOARD['kernel_load'], 0, 0, 0)))

        android_path = self.root / 'android.img'
        H['seal_boot_image'](make_v4_boot(linux), BOARD['boot_bytes'], None, AVBTOOL, android_path)
        hooked_android = self.root / 'hooked-android.img'
        H['hook_boot_image'](
            android_path=android_path, no_android=False, stage0_path=self.stage0, uefi_path=uefi_path,
            output_path=hooked_android, board_path=self.board, gop_path=self.gop, avbtool_path=AVBTOOL,
        )
        hooked_standalone = self.root / 'hooked-standalone.img'
        H['hook_boot_image'](
            android_path=None, no_android=True, stage0_path=self.stage0, uefi_path=uefi_path,
            output_path=hooked_standalone, board_path=self.board, gop_path=self.gop, avbtool_path=AVBTOOL,
        )

        for path, want_android in ((hooked_android, 1), (hooked_standalone, 0)):
            data = path.read_bytes()
            info = H['inspect_hooked_boot'](data)
            self.assertIsNotNone(info)
            self.assertEqual(info['have_android'], want_android)
            self.assertEqual(info['shim'], shim)
            ok, reason = H['matches_stage0_and_uefi'](
                data, stage0_path=self.stage0, uefi_path=uefi_path, board_path=self.board, gop_path=self.gop,
            )
            self.assertTrue(ok, reason)
            self.assertIsNone(reason)

        # Unhooked stock Android v4 and unhooked RAM-installer v2 are rejected.
        self.assertIsNone(H['inspect_hooked_boot'](android_path.read_bytes()))
        ok, reason = H['matches_stage0_and_uefi'](
            android_path.read_bytes(), stage0_path=self.stage0, uefi_path=uefi_path,
            board_path=self.board, gop_path=self.gop,
        )
        self.assertFalse(ok)
        self.assertIn('does not carry the unified Stage 0 boot image', reason)

        ram_v2 = self.root / 'ram.img'
        H['seal_boot_image'](H['write_v2_boot'](arm64_image(b'ram'), b'rd', dtb, b'rdinit=/init', 0,
                             (BOARD['kernel_load'], 0, 0, 0)), BOARD['boot_bytes'], None, AVBTOOL, ram_v2)
        self.assertIsNone(H['inspect_hooked_boot'](ram_v2.read_bytes()))

        # Mismatched stage0, board parameter, BootShim UEFI or corrupt AVB footer are rejected.
        other_stage0 = self.root / 'other-stage0.bin'
        other_stage0.write_bytes(b'\x00' * 16 + self.stage0.read_bytes()[16:])
        ok, reason = H['matches_stage0_and_uefi'](
            hooked_standalone.read_bytes(), stage0_path=other_stage0, uefi_path=uefi_path,
            board_path=self.board, gop_path=self.gop,
        )
        self.assertFalse(ok)
        self.assertIn('Stage 0 binary', reason)

        other_board = self.root / 'other-board.toml'
        other_board.write_text(self.board.read_text(encoding='utf-8').replace('0x9cb00000', '0x9cb01000'),
                               encoding='utf-8')
        ok, reason = H['matches_stage0_and_uefi'](
            hooked_android.read_bytes(), stage0_path=self.stage0, uefi_path=uefi_path,
            board_path=other_board, gop_path=self.gop,
        )
        self.assertFalse(ok)
        self.assertIn('board parameters', reason)

        sdam_board = self.root / 'sdam-board.toml'
        sdam_board.write_text(self.board.read_text(encoding='utf-8').replace('sdam_offset = 0x50', 'sdam_offset = 0x68'),
                              encoding='utf-8')
        ok, reason = H['matches_stage0_and_uefi'](
            hooked_android.read_bytes(), stage0_path=self.stage0, uefi_path=uefi_path,
            board_path=sdam_board, gop_path=self.gop,
        )
        self.assertFalse(ok)
        self.assertIn('board parameters', reason)

        other_uefi = self.root / 'other-uefi.img'
        other_uefi.write_bytes(H['write_v2_boot'](arm64_image(b'other-shim', size=PAGE, image_size=PAGE, efi_stub=False),
                                                  b'', dtb, b'', 0, (BOARD['kernel_load'], 0, 0, 0)))
        ok, reason = H['matches_stage0_and_uefi'](
            hooked_standalone.read_bytes(), stage0_path=self.stage0, uefi_path=other_uefi,
            board_path=self.board, gop_path=self.gop,
        )
        self.assertFalse(ok)
        self.assertIn('board UEFI', reason)

        corrupt = bytearray(hooked_standalone.read_bytes())
        corrupt[PAGE] ^= 0xFF
        ok, reason = H['matches_stage0_and_uefi'](
            bytes(corrupt), stage0_path=self.stage0, uefi_path=uefi_path, board_path=self.board, gop_path=self.gop,
        )
        self.assertFalse(ok)
        self.assertIn('not a valid Stage 0 boot image', reason)

    def test_splash_reservation(self):
        """The bootloader finds /reserved-memory/splash_region; the range is reserved once."""
        base, size = BOARD['splash_base'], BOARD['splash_size']
        reg = struct.pack('>QQ', base, size)
        label = b'cont_splash_region\0'
        dt = runpy.run_path(str(REPO / 'tools/erhai-memory.py'))['nodes']
        cases = [
            (fdt(), {'label': label, 'reg': reg}),
            (fdt(('splash@fc800000', {'reg': reg, 'no-map': b''})), {'label': label, 'reg': reg, 'no-map': b''}),
            (fdt(('splash_region', {'reg': reg})), {'label': label, 'reg': reg}),
        ]
        for source, expected in cases:
            out = H['ensure_splash_dtb'](source, base, size)
            props = dt(out)[0]
            self.assertEqual([path for path in props if path.startswith('/reserved-memory/')], ['/reserved-memory/splash_region'])
            self.assertEqual(props['/reserved-memory/splash_region'], expected)
            self.assertEqual(H['ensure_splash_dtb'](out, base, size), out)
        for source in (fdt(('splash_region', {'reg': struct.pack('>QQ', base, size // 2)})),
                       fdt(('other@fd000000', {'reg': struct.pack('>QQ', base + size // 2, size)})),
                       fdt(('splash@fc800000', {'reg': reg}), ('other@fc800000', {'reg': reg}))):
            with self.assertRaisesRegex(ValueError, 'overlapping splash framebuffer range inconsistently'):
                H['ensure_splash_dtb'](source, base, size)

    def test_read_regular_windows_flags(self):
        import os
        import types
        import unittest.mock
        sample = self.root / 'sample.bin'
        sample.write_bytes(b'\x00\x1a\r\nhello')
        seen_flags = []
        sentinel_binary = 0x8000

        def fake_open(path, flags):
            seen_flags.append(flags)
            return os.open(path, os.O_RDONLY | getattr(os, 'O_BINARY', 0))

        fake_os = types.SimpleNamespace(
            O_RDONLY=os.O_RDONLY,
            O_BINARY=sentinel_binary,
            open=fake_open,
            fdopen=os.fdopen,
            fstat=os.fstat,
        )
        with unittest.mock.patch.dict(H['read_regular'].__globals__, {'os': fake_os}):
            self.assertEqual(H['read_regular'](sample, 64), b'\x00\x1a\r\nhello')
        self.assertEqual(seen_flags, [os.O_RDONLY | sentinel_binary])


if __name__ == '__main__':
    unittest.main()
