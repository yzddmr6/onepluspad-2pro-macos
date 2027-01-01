#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""speaker-parameters.py against a made-up calibration library."""
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest

AUDIO = Path(__file__).resolve().parents[1]
SCRIPT = runpy.run_path(str(AUDIO / 'speaker-parameters.py'), run_name='script')
BOARD_HEADER = AUDIO / 'board-header.py'
SPEAKER, FEEDBACK, OTHER = 0xb0000002, 0xb00000d5, 0xb0000009


def library(subgraphs):
    """The chunks SCRIPT reads for {subgraph: [(keys, [(instance, parameter, bytes)])]}."""
    pool = keys = lookup = names = values = b''
    index = struct.pack('<I', len(subgraphs))
    for subgraph, tables in subgraphs.items():
        index += struct.pack('<2I', subgraph, len(tables))
        for keyed, rows in tables:
            index += struct.pack('<2I', len(keys), len(lookup))
            keys += struct.pack(f'<{1 + len(keyed)}I', len(keyed), *keyed)
            lookup += struct.pack('<2I', len(keyed), 1) + struct.pack(f'<{len(keyed) + 3}I', *keyed, len(names), len(values), 0)
            names += struct.pack('<I', len(rows))
            values += struct.pack('<I', len(rows))
            for instance, parameter, body in rows:
                names += struct.pack('<2I', instance, parameter)
                values += struct.pack('<I', len(pool))
                pool += struct.pack('<I', len(body)) + body
    chunks = zip(SCRIPT['CHUNKS'], (pool, index, keys, lookup, names, values))
    return bytes(12) + b''.join(name.encode() + struct.pack('<I', len(body)) + body for name, body in chunks)


ON = struct.pack('<I', 1)
ROWS = {SPEAKER: [((7,), [(0x4417, 0x10013d11, bytes(4))]),
                  ((), [(0x4417, 0x10013d11, ON), (0x4417, 0x10013d12, struct.pack('<3I', 5, 6, 7)), (0x4308, 0x11000001, ON), (0x4418, 0x10013d14, ON)])],
        FEEDBACK: [((), [(0x4079, 0x10013d13, ON)])],
        OTHER: [((), [(0x4417, 0x10013d12, ON)])]}


class Parameters(unittest.TestCase):
    def test_the_modules_defaults_and_nothing_else(self):
        self.assertEqual(list(SCRIPT['blocks'](library(ROWS), [SPEAKER, FEEDBACK])), [
            ['AR_IID_SPK_PROTECTION', '0x10013d11', '4', '0', '0x1', '0'],
            ['AR_IID_SPK_PROTECTION', '0x10013d12', '12', '0', '0x5', '0x6', '0x7', '0'],
            ['AR_IID_SPK_TUNING', '0x10013d14', '4', '0', '0x1', '0'],
            ['AR_IID_SPK_FEEDBACK', '0x10013d13', '4', '0', '0x1', '0']])

    def test_a_missing_module_stops_the_build(self):
        with self.assertRaises(ValueError):
            list(SCRIPT['blocks'](library(ROWS), [SPEAKER]))
        with self.assertRaises(ValueError):
            list(SCRIPT['blocks'](library(ROWS)[:-3], [SPEAKER, FEEDBACK]))

    def test_board_header_rejects_out_of_range_amp_tables(self):
        base = (
            '[audio]\n'
            'tlmm = 0x0f100000\nsmmu = 0x15000000\nsmmu_size = 0x100000\n'
            'pcm_stream_groups = [[0x1001, 0x80]]\ni2c_pins = [[72, 73], [80, 81]]\n'
            'amp_channels = [[3, 1, 5], [0, 2, 6]]\nlink_pins = [121, 122, 123, 124]\n'
            'link_slots = 8\nslot_width = 32\nsample_rate = 48000\n'
            'speaker_mix = [1, 0x00040008]\nspeaker_route = [[0, 1, 0, 1]]\n'
        )
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'ErhaiAudioBoard.h'
            bad = Path(tmp) / 'bad.toml'
            for patch, err in (
                ('amp_channels = [[3, 1, 5], [0, 2, 8]]', 'amp_channels must be slot indices below link_slots'),
                ('amp_channels = [[3, 1, 5], [0, 2, 6]]\namp_attenuation = [0, 0, 0, 0, 0, 0]',
                 'amp_attenuation must have one entry per link slot'),
            ):
                bad.write_text(base.replace('amp_channels = [[3, 1, 5], [0, 2, 6]]', patch))
                fail = subprocess.run([sys.executable, str(BOARD_HEADER), str(bad), str(out)],
                                      capture_output=True, text=True)
                self.assertNotEqual(fail.returncode, 0)
                self.assertIn(err, fail.stderr)


if __name__ == '__main__':
    unittest.main()
