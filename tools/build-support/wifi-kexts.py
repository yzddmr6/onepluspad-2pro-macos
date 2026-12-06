#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile both WCN7860 native modules against the current kernel's compiler recipes."""
from pathlib import Path
import runpy
import subprocess
import sys

PROJECT = Path('/project')
ERHAI = PROJECT / 'drivers/soc/wifi'
NATIVE = ERHAI / 'native'
WORK = Path('/build/wifi')
PACKAGE = WORK / 'kernel-source/package'
WIFI = PACKAGE / 'PianoWifi'
OBJCOPY = '/usr/lib/llvm-21/bin/llvm-objcopy'
DISPATCH = '__ZN15OSMetaClassBase25_RESERVEDOSMetaClassBase3Ev=__ZN15OSMetaClassBase8DispatchE5IORPC'
driver = runpy.run_path(str(PROJECT / 'tools/build-support/drivers.py'))
subprocess.run([sys.executable, ERHAI / 'board-header.py', PROJECT / 'boards/erhai/board.toml',
                WORK / 'ErhaiWifiBoard.h'], check=True)
common_includes = [WORK, WIFI, PACKAGE / 'include', driver['INCLUDE']]
wifi_includes = [*common_includes, NATIVE, NATIVE / 'adoption']
driver['compile_driver'](
    'PianoWifi',
    [
        WIFI / 'PianoWifi.cpp',
        ERHAI / 'WifiFirmware.cpp',
        WIFI / 'WifiQrtr.c',
        WIFI / 'WifiProfileFile.c',
        NATIVE / 'PianoWifiStaStatus.cpp',
        NATIVE / 'FactoryController.cpp',
        NATIVE / 'infra/NativeInfraProtocol.cpp',
        NATIVE / 'infra/NativeStaQueues.cpp',
    ],
    wifi_includes,
    descriptor=ERHAI / 'PianoWifi.json',
)
# Map the XNU header slot-16 placeholder to macOS 26C5035r OSMetaClassBase::Dispatch(IORPC)
# for the three translation units that subclass stock IO80211/IOSkywalk classes.
objects = driver['OUTPUT'] / 'PianoWifi'
for name in ('FactoryController.o', 'NativeInfraProtocol.o', 'NativeStaQueues.o'):
    obj = objects / name
    remapped = obj.with_suffix('.26C5035r.o')
    subprocess.run([OBJCOPY, f'--redefine-sym={DISPATCH}', obj, remapped], check=True)
    remapped.replace(obj)
driver['compile_driver']('PianoWifiEthernet', [WIFI / 'PianoWifiEthernet.cpp'], common_includes,
                         descriptor=ERHAI / 'PianoWifiEthernet.json')
