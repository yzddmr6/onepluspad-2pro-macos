# SPDX-License-Identifier: GPL-2.0-only
# The hw_platform and platform_subtype names and the formats of the soc0 attributes follow
# Qualcomm's Android socinfo driver: The Linux Foundation, Linaro Ltd. and Qualcomm Innovation Center.
# Origin: https://github.com/MiCode/Xiaomi_Kernel_OpenSource
# 45fb9bd6ae5ba2942fc1d53e4b6b46ef76992f71, drivers/soc/qcom/socinfo.c (tables and show functions).
"""This tablet's sensor pack: its persist registry, its speakers' calibration and its SoC identity with the bundled stock configuration."""
from pathlib import Path, PurePosixPath
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tarfile

REPO = Path(__file__).resolve().parents[2]
ROM = runpy.run_path(str(REPO / 'tools/board.py'))['FIRMWARE'] / 'sensors'
GENERATOR = REPO / 'drivers/soc/sensors/make-erhai-sensor-pack.py'
PACK = 'EFI/DARWIN/erhai-sensors.pack'
SPEAKERS = [('media', 'aw_cali.bin'), ('media', 'aw_cali_f0.bin')]

HW_PLATFORM = {0: 'Unknown', 1: 'Surf', 2: 'FFA', 3: 'Fluid', 4: 'SVLTE_FFA', 5: 'SLVTE_SURF',
               7: 'MDM_MTP_NO_DISPLAY', 8: 'MTP', 9: 'Liquid', 10: 'Dragon', 11: 'QRD', 13: 'HRD', 14: 'DTV',
               21: 'RCM', 23: 'STP', 24: 'SBC', 25: 'ADP', 31: 'HDK', 33: 'ATP', 34: 'IDP', 36: 'WDP', 40: 'CRD'}
QRD = 11
QRD_SUBTYPE = {0: 'QRD', 1: 'SKUAA', 2: 'SKUF', 3: 'SKUAB', 5: 'SKUG'}
SUBTYPE = {0: 'Unknown', 1: 'charm', 2: 'strange', 3: 'strange_2a'}


def need(condition, message):
    if not condition:
        raise ValueError(message)


def soc0(text):
    """The Android /sys/devices/soc0 attributes from the mainline soc0 device and its qcom_socinfo debugfs
    fields, which read the same SMEM socinfo words."""
    values = dict(re.findall(r'^(?:SOC0|SOCINFO) (\w+) (\S+)$', text, re.M))
    need(all(k in values for k in ('soc_id', 'revision', 'hardware_platform', 'hardware_platform_subtype',
                                   'platform_version')), 'The RAM installer reported no SoC identity')
    platform, subtype = int(values['hardware_platform']), int(values['hardware_platform_subtype'])
    need(platform in HW_PLATFORM, f'Unknown hardware platform {platform}')
    if platform == QRD:
        name = 'INVALID' if subtype > max(QRD_SUBTYPE) else QRD_SUBTYPE.get(subtype)
    else:
        name = 'Invalid' if subtype > max(SUBTYPE) else SUBTYPE[subtype]
    need(name is not None, f'Unknown platform subtype {subtype}')
    text = dict(hw_platform=HW_PLATFORM[platform], platform_subtype=name, platform_subtype_id=str(subtype),
                platform_version=str(int(values['platform_version'])), soc_id=values['soc_id'],
                revision=values['revision'])
    return {key: (value + '\n').encode() for key, value in text.items()}


def unpack_registry(archive, root):
    """Regular files and directories under sensors/registry, and the speakers' two files."""
    with tarfile.open(archive) as source:
        for member in source.getmembers():
            path = PurePosixPath(member.name)
            need(not path.is_absolute() and '..' not in path.parts and
                 (path.parts[:2] == ('sensors', 'registry') or path.parts in SPEAKERS and member.isfile()),
                 f'Unexpected sensor registry entry {member.name}')
            need(member.isfile() or member.isdir(), f'Sensor registry entry {member.name} is not a regular file')
            target = root.joinpath(*path.parts)
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(source.extractfile(member).read())


def build(text, stage):
    """Build stage/erhai-sensors.pack from the RAM installer's report and stage/persist.tar."""
    for name in ('persist', 'soc0', 'rom'):
        shutil.rmtree(stage / name, ignore_errors=True)
    unpack_registry(stage / 'persist.tar', stage / 'persist')
    (stage / 'soc0').mkdir()
    for name, value in soc0(text).items():
        (stage / 'soc0' / name).write_bytes(value)
    # The generator reads every file of the configuration tree; the stock files only, without license sidecars.
    shutil.copytree(ROM, stage / 'rom', ignore=shutil.ignore_patterns('*.license'))
    pack = stage / 'erhai-sensors.pack'
    result = subprocess.run([sys.executable, '-I', GENERATOR, '--rom-config', stage / 'rom',
                             '--persist', stage / 'persist', '--soc0', stage / 'soc0', '--out', pack],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    need(result.returncode == 0, 'Sensor pack: ' + result.stdout.strip())
    print(result.stdout.strip(), flush=True)
    return pack


def pack_entries(blob):
    """Paths carried in an SSCPACK1 blob (make-erhai-sensor-pack.py), or None when unreadable."""
    if len(blob) < 32 or blob[:8] != b'SSCPACK1':
        return None
    count, names_len, total, _, _ = struct.unpack_from('<IIQII', blob, 8)
    names_at = 32 + 24 * count
    if total != len(blob) or names_at + names_len > len(blob):
        return None
    return {name.decode('utf-8', 'replace') for name in blob[names_at:names_at + names_len].split(b'\0') if name}
