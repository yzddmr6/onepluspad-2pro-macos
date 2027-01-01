#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
from pathlib import Path
import sys
import tomllib

config = tomllib.loads(Path(sys.argv[1]).read_text())
board = dict(config['keyboard'])
layout = board.pop('layout')
sleep = config['sleep']
board.update(hall_gpio=sleep['hall_gpio'], hall_active_low=int(sleep['hall_active_low']))


def usages(table, low, high):
    pairs = {int(k, 0): v for k, v in table.items()}
    for usage in [*pairs, *pairs.values()]:
        if not low <= usage <= high:
            raise SystemExit(f'keyboard.layout usage {usage:#x} outside {low:#x}..{high:#x}')
    return pairs


# modifier_map[bit]: the modifier bit macOS gets for the cover's modifier bit (0 = Left Control).
modifiers = usages(layout['modifiers'], 0xe0, 0xe7)
modifier_map = [modifiers.get(0xe0 + bit, 0xe0 + bit) - 0xe0 for bit in range(8)]
fn_keys = usages(layout['fn_keys'], 0x01, 0xff)
fn_consumer = usages(layout['fn_consumer'], 0x01, 0x3ff)
for key in fn_consumer.values():
    if key > 0xff:
        raise SystemExit(f'keyboard.layout fn_consumer target {key:#x} is not a keyboard usage')
consumer_keys = usages(layout['consumer_keys'], 0x01, 0x3ff)
for key in consumer_keys.values():
    if key > 0xff:
        raise SystemExit(f'keyboard.layout consumer_keys target {key:#x} is not a keyboard usage')
consumer_map = usages(layout['consumer_map'], 0x01, 0x3ff)

lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '#pragma once', '#include <stdint.h>',
         'namespace erhaiboard {']
for key, value in board.items():
    lines.append(f'constexpr unsigned {key} = {value:#x}u;')
lines.append('constexpr uint8_t modifier_map[8] = {' + ', '.join(map(str, modifier_map)) + '};')
for name in ('fn_key', 'screenshot_key', 'lock_key'):
    key = layout[name]
    if not 0x01 <= key <= 0xff:
        raise SystemExit(f'keyboard.layout {name} {key:#x} outside 0x1..0xff')
    lines.append(f'constexpr uint8_t {name} = {key:#x}u;')
lines.append('constexpr uint8_t fn_keys[][2] = {' +
             ', '.join(f'{{{k:#x}, {v:#x}}}' for k, v in sorted(fn_keys.items())) + '};')
lines.append('constexpr uint16_t fn_consumer[][2] = {' +
             ', '.join(f'{{{k:#x}, {v:#x}}}' for k, v in sorted(fn_consumer.items())) + '};')
lines.append('constexpr uint16_t consumer_keys[][2] = {' +
             ', '.join(f'{{{k:#x}, {v:#x}}}' for k, v in sorted(consumer_keys.items())) + '};')
lines.append('constexpr uint16_t consumer_map[][2] = {' +
             ', '.join(f'{{{k:#x}, {v:#x}}}' for k, v in sorted(consumer_map.items())) + '};')
Path(sys.argv[2]).write_text('\n'.join([*lines, '}', '']))
