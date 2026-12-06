#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests for boot/stage0 binary invariants and tools/boot-hook.py."""
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
STAGE0_DIR = REPO / 'boot/stage0'
HOOK_TOOL = REPO / 'tools/boot-hook.py'
AVBTOOL = REPO / 'tools/build-support/avbtool.py'
HOOK = runpy.run_path(str(HOOK_TOOL))
PAGE = 4096

STAGE0_TOML_STANZA = """
[boot.stage0]
mailbox_base = 0x9cb00000
sdam_ppid = 0x071
sdam_offset = 0x60
kernel_load = 0xa8000000
initrd_top = 0xb7fff000
dtb_window = 0x201000
boot_bytes = 0x1000000
charger_bootargs = ["oplusboot.mode=charger", "androidboot.mode=charger"]
recovery_bootargs = ["oplusboot.mode=recovery", "androidboot.mode=recovery"]
"""


def pad(data, alignment=PAGE):
    return data + bytes((-len(data)) % alignment)


def pad4(data):
    return data + bytes((-len(data)) % 4)


def make_arm64_kernel(file_bytes=128 * 1024, image_bytes=192 * 1024, code1=0x14000010, efi_stub=True):
    buf = bytearray((i * 131 + 17) & 0xFF for i in range(file_bytes))
    code0 = 0xFA405A4D if efi_stub else 0xD503201F
    struct.pack_into('<IIQQQ', buf, 0, code0, code1, 0, image_bytes, 0x0A)
    if efi_stub:
        buf[0:2] = b'MZ'
    buf[56:60] = b'ARMd'
    return bytes(buf)


def make_bootshim(size=96 * 1024):
    buf = bytearray((i * 73 + 9) & 0xFF for i in range(size))
    struct.pack_into('<IIQQQ', buf, 0, 0x14000010, 0, 0, size, 0x08)
    buf[56:60] = b'ARMd'
    return bytes(buf)


def make_fdt(*reserved_children):
    strings = bytearray()

    def prop(name, val):
        key = name.encode('ascii') + b'\0'
        if key not in strings:
            strings.extend(key)
        return struct.pack('>III', 3, len(val), strings.index(key)) + pad4(val)

    body = struct.pack('>I', 1) + bytes(4) + struct.pack('>I', 1) + pad4(b'reserved-memory\0')
    body += prop('#address-cells', struct.pack('>I', 2)) + prop('#size-cells', struct.pack('>I', 2))
    body += prop('ranges', b'')
    for name, props in reserved_children:
        body += struct.pack('>I', 1) + pad4(name.encode('ascii') + b'\0')
        for k, v in props.items():
            body += prop(k, v)
        body += struct.pack('>I', 2)
    body += struct.pack('>III', 2, 2, 9)
    off_struct = 56
    hdr = struct.pack('>10I', 0xD00DFEED, off_struct + len(body) + len(strings), off_struct,
                      off_struct + len(body), 40, 17, 16, 0, len(strings), len(body))
    return hdr + bytes(16) + body + bytes(strings)


