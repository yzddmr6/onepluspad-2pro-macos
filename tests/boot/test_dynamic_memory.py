#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host ASan+UBSan oracle tests for boot/darwin/ErhaiMemoryFdt.c and dynamic ADT memory patching."""
import json
from pathlib import Path
import re
import runpy
import struct
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
MEMORY = runpy.run_path(str(REPO / 'tools/erhai-memory.py'))
ORACLE = runpy.run_path(str(REPO / 'tests/boot/memory_oracle.py'))
LIVE_16G = REPO / 'tests/linux_uefi/fixtures/android-live-sanitized.dtb'
ROW_RE = re.compile(r'\s*\{"([^"]+)",\s*(0x[0-9a-fA-F]+)\w*,\s*(0x[0-9a-fA-F]+)\w*,\s*(.+?)\},?\s*$')


def board_table_text():
    patch = (REPO / 'firmware/erhai/uefi-erhai.patch').read_text()
    body = patch.split('+++ b/Platforms/OnePlus/erhaiPkg/Library/MemoryMapLib/MemoryMapLib.c\n', 1)[1]
    body = body.split('\ndiff --git', 1)[0].splitlines()[1:]
    return ''.join(line[1:] + '\n' for line in body if line.startswith('+'))


def parse_base_regions(text):
    rows = []
    idx = 0
    for line in text.splitlines():
        m = ROW_RE.fullmatch(line)
        if not m:
            continue
        name, addr, size, attrs = m.groups()
        a = int(addr, 16)
        b = a + int(size, 16)
        if name == 'DXE_Heap':
            kind = 2
        elif name in ('Kernel', 'PIL_Reserved'):
            kind = 3
        elif any(w in attrs.split(',')[0] for w in ('NoHob', 'AddDev')) or re.search(r'\b(Reserv|RtData|RtCode|MmIO)\b', attrs):
            kind = 1
        else:
            kind = 0
        rows.append((a, b, kind, idx, name, attrs))
        idx += 1
    return rows


def build_fdt(nodes_spec, *, mem_reserves=(), magic=0xd00dfeed):
    """Build a valid big-endian FDT blob from a nested (name, props_list, children_list) tree."""
    strings = bytearray()
    str_cache = {}

    def str_off(s):
        if s not in str_cache:
            str_cache[s] = len(strings)
            strings.extend(s.encode('ascii') + b'\0')
        return str_cache[s]

    struct_buf = bytearray()

    def emit(node):
        name, props, children = node
        struct_buf.extend(struct.pack('>I', 1))
        raw_name = name.encode('ascii') + b'\0'
        struct_buf.extend(raw_name + bytes(-len(raw_name) % 4))
        for k, v in props:
            struct_buf.extend(struct.pack('>III', 3, len(v), str_off(k)))
            struct_buf.extend(v + bytes(-len(v) % 4))
        for child in children:
            emit(child)
        struct_buf.extend(struct.pack('>I', 2))

    emit(nodes_spec)
    struct_buf.extend(struct.pack('>I', 9))

    rsv_buf = bytearray()
    for a, n in mem_reserves:
        rsv_buf.extend(struct.pack('>QQ', a, n))
    rsv_buf.extend(struct.pack('>QQ', 0, 0))

    off_rsv = 40
    off_struct = off_rsv + len(rsv_buf)
    off_strings = off_struct + len(struct_buf)
    totalsize = off_strings + len(strings)
    hdr = struct.pack('>10I', magic, totalsize, off_struct, off_strings, off_rsv,
                      17, 16, 0, len(strings), len(struct_buf))
    return bytes(hdr + rsv_buf + struct_buf + strings)


def u32(v):
    return struct.pack('>I', v)


def reg_pairs(*pairs):
    return b''.join(struct.pack('>QQ', a, n) for a, n in pairs)


def make_adt_node(props, children=()):
    out = [struct.pack('<II', len(props), len(children))]
    for k, v in props:
        out.append(struct.pack('<32sI', k.encode('ascii'), len(v)))
        out.append(v)
        out.append(bytes(-len(v) % 4))
    for ch in children:
        out.append(ch)
    return b''.join(out)


