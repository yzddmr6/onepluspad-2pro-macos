#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build LLVM's universal macOS builtins archive in the SDK container."""
import json
import os
from pathlib import Path
import subprocess
import tempfile

from darwin_ld import BUILTINS, RESOURCE

LLVM = Path('/usr/lib/llvm-21/bin')


def main():
    sdk = Path(os.environ['MACOS_SDK'])
    version = json.loads((sdk / 'SDKSettings.json').read_text())['Version']
    # CompilerRTDarwinUtils and builtin-config-ix normally query xcrun and PlistBuddy.
    options = dict(CMAKE_SYSTEM_NAME='Darwin', CMAKE_SYSTEM_PROCESSOR='arm64', CMAKE_OSX_SYSROOT=sdk,
                   CMAKE_BUILD_TYPE='Release', LLVM_DIR=LLVM.parent / 'lib/cmake/llvm',
                   CMAKE_LIBTOOL=LLVM / 'llvm-libtool-darwin', CMAKE_LIPO=LLVM / 'llvm-lipo',
                   DARWIN_macosx_CACHED_SYSROOT=sdk, DARWIN_macosx_OVERRIDE_SDK_VERSION=version,
                   DARWIN_osx_BUILTIN_ARCHS='arm64;arm64e')
    for language, compiler in [('C', 'clang'), ('CXX', 'clang++'), ('ASM', 'clang')]:
        options[f'CMAKE_{language}_COMPILER'] = LLVM / compiler
        options[f'CMAKE_{language}_COMPILER_TARGET'] = 'arm64-apple-darwin'
    with tempfile.TemporaryDirectory(dir=RESOURCE) as build:
        subprocess.run(['cmake', '-G', 'Ninja', '-S', RESOURCE / 'llvm/compiler-rt/lib/builtins', '-B', build,
                        *(f'-D{k}={v}' for k, v in options.items())], check=True)
        subprocess.run(['ninja', '-C', build, '-j' + os.environ['JOBS'], 'clang_rt.osx'], check=True)
        BUILTINS.parent.mkdir(parents=True, exist_ok=True)
        (Path(build) / BUILTINS.relative_to(RESOURCE)).replace(BUILTINS)


if __name__ == '__main__':
    main()
