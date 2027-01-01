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
    """The chunks SCRIPT reads for {subgraph: [(key_ids, [(key_vals, [(instance, parameter, bytes)])])]}."""
    pool = keys = lookup = names = values = b''
    index = struct.pack('<I', len(subgraphs))
    for subgraph, tables in subgraphs.items():
        index += struct.pack('<2I', subgraph, len(tables))
        for key_ids, entries in tables:
            index += struct.pack('<2I', len(keys), len(lookup))
            keys += struct.pack(f'<{1 + len(key_ids)}I', len(key_ids), *key_ids)
            lookup += struct.pack('<2I', len(key_ids), len(entries))
            for key_vals, rows in entries:
                lookup += struct.pack(f'<{len(key_ids) + 3}I', *key_vals, len(names), len(values), 0)
                names += struct.pack('<I', len(rows))
                values += struct.pack('<I', len(rows))
                for instance, parameter, body in rows:
                    names += struct.pack('<2I', instance, parameter)
                    values += struct.pack('<I', len(pool))
                    pool += struct.pack('<I', len(body)) + body
    chunks = zip(SCRIPT['CHUNKS'], (pool, index, keys, lookup, names, values))
    return bytes(12) + b''.join(name.encode() + struct.pack('<I', len(body)) + body for name, body in chunks)


ON = struct.pack('<I', 1)
SCENE = 0xef000000
ROWS = {SPEAKER: [((7,), [((7,), [(0x4417, 0x10013d11, bytes(4))])]),
                  ((), [((), [(0x4417, 0x10013d11, ON), (0x4417, 0x10013d12, struct.pack('<3I', 5, 6, 7)), (0x4308, 0x11000001, ON), (0x4418, 0x10013d14, ON)])])],
        FEEDBACK: [((), [((), [(0x4079, 0x10013d13, ON)])])],
        OTHER: [((), [((), [(0x4417, 0x10013d12, ON)])])]}
KEYED_ROWS = {SPEAKER: [((SCENE,), [((0,), [(0x4023, 0x10013d11, ON), (0x4023, 0x10013d12, struct.pack('<2I', 9, 10))]),
                                    ((1,), [(0x4023, 0x10013d11, bytes(4))])]),
                        ((), [((), [(0x4023, 0x10013d30, struct.pack('<2I', 108680, 7200000))])])],
              FEEDBACK: [((), [((), [(0x4451, 0x10013d13, ON)])])]}


