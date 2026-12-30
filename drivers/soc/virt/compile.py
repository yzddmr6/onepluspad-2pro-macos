#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the native service using the pinned build environment."""
from pathlib import Path
import runpy
here = Path(__file__).resolve().parent
drivers = runpy.run_path('/project/tools/build-support/drivers.py')
drivers['compile_driver']('Sm8750Gunyah', [here/n for n in ('Sm8750Gunyah.cpp', 'GunyahMachine.cpp', 'GunyahRm.cpp')],
    [here, drivers['INCLUDE']], descriptor=here/'Sm8750Gunyah.json')
