# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare the production frontend's pipeline ABI with compiled stock Metal pipelines."""
from pathlib import Path
import subprocess
import sys

from submit_frontend import NATIVE_METAL, between, frontend_source


out, sdk = map(Path, sys.argv[1:])
frontend = frontend_source()
(out / 'pipeline_frontend.inc').write_text(
    between(frontend, '@interface NBComputePipeline : NBObject', '@interface NBSampler : NBObject') +
    # Compile the descriptor's initial shape capture. Stage and linking policy are separate.
    between(frontend, 'static bool computeDescriptor(', ' // Metal may materialize empty stage/linked descriptors') +
    ' (void)p; (void)linkedStore; (void)privateStore; (void)preloadedStore; return true;\n}\n'
)
exe = out / 'pipeline-facts'
subprocess.run(['xcrun', 'clang++', '-isysroot', sdk, '-std=c++17', '-fobjc-arc', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', out, '-I', NATIVE_METAL,
                'tests/metal/test_pipeline_facts.mm', '-framework', 'Foundation', '-framework', 'Metal', '-o', exe],
               check=True)
subprocess.run([exe], check=True)
