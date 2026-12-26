# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The RAM layout rules boot/darwin/ErhaiMemoryFdt.c applies at boot: read a live flattened device tree and
render the board reservations both sides share."""
from pathlib import Path
import re
import runpy
import struct

ROOT = Path(__file__).resolve().parents[1]
PAGE = 4096


def merge(intervals):
    out = []
    for start, end in sorted(intervals):
        if start >= end:
            continue
        if out and start <= out[-1][1]:
            out[-1][1] = max(end, out[-1][1])
        else:
            out.append([start, end])
    return out


def subtract(ranges, holes):
    result = []
    for a, b in merge(ranges):
        for c, d in merge(holes):
            if d <= a or c >= b:
                continue
            if a < c:
                result.append([a, c])
            a = max(a, d)
        if a < b:
            result.append([a, b])
    return result


def nodes(blob):
    magic, size, off, strings, reserves, _, _, _, string_size, struct_size = struct.unpack_from('>10I', blob)
    if magic != 0xd00dfeed or size > len(blob) or off + struct_size > size or strings + string_size > size:
        raise ValueError('Invalid flattened device tree')
    reserved = []
    while True:
        a, n = struct.unpack_from('>QQ', blob, reserves)
        reserves += 16
        if a == n == 0:
            break
        reserved.append([a, a+n])
    props, stack = {}, []
    while True:
        tag, = struct.unpack_from('>I', blob, off)
        off += 4
        if tag == 1:
            end = blob.index(0, off)
            stack.append(blob[off:end].decode())
            off = (end + 4) & ~3
        elif tag == 2:
            stack.pop()
        elif tag == 3:
            n, key = struct.unpack_from('>II', blob, off)
            off += 8
            key = blob[strings+key:blob.index(0, strings+key)].decode()
            props.setdefault('/'.join(stack), {})[key] = blob[off:off+n]
            off = (off+n+3) & ~3
        elif tag == 9:
            return props, reserved
        elif tag != 4:
            raise ValueError('Invalid FDT structure token')


def pairs(data):
    return [[a, a+n] for a, n in struct.iter_unpack('>QQ', data) if n]


def check_cells(prop):
    if any(int.from_bytes(prop[key], 'big') != 2 for key in ('#address-cells', '#size-cells')):
        raise ValueError('Expected two address and two size cells')


def ddr_banks(dt):
    banks = []
    for k, v in dt['/ddr-regions'].items():
        if re.fullmatch(r'region[0-9]+', k):
            banks.extend(pairs(v[:16]))
    return sorted(banks)


def enabled(prop):
    return prop.get('status', b'okay\0').rstrip(b'\0') in (b'ok', b'okay')


def reservations(dt):
    for path, prop in dt.items():
        if path.startswith('/reserved-memory/') and path.count('/') == 2 and 'reg' in prop and enabled(prop):
            yield prop


def check_installer_ramoops(live, target):
    # LinuxFdtTransplant.h takes DDR from ABL but keeps the new installer's reserved-memory.
    dt, _ = nodes(target.read_bytes())
    ranges = []
    for prop in reservations(dt):
        if b'ramoops' in prop.get('compatible', b'').split(b'\0'):
            check_cells(dt['/reserved-memory'])
            ranges.extend(pairs(prop['reg']))
    if not ranges:
        return
    abl, _ = nodes(live.read_bytes())
    if subtract(ranges, ddr_banks(abl)):
        raise ValueError("The new installer's ramoops reservation extends outside this tablet's DDR")


def extract(path):
    dt, retained = nodes(path.read_bytes())
    for node in ('', '/reserved-memory'):
        check_cells(dt[node])
    banks = ddr_banks(dt)
    hlos = []
    for path, prop in dt.items():
        if not enabled(prop):
            continue
        if path.count('/') == 1 and prop.get('device_type') == b'memory\0':
            hlos.extend(pairs(prop['reg']))
    for prop in reservations(dt):
        retained.extend(pairs(prop['reg']))
    layout = physical_layout(banks, hlos, retained)
    return {name: layout[name] for name in ('banks', 'granted', 'reserved')}


def board_reserved_regions(board_cfg=None):
    """Return (ramoops_start, ramoops_size, [(start, end), ...]) for the board."""
    files = runpy.run_path(str(ROOT / 'tools/board.py'))
    dts = files['DTS'].read_text()
    board = dts.split('reserved-memory {', 1)[1].split('\n    };', 1)[0]
    regions = []
    for cells in re.findall(r'\breg\s*=\s*<([^>]+)>', board):
        regions.extend(pairs(struct.pack('>4I', *(int(x, 0) for x in cells.split()))))
    # Android's adspslpi reservation can end inside the image window checked by Sm8750Adsp.
    if board_cfg is None:
        board_cfg = files['CONFIG']
    adsp = board_cfg['adsp']
    regions.append((adsp['image_base'], adsp['image_base'] + adsp['image_size']))
    match = re.search(r'ramoops@[0-9a-f]+\s*\{[^}]*reg\s*=\s*<([^>]+)>', dts)
    ra, rb = pairs(struct.pack('>4I', *(int(x, 0) for x in match[1].split())))[0]
    return ra, rb - ra, regions


def render_board_reserved_header(board_cfg=None):
    """Generate the shared UEFI and DarwinLoader reservations."""
    ra, rsize, regions = board_reserved_regions(board_cfg)
    rows = ',\n'.join(f'    {{{a:#x}ULL, {b:#x}ULL}}' for a, b in regions)
    return (
        '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
        '#ifndef ERHAI_BOARD_RESERVED_H\n'
        '#define ERHAI_BOARD_RESERVED_H\n'
        '#include "ErhaiMemoryFdt.h"\n\n'
        f'#define ERHAI_RAMOOPS_BASE {ra:#x}ULL\n'
        f'#define ERHAI_RAMOOPS_SIZE {rsize:#x}ULL\n'
        f'#define ERHAI_BOARD_RESERVED_COUNT {len(regions)}U\n\n'
        'static const struct em_range kErhaiBoardReserved[ERHAI_BOARD_RESERVED_COUNT] = {\n'
        f'{rows}\n'
        '};\n'
        '#endif\n'
    )


def physical_layout(banks, hlos, reserved):
    retained = list(reserved)
    for rows in (banks, hlos, reserved):
        if any(type(a) is not int or type(b) is not int or not 0 <= a < b < 1 << 64 for a,b in rows):
            raise ValueError('A RAM interval has invalid endpoints')
    banks = sorted(banks)
    if any(b > c for (_,b),(c,_) in zip(banks,banks[1:])):
        raise ValueError('DDR banks overlap')
    # Keep the board minimum even when the live FDT omits or shortens a reservation.
    _, _, fixed = board_reserved_regions()
    retained.extend(fixed)
    hlos = merge(hlos)
    if not banks or not hlos or subtract(hlos, banks):
        raise ValueError('Missing or inconsistent DDR banks and ABL grants')
    held = merge([[a & -PAGE, (b+PAGE-1) & -PAGE] for a,b in retained])
    free = merge([[(a+PAGE-1) & -PAGE, b & -PAGE] for a,b in subtract(hlos, held)])
    low = [row for row in free if row[1] <= 1 << 32]
    high = [row for row in free if row[0] >= 1 << 32]
    if len(low)+len(high) != len(free) or not high:
        raise ValueError('Unexpected low/high DDR layout')
    span = [high[0][0], high[-1][1]]
    if len(banks) > 16 or len(low) > 128:
        raise ValueError("Map exceeds the XNU DDR or outside range capacity")
    if span[0] % (2 << 20):
        raise ValueError('The first high grant is not 2 MiB aligned')
    return dict(banks=banks, granted=hlos, reserved=subtract(hlos, free), main=high,
                excluded=subtract([span], high), outside=low)