def make_android_v4(kernel, ramdisk=b'', sig_bytes=0, cmdline=b'console=ttynull bootconfig'):
    hdr = bytearray(1584)
    hdr[:8] = b'ANDROID!'
    struct.pack_into('<4I', hdr, 8, len(kernel), len(ramdisk), 0x1E0001A7, 1584)
    struct.pack_into('<I', hdr, 40, 4)
    hdr[44:44 + len(cmdline)] = cmdline
    struct.pack_into('<I', hdr, 1580, sig_bytes)
    out = bytes(hdr) + bytes(PAGE - len(hdr))
    for section in (kernel, ramdisk, bytes(range(256)) * (sig_bytes // 256)):
        if section:
            out += pad(section)
    return out


def seal_with_avb(raw_img, path, capacity=0x1000000, rollback=7, props=None):
    path.write_bytes(raw_img)
    cmd = [
        sys.executable, str(AVBTOOL), 'add_hash_footer',
        '--image', str(path),
        '--partition_name', 'boot',
        '--partition_size', str(capacity),
        '--algorithm', 'NONE',
        '--hash_algorithm', 'sha256',
        '--salt', '0123456789abcdef' * 4,
        '--rollback_index', str(rollback),
    ]
    for k, v in sorted((props or {}).items()):
        cmd.extend(['--prop', f'{k}:{v}'])
    subprocess.run(cmd, check=True, capture_output=True, text=True)
    return path.read_bytes()


class Stage0AndBootHookTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._build_tmp = tempfile.TemporaryDirectory(prefix='stage0-test.')
        cls.build_dir = Path(cls._build_tmp.name)
        subprocess.run(['make', '-s', '-C', str(STAGE0_DIR), f'OUT={cls.build_dir}'], check=True)
        cls.stage0_obj = cls.build_dir / 'stage0.o'
        cls.stage0_bin = cls.build_dir / 'stage0.bin'
        cls.objdump = 'aarch64-linux-gnu-objdump' if shutil.which('aarch64-linux-gnu-objdump') else 'llvm-objdump'

    @classmethod
    def tearDownClass(cls):
        cls._build_tmp.cleanup()

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='boot-hook-case.')
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        base_board = (REPO / 'boards/erhai/board.toml').read_text(encoding='utf-8')
        # Replace [boot.stage0] so the test controls boot_bytes and mailbox_base deterministically.
        base_board = re.sub(r'(?ms)^\[boot\.stage0\]\n.*?(?=^\[|\Z)', '', base_board).rstrip() + '\n'
        self.board_path = self.work / 'board.toml'
        self.board_path.write_text(base_board + STAGE0_TOML_STANZA, encoding='utf-8')
        shutil.copyfile(REPO / 'boards/erhai/gop.toml', self.work / 'gop.toml')

    def run_cli(self, *args):
        return subprocess.run(
            [sys.executable, str(HOOK_TOOL), '--stage0', str(self.stage0_bin), '--board', str(self.board_path), *args],
            capture_output=True, text=True,
        )

    def test_stage0_binary_invariants(self):
        data = self.stage0_bin.read_bytes()
        rel = subprocess.check_output([self.objdump, '-r', str(self.stage0_obj)], text=True)
        self.assertNotIn('R_AARCH64', rel)

        syms = subprocess.check_output([self.objdump, '-t', str(self.stage0_obj)], text=True)
        starts = [line for line in syms.splitlines() if line.endswith(' _start')]
        self.assertEqual(len(starts), 1)
        self.assertTrue(starts[0].startswith('0000000000000000'))
        self.assertIsNone(re.search(r'\bg\s+(F\s+)?\.text', syms))

        # Entry saves x0..x3, sp, DAIF and masks interrupts before touching anything else.
        words = [int.from_bytes(data[i:i + 4], 'little') for i in range(0, 28, 4)]
        self.assertEqual(words, [0xAA0003F3, 0xAA0103F4, 0xAA0203F5, 0xAA0303F6, 0x910003F7, 0xD53B4238, 0xD5034FDF])

        pos = HOOK['validate_stage0_template'](data)
        self.assertEqual(pos % 16, 0)

        dis = subprocess.check_output([self.objdump, '-d', str(self.stage0_obj)], text=True)
        self.assertIsNone(re.search(r'\s(ldr|str|ldp|stp)\s+q|\sv[0-9]+\.', dis))
        self.assertRegex(dis, r'dc\s+civac')
        for line in dis.splitlines():
            m = re.match(r'\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+(?:adr|b|bl|cbz|cbnz|b\.\w+|tbz|tbnz)\s.*?0x([0-9a-f]+)', line)
            if m:
                self.assertLess(int(m.group(1), 16), len(data))

    def test_android_v4_hook_determinism_and_rehook(self):
        kern = make_arm64_kernel()
        ramdisk = bytes((i * 37 + 5) & 0xFF for i in range(20000))
        props = {
            'com.android.build.boot.os_version': '15',
            'com.android.build.boot.fingerprint': 'qti/sun/sun:15/AP3A.240617.008/178:user/release-keys',
            'com.android.build.boot.security_patch': '2026-07-01',
        }
        android_path = self.work / 'android.img'
        seal_with_avb(make_android_v4(kern, ramdisk, sig_bytes=4096), android_path, props=props)

        shim = make_bootshim()
        uefi_path = self.work / 'uefi.img'
        uefi_path.write_bytes(HOOK['write_v2_boot'](shim, b'', make_fdt(), b'', 0x1E0001A7, (0x8000, 0x1000000, 0x100, 0x1F00000)))

        out1 = self.work / 'hooked1.img'
        res1 = self.run_cli('--android', str(android_path), '--uefi', str(uefi_path), '-o', str(out1))
        self.assertEqual(res1.returncode, 0, res1.stderr)
        bytes1 = out1.read_bytes()
        self.assertEqual(len(bytes1), 0x1000000)

        avb = HOOK['parse_avb_footer'](bytes1)
        self.assertIsNotNone(avb)
        self.assertEqual(avb['props'], props)
        self.assertEqual(avb['rollback_index'], 7)

        # Verify embedded metadata and exact Android kernel recovery.
        ksize = struct.unpack_from('<I', bytes1, 8)[0]
        wrapped = bytes1[PAGE:PAGE + ksize]
        have_android, restored, extracted_shim = HOOK['unhook_kernel'](wrapped)
        self.assertEqual(have_android, 1)
        self.assertEqual(restored, kern)
        self.assertEqual(extracted_shim, shim)
        roff = PAGE + HOOK['align'](ksize)
        self.assertEqual(bytes1[roff:roff + len(ramdisk)], ramdisk)

        # Determinism: fresh run produces byte-identical output.
        out2 = self.work / 'hooked2.img'
        self.assertEqual(self.run_cli('--android', str(android_path), '--uefi', str(uefi_path), '-o', str(out2)).returncode, 0)
        self.assertEqual(out2.read_bytes(), bytes1)

        # Idempotent repeat execution on an already-hooked image (new file and in-place).
        out3 = self.work / 'hooked3.img'
        self.assertEqual(self.run_cli('--android', str(out1), '--uefi', str(uefi_path), '-o', str(out3)).returncode, 0)
        self.assertEqual(out3.read_bytes(), bytes1)
        self.assertEqual(self.run_cli('--android', str(out3), '--uefi', str(uefi_path), '-o', str(out3)).returncode, 0)
        self.assertEqual(out3.read_bytes(), bytes1)

        # Re-hooking an already-hooked image with a new BootShim + updated board parameter equals hooking fresh.
        shim2 = make_bootshim(112 * 1024)
        uefi2_path = self.work / 'uefi2.img'
        uefi2_path.write_bytes(HOOK['write_v2_boot'](shim2, b'', make_fdt(), b'', 0x1E0001A7, (0x8000, 0x1000000, 0x100, 0x1F00000)))
        self.board_path.write_text(
            self.board_path.read_text(encoding='utf-8').replace('sdam_offset = 0x60', 'sdam_offset = 0x50'),
            encoding='utf-8',
        )
        fresh_v2 = self.work / 'fresh_v2.img'
        rehook_v2 = self.work / 'rehook_v2.img'
        self.assertEqual(self.run_cli('--android', str(android_path), '--uefi', str(uefi2_path), '-o', str(fresh_v2)).returncode, 0)
        self.assertEqual(self.run_cli('--android', str(out1), '--uefi', str(uefi2_path), '-o', str(rehook_v2)).returncode, 0)
        self.assertEqual(rehook_v2.read_bytes(), fresh_v2.read_bytes())
        self.assertNotEqual(rehook_v2.read_bytes(), bytes1)

    def test_no_android_mode_and_rehook(self):
        shim = make_bootshim()
        dtb = make_fdt()
        uefi_v2 = self.work / 'esp-loader.img'
        uefi_v2.write_bytes(HOOK['write_v2_boot'](shim, b'', dtb, b'', 0x1E0001A7, (0x8000, 0, 0x100, 0x1F00000)))

        standalone1 = self.work / 'standalone1.img'
        res = self.run_cli('--no-android', '--uefi', str(uefi_v2), '-o', str(standalone1))
        self.assertEqual(res.returncode, 0, res.stderr)
        data1 = standalone1.read_bytes()
        self.assertEqual(len(data1), 0x1000000)

        avb = HOOK['parse_avb_footer'](data1)
        self.assertIsNotNone(avb)
        v2 = HOOK['read_v2_boot'](data1[:avb['original_size']])
        self.assertIsNotNone(v2)
        self.assertIn(b'splash_region\0', v2['dtb'])
        have_android, orig_kern, extracted_shim = HOOK['unhook_kernel'](v2['kernel'])
        self.assertEqual(have_android, 0)
        self.assertIsNone(orig_kern)
        self.assertEqual(extracted_shim, shim)

        # Repeated execution on already-built standalone image (separate output and in-place).
        standalone2 = self.work / 'standalone2.img'
        self.assertEqual(self.run_cli('--no-android', '--uefi', str(standalone1), '-o', str(standalone2)).returncode, 0)
        self.assertEqual(standalone2.read_bytes(), data1)
        self.assertEqual(self.run_cli('--no-android', '--uefi', str(standalone2), '-o', str(standalone2)).returncode, 0)
        self.assertEqual(standalone2.read_bytes(), data1)

        # Raw BootShim + explicit --dtb produces the same standalone kernel and splash DTB.
        raw_shim = self.work / 'shim.bin'
        raw_dtb = self.work / 'board.dtb'
        raw_shim.write_bytes(shim)
        raw_dtb.write_bytes(dtb)
        standalone_raw = self.work / 'standalone_raw.img'
        self.assertEqual(
            self.run_cli('--no-android', '--uefi', str(raw_shim), '--dtb', str(raw_dtb), '-o', str(standalone_raw)).returncode,
            0,
        )
        avb_raw = HOOK['parse_avb_footer'](standalone_raw.read_bytes())
        v2_raw = HOOK['read_v2_boot'](standalone_raw.read_bytes()[:avb_raw['original_size']])
        self.assertEqual(v2_raw['kernel'], v2['kernel'])
        self.assertEqual(v2_raw['dtb'], v2['dtb'])

        # Passing a --no-android image to --android must be refused cleanly.
        bad = self.run_cli('--android', str(standalone1), '--uefi', str(uefi_v2), '-o', str(self.work / 'bad.img'))
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn('expected Android boot image header v4', bad.stderr)

    def test_refusals(self):
        shim = make_bootshim()
        uefi_v2 = self.work / 'esp-loader.img'
        uefi_v2.write_bytes(HOOK['write_v2_boot'](shim, b'', make_fdt(), b'', 0, (0x8000, 0, 0x100, 0x1F00000)))

        # Corrupt AVB payload byte must be refused.
        corrupt = self.work / 'corrupt.img'
        sealed = bytearray(seal_with_avb(make_android_v4(make_arm64_kernel()), corrupt))
        sealed[PAGE + 64] ^= 0x01
        corrupt.write_bytes(sealed)
        res = self.run_cli('--android', str(corrupt), '--uefi', str(uefi_v2), '-o', str(self.work / 'x.img'))
        self.assertNotEqual(res.returncode, 0)
        self.assertIn('AVB payload digest mismatch', res.stderr)
        self.assertFalse((self.work / 'x.img').exists())

        # Symlink output target must be refused without touching target.
        victim = self.work / 'victim.bin'
        victim.write_bytes(b'keep-me')
        link = self.work / 'link.img'
        link.symlink_to(victim)
        res = self.run_cli('--no-android', '--uefi', str(uefi_v2), '-o', str(link))
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(victim.read_bytes(), b'keep-me')

        # mailbox_base outside cvp carveout or not 4 KiB-aligned in board.toml must be refused.
        bad_board = self.work / 'bad-board.toml'
        bad_board.write_text(
            self.board_path.read_text(encoding='utf-8').replace('mailbox_base = 0x9cb00000', 'mailbox_base = 0x9b300000'),
            encoding='utf-8',
        )
        res = subprocess.run(
            [sys.executable, str(HOOK_TOOL), '--no-android', '--stage0', str(self.stage0_bin),
             '--board', str(bad_board), '--uefi', str(uefi_v2), '-o', str(self.work / 'y.img')],
            capture_output=True, text=True,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn('outside cvp', res.stderr)

        unaligned_board = self.work / 'unaligned-board.toml'
        unaligned_board.write_text(
            self.board_path.read_text(encoding='utf-8').replace('mailbox_base = 0x9cb00000', 'mailbox_base = 0x9cb00040'),
            encoding='utf-8',
        )
        res = subprocess.run(
            [sys.executable, str(HOOK_TOOL), '--no-android', '--stage0', str(self.stage0_bin),
             '--board', str(unaligned_board), '--uefi', str(uefi_v2), '-o', str(self.work / 'z.img')],
            capture_output=True, text=True,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn('4 KiB aligned', res.stderr)

        # Out-of-range or reserved PMIC SDAM2 offsets must be refused cleanly.
        for bad_off, needle in (
            (0x38, 'sdam_offset'),
            (0x79, 'sdam_offset'),
            (0x48, 'reserved SDAM'),
            (0x58, 'reserved SDAM'),
            (0x76, 'reserved SDAM'),
        ):
            sdam_bad = self.work / f'sdam-{bad_off:02x}.toml'
            sdam_bad.write_text(
                self.board_path.read_text(encoding='utf-8').replace('sdam_offset = 0x60', f'sdam_offset = {bad_off:#x}'),
                encoding='utf-8',
            )
            res = subprocess.run(
                [sys.executable, str(HOOK_TOOL), '--no-android', '--stage0', str(self.stage0_bin),
                 '--board', str(sdam_bad), '--uefi', str(uefi_v2), '-o', str(self.work / f'sdam-{bad_off:02x}.img')],
                capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn(needle, res.stderr)


if __name__ == '__main__':
    unittest.main()
