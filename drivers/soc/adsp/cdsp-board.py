# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Resolve the CDSP regions from the same physical ownership map as sensors."""
import json


def header(config):
    board = config['cdsp']
    if type(board['live_verified']) is not bool:
        raise ValueError('CDSP live_verified must be a boolean')
    if board['power_domains'] != ['cx', 'mxc', 'nsp']:
        raise ValueError('unexpected CDSP proxy domains')
    if (board['wdog_spi'], board['stop_bit'], board['stop_ack_bit']) != (0x242, 0, 3):
        raise ValueError('unexpected CDSP interrupt or SMP2P stop')
    if (board['clocks'] != ['xo'] or board['dma_coherent'] is not True or
            board['interconnects'] != [[0x166, 0, 7], [0x19, 1, 7]]):
        raise ValueError('unexpected CDSP clock, coherency or interconnect')
    rows = board['compute_cb']
    if [row[0] for row in rows] != [*range(1, 9), 12, 13, 14]:
        raise ValueError('unexpected compute context list')
    for cb, *streams in rows:
        if not streams or any(not (0 < sid <= 0x7fff and mask in (0, 0x20, 0x40))
                              for sid, mask in streams):
            raise ValueError(f'invalid SMMU stream in compute-cb@{cb}')
    # Expand masked pairs to exact SIDs. A repeated match in one context
    # (CB12) is harmless after deduplication. Cross-context matches are not.
    owners = {}
    for cb, *streams in rows:
        for sid, mask in streams:
            for exact in {sid, sid ^ mask}:
                owners.setdefault(exact, set()).add(cb)
    conflicts = {cb for ids in owners.values() if len(ids) > 1 for cb in ids}
    entries = [f'{{{cb}, {sid:#x}, {int(cb in conflicts)}}}'
               for sid, ids in sorted(owners.items()) for cb in sorted(ids)]
    ranges = sorted((base, base + size, name) for name, base, size in config['sensors']['reserved'])
    by_name = {}
    end = 0
    for base, limit, name in ranges:
        if name in by_name or base < end or limit <= base or limit > 1 << 64:
            raise ValueError(f'invalid or overlapping reservation {name}')
        by_name[name] = base, limit - base
        end = limit
    lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '#pragma once']
    lines.append('#define ERHAI_CDSP_STREAMS {' + ', '.join(entries) + '}')
    for key, expected in [('image', 'cdsp'), ('dtb', 'q6-cdsp-dtb'), ('shared', 'global-sync')]:
        if board[key] != expected:
            raise ValueError(f'invalid CDSP {key}')
        base, size = by_name[expected]
        if not base or (base | size) & 4095:
            raise ValueError(f'unaligned CDSP {key}')
        lines += [f'#define ERHAI_CDSP_{key.upper()}_BASE {base:#x}ULL',
                  f'#define ERHAI_CDSP_{key.upper()}_SIZE {size:#x}ULL']
    for key, value in board.items():
        if type(value) is int:
            if not 0 <= value <= 65535:
                raise ValueError(key)
            lines.append(f'#define ERHAI_CDSP_{key.upper()} {value}u')
    lines += [f'#define ERHAI_CDSP_CHANNEL {json.dumps(board["channel"])}',
              f'#define ERHAI_CDSP_VERIFIED {int(board["live_verified"])}']
    return '\n'.join(lines) + '\n'
