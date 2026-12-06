#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Guard invariants of kernel/config/desktop-kc-keep.txt (FairPlayIOKit retained, no Apple-SoC stand-in targets)."""
from pathlib import Path
import re
import unittest

REPO = Path(__file__).resolve().parents[2]
KEEP = REPO / 'kernel/config/desktop-kc-keep.txt'

# Apple Silicon hardware kexts that SM8750 replaces with stand-ins (never pull into desktop KC).
FORBIDDEN_APPLE_SOC = {
    'com.apple.driver.AppleA7IOP',
    'com.apple.driver.AppleARMPMU',
    'com.apple.driver.AppleARMPlatform',
    'com.apple.driver.AppleSEPManager',
    'com.apple.driver.AppleSMC',
    'com.apple.driver.RTBuddy',
}

BUNDLE_ID = re.compile(r'^[A-Za-z0-9-]+(?:\.[A-Za-z0-9_-]+)+$')


class DesktopKcKeepList(unittest.TestCase):
    def setUp(self):
        self.lines = KEEP.read_text(encoding='utf-8').splitlines()

    def test_entries_well_formed_and_unique(self):
        self.assertGreater(len(self.lines), 0)
        for line in self.lines:
            self.assertEqual(line, line.strip(), f'unexpected surrounding whitespace: {line!r}')
            self.assertRegex(line, BUNDLE_ID, f'invalid bundle identifier: {line!r}')
        self.assertEqual(len(self.lines), len(set(self.lines)), 'duplicate entries in desktop-kc-keep.txt')

    def test_retains_fairplay_and_credential_manager(self):
        entries = set(self.lines)
        self.assertIn('com.apple.driver.FairPlayIOKit', entries)
        self.assertIn('com.apple.driver.AppleCredentialManager', entries)

    def test_excludes_apple_soc_standin_targets(self):
        overlap = FORBIDDEN_APPLE_SOC & set(self.lines)
        self.assertEqual(overlap, set(), f'Apple SoC kexts must not be kept: {sorted(overlap)}')


if __name__ == '__main__':
    unittest.main()
