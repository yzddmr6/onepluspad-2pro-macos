#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the audio drivers' shared board description."""
from pathlib import Path
import sys
import tomllib

board = tomllib.loads(Path(sys.argv[1]).read_text())
lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '#pragma once']
audio = board['audio']
for key in ('tlmm', 'smmu', 'smmu_size', 'link_slots', 'sample_rate', 'slot_width'):
    lines.append(f'#define ERHAI_AUDIO_{key.upper()} {audio[key]:#x}U')
slots = audio['link_slots']
channels = [ch for group in audio['amp_channels'] for ch in group]
if len(set(channels)) != len(channels) or any(ch < 0 or ch >= slots for ch in channels):
    raise ValueError('amp_channels must be unique slot indices below link_slots')
# PARAM_ID_CHMIXER_COEFF (0x0800101f): AudioReach/audioreach-engine modules/processing/channel_mixer/api/chmixer_common_api.h:28-80, 109.
mix = audio['speaker_mix']
num_in = mix[1] >> 16 if len(mix) >= 2 else 0
if (len(mix) < 2 or mix[0] != 1 or (mix[1] & 0xffff) != slots or num_in == 0
        or len(mix) != (4 + slots + num_in + slots * num_in + 1) // 2):
    raise ValueError('speaker_mix header and length must match link_slots')
lines.append(f'#define ERHAI_AUDIO_I2S_LINE {audio.get("i2s_line", 0):#x}U')   # 0: a TDM link
# The protection in the DSP: without it no line comes back and nothing is held down.
protection = audio.get('protection')
if protection is not None:
    closed_loop = protection.get('closed_loop_channels', channels)
    if not closed_loop or len(set(closed_loop)) != len(closed_loop) or not set(closed_loop) <= set(channels):
        raise ValueError('closed_loop_channels must be a non-empty subset of amp_channels')
    protection_mask = sum(1 << ch for ch in closed_loop)
    amp_mask = sum(1 << ch for ch in channels)
    feedforward_mask = amp_mask & ~protection_mask
    tuning = bool(protection.get('tuning', True))
    feedback_stack = protection.get('feedback_stack', 0x2000)
    if feedback_stack <= 0:
        raise ValueError('feedback_stack must be positive')
    # AudioReach/audioreach-graphservices spf/api/modules/hw_intf_cmn_api.h:314-334 (PARAM_ID_HW_EP_SRC_CHANNEL_MAP 0x0800108A): 48..63 or 0.
    feedback_map = protection.get('feedback_channel_map', [])
    if not audio.get('i2s_line', 0):
        if len(feedback_map) != slots or any(c != 0 and not (48 <= c <= 63) for c in feedback_map):
            raise ValueError('TDM protection requires feedback_channel_map of link_slots entries in 0 or 48..63')
    elif feedback_map:
        raise ValueError('feedback_channel_map applies only to TDM protection')
    least, most = protection['resistance']
    resistance_default = protection.get('resistance_default', 0)
    if (feedforward_mask or resistance_default) and not (least <= resistance_default <= most):
        raise ValueError('resistance_default must be within resistance')
    feedback_line, hold_db = protection['feedback_line'], protection['hold_db']
    if feedback_line <= 0:
        raise ValueError('feedback_line must be positive when [audio.protection] is set')
else:
    protection_mask = least = most = resistance_default = feedback_line = hold_db = feedforward_mask = 0
    tuning = False
    feedback_stack = 0x2000
    feedback_map = []
for key, value in (('FEEDBACK_LINE', feedback_line), ('RESISTANCE_MIN', least), ('RESISTANCE_MAX', most),
                   ('RESISTANCE_DEFAULT', resistance_default),
                   ('PROTECTION_MASK', protection_mask), ('FEEDFORWARD_MASK', feedforward_mask),
                   ('TUNING', 1 if tuning else 0),
                   ('FEEDBACK_STACK', feedback_stack), ('HAS_FEEDBACK_MAP', 1 if feedback_map else 0)):
    lines.append(f'#define ERHAI_AUDIO_{key} {value:#x}U')
lines.append(f'#define ERHAI_AUDIO_HOLD_Q15 {round(32768 * 10 ** (-hold_db / 20))}')
def array(key, values):
    lines.append(f'static const unsigned {key}[] = {{' + ', '.join(hex(v) for v in values) + '};')
array('erhai_feedback_channel_map', feedback_map or [0])
attenuation = audio.get('amp_attenuation', [0] * slots)
if len(attenuation) != slots:
    raise ValueError('amp_attenuation must have one entry per link slot')
array('erhai_amp_attenuation', attenuation)
array('erhai_speaker_mix', audio['speaker_mix'])
array('erhai_speaker_route', [v for row in audio['speaker_route'] for v in row])
array('erhai_link_pins', audio['link_pins'])
array('erhai_i2c_pins', [p for pair in audio['i2c_pins'] for p in pair])
resets = audio.get('amp_reset_pins', [[None] * len(group) for group in audio['amp_channels']])
amps = [f'{{{bus}, {0x34 + n:#x}, {channel}, {"~0u" if reset is None else reset}}}'
        for bus, (channels, pins) in enumerate(zip(audio['amp_channels'], resets, strict=True))
        for n, (channel, reset) in enumerate(zip(channels, pins, strict=True))]
lines.append('static const struct { unsigned bus, address, channel, reset; } erhai_amps[] = {' + ', '.join(amps) + '};')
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
