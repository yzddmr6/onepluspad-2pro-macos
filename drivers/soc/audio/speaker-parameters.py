#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The stock parameters of the speaker protection, from the stock calibration library (ACDB) of the board, as the parameter blocks the
DSP reads in shared memory (Sm8750AudioReach.h): SpeakerParameters.h. A board without the protection has none."""
import hashlib
from pathlib import Path
import runpy
import struct
import sys
import tomllib

# The parameter that switches each of Awinic's modules on names its instance; ours are Sm8750AudioReach.h's.
MODULES = {0x10013d14: 'AR_IID_SPK_TUNING', 0x10013d11: 'AR_IID_SPK_PROTECTION', 0x10013d13: 'AR_IID_SPK_FEEDBACK'}
CHUNKS = ('POOL', 'CSLU', 'CAKT', 'CDLU', 'CDDE', 'CDDO')


def words(data, at, count):
    return struct.unpack_from(f'<{count}I', data, at)


def library(data):
    """The chunks of a library, by name."""
    chunks, at = {}, 12
    while at < len(data):
        name, size = struct.unpack_from('<4sI', data, at)
        chunks[name.decode()] = data[at + 8:at + 8 + size]
        at += 8 + size
    if at != len(data) or any(name not in chunks for name in CHUNKS):
        raise ValueError('not a calibration library')
    return chunks


def entries(chunks, subgraph, key=None):
    """(nkeys, instance, parameter, bytes) of the subgraph's unkeyed calibration and, when KEY is (id, value), its keyed scene."""
    pool, subgraphs, keys, lookup, names, values = (chunks[name] for name in CHUNKS)
    at = 4
    for _ in range(*words(subgraphs, 0, 1)):
        found, rows = words(subgraphs, at, 2)
        at += 8
        for i in range(rows):
            keyed, table = words(subgraphs, at + 8 * i, 2)
            if found != subgraph:
                continue
            nkeys, = words(keys, keyed, 1)
            key_ids = words(keys, keyed + 4, nkeys) if nkeys else ()
            if nkeys == 0:
                want = ()
            elif key is not None and key_ids == (key[0],):
                want = (key[1],)
            elif key is not None and key[0] in key_ids:
                raise ValueError(f'unsupported multi-key table {key_ids!r} for key {key[0]:#x}')
            else:
                continue
            lnkeys, count = words(lookup, table, 2)
            if lnkeys != nkeys:
                raise ValueError(f'subgraph {subgraph:#x} key count mismatch')
            stride = 4 * (lnkeys + 3)
            matched = []
            for e in range(count):
                entry = table + 8 + e * stride
                if (words(lookup, entry, lnkeys) if lnkeys else ()) == want:
                    matched.append(words(lookup, entry + 4 * lnkeys, 3))
            if len(matched) != 1:
                raise ValueError(f'subgraph {subgraph:#x} has no single entry for key {want}')
            of, to, _ = matched[0]
            if words(names, of, 1) != words(values, to, 1):
                raise ValueError(f'subgraph {subgraph:#x} has mismatched names and values')
            for k in range(*words(names, of, 1)):
                instance, parameter = words(names, of + 4 + 8 * k, 2)
                offset, = words(values, to + 4 + 4 * k, 1)
                size, = words(pool, offset, 1)
                yield nkeys, instance, parameter, pool[offset + 4:offset + 4 + size]
        at += 8 * rows


def blocks(data, subgraphs, key=None, tuning=True):
    """The modules' blocks: instance, parameter, size and no error, then the bytes, each block aligned to 8."""
    chunks = library(data)
    raw = [row for subgraph in subgraphs for row in entries(chunks, subgraph, key)]
    if key is not None and not any(nkeys for nkeys, _, _, _ in raw):
        raise ValueError(f'key {key[0]:#x}={key[1]} not found in subgraphs')
    wanted = MODULES if tuning else {pid: iid for pid, iid in MODULES.items() if iid != 'AR_IID_SPK_TUNING'}
    all_modules = {}
    for _, instance, parameter, _ in raw:
        if parameter in MODULES:
            if instance in all_modules and all_modules[instance] != MODULES[parameter]:
                raise ValueError('the library maps one instance to two modules')
            all_modules[instance] = MODULES[parameter]
    ours = {iid: role for iid, role in all_modules.items() if role in wanted.values()}
    if sorted(ours.values()) != sorted(wanted.values()):
        raise ValueError('the library does not have each module once')
    seen = set()
    for _, instance, parameter, body in raw:
        if instance in ours:
            if (instance, parameter) in seen:
                raise ValueError(f'duplicate parameter {parameter:#x} on instance {instance:#x}')
            seen.add((instance, parameter))
            if len(body) % 4:
                raise ValueError(f'parameter {parameter:#x} is not in words')
            yield [ours[instance], hex(parameter), str(len(body)), '0', *map(hex, words(body, 0, len(body) // 4)), *['0'] * (len(body) // 4 % 2)]


def main(output):
    board = runpy.run_path(str(Path(__file__).resolve().parents[3] / 'tools/board.py'))
    protection = board['CONFIG']['audio'].get('protection')
    rows = [['0']]
    if protection:
        name = protection['library']
        pin = next(p for p in tomllib.loads((board['PINS'] / 'vendor-firmware.lock.toml').read_text())['file'] if p['path'] == name)
        data = (board['FIRMWARE'] / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != pin['sha256']:
            raise ValueError('unexpected calibration library digest')
        rows = list(blocks(data, protection['subgraphs'], key=protection.get('key'), tuning=protection.get('tuning', True)))
    output.write_text('// SPDX-License-Identifier: LicenseRef-OnePlus-C34-Stock\n#pragma once\n#include "Sm8750AudioReach.h"\n'
                      'static const uint32_t erhai_speaker_parameters[] = {\n' + ''.join(f'    {", ".join(row)},\n' for row in rows) + '};\n')


if __name__ == '__main__':
    main(Path(sys.argv[1]))