class Parameters(unittest.TestCase):
    def test_the_modules_defaults_and_nothing_else(self):
        self.assertEqual(list(SCRIPT['blocks'](library(ROWS), [SPEAKER, FEEDBACK])), [
            ['AR_IID_SPK_PROTECTION', '0x10013d11', '4', '0', '0x1', '0'],
            ['AR_IID_SPK_PROTECTION', '0x10013d12', '12', '0', '0x5', '0x6', '0x7', '0'],
            ['AR_IID_SPK_TUNING', '0x10013d14', '4', '0', '0x1', '0'],
            ['AR_IID_SPK_FEEDBACK', '0x10013d13', '4', '0', '0x1', '0']])

    def test_keyed_scene_merges_with_defaults_and_optional_tuning(self):
        self.assertEqual(list(SCRIPT['blocks'](library(KEYED_ROWS), [SPEAKER, FEEDBACK], key=(SCENE, 0), tuning=False)), [
            ['AR_IID_SPK_PROTECTION', '0x10013d11', '4', '0', '0x1', '0'],
            ['AR_IID_SPK_PROTECTION', '0x10013d12', '8', '0', '0x9', '0xa'],
            ['AR_IID_SPK_PROTECTION', '0x10013d30', '8', '0', '0x1a888', '0x6ddd00'],
            ['AR_IID_SPK_FEEDBACK', '0x10013d13', '4', '0', '0x1', '0']])
        with self.assertRaises(ValueError):
            list(SCRIPT['blocks'](library(KEYED_ROWS), [SPEAKER, FEEDBACK], key=(SCENE, 99), tuning=False))
        with self.assertRaises(ValueError):
            list(SCRIPT['blocks'](library(ROWS), [SPEAKER, FEEDBACK], key=(SCENE, 0), tuning=False))
        # tuning=False omits AR_IID_SPK_TUNING even when the stock subgraph includes it, while still checking collisions.
        self.assertEqual(list(SCRIPT['blocks'](library(ROWS), [SPEAKER, FEEDBACK], tuning=False)), [
            ['AR_IID_SPK_PROTECTION', '0x10013d11', '4', '0', '0x1', '0'],
            ['AR_IID_SPK_PROTECTION', '0x10013d12', '12', '0', '0x5', '0x6', '0x7', '0'],
            ['AR_IID_SPK_FEEDBACK', '0x10013d13', '4', '0', '0x1', '0']])
        clash = {SPEAKER: [((), [((), [(0x4023, 0x10013d11, ON), (0x4023, 0x10013d14, ON)])])],
                 FEEDBACK: [((), [((), [(0x4451, 0x10013d13, ON)])])]}
        with self.assertRaisesRegex(ValueError, 'maps one instance to two modules'):
            list(SCRIPT['blocks'](library(clash), [SPEAKER, FEEDBACK], tuning=False))
        dup = {SPEAKER: [((SCENE,), [((0,), [(0x4023, 0x10013d11, ON)])]),
                         ((), [((), [(0x4023, 0x10013d11, ON)])])],
               FEEDBACK: [((), [((), [(0x4451, 0x10013d13, ON)])])]}
        with self.assertRaises(ValueError):
            list(SCRIPT['blocks'](library(dup), [SPEAKER, FEEDBACK], key=(SCENE, 0), tuning=False))
        multi = {SPEAKER: [((SCENE, 0xdead), [((0, 1), [(0x4023, 0x10013d11, ON)])])],
                 FEEDBACK: [((), [((), [(0x4451, 0x10013d13, ON)])])]}
        with self.assertRaisesRegex(ValueError, 'unsupported multi-key table'):
            list(SCRIPT['blocks'](library(multi), [SPEAKER, FEEDBACK], key=(SCENE, 0), tuning=False))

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
            'speaker_mix = [' + ', '.join(['1', '0x00040008'] + ['0'] * 22) + ']\nspeaker_route = [[0, 1, 0, 1]]\n'
        )
        tdm = (Path(__file__).resolve().parent / 'protected-tdm.toml').read_text()
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'ErhaiAudioBoard.h'
            bad = Path(tmp) / 'bad.toml'
            for text, old, new, err in (
                (base, 'amp_channels = [[3, 1, 5], [0, 2, 6]]', 'amp_channels = [[3, 1, 5], [0, 2, 8]]',
                 'amp_channels must be unique slot indices below link_slots'),
                (base, 'amp_channels = [[3, 1, 5], [0, 2, 6]]', 'amp_channels = [[3, 1, 5], [0, 2, 5]]',
                 'amp_channels must be unique slot indices below link_slots'),
                (base, 'speaker_mix = [' + ', '.join(['1', '0x00040008'] + ['0'] * 22) + ']',
                 'speaker_mix = [1, 0x00040008]',
                 'speaker_mix header and length must match link_slots'),
                (base + '\n[audio.protection]\n', '', '',
                 'TDM protection requires feedback_channel_map'),
                (base, 'amp_channels = [[3, 1, 5], [0, 2, 6]]',
                 'amp_channels = [[3, 1, 5], [0, 2, 6]]\namp_attenuation = [0, 0, 0, 0, 0, 0]',
                 'amp_attenuation must have one entry per link slot'),
                (tdm, 'feedback_channel_map = [48, 49, 50, 51, 52, 54, 55, 56]',
                 'feedback_channel_map = [1, 2, 3, 4, 5, 7, 8, 9]',
                 'TDM protection requires feedback_channel_map'),
                (tdm, 'closed_loop_channels = [0, 1, 2, 3]', 'closed_loop_channels = [0, 4]',
                 'closed_loop_channels must be a non-empty subset'),
                (tdm, 'feedback_stack = 0x1e000', 'feedback_stack = 0',
                 'feedback_stack must be positive'),
                (tdm, 'feedback_line = 1', 'feedback_line = 0',
                 'feedback_line must be positive when [audio.protection] is set'),
                (tdm, 'resistance_default = 7000\n', '',
                 'resistance_default must be within resistance'),
                (tdm, 'resistance_default = 7000', 'resistance_default = 9000',
                 'resistance_default must be within resistance'),
            ):
                bad.write_text(text.replace(old, new))
                fail = subprocess.run([sys.executable, str(BOARD_HEADER), str(bad), str(out)],
                                      capture_output=True, text=True)
                self.assertNotEqual(fail.returncode, 0)
                self.assertIn(err, fail.stderr)


if __name__ == '__main__':
    unittest.main()
