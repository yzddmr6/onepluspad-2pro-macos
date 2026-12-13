# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile and run the real NmbArgumentLayout bridge functions from NativeMetalObjects.rs."""
import os
from pathlib import Path
import subprocess
import sys

from submit_frontend import NATIVE_METAL, between

out = Path(sys.argv[1])
bridge = (NATIVE_METAL / 'bridge/NativeMetalObjects.rs').read_text()
layout_bridge = out / 'layout_bridge.rs'
layout_bridge.write_text(
    between(bridge, '/// `_MTLIndirectArgumentBufferLayout`:', '\n/// `newArgumentEncoderWithBufferBinding:')
)
exe = out / 'indirect-argument-layout-bridge'
subprocess.run(
    ['rustc', '--edition=2021', '--test', 'tests/metal/test_indirect_argument_layout.rs', '-o', exe],
    env={**os.environ, 'LAYOUT_BRIDGE': str(layout_bridge.resolve())},
    check=True,
)
subprocess.run([exe], check=True)
