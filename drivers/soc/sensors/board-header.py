#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the sensor driver configuration from the board description."""
import json
import sys
import tomllib
from pathlib import Path


def axis_map(matrix):
    # iio-sensor-proxy and SensorsOrient use opposite vertical screen axes.
    # sfx_accel_ios already negates all three accelerometer components.
    axes = []
    for row, sign in zip(matrix, (1, -1, 1), strict=True):
        if sorted(abs(x) for x in row) != [0, 0, 1]:
            raise ValueError("Expected a signed axis permutation")
        column = next(i for i, x in enumerate(row) if x)
        axes.append(("+" if row[column] * sign > 0 else "-") + "xyz"[column])
    if len({axis[1] for axis in axes}) != 3:
        raise ValueError("Each accelerometer axis must occur once")
    return "a" + "".join(axes)


def main(board, output):
    spec = tomllib.loads(board.read_text())
    sensors = spec["sensors"]
    ranges = sensors["reserved"]
    cdsp = next(row for row in ranges if row[0] == "cdsp")
    entries = [f"    {{0x{base:x}ull, 0x{size:x}ull, {json.dumps(name)}}}"
               for name, base, size in ranges]
    bank = sensors["context_bank"]
    (sid_a, mask_a), (sid_b, mask_b) = sensors["stream_groups"]
    light = sensors.get("light", "ambient_light")
    output.write_text("\n".join([
        "// SPDX-License-Identifier: BSD-2-Clause-Patent", "#pragma once",
        f'#define PS_ACCEL_AXES {json.dumps(axis_map(sensors["mount_matrix"]))}',
        f'#define PS_TYPE_LIGHT {json.dumps(light)}', f'#define PS_LIGHT_RGB {int(light in ("rgb", "wise_rgb"))}',
        f'#define SL_PARTITION {json.dumps(sensors["esp_label"])}',
        f'#define SL_PATH {json.dumps(sensors["esp_path"])}',
        f'#define PS_CONTEXT_BANK {bank}u',
        f'#define PS_STREAM_A 0x{sid_a:x}u', f'#define PS_STREAM_A_MASK 0x{mask_a:x}u',
        f'#define PS_STREAM_B 0x{sid_b:x}u', f'#define PS_STREAM_B_MASK 0x{mask_b:x}u',
        f'#define PS_SMMU_BASE 0x{spec["audio"]["smmu"]:x}ull',
        f'#define PS_SMMU_BYTES 0x{spec["audio"]["smmu_size"]:x}ull',
        f'#define PS_CDSP_BASE 0x{cdsp[1]:x}ull', f'#define PS_CDSP_BYTES 0x{cdsp[2]:x}ull',
        "#define PS_RESERVED_RANGES " + ", ".join(entries), ""]))


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
