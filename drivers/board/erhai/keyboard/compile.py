#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the pogo serial transport and its physical HID clients."""
from pathlib import Path
import runpy
import subprocess
import sys

repo = Path('/project')
local = Path(__file__).resolve().parent
work = Path('/build/keyboard')
work.mkdir(exist_ok=True)
drivers = runpy.run_path(str(repo/'tools/build-support/drivers.py'))
subprocess.run([sys.executable, local/'board-header.py', drivers['BOARD']['TOML'], work/'KeyboardBoard.h'], check=True)
drivers['compile_driver']('ErhaiKeyboard', [local/'ErhaiKeyboard.cpp', local/'KeyboardUart.cpp', drivers['DRIVERS']/'soc/qup/QupDma.cpp', local/'ChargerService.cpp',
                                            local/'PrecisionTouchpad.cpp'],
                          [local, work, drivers['INCLUDE']], descriptor=local/'ErhaiKeyboard.json')
