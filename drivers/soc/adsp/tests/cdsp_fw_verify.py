#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for drivers/soc/adsp/cdsp-fw-verify.py."""
from pathlib import Path
import runpy
import struct
import tempfile

ROOT = Path(__file__).resolve().parents[4]
MOD = runpy.run_path(str(ROOT / 'drivers/soc/adsp/cdsp-fw-verify.py'))
BOARD = ROOT / 'boards/erhai/board.toml'


def make_elf32_mdt(path: Path, segments: list[tuple[int, int, int, int, int]]) -> None:
    """Build a minimal little-endian ELF32 MDT file.
    Each segment is (p_type, p_paddr, p_filesz, p_memsz, p_flags).
    """
    e_ehsize = 52
    e_phentsize = 32
    e_phnum = len(segments)
    ehdr = struct.pack(
        '<4sBBBBB7sHHIIIIIHHHHHH',
        b'\x7fELF', 1, 1, 1, 0, 0, b'\x00' * 7,
        2, 164, 1, 0, e_ehsize, 0, 0, e_ehsize, e_phentsize, e_phnum, 0, 0, 0,
    )
    phdrs = bytearray()
    for p_type, p_paddr, p_filesz, p_memsz, p_flags in segments:
        phdrs += struct.pack('<IIIIIIII', p_type, 0, p_paddr, p_paddr, p_filesz, p_memsz, p_flags, 4096)
    path.write_bytes(ehdr + phdrs)


def write_valid_pair(d: Path) -> None:
    # Relocatable DTB (fits q6-cdsp-dtb 0x80000) and main CDSP (fits cdsp 0x1e00000)
    make_elf32_mdt(d / 'cdsp_dtb.mdt', [
        (1, 0x0, 64, 4096, 0x08000004),  # PT_LOAD | RELOCATABLE
    ])
    (d / 'cdsp_dtb.b00').write_bytes(b'\xaa' * 64)
    make_elf32_mdt(d / 'cdsp.mdt', [
        (0, 0x0, 32, 0, 0x02000000),      # hash segment (non-load)
        (1, 0x0, 128, 0x20000, 0x08000005),
        (1, 0x20000, 0, 0x10000, 0x08000006),  # BSS-only segment (no .b02 required)
    ])
    (d / 'cdsp.b00').write_bytes(b'\xbb' * 32)
    (d / 'cdsp.b01').write_bytes(b'\xcc' * 128)


def main() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        write_valid_pair(d)
        res = MOD['verify_mdt_pair'](d, BOARD)
        assert res['cdsp_dtb']['checked_blobs'] == 1
        assert res['cdsp']['checked_blobs'] == 2
        assert res['cdsp']['span'] == 0x30000
        assert MOD['main'](['cdsp-fw-verify.py', str(d), str(BOARD)]) == 0

        # 1. Truncated split segment must fail.
        (d / 'cdsp.b01').write_bytes(b'\xcc' * 127)
        try:
            MOD['verify_mdt_pair'](d, BOARD)
            raise AssertionError('expected size mismatch failure')
        except ValueError as exc:
            assert 'size 127' in str(exc)

        # 2. Missing split segment must fail.
        (d / 'cdsp.b01').unlink()
        try:
            MOD['verify_mdt_pair'](d, BOARD)
            raise AssertionError('expected missing blob failure')
        except FileNotFoundError:
            pass

        # 3. Span exceeding board reservation must fail.
        write_valid_pair(d)
        make_elf32_mdt(d / 'cdsp_dtb.mdt', [
            (1, 0x0, 64, 0x100000, 0x08000004),  # > 0x80000 reservation
        ])
        try:
            MOD['verify_mdt_pair'](d, BOARD)
            raise AssertionError('expected span overflow failure')
        except ValueError as exc:
            assert 'exceeds' in str(exc)

        # 4. Non-relocatable segment outside board reservation must fail.
        write_valid_pair(d)
        make_elf32_mdt(d / 'cdsp.mdt', [
            (1, 0x10000000, 128, 0x10000, 0x00000005),  # not relocatable, wrong phys base
        ])
        (d / 'cdsp.b00').write_bytes(b'\xcc' * 128)
        try:
            MOD['verify_mdt_pair'](d, BOARD)
            raise AssertionError('expected non-relocatable bounds failure')
        except ValueError as exc:
            assert 'outside' in str(exc)

        # 5. Bad ELF magic must fail.
        (d / 'cdsp.mdt').write_bytes(b'NOT_ELF' + b'\x00' * 64)
        try:
            MOD['verify_mdt_pair'](d, BOARD)
            raise AssertionError('expected bad magic failure')
        except ValueError as exc:
            assert 'ELF magic' in str(exc)

    print('CDSP_FW_VERIFY_TEST_PASS')


if __name__ == '__main__':
    main()
