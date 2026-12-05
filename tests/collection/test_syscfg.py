# SPDX-License-Identifier: BSD-2-Clause-Patent
import json
from pathlib import Path
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[2]


class SysCfg(unittest.TestCase):
    def test_chosen_is_erased(self):
        board = tomllib.loads((ROOT / 'boards/erhai/board.toml').read_text())
        data = bytes.fromhex(board['adt']['chosen']['bytes']['syscfg-v2-data'])
        # 26C5035r accepts a present data source before checking its magic.
        # An erased 24-byte header then yields no factory keys on this board.
        self.assertEqual(data, b'\xff' * 24)

    def test_read_only_class_matches_chosen(self):
        spec = json.loads((ROOT / 'drivers/common/platform/ARMPlatformStandIn.json').read_text())
        rules = list(spec['personalities'].values())
        self.assertNotIn('AppleDiagnosticDataAccess', [r['IOClass'] for r in rules])
        rule, = [r for r in rules if r['IOClass'] == 'AppleDiagnosticDataAccessReadOnly']
        self.assertEqual(rule['CFBundleIdentifier'], spec['bundle'])
        self.assertEqual((rule['IOProviderClass'], rule['IONameMatch']), ('IOPlatformDevice', 'chosen'))
        self.assertNotIn('IOUserClientClass', rule)
