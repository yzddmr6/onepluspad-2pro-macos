#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate board configuration for PianoThermal's PMIC observer."""
import json
from pathlib import Path
import sys
import tomllib

ROLES = ('connector', 'connector2')
board = tomllib.loads(Path(sys.argv[1]).read_text())
connectors = board['thermal']['connectors']
rows = [f'    {{{json.dumps(c["name"])}, {json.dumps(c["label"])}, "", {c["reg"]:#x}, Gen::gen{c["gen"]}, '
        f'{c["decimation"]}, {c["settle_us"]}, Role::{role}}},' for c, role in zip(connectors, ROLES, strict=True)]
Path(sys.argv[2]).write_text('\n'.join([
    '// SPDX-License-Identifier: BSD-2-Clause-Patent',
    '// Generated from boards/erhai/board.toml [thermal].',
    '#pragma once',
    'namespace pianothermal::adc {',
    'constexpr ChannelDesc connectors[] = {', *rows, '};', '}', '']))

pon = board['pon_log']
sid, bases = pon['sid'], pon['sdam_bases']
if (not 0 <= sid <= 15 or len(bases) != 2 or len(set(bases)) != len(bases)
        or any(not 0 < base <= 0xff00 or base % 256 for base in bases)):
    raise ValueError('Invalid PMK8550 PON log SID or SDAM peripheral bases')
base_list = ', '.join(hex(base) for base in bases)
Path(sys.argv[2]).with_name('ErhaiPonBoard.h').write_text(
    '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
    '// Generated from boards/erhai/board.toml [pon_log], in vendor nvmem order.\n'
    f'// {pon["source"]}\n'
    '#pragma once\n#include <stdint.h>\n'
    'namespace erhai {\n'
    f'constexpr uint8_t ponLogSid = {sid};\n'
    f'constexpr uint16_t ponLogBases[] = {{{base_list}}};\n'
    '}\n')
