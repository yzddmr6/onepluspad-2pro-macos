#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the native service using the pinned build environment."""
from pathlib import Path
import runpy
here = Path(__file__).resolve().parent
drivers = runpy.run_path('/project/tools/build-support/drivers.py')
drivers['compile_driver']('Sm8750Dp', [here/'Sm8750Dp.cpp', here/'Sm8750DpBridge.cpp', here/'Sm8750DpOut.cpp'],
    [here], descriptor=here/'Sm8750Dp.json')
