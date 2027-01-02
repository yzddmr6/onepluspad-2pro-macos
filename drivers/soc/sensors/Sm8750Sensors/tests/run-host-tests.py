#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026, Leo Zhang. All rights reserved.
"""Host tests of Sm8750Sensors, all with -Wall -Wextra -Werror and ASan/UBSan (cc from the environment's CC, default cc):

  wire     PaganiSensors' protobuf and SNS vectors (unchanged test), vector 4 framed by Sm8750Power's own QcomQrtr.c
  fixed    the integer float conversions and axis maps (PaganiSensors' test)
  orient   the orientation state machine (PaganiSensors' test)
  rpc      the FastRPC file service and the pack against PaganiSensors' simulated DSP
  bringup  the file service's bring-up after the tablet's first S2 (2026-11-14): Linux's metadata page with every invoke, the init2
           framing ladder, the release after the attach (withheld from a dying DSP), the deadline; and after s1b's alignment fault: the
           DSP's calls at odd offsets (its first, remotectl open "apps_std", byte for byte) with the arena unreadable outside
           SensorsArena.c and every access there checked for natural alignment
  board    SensorsGuard, SensorsPolicy, SensorsClient against a simulated hub, SensorsHealth (Sm8750Power's report), the arena check, a
           declined DSP call, and the independent cross-checks against libqmi, libssc, Linux fastrpc.c and qualcomm/fastrpc
  streams  SensorsStream over Sm8750Rotate's AutoStream (compiled from their package) against a simulated hub
           with the service's message shapes: the requests byte for byte, the light and the accelerometer, off/on cycles, the
           guard, a sleep, generations, the sensor list feeding the streams
  load     SensorsLoad + FatVolume on a FAT32 image made by mtools as build-esp.py makes the ESP
  report   SensorsReport.h: the light's readings merged to the report interval the HID event system sets

Synthetic inputs only: no vendor file, no registry, no calibration of any unit is read or written. Host tests do not establish that the
sensor hub or the DSP answers."""
import os
import runpy
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PKG = HERE.parent
REPO = PKG.parents[3]
POWER = REPO / 'drivers/soc/power/Sm8750Power'
AUTO = PKG.parent / 'Sm8750Rotate'   # AutoStream.c: the streams' off/on lifecycle
INCLUDE = REPO / 'drivers/common/include'
FAT = REPO / 'drivers/common/fat'
CFLAGS = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']


def build(out, name, sources, extra=()):
    exe = out / name
    subprocess.run([os.environ.get('CC', 'cc'), *CFLAGS, *map(str, sources), *extra, '-o', str(exe)], check=True)
    return exe


def run(exe, *args):
    result = subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True)
    text = (result.stdout + result.stderr).strip()
    print(text)
    if result.returncode or not text.splitlines()[-1].startswith('PASS'):
        sys.exit(f'FAIL: {exe.name}')


def sample_pack():
    """A pack as the installer's generator writes it, with made-up contents."""
    return runpy.run_path(str(PKG.parent / 'make-erhai-sensor-pack.py'))['pack']({
        '/vendor/etc/sensors/sns_reg_config': b'version=1\n',
        '/odm/etc/sensor/config/json_list': b'b.json\n',
        '/mnt/vendor/persist/sensors/registry/registry/group_a': b'made-up group a',
        '/sys/devices/soc0/soc_id': b'618\n',
    })


def esp_image(out, data):
    """A FAT32 volume as build-esp.py formats the ESP (4096-byte sectors, one per cluster), the pack at SensorsLoad.h's SL_PATH,
    a damaged copy, a short file and one too big."""
    image = out / 'esp.img'
    mtools = lambda *a: subprocess.run(list(a), check=True, capture_output=True)
    mtools('mformat', '-C', '-F', '-S', '5', '-M', '4096', '-T', '70000', '-h', '1', '-s', '1', '-c', '1', '-i', str(image), '::')
    mtools('mmd', '-i', str(image), '::/EFI', '::/EFI/DARWIN')
    bad = bytearray(data)
    bad[40] ^= 0xff                                   # inside the table: the sum no longer holds
    files = {'erhai-sensors.pack': data, 'bad-sensors.pack': bytes(bad), 'short-sensors.pack': data[:16],
             'big-sensors.pack': data[:32] + bytes(5 << 20)}
    for name, body in files.items():
        (out / name).write_bytes(body)
        mtools('mcopy', '-i', str(image), str(out / name), f'::/EFI/DARWIN/{name}')
    return image


def main():
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        subprocess.run([sys.executable, str(PKG.parent / 'board-header.py'),
                        str(REPO / 'boards/erhai/board.toml'), str(out / 'ErhaiSensorsBoard.h')], check=True)
        board_inc = ['-I', str(out)]
        src = lambda *names: [PKG / n for n in names]
        run(build(out, 'wire', [HERE / 'wire.c', *src('SensorsPb.c', 'SensorsSsc.c'), POWER / 'QcomQrtr.c'],
                  ['-I', str(POWER), *board_inc]))
        run(build(out, 'fixed', [HERE / 'fixed.c', *src('SensorsFixed.c')], ['-lm']))
        run(build(out, 'orient', [HERE / 'orient.c', *src('SensorsOrient.c')], ['-lm']))
        run(build(out, 'rpc', [HERE / 'rpc.c', *src('SensorsRpc.c', 'SensorsArena.c', 'SensorsPack.c')], ['-D_DARWIN_C_SOURCE', '-lpthread']))
        # SAR_CHECK: every arena access reported and checked; the arena unreadable outside SensorsArena.c's functions
        run(build(out, 'bringup', [HERE / 'bringup.c', *src('SensorsRpc.c', 'SensorsArena.c', 'SensorsPack.c')],
                  ['-DSAR_CHECK', '-D_DARWIN_C_SOURCE']))
        run(build(out, 'board', [HERE / 'erhai_board.c', *src('SensorsGuard.c', 'SensorsPolicy.c', 'SensorsFixed.c', 'SensorsOrient.c',
                                                             'SensorsSsc.c', 'SensorsPb.c', 'SensorsRpc.c', 'SensorsArena.c', 'SensorsPack.c',
                                                             'SensorsClient.c'),
                                 POWER / 'QcomQrtr.c'], ['-lm', '-I', str(INCLUDE), '-I', str(POWER), *board_inc]))
        run(build(out, 'streams', [HERE / 'streams.c', *src('SensorsStream.c', 'SensorsSsc.c', 'SensorsPb.c', 'SensorsPolicy.c',
                                                           'SensorsFixed.c', 'SensorsOrient.c', 'SensorsGuard.c', 'SensorsClient.c'),
                                   AUTO / 'AutoStream.c'],
                  ['-lm', '-I', str(PKG), '-I', str(INCLUDE), '-I', str(AUTO), *board_inc]))
        run(build(out, 'load', [HERE / 'load.c', *src('SensorsLoad.c', 'SensorsPack.c'), FAT / 'FatVolume.c'], ['-I', str(FAT), *board_inc]),
            esp_image(out, sample_pack()))
        run(build(out, 'report', [HERE / 'report.c']))
    print('PASS Sm8750Sensors host tests')


if __name__ == '__main__':
    main()
