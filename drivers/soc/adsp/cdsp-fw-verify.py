#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify SM8750 CDSP MDT firmware pairs (cdsp.mdt + cdsp_dtb.mdt) against board.toml.

Used during P02 (modem_a/modem_b firmware audit) before unlocking ERHAI_CDSP_VERIFIED.
Checks ELF32/ELF64 MDT headers, Qualcomm hash/relocatable flags, PT_LOAD span vs
board.toml reserved regions, companion .bNN split-segment presence and exact byte
sizes, and SHA-256 digests without modifying or copying proprietary firmware.
"""
from __future__ import annotations

import hashlib
from pathlib import Path
import struct
import sys
import tomllib

PT_LOAD = 1
PF_QCOM_HASH = 0x02000000  # QCOM_MDT_TYPE_HASH (segment type 2 in p_flags >> 24)
PF_QCOM_TYPE_MASK = 0x07000000
PF_QCOM_RELOCATABLE = 0x08000000


def parse_mdt(mdt_path: Path) -> dict:
    data = mdt_path.read_bytes()
    if len(data) < 52 or data[:4] != b'\x7fELF':
        raise ValueError(f'{mdt_path}: invalid ELF magic')
    ei_class = data[4]
    ei_data = data[5]
    if ei_data != 1:
        raise ValueError(f'{mdt_path}: unsupported endianness {ei_data}')

    if ei_class == 1:
        e_phoff, = struct.unpack_from('<I', data, 28)
        e_phentsize, e_phnum = struct.unpack_from('<HH', data, 42)
        if e_phentsize < 32:
            raise ValueError(f'{mdt_path}: invalid ELF32 phdr size {e_phentsize}')
    elif ei_class == 2:
        if len(data) < 64:
            raise ValueError(f'{mdt_path}: truncated ELF64 header')
        e_phoff, = struct.unpack_from('<Q', data, 32)
        e_phentsize, e_phnum = struct.unpack_from('<HH', data, 54)
        if e_phentsize < 56:
            raise ValueError(f'{mdt_path}: invalid ELF64 phdr size {e_phentsize}')
    else:
        raise ValueError(f'{mdt_path}: unsupported ELF class {ei_class}')

    if e_phnum == 0 or e_phoff + e_phnum * e_phentsize > len(data):
        raise ValueError(f'{mdt_path}: program header table out of bounds')

    segments = []
    relocatable = False
    min_addr = None
    max_addr = 0
    for idx in range(e_phnum):
        off = e_phoff + idx * e_phentsize
        if ei_class == 1:
            p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = \
                struct.unpack_from('<IIIIIIII', data, off)
        else:
            p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
                struct.unpack_from('<IIQQQQQQ', data, off)
        is_hash = (p_flags & PF_QCOM_TYPE_MASK) == PF_QCOM_HASH
        is_load = (p_type == PT_LOAD) and (not is_hash) and (p_memsz > 0)
        if p_filesz > p_memsz and is_load:
            raise ValueError(f'{mdt_path}: seg {idx} filesz {p_filesz} > memsz {p_memsz}')
        if is_load:
            if p_flags & PF_QCOM_RELOCATABLE:
                relocatable = True
            end = p_paddr + p_memsz
            if end < p_paddr:
                raise ValueError(f'{mdt_path}: seg {idx} address overflow')
            min_addr = p_paddr if min_addr is None else min(min_addr, p_paddr)
            max_addr = max(max_addr, end)
        segments.append({
            'index': idx,
            'type': p_type,
            'paddr': p_paddr,
            'filesz': p_filesz,
            'memsz': p_memsz,
            'flags': p_flags,
            'load': is_load,
            'hash': is_hash,
        })

    if min_addr is None:
        raise ValueError(f'{mdt_path}: no PT_LOAD segments found')

    return {
        'path': str(mdt_path),
        'elf_class': 32 if ei_class == 1 else 64,
        'sha256': hashlib.sha256(data).hexdigest(),
        'relocatable': relocatable,
        'min_addr': min_addr,
        'max_addr': max_addr,
        'span': max_addr - min_addr,
        'segments': segments,
    }


def verify_mdt_pair(fw_dir: Path, board_toml: Path, stem: str = 'cdsp') -> dict:
    config = tomllib.loads(board_toml.read_text(encoding='utf-8'))
    reserved = {name: (base, size) for name, base, size in config['sensors']['reserved']}
    targets = [
        (f'{stem}_dtb', config['cdsp']['dtb'], reserved[config['cdsp']['dtb']]),
        (stem, config['cdsp']['image'], reserved[config['cdsp']['image']]),
    ]

    results = {}
    for name, region_name, (region_base, region_size) in targets:
        mdt_path = fw_dir / f'{name}.mdt'
        if not mdt_path.is_file():
            raise FileNotFoundError(f'missing MDT file: {mdt_path}')
        info = parse_mdt(mdt_path)
        if info['span'] > region_size:
            raise ValueError(
                f'{name}.mdt span {info["span"]:#x} exceeds {region_name} reservation {region_size:#x}'
            )
        if not info['relocatable']:
            if info['min_addr'] < region_base or info['max_addr'] > region_base + region_size:
                raise ValueError(
                    f'{name}.mdt non-relocatable range [{info["min_addr"]:#x}, {info["max_addr"]:#x}) '
                    f'outside {region_name} [{region_base:#x}, {region_base + region_size:#x})'
                )

        # Verify companion .bNN split segments for all non-zero filesz segments.
        checked_blobs = 0
        for seg in info['segments']:
            if seg['filesz'] == 0:
                continue
            blob = fw_dir / f'{name}.b{seg["index"]:02d}'
            if not blob.is_file():
                raise FileNotFoundError(f'missing split segment {blob}')
            actual_size = blob.stat().st_size
            if actual_size != seg['filesz']:
                raise ValueError(
                    f'{blob}: size {actual_size} != header p_filesz {seg["filesz"]}'
                )
            checked_blobs += 1

        info['region_name'] = region_name
        info['region_base'] = region_base
        info['region_size'] = region_size
        info['checked_blobs'] = checked_blobs
        results[name] = info
    return results


def main(argv: list[str]) -> int:
    if len(argv) not in (3, 4):
        print(f'Usage: {argv[0]} <modem-image-dir> <board.toml> [stem=cdsp]', file=sys.stderr)
        return 2
    fw_dir = Path(argv[1])
    board_toml = Path(argv[2])
    stem = argv[3] if len(argv) == 4 else 'cdsp'
    try:
        res = verify_mdt_pair(fw_dir, board_toml, stem)
    except Exception as exc:
        print(f'FAIL: {exc}', file=sys.stderr)
        return 1
    for name, info in res.items():
        print(
            f'PASS: {name}.mdt (ELF{info["elf_class"]}, reloc={int(info["relocatable"])}, '
            f'span={info["span"]:#x}/{info["region_size"]:#x} in {info["region_name"]}@{info["region_base"]:#x}, '
            f'blobs={info["checked_blobs"]}, sha256={info["sha256"][:16]}...)'
        )
    return 0


if __name__ == '__main__':
    raise SystemExit(main(sys.argv))
