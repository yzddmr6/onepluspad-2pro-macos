#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The ALU kernels of gpu_microbench stay scalar independent chains with matching FLOP accounting and bounded output."""
from pathlib import Path
import math
import re
import struct
import unittest

REPO = Path(__file__).resolve().parents[2]
SOURCE = REPO / 'userland/bench/snapdragon-hackintosh/tools/perf-suite/gpu_microbench.mm'


def kernel(text, name, next_name):
    start = text.index(f'kernel void {name}(')
    end = text.index(f'kernel void {next_name}(', start)
    return text[start:end]


def loop_body(body):
    start = body.index('for (uint i = 0; i < iters; i++) {') + len('for (uint i = 0; i < iters; i++) {')
    depth, i = 1, start
    while depth:
        depth += {'{': 1, '}': -1}.get(body[i], 0)
        i += 1
    return body[start:i - 1], body[:start] + body[i:]


def f32(v):
    return struct.unpack('<f', struct.pack('<f', v))[0]


def f16(v):
    return struct.unpack('<e', struct.pack('<e', v))[0]


class GpuMicrobenchAlu(unittest.TestCase):
    def test_kernels_are_unrolled_scalar_chains_with_matching_flops(self):
        text = SOURCE.read_text(encoding='utf-8')
        counts = []
        for name, next_name, pointer in (
            ('alu_fp32_fma', 'alu_fp16_fma', 'device float* dst'),
            ('alu_fp16_fma', 'small_noop', 'device half* dst'),
        ):
            body = kernel(text, name, next_name)
            self.assertIn(pointer, body)
            self.assertNotRegex(body, r'device (float4|half4)\*')
            inner, outside = loop_body(body)
            chains = re.findall(r'\b(x\d+) = fma\(\1, a, b\);', inner)
            counts.append(len(chains))
            self.assertIsNone(re.search(r'\bfma\(', outside), name)
            self.assertEqual(sorted(set(chains)), [f'x{i}' for i in range(8)], name)
            for chain in sorted(set(chains)):
                self.assertEqual(chains.count(chain), 8, f'{name}: {chain}')
            self.assertIn('dst[gid] = ' + ' + '.join(f'x{i}' for i in range(8)) + ';', body, name)
        self.assertEqual(counts, [64, 64])  # 8 chains x 8 unroll per outer iteration
        fp16 = kernel(text, 'alu_fp16_fma', 'small_noop')
        self.assertIn('half g = half(gid & 15) * 0.001h;', fp16)
        decl = fp16[:fp16.index('for (uint i')]
        seeds = dict(re.findall(r'\b(x[0-7]) = ([^,;]+)', decl))
        self.assertEqual(sorted(seeds), [f'x{i}' for i in range(8)])
        for name, seed in seeds.items():
            self.assertTrue(seed.strip().endswith('+ g'), f'{name} = {seed}')
        self.assertIn('id<MTLBuffer> dst32 = [dev newBufferWithLength:elems * 4 options:MTLResourceStorageModeShared];', text)
        self.assertIn('id<MTLBuffer> dst16 = [dev newBufferWithLength:elems * 2 options:MTLResourceStorageModeShared];', text)
        match = re.search(r'double tflops = \(double\)elems \* \(double\)iters \* ([0-9.]+) \* reps', text)
        self.assertIsNotNone(match)
        self.assertEqual(float(match[1]), counts[0] * 2)  # each fma is 2 flops per thread
        self.check_bounded()

    def check_bounded(self):
        text = SOURCE.read_text(encoding='utf-8')
        f32_body = kernel(text, 'alu_fp32_fma', 'alu_fp16_fma')
        m = re.search(r'float a = ([0-9.eE+-]+)f \+ float\(gid & 255\) \* ([0-9.eE+-]+)f;', f32_body)
        a0, da = map(f32, map(float, m.groups()))
        b = f32(float(re.search(r'float b = ([0-9.eE+-]+)f;', f32_body)[1]))
        nums = list(map(float, re.search(r'x0 = ([0-9.eE+-]+)f \+ float\(gid & 255\) \* ([0-9.eE+-]+)f, '
                                         r'x1 = ([0-9.eE+-]+)f, x2 = ([0-9.eE+-]+)f, x3 = ([0-9.eE+-]+)f;', f32_body)
                        .groups() + tuple(re.search(r'x4 = ([0-9.eE+-]+)f, x5 = ([0-9.eE+-]+)f, '
                                                    r'x6 = ([0-9.eE+-]+)f, x7 = ([0-9.eE+-]+)f;', f32_body).groups())))
        for g in (0, 255):
            a, x = f32(a0 + g * da), [f32(nums[0] + g * nums[1])] + [f32(v) for v in nums[2:]]
            for _ in range(1024 * 8):
                x = [f32(f32(v * a) + b) for v in x]
            total = 0.0
            for v in x:
                total = f32(total + v)
            self.assertTrue(math.isfinite(total) and abs(total) < 3.4e38)

        f16_body = kernel(text, 'alu_fp16_fma', 'small_noop')
        m = re.search(r'half a = ([0-9.]+)h, b = ([0-9.]+)h;', f16_body)
        a, b = map(lambda v: f16(float(v)), m.groups())
        g_scale = f16(float(re.search(r'half g = half\(gid & 15\) \* ([0-9.]+)h;', f16_body)[1]))
        m = re.search(r'half x0 = ([0-9.]+)h \+ g, x1 = ([0-9.]+)h \+ g, '
                      r'x2 = ([0-9.]+)h \+ g, x3 = ([0-9.]+)h \+ g;', f16_body)
        seeds = list(map(float, m.groups() + re.search(
            r'half x4 = ([0-9.]+)h \+ g, x5 = ([0-9.]+)h \+ g, '
            r'x6 = ([0-9.]+)h \+ g, x7 = ([0-9.]+)h \+ g;', f16_body).groups()))
        totals = []
        for r in range(16):
            g = f16(f16(r) * g_scale)
            x = [f16(f16(v) + g) for v in seeds]
            for _ in range(1024 * 8):
                x = [f16(f16(v * a) + b) for v in x]
            total = 0.0
            for v in x:
                total = f16(total + v)
            self.assertTrue(math.isfinite(total) and abs(total) < 65504)
            totals.append(total)
        self.assertNotEqual(totals[0], totals[15])
        self.assertGreater(len(set(totals)), 1)


if __name__ == '__main__':
    unittest.main()
