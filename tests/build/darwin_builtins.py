#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise both Darwin userland link paths with a reference that has to survive dead stripping."""
import os
from pathlib import Path
import runpy
import subprocess
import sys


def check():
    sys.path.insert(0, '/project/tools/build-support')
    import metal_driver
    import wifi

    sdk = metal_driver.SDK
    source = Path('check.m')
    source.write_text("""
int main(void) {
    if (@available(macOS 27.0, *))
        return 0;
    return 1;
}
""")

    def compile_for(arch, version):
        obj = Path(arch + '.o')
        subprocess.run(['clang', '-target', f'{arch}-apple-macos{version}', '-isysroot', sdk, '-c', source, '-o', obj],
                       check=True)
        return obj

    plugin = Path('check.bundle')
    objects = sorted(Path('/build/graphics/objects').glob('*.o'))
    backend = Path('/build/metal-backend/driver/libadreno.a')
    metal_driver.link([*objects, compile_for('arm64e', metal_driver.DEPLOYMENT)], [backend], Path('frameworks'), plugin,
                      '-exported_symbol', '_main')
    program = Path('check')
    wifi.link_service('clang', sdk, compile_for('arm64', '14.0'), [], program)
    for binary in (plugin, program):
        symbols = subprocess.check_output(['llvm-nm', '--defined-only', '--just-symbol-name', binary], text=True)
        if '___isPlatformVersionAtLeast' not in symbols.splitlines():
            sys.exit(f'{binary} does not define the availability check')


def run(driver):
    graphics = next((p for p in driver.parents if p.name == 'graphics'), None)
    if graphics is None or not any((graphics / 'objects').glob('*.o')):
        sys.exit('Set METAL_DRIVER to graphics/TurnipMetal from a source run of tools/build graphics with its link inputs')
    build = graphics.parent
    tools = runpy.run_path('tools/build')
    pin = tools['PIN']['mac_sdk']
    sdk = (build / 'driver-inputs' / pin['directory']).resolve()
    if not sdk.is_dir() or tools['digest'](sdk / 'SDKSettings.json') != pin['settings_sha256']:
        sys.exit(f'Expected {pin["directory"]} in {build}')
    subprocess.run(['docker', 'run', '--rm', '--network', 'none', '--user', f'{os.getuid()}:{os.getgid()}',
                    '-v', f'{build}:/build:ro', '-v', f'{Path.cwd()}:/project:ro', '-v', f'{sdk}:/macos-sdk:ro',
                    '-w', '/tmp', '-e', 'MACOS_SDK=/macos-sdk', tools['PIN']['container']['image'],
                    'python3', '/project/tests/build/darwin_builtins.py'], check=True)


if __name__ == '__main__':
    if len(sys.argv) > 1:
        run(Path(sys.argv[1]).resolve(strict=True))
    else:
        check()
