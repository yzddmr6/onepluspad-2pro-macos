#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the pinned native frontend after the board's audio transport."""
from pathlib import Path
import runpy
import shutil
import subprocess
import tomllib

repo = Path('/project')
local = repo / 'drivers/soc/audio-output'
work = Path('/build/audio')
source = work / 'source/package/PianoAudio'
stage = work / 'output-frontend'
stage.mkdir(exist_ok=True)
channels = tomllib.loads((repo/'boards/erhai/board.toml').read_text())['audio']['capture']['channels']
if channels != 2:
    raise SystemExit('The Erhai capture transport exposes interleaved stereo')
(stage/'ErhaiAudioFrontend.h').write_text('// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
    '#pragma once\nnamespace erhai_frontend { constexpr unsigned inputChannels = '
    + str(channels) + '; }\n')
shutil.copyfile(source / 'PianoAudioDevice.cpp', stage / 'PianoAudioDevice.cpp')
subprocess.run(['patch', '--batch', '-p1', '-d', str(stage), '-i', str(local / 'devices.patch')], check=True)
subprocess.run(['patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', str(stage),
                '-i', str(local / 'serialize-audio-control.patch')], check=True)
drivers = runpy.run_path(str(repo / 'tools/build-support/drivers.py'))
drivers['compile_driver']('ErhaiAudioOutput',
    [local / 'ErhaiAudioOutput.cpp', stage / 'PianoAudioDevice.cpp'],
    [stage, source, drivers['INCLUDE']], descriptor=local / 'ErhaiAudioOutput.json')
