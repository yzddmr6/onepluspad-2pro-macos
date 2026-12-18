#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-compile, sign and stage ErhaiVKeyboard.app and its LaunchAgent."""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from project_identity import bundle

APP_CONFIG = {'copyright': ''}
C_SOURCES = ('VKeyLayout',)
OBJC_SOURCES = ('VKeyHidBridge', 'VKeyView', 'VKeyPanelController', 'main')


def build(work):
    source = Path(__file__).resolve().parent
    work = Path(work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    sdk, cc, ld, signer = (os.environ[k] for k in ('SDK', 'CC', 'LD', 'SIGNER'))
    common = ['-target', 'arm64e-apple-macos14.0', '-isysroot', sdk,
              '-Wall', '-Wextra', '-Werror', '-O2', '-I', str(source)]
    objects = []
    for name in C_SOURCES:
        obj = work / f'vkeyboard-{name}.o'
        subprocess.run([cc, *common, '-std=c11', '-c', str(source / f'{name}.c'), '-o', str(obj)], check=True)
        objects.append(str(obj))
    for name in OBJC_SOURCES:
        obj = work / f'vkeyboard-{name}.o'
        subprocess.run([cc, *common, '-fobjc-arc', '-fblocks',
                        '-c', str(source / f'{name}.m'), '-o', str(obj)], check=True)
        objects.append(str(obj))

    root = work / 'install'
    contents = root / 'Applications/ErhaiVKeyboard.app/Contents'
    macos = contents / 'MacOS'
    macos.mkdir(parents=True, exist_ok=True)
    binary = macos / 'ErhaiVKeyboard'

    info = {
        'CFBundleIdentifier': 'org.erhai.vkeyboard',
        'CFBundleExecutable': 'ErhaiVKeyboard',
        'CFBundleName': 'ErhaiVKeyboard',
        'CFBundleDisplayName': 'ErhaiVKeyboard',
        'CFBundlePackageType': 'APPL',
        'CFBundleDevelopmentRegion': 'zh-Hans',
        'LSMinimumSystemVersion': '14.0',
        'LSUIElement': True,
        'NSHighResolutionCapable': True,
    }
    bundle(info, APP_CONFIG)
    (contents / 'Info.plist').write_bytes(plistlib.dumps(info))

    subprocess.run([
        ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
        '-syslibroot', sdk, '-o', str(binary), *objects,
        '-framework', 'AppKit', '-framework', 'Foundation', '-framework', 'CoreFoundation',
        '-framework', 'CoreGraphics', '-framework', 'QuartzCore',
        '-framework', 'Carbon', '-framework', 'ApplicationServices', '-framework', 'IOKit',
        '-lobjc', '-lSystem',
    ], check=True)
    subprocess.run([
        signer, 'sign', '--config-file', '/dev/null', '--binary-identifier', 'org.erhai.vkeyboard',
        str(binary),
    ], check=True)
    binary.chmod(0o755)

    launch = root / 'Library/LaunchAgents/org.erhai.vkeyboard.plist'
    launch.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source / launch.name, launch)
    launch.chmod(0o644)


if __name__ == '__main__':
    build(Path(sys.argv[1]))
