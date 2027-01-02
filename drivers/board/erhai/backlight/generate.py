#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Join the panel's factory luminance calibration to its KTZ8868 register codes."""
from pathlib import Path
import re
import sys
import tomllib
import xml.etree.ElementTree as ET
from decimal import Decimal

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def generate(board_path, destination):
    board = tomllib.loads(board_path.read_text())['display']['backlight']
    # The stock panel calibration and the OnePlus register map; their .license files name the sources.
    table = ET.fromstring((HERE / 'vendor/display_brightness_config_P_D.xml').read_bytes()).find('brightness_table')
    body = re.search(rb'backlight_map\s*\[[^\]]*\]\s*=\s*\{([^}]*)\}', (HERE / 'vendor/oplus_bl_ic_ktz8868.h').read_bytes(), re.S)
    codes = [int(x) for x in re.findall(rb'\d+', body[1])]
    rows = []
    high = 0
    for i, line in enumerate(table.findall('level')):
        level, dbv, nits, _ = (Decimal(v.strip()) for v in line.text.split(','))
        if level != i or dbv != i:
            raise ValueError('Unexpected panel calibration index')
        # Small reversals in the factory samples should not dim a rising slider.
        high = max(high, int(round(nits * 65536)))
        rows.append(f'{{{high}u, {codes[i]}}}')
    if len(rows) != 2048 or len(codes) != len(rows) or codes != sorted(codes) or codes[-1] != 2047:
        raise ValueError('Unexpected KTZ8868 calibration dimensions')
    # The table's max is the panel's full SDR brightness, the top of the stock slider; the levels above it are the
    # sunlight boost. A Mac's slider ends at its product maximum (lMaxProduct), so CoreBrightness gets the range up to max.
    least, most = int(table.attrib['min']), int(table.attrib['max'])
    if not 0 < least < most < len(rows):
        raise ValueError('Unexpected panel calibration range')
    pins = ', '.join('{%d, %d}' % tuple(pair) for pair in board['i2c_pins'])
    sinks = sum(1 << bit for bit in board['led_sources'])
    lines = ['// Generated from the Erhai board and stock display calibration.',
             '#include <stdint.h>', f'constexpr uint64_t kTlmm = {board["tlmm"]:#x}ULL;',
             f'constexpr unsigned kPins[2][2] = {{{pins}}};',
             f'constexpr uint8_t kAddress = {board["address"]:#x}, kSinks = {sinks:#x};',
             f'constexpr unsigned kMinLevel = {least}, kLastLevel = {most};',
             f'constexpr unsigned kBootLevel = {board["default_level"]};',
             'struct CalPoint { uint32_t nits; uint16_t code; };',
             'constexpr CalPoint kPanel[] = {']
    lines.extend('    ' + ', '.join(rows[i:i + 6]) + ',' for i in range(0, len(rows), 6))
    destination.write_text('\n'.join([*lines, '};', '']))


if __name__ == '__main__':
    generate(Path(sys.argv[1]), Path(sys.argv[2]))
