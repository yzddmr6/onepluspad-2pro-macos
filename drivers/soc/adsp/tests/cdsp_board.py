# SPDX-License-Identifier: BSD-2-Clause-Patent
import runpy
import tomllib
from pathlib import Path

header = runpy.run_path('drivers/soc/adsp/cdsp-board.py')['header']
board = tomllib.loads(Path('boards/erhai/board.toml').read_text())
valid = header(board)
assert 'ERHAI_CDSP_IMAGE_BASE 0x9d200000ULL' in valid
assert 'ERHAI_CDSP_DTB_BASE 0x9eb00000ULL' in valid
assert 'ERHAI_CDSP_VERIFIED 1' in valid
region = next(r for r in board['sensors']['reserved'] if r[0] == 'cdsp')
for obj, field, value in [(region, 2, region[2] + 4096), (region, 1, 0x9d200001),
                          (board['cdsp'], 'live_verified', 'yes'), (board['cdsp'], 'stop_ack_bit', 7),
                          (board['cdsp'], 'compute_cb', board['cdsp']['compute_cb'][:-1]), (board['cdsp'], 'image', 'mpss')]:
    old = obj[field]
    obj[field] = value
    try:
        header(board)
    except ValueError:
        pass
    else:
        raise AssertionError(field)
    obj[field] = old