def parse_adt_chosen(blob):
    def walk(off, depth):
        nprops, nchild = struct.unpack_from('<II', blob, off)
        off += 8
        props = {}
        for _ in range(nprops):
            name, length = struct.unpack_from('<32sI', blob, off)
            val = blob[off + 36:off + 36 + length]
            props[name.rstrip(b'\0').decode('ascii')] = val
            off += 36 + ((length + 3) & ~3)
        found = props if depth == 1 and props.get('name') == b'chosen\0' else None
        for _ in range(nchild):
            sub, off = walk(off, depth + 1)
            if sub is not None:
                found = sub
        return found, off

    chosen, end = walk(0, 0)
    assert end == len(blob), f'ADT length mismatch: {end} != {len(blob)}'
    return chosen


class DynamicMemoryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.tmp.name)
        (cls.root / 'ErhaiBoardReserved.h').write_text(MEMORY['render_board_reserved_header']())
        cls.bin = cls.root / 'test_dynamic_memory'
        subprocess.run([
            'cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
            '-DDARWIN_IDENTITY_HOST_TEST',
            '-I', str(REPO / 'boot/darwin'), '-I', str(cls.root),
            str(REPO / 'boot/darwin/ErhaiMemoryFdt.c'),
            str(REPO / 'boot/darwin/DarwinBundle.c'),
            str(REPO / 'tests/boot/test_dynamic_memory.c'),
            '-o', str(cls.bin),
        ], check=True)
        cls.base_text = board_table_text()
        cls.base_rows = parse_base_regions(cls.base_text)
        cls.base_file = cls.root / 'base.txt'
        cls.base_file.write_text(''.join(f'{a:x} {b:x} {k} {i}\n' for a, b, k, i, _, _ in cls.base_rows))

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_parse(self, dtb_path):
        out = subprocess.check_output([str(self.bin), 'parse', str(dtb_path), str(self.base_file)], text=True)
        return json.loads(out)

    def assert_matches_python_oracle(self, dtb_path):
        extracted = MEMORY['extract'](dtb_path)
        py_layout = MEMORY['physical_layout'](extracted['banks'], extracted['granted'], extracted['reserved'])
        py_fd_text, py_eligible = ORACLE['fd_map'](py_layout, self.base_text)
        py_fd_rows = sorted(
            (int(m[2], 16), int(m[2], 16) + int(m[3], 16))
            for line in py_fd_text.splitlines()
            if (m := ROW_RE.fullmatch(line))
        )

        c = self.run_parse(dtb_path)
        self.assertTrue(c['ok'])
        self.assertTrue(c['plan_ok'])
        self.assertEqual(c['banks'], py_layout['banks'])
        self.assertEqual(c['main'], py_layout['main'])
        self.assertEqual(c['excluded'], py_layout['excluded'])
        self.assertEqual(c['outside'], py_layout['outside'])
        self.assertEqual(c['outside_eligible'], py_eligible)
        self.assertEqual(c['dram_base'], py_layout['banks'][0][0])
        self.assertEqual(c['dram_size'], sum(b - a for a, b in py_layout['banks']))
        self.assertEqual(c['main_base'], py_layout['main'][0][0])
        self.assertEqual(c['main_span'], py_layout['main'][-1][1] - py_layout['main'][0][0])
        self.assertEqual(c['main_usable'], sum(b - a for a, b in py_layout['main']))

        c_fd_rows = sorted((row[0], row[1]) for row in c['fd_rows'])
        self.assertEqual(c_fd_rows, py_fd_rows)

        # Verify no DDR overlaps (SEC ValidateMemoryMap invariant).
        ddr_rows = sorted((s, e) for s, e in c_fd_rows if s >= 0x80000000)
        for (a, b), (x, y) in zip(ddr_rows, ddr_rows[1:]):
            self.assertLessEqual(b, x, f'DDR overlap {a:#x}..{b:#x} vs {x:#x}..{y:#x}')

    def run_find_i2c(self, dtb_path, compatible='oplus,bq27z561-battery'):
        out = subprocess.check_output([str(self.bin), 'find-i2c', str(dtb_path), compatible], text=True)
        return out.strip()

    def test_i2c_device_found_when_enabled(self):
        # The live tree ABL hands on: the boot DTB's __symbols__ point every label a stock overlay targets, here the
        # gauge-id 2 overlays' (erhai_GDPR, erhai-O_EU) qupv3_hub_i2c1, at the disabled /erhai-abl/overlay-sink.
        def tree(node_status=b'okay\0', compatible=b'oplus,bq27z561-battery\0', reg=0x55):
            node = [('status', node_status), ('compatible', compatible), ('reg', u32(reg))]
            return build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('erhai-abl', [('status', b'disabled\0')], [
                    ('overlay-sink', [('status', b'ok\0'), ('#address-cells', u32(1)), ('#size-cells', u32(0))], [
                        ('bq27541-battery@55', node, []),
                    ]),
                ]),
            ]))
        path = self.root / 'gauge.dtb'
        cases = {
            'enabled': (tree(), '85'),
            'later_in_compatible_list': (tree(compatible=b'ti,bq27z561\0oplus,bq27z561-battery\0'), '85'),
            'node_disabled': (tree(node_status=b'disabled\0'), 'none'),
            'other_device': (tree(compatible=b'oplus-maxim\0'), 'none'),
            'prefix_only': (tree(compatible=b'oplus,bq27z561\0'), 'none'),
            'longer_name': (tree(compatible=b'oplus,bq27z561-battery2\0'), 'none'),
            'not_an_i2c_address': (tree(reg=0x80), 'none'),
            'general_call': (tree(reg=0), 'none'),
        }
        for name, (blob, want) in cases.items():
            with self.subTest(name):
                path.write_bytes(blob)
                self.assertEqual(self.run_find_i2c(path), want)
        path.write_bytes(tree()[:-24])
        self.assertEqual(self.run_find_i2c(path), 'none')

    def test_gunyah_queues_found_under_hypervisor(self):
        reg, interrupts = bytes(range(16)), bytes(range(16, 40))

        def tree(parent='hypervisor', name=b'gunyah-resource-manager\0qcom,resource-manager\0', reg=reg, extra=()):
            node = [('reg', reg), ('compatible', name), *extra]
            return build_fdt(('', [], [(parent, [], [('other@0', [('reg', bytes(16))], []), ('rm@1', node, [])])]))
        path = self.root / 'gunyah.dtb'
        irq = [('interrupts', interrupts)]
        cases = {
            'found': (tree(extra=irq), (reg + interrupts).hex()),
            'elsewhere': (tree(parent='soc', extra=irq), 'none'),
            'other_node': (tree(name=b'gunyah-message-queue\0', extra=irq), 'none'),
            'polled_queues': (tree(), 'none'),
            'short_reg': (tree(reg=bytes(8), extra=irq), 'none'),
        }
        for name, (blob, want) in cases.items():
            with self.subTest(name):
                path.write_bytes(blob)
                out = subprocess.check_output([str(self.bin), 'find-gunyah', str(path)], text=True)
                self.assertEqual(out.strip(), want)

    def test_real_16gb_live_fdt_matches_python_bit_for_bit(self):
        self.assert_matches_python_oracle(LIVE_16G)

    def test_live_adsp_reservation_cannot_shrink_the_firmware_window(self):
        cells = [('#address-cells', u32(2)), ('#size-cells', u32(2))]
        low = (0x80000000, 0x80000000)
        high = (0x880000000, 0x280000000)
        path = self.root / 'adsp.dtb'
        # Android vendor_boot can report 76.5 MiB. Erhai Linux reserves 80.5 MiB.
        for size, end in ((0x4c80000, 0xa3e80000), (0x5100000, 0xa3f00000)):
            with self.subTest(size=hex(size)):
                path.write_bytes(build_fdt(('', cells, [
                    ('ddr-regions', [('region0', reg_pairs(low)), ('region1', reg_pairs(high))], []),
                    ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs(low, high))], []),
                    ('reserved-memory', cells, [
                        ('adspslpi@9ee00000', [('reg', reg_pairs((0x9ee00000, size)))], []),
                    ]),
                ])))
                self.assert_matches_python_oracle(path)
                layout = self.run_parse(path)
                for key in ('outside', 'outside_eligible'):
                    runs = layout[key]
                    self.assertFalse(any(a < end and b > 0x9ee00000 for a, b in runs), key)
                    self.assertIn(end, [a for a, _ in runs], key)

    def test_synthetic_12gb_8gb_and_multihole_fdts_match_python(self):
        # 12 GB SKU: 2 GiB low + 10 GiB high with ramoops hole near top.
        fdt_12g = build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
            ('ddr-regions', [
                ('region0', reg_pairs((0x80000000, 0x80000000)) + b'\x00' * 16),
                ('region1', reg_pairs((0x880000000, 0x280000000)) + b'\x00' * 16),
                ('other-prop', b'ignored\0'),
            ], []),
            # Deliberately put reg BEFORE device_type and status to test arbitrary property order.
            ('memory@80000000', [
                ('reg', reg_pairs((0x80000000, 0x80000000), (0x880000000, 0x280000000))),
                ('device_type', b'memory\0'),
                ('status', b'okay\0'),
            ], []),
            ('memory@disabled', [
                ('device_type', b'memory\0'),
                ('status', b'disabled\0'),
                ('reg', reg_pairs((0x1000000000, 0x40000000))),
            ], []),
            ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('pil@8ba00000', [('reg', reg_pairs((0x8ba00000, 0x18480000)))], [
                    ('nested-child', [('reg', reg_pairs((0x880000000, 0x1000000)))], []),
                ]),
                ('disabled-resv@900000000', [
                    ('reg', reg_pairs((0x900000000, 0x10000000))),
                    ('status', b'disabled\0'),
                ], []),
            ]),
        ]), mem_reserves=[(0x81a00000, 0x40000)])
        p12 = self.root / 'fdt_12g.dtb'
        p12.write_bytes(fdt_12g)
        self.assert_matches_python_oracle(p12)

        # 8 GB SKU with zero high excluded holes (contiguous main span).
        fdt_8g = build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
            ('ddr-regions', [
                ('region0', reg_pairs((0x80000000, 0x80000000))),
                ('region1', reg_pairs((0x880000000, 0x180000000))),
            ], []),
            ('memory', [
                ('device_type', b'memory\0'),
                ('reg', reg_pairs((0x80000000, 0x80000000), (0x880000000, 0x180000000))),
            ], []),
            ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('unaligned@90000123', [('reg', reg_pairs((0x90000123, 0x1234)))], []),
            ]),
        ]))
        p8 = self.root / 'fdt_8g.dtb'
        p8.write_bytes(fdt_8g)
        self.assert_matches_python_oracle(p8)
        self.assertEqual(self.run_parse(p8)['excluded'], [])

        # Multi-hole high DDR with two holes + overlapping reservations.
        fdt_holes = build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
            ('ddr-regions', [
                ('region0', reg_pairs((0x80000000, 0x80000000))),
                ('region1', reg_pairs((0x880000000, 0x380000000))),
            ], []),
            ('memory', [
                ('device_type', b'memory\0'),
                ('status', b'ok\0'),
                ('reg', reg_pairs((0x80000000, 0x80000000), (0x880000000, 0x380000000))),
            ], []),
            ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('hole1@900000000', [('reg', reg_pairs((0x900000000, 0x200000)))], []),
                ('hole1b@900100000', [('reg', reg_pairs((0x900100000, 0x300000)))], []),
                ('hole2@a00000000', [('reg', reg_pairs((0xa00000000, 0x10000)))], []),
            ]),
        ]))
        ph = self.root / 'fdt_holes.dtb'
        ph.write_bytes(fdt_holes)
        self.assert_matches_python_oracle(ph)
        self.assertGreaterEqual(len(self.run_parse(ph)['excluded']), 2)

    def test_malformed_and_adversarial_fdts_rejected_cleanly(self):
        cases = {
            'bad_magic': build_fdt(('', [], []), magic=0xdeadbeef),
            'truncated': b'\xd0\x0d\xfe\xed\x00\x00\x00\x40' + b'\x00' * 12,
            'missing_reserved_memory': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [('region0', reg_pairs((0x80000000, 0x80000000)))], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x80000000, 0x80000000)))], []),
            ])),
            'wrong_addr_cells': build_fdt(('', [('#address-cells', u32(1)), ('#size-cells', u32(2))], [
                ('ddr-regions', [('region0', reg_pairs((0x80000000, 0x80000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'overlapping_banks': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [
                    ('region0', reg_pairs((0x80000000, 0x90000000))),
                    ('region1', reg_pairs((0x100000000, 0x200000000))),
                ], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x80000000, 0x80000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'hlos_outside_banks': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [('region0', reg_pairs((0x80000000, 0x80000000)))], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x880000000, 0x100000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'straddles_4gib': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [('region0', reg_pairs((0x80000000, 0x180000000)))], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x80000000, 0x180000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'unaligned_main_base': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [
                    ('region0', reg_pairs((0x80000000, 0x80000000))),
                    ('region1', reg_pairs((0x880001000, 0x100000000))),
                ], []),
                ('memory', [('device_type', b'memory\0'),
                            ('reg', reg_pairs((0x80000000, 0x80000000), (0x880001000, 0x100000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
            'u64_overflow': build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
                ('ddr-regions', [('region0', reg_pairs((0xfffffffffffff000, 0x2000)))], []),
                ('memory', [('device_type', b'memory\0'), ('reg', reg_pairs((0x80000000, 0x80000000)))], []),
                ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            ])),
        }
        for name, blob in cases.items():
            with self.subTest(case=name):
                p = self.root / f'bad_{name}.dtb'
                p.write_bytes(blob)
                self.assertFalse(self.run_parse(p)['ok'], f'expected rejection for {name}')

    def test_darwin_adt_set_chosen_property_matches_python_update_adt(self):
        # Construct a realistic ADT with sibling before/after /chosen and children under /chosen.
        placeholder_adt = make_adt_node(
            [('name', b'device-tree\0'), ('model', b'Erhai\0')],
            [
                make_adt_node([('name', b'other\0'), ('foo', b'bar\0')]),
                make_adt_node(
                    [('name', b'chosen\0'), ('dram-base', struct.pack('<Q', 0x80000000)),
                     ('dram-size', struct.pack('<Q', 0x80000000)), ('keep-me', b'preserved\0')],
                    [make_adt_node([('name', b'memory-map\0'), ('TrustCache', b'\x00' * 16)])],
                ),
                make_adt_node([('name', b'cpus\0')]),
            ],
        )
        adt_in = self.root / 'in.adt'
        adt_out = self.root / 'out.adt'
        adt_in.write_bytes(placeholder_adt)
        subprocess.run([str(self.bin), 'patch-adt', str(LIVE_16G), str(adt_in), str(adt_out)], check=True)

        extracted = MEMORY['extract'](LIVE_16G)
        py_layout = MEMORY['physical_layout'](extracted['banks'], extracted['granted'], extracted['reserved'])
        py_adt = ORACLE['update_adt'](placeholder_adt, py_layout)

        c_chosen = parse_adt_chosen(adt_out.read_bytes())
        py_chosen = parse_adt_chosen(py_adt)
        self.assertEqual(c_chosen, py_chosen)

    def test_deep_ignored_subtrees_parse_cleanly(self):
        # Verify an FDT with a 20-level unrelated subtree (> EM_MAX_DEPTH=16) parses identically.
        deep = ('leaf', [('prop', u32(1))], [])
        for i in range(20):
            deep = (f'sub-{i}', [('level', u32(i))], [deep])
        fdt = build_fdt(('', [('#address-cells', u32(2)), ('#size-cells', u32(2))], [
            ('ddr-regions', [
                ('region0', reg_pairs((0x80000000, 0x80000000))),
                ('region1', reg_pairs((0x880000000, 0x200000000))),
            ], []),
            ('memory', [('device_type', b'memory\0'),
                        ('reg', reg_pairs((0x80000000, 0x80000000), (0x880000000, 0x200000000)))], []),
            ('reserved-memory', [('#address-cells', u32(2)), ('#size-cells', u32(2))], []),
            deep,
        ]))
        p = self.root / 'deep.dtb'
        p.write_bytes(fdt)
        self.assert_matches_python_oracle(p)


if __name__ == '__main__':
    unittest.main()
