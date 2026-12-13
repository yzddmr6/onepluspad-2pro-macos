#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile both WCN7860 native modules against the current kernel's compiler recipes."""
from pathlib import Path
import runpy
import subprocess
import sys

PROJECT = Path('/project')
ERHAI = PROJECT / 'drivers/soc/wifi'
WORK = Path('/build/wifi')
WIFI = ERHAI / 'PianoWifi'
driver = runpy.run_path(str(PROJECT / 'tools/build-support/drivers.py'))
WORK.mkdir(exist_ok=True)
scanner = WORK / 'macho-inventory'
subprocess.run(['gcc', '-O2', PROJECT / 'image/macho_inventory.c', '-o', scanner], check=True)
helper = WORK / 'install/usr/local/libexec/piano-wifi-supplicant'
inventory = WORK / 'supplicant-signature.bin'
with inventory.open('wb') as out:
    subprocess.run([scanner, helper.parent], stdout=out, check=True)
sys.path.insert(0, str(PROJECT / 'image'))
from trust_gate import inventory_records
record, = (r for r in inventory_records(inventory) if Path(r['path']) == helper)
if record['hash_type'] != 2 or record['cpu'] != 0x0100000c:
    raise ValueError('The Wi-Fi handshake helper needs an arm64 SHA-256 CodeDirectory')
octets = ', '.join(f'0x{byte:02x}' for byte in bytes.fromhex(record['cdhash']))
(WORK / 'PianoWifiSupplicantHash.h').write_text(f'constexpr uint8_t kPianoWifiSupplicantHash[] = {{{octets}}};\n')
subprocess.run([sys.executable, ERHAI / 'board-header.py', PROJECT / 'boards/erhai/board.toml',
                WORK / 'ErhaiWifiBoard.h'], check=True)
includes = [WORK, WIFI, ERHAI / 'include', PROJECT / 'drivers/soc/power/include', driver['INCLUDE']]
driver['compile_driver']('PianoWifi', [WIFI / 'PianoWifi.cpp', ERHAI / 'WifiFirmware.cpp', WIFI / 'WifiQrtr.c',
                        WIFI / 'WifiProfileFile.c'], includes, descriptor=ERHAI / 'PianoWifi.json')
driver['compile_driver']('PianoWifiEthernet', [WIFI / 'PianoWifiEthernet.cpp'], includes,
                         descriptor=ERHAI / 'PianoWifiEthernet.json')
