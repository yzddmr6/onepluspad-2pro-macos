#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The userland linker, also passed as LD to the standalone build scripts."""
from pathlib import Path
import subprocess
import sys

RESOURCE = Path('/build/compiler-rt')
BUILTINS = RESOURCE / 'lib/darwin/libclang_rt.osx.a'


def link(*args, clang=None):
    # Darwin.cpp adds builtins after -lSystem, silently omitting them if the file is absent.
    if clang:
        if not BUILTINS.is_file():
            sys.exit(f'Missing {BUILTINS}')
        command = [clang, '-resource-dir', RESOURCE, *args]
    else:
        command = ['/opt/apple-toolchain/bin/aarch64-apple-darwin-ld', *args, BUILTINS]
    subprocess.run(command, check=True)


if __name__ == '__main__':
    link(*sys.argv[1:])
