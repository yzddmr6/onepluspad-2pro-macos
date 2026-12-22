#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the audio drivers' shared board description."""
from pathlib import Path
import sys
import tomllib

board = tomllib.loads(Path(sys.argv[1]).read_text())
lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '#pragma once']
for key, value in board['adsp'].items():
    lines.append(f'#define ERHAI_ADSP_{key.upper()} {value:#x}ULL')
audio = board['audio']
for key in ('tlmm', 'smmu', 'smmu_size', 'tdm_slots', 'sample_rate', 'slot_width'):
    lines.append(f'#define ERHAI_AUDIO_{key.upper()} {audio[key]:#x}U')
def array(key, values):
    lines.append(f'static const unsigned {key}[] = {{' + ', '.join(hex(v) for v in values) + '};')
array('erhai_speaker_mix', audio['speaker_mix'])
array('erhai_speaker_route', [v for row in audio['speaker_route'] for v in row])
array('erhai_tdm_pins', audio['tdm_pins'])
array('erhai_i2c_pins', [p for pair in audio['i2c_pins'] for p in pair])
array('erhai_amp_channels', [n for group in audio['amp_channels'] for n in group])
streams = []
for sid, mask in audio['pcm_stream_groups']:
    subset = mask
    while True:
        streams.append(sid | subset)
        if subset == 0:
            break
        subset = (subset - 1) & mask
array('erhai_audio_sids', sorted(set(streams)))
Path(sys.argv[2]).write_text('\n'.join(lines)+'\n')
