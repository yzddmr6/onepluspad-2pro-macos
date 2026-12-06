#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host checks for USB Host Stack A2 Realtek CDC-NCM and UAS matching.

Empirical macOS 27.3 KC audit findings encoded in this test:
- com.apple.driver.usb.realtek8153patcher: switches RTL8153/8156 adapters from
  vendor class 0xff Config 1 to native CDC-NCM Config 2 (+33.8 KiB, 0 transitive
  non-KPI deps, verified linking cleanly into the BootKC). Because it omits
  OSBundleCompatibleVersion, it belongs in desktop-kc-keep.txt, not libraries.
- com.apple.iokit.IOUSBAttachedSCSI: does not exist as a standalone bundle in
  macOS 27.3; IOUSBMassStorageUASDriver (bInterfaceProtocol=98) lives inside
  com.apple.iokit.IOUSBMassStorageDriver, which is already in Stack A2.
- com.apple.driver.AppleUSBAudio: depends on com.apple.driver.AppleAudioClockLibs
  (__ZN15AppleAudioClock7Utility20getUSBAudioAlignmentEv), which is absent from
  the macOS 27.3 desktop_collection.bin BootKC donor closure; excluded here so
  the KC links cleanly until AppleAudioClockLibs can be sourced separately.
"""
import json
from pathlib import Path
import plistlib
import subprocess
import tempfile

REPO = Path(__file__).resolve().parents[5]
HOST_DIR = REPO / 'drivers/soc/usb/host'
KEEP_FILE = REPO / 'kernel/config/desktop-kc-keep.txt'

# Exact baseline skeleton of tooling/k27/kext/PianoUsbHostStackA2.json before stack-a2-match.patch.
BASE_MANIFEST = """{
  "name": "PianoUsbHostStackA2",
  "bundle": "com.unixnu.driver.PianoUsbHostStackA2",
  "version": "1.0.0",
  "libraries": {
    "com.apple.driver.usb.AppleUSBXHCI": "1.2",
    "com.apple.iokit.IOUSBHostFamily": "1.2",
    "com.apple.driver.usb.AppleUSBHub": "1.2",
    "com.apple.driver.usb.AppleUSBHostCompositeDevice": "1.2",
    "com.apple.driver.usb.IOUSBHostHIDDevice": "1.2",
    "com.apple.iokit.IOUSBMassStorageDriver": "283",
    "com.apple.driver.usb.cdc.ncm": "5.0.0",
    "com.apple.driver.usb.cdc.ecm": "5.0.0",
    "com.apple.driver.usb.ethernet.asix": "5.0.0"
  },
  "personalities": {},
  "patch_personalities": {
    "com.apple.iokit.IOUSBHostFamily": {
      "AppleUSBHostResources": {
      }
    }
  }
}
"""


def main():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        target = root / 'tooling/k27/kext/PianoUsbHostStackA2.json'
        target.parent.mkdir(parents=True)
        target.write_text(BASE_MANIFEST)
        subprocess.run(
            ['patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', str(root),
             '-i', str(HOST_DIR / 'stack-a2-match.patch')],
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        manifest = json.loads(target.read_text())

    libs = manifest['libraries']
    assert 'com.apple.iokit.IOUSBMassStorageDriver' in libs
    assert 'com.apple.iokit.IOSCSIBlockCommandsDevice' in libs
    assert 'com.apple.driver.usb.cdc.ncm' in libs
    assert 'com.apple.driver.usb.cdc.ecm' in libs
    assert 'com.apple.driver.usb.ethernet.asix' in libs
    # realtek8153patcher omits OSBundleCompatibleVersion, so it lives in desktop-kc-keep.txt, not libraries.
    assert 'com.apple.driver.usb.realtek8153patcher' not in libs
    # UAS is inside IOUSBMassStorageDriver; AppleUSBAudio lacks AppleAudioClockLibs in desktop_collection.bin.
    assert 'com.apple.iokit.IOUSBAttachedSCSI' not in libs
    assert 'com.apple.driver.AppleUSBAudio' not in libs

    keep = [line.strip() for line in KEEP_FILE.read_text().splitlines() if line.strip() and not line.startswith('#')]
    assert len(keep) == len(set(keep)), 'duplicate entry in desktop-kc-keep.txt'
    assert 'com.apple.driver.usb.realtek8153patcher' in keep
    assert 'com.apple.iokit.IOUSBAttachedSCSI' not in keep
    assert 'com.apple.driver.AppleUSBAudio' not in keep
    assert 'com.apple.driver.AppleAudioClockLibs' not in keep

    # When running on macOS, cross-check live /System/Library/Extensions bundle metadata.
    sle = Path('/System/Library/Extensions')
    if sle.is_dir():
        rtk = plistlib.loads((sle / 'AppleUSBRealtek8153Patcher.kext/Contents/Info.plist').read_bytes())
        assert rtk['CFBundleIdentifier'] == 'com.apple.driver.usb.realtek8153patcher'
        assert rtk.get('OSBundleCompatibleVersion') is None
        rtk_non_kpi = [k for k in rtk.get('OSBundleLibraries', {}) if not k.startswith('com.apple.kpi.')]
        assert rtk_non_kpi == ['com.apple.iokit.IOUSBHostFamily'], rtk_non_kpi

        ums = plistlib.loads((sle / 'IOUSBMassStorageDriver.kext/Contents/Info.plist').read_bytes())
        uas = ums['IOKitPersonalities']['IOUSBMassStorageUASDriver']
        assert uas['bInterfaceProtocol'] == 98
        assert not (sle / 'IOUSBAttachedSCSI.kext').exists()

        # Document why AppleUSBAudio is intentionally excluded until BootKC donor carries AppleAudioClockLibs.
        usbaudio = plistlib.loads((sle / 'AppleUSBAudio.kext/Contents/Info.plist').read_bytes())
        assert 'com.apple.driver.AppleAudioClockLibs' in usbaudio.get('OSBundleLibraries', {})

    print('test_stack_a2_manifest: PASS')


if __name__ == '__main__':
    main()
