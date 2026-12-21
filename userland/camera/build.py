#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-compile the native camera clients; CC, LD, SDK, SIGNER are explicit inputs."""
import os
from pathlib import Path
import plistlib
import subprocess
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from project_identity import bundle


APP_CONFIG = {'copyright': ''}


def build(output):
    source = Path(__file__).resolve().parent
    driver = source.parents[1] / 'drivers/soc/camera'
    output.mkdir(parents=True, exist_ok=True)
    sdk, cc, ld, signer = (os.environ[k] for k in ('SDK', 'CC', 'LD', 'SIGNER'))
    flags = ['-target', 'arm64e-apple-macos14.0', '-isysroot', sdk, '-O3', '-Wall', '-Wextra', '-Werror',
             '-fobjc-arc', '-fblocks', '-I', str(driver)]
    for name in ('CameraClient', 'main', 'App'):
        subprocess.run([cc, *flags, '-c', str(source / (name + '.m')), '-o', str(output / (name + '.o'))], check=True)
    app = output / 'install/Applications/ErhaiCamera.app/Contents'
    (app / 'MacOS').mkdir(parents=True, exist_ok=True)
    cli = output / 'install/usr/local/bin/erhai-camera'
    cli.parent.mkdir(parents=True, exist_ok=True)
    info = dict(CFBundleIdentifier='org.unixnu.ErhaiCamera', CFBundleExecutable='ErhaiCamera',
                CFBundleName='Erhai Camera', CFBundlePackageType='APPL',
                LSMinimumSystemVersion='14.0', NSHighResolutionCapable=True)
    bundle(info, APP_CONFIG)
    (app / 'Info.plist').write_bytes(plistlib.dumps(info))
    entitlement = output / 'camera-entitlements.plist'
    entitlement.write_bytes(plistlib.dumps({'org.erhai.camera.client': True}))
    for entry, binary, identifier in [('main', cli, 'org.unixnu.erhai-camera'),
                                      ('App', app / 'MacOS/ErhaiCamera', 'org.unixnu.ErhaiCamera')]:
        subprocess.run([ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1', '-syslibroot', sdk,
                        '-o', str(binary), str(output / 'CameraClient.o'), str(output / (entry + '.o')),
                        '-framework', 'AppKit', '-framework', 'Foundation', '-framework', 'CoreFoundation',
                        '-framework', 'CoreGraphics', '-framework', 'IOKit', '-lobjc', '-lSystem'], check=True)
        subprocess.run([signer, 'sign', '--config-file', '/dev/null', '--binary-identifier', identifier,
                        '--entitlements-xml-file', str(entitlement), str(binary)], check=True)
    print(output / 'install')


if __name__ == '__main__':
    build(Path(sys.argv[1]).resolve())
