#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode model profiles from the stock Awinic ACF v1 directory."""
import hashlib
from pathlib import Path
import runpy
import struct
import sys
import tomllib

board = runpy.run_path(str(Path(__file__).resolve().parents[3]/'tools/board.py'))
name = board['CONFIG']['audio']['amp_profile']
pin = next(p for p in tomllib.loads((board['PINS']/'vendor-firmware.lock.toml').read_text())['file'] if p['path']==name)
data = (board['FIRMWARE']/name).read_bytes()
if hashlib.sha256(data).hexdigest() != pin['sha256']:
    raise ValueError('unexpected ACF digest')
size, count, start, version = struct.unpack_from('<4I',data,52)
if int.from_bytes(data[:4],'little')!=0x0a15f908 or version!=1 or size!=count*64 or start+size>len(data):
    raise ValueError('unsupported ACF directory')
profiles = {}
for i in range(count):
    channel, _, _, profile, kind, length, offset, _ = struct.unpack_from('<4H4I',data,start+i*64+20)
    if kind!=4 or profile!=0:
        continue
    n, = struct.unpack_from('<I',data,offset+60)
    if 64+4*n!=length or offset+length>len(data) or channel in profiles:
        raise ValueError('invalid register payload')
    regs = list(struct.iter_unpack('<2H',data[offset+64:offset+length]))
    if regs[-1]==(0xff,0):   # the end mark
        regs.pop()
    if any(reg>=0x70 for reg,_ in regs):
        raise ValueError('preset contains a test/efuse register')
    profiles[channel]=regs
if set(profiles)!=set(range(len(profiles))) or len(set(map(len,profiles.values())))!=1:
    raise ValueError('incomplete music profiles')
if any(ch not in profiles for group in board['CONFIG']['audio']['amp_channels'] for ch in group):
    raise ValueError('ACF profiles do not cover every amp_channels slot')
rows = [', '.join(f'{{0x{r:02x},0x{v:04x}}}' for r,v in profiles[ch]) for ch in range(len(profiles))]
Path(sys.argv[1]).write_text('// SPDX-License-Identifier: LicenseRef-OnePlus-C34-Stock\n'
    'static const struct { unsigned short reg, value; } profile[]['+str(len(profiles[0]))+'] = {\n'
    +''.join('    {'+r+'},\n' for r in rows)+'};\n')
