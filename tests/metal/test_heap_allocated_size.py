# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the real heap queries and purge lifecycle with a host heap backend."""
import os
from pathlib import Path
import subprocess
import sys

from submit_frontend import NATIVE_METAL, between

out = Path(sys.argv[1])
bridge = (NATIVE_METAL / 'bridge/NativeMetalObjects.rs').read_text()
queries = out / 'heap_queries.rs'
queries.write_text(
    between(bridge, 'pub struct NmbHeap(', '\n/// `newHeapWithDescriptor:') + '\n' +
    '#[unsafe(no_mangle)]\n' +
    between(bridge, 'pub extern "C" fn nmb_heap_size(', '\n#[unsafe(no_mangle)]\npub extern "C" fn nmb_heap_max_available_size(')
)
exe = out / 'heap-allocated-size'
subprocess.run(['rustc', '--edition=2024', '--test', 'tests/metal/test_heap_allocated_size.rs', '-o', exe],
               env={**os.environ, 'HEAP_QUERIES': str(queries.resolve())}, check=True)
subprocess.run([exe], env={**os.environ, 'NATIVE_METAL_PURGE': '1'}, check=True)
