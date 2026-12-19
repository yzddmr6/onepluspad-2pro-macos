#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
from pathlib import Path
import sys
import tomllib

board = tomllib.loads(Path(sys.argv[1]).read_text())
panel = board['display']['panel']
touch = board['touch']
tlmm_ranges = board.get('tlmm', {}).get('reserved_ranges', [[36, 4], [74, 1]])
range_init = ', '.join(f'{{{int(start)}u, {int(count)}u}}' for start, count in tlmm_ranges)
width, height = (int(v) for v in panel['active'])
width_mm, height_mm = (int(v) for v in panel['size_mm'])
lines = [
    '// SPDX-License-Identifier: BSD-2-Clause-Patent',
    '#pragma once',
    '#include <stdint.h>',
    'namespace erhaitouchboard {',
    f'constexpr uint32_t tlmm = {int(touch["tlmm"]):#x}u;',
    f'constexpr unsigned miso = {int(touch["miso"])}u, mosi = {int(touch["mosi"])}u, clk = {int(touch["clk"])}u, cs = {int(touch["cs"])}u, irq = {int(touch["irq"])}u;',
    f'constexpr unsigned spi_max_hz = {int(touch["spi_max_hz"])}u;',
    f'constexpr int32_t panel_width = {width};',
    f'constexpr int32_t panel_height = {height};',
    f'constexpr int32_t panel_width_tenths_mm = {width_mm * 10};',
    f'constexpr int32_t panel_height_tenths_mm = {height_mm * 10};',
    'struct TlmmRange { uint16_t start, count; };',
    f'constexpr TlmmRange tlmm_reserved_ranges[] = {{{range_init}}};',
    f'constexpr unsigned tlmm_reserved_range_count = {len(tlmm_ranges)}u;',
    '}',
    '',
]
Path(sys.argv[2]).write_text('\n'.join(lines))
