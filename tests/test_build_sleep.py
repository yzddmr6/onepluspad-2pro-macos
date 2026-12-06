# SPDX-License-Identifier: BSD-2-Clause-Patent
from pathlib import Path
import runpy
import unittest
from tempfile import TemporaryDirectory
from unittest.mock import Mock, patch
import sys


class SleepArgsTest(unittest.TestCase):
    def test_packed_boot_arguments(self):
        build = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'tools/build'))
        pack = build['pack_boot']
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            tool = root / 'boot-inputs/tools/usr/bin/dtc'
            tool.parent.mkdir(parents=True)
            tool.touch()
            pins = build['PIN']
            (root / 'boot-inputs/tools/.dtc-inputs.sha256').write_text(pins['dtc']['sha256'] + pins['libfdt']['sha256'])
            seed = root / 'seed'
            seed.touch()
            gate = Mock()
            command = Mock()
            with patch.dict(pack.__globals__, ensure_native_checkout=Mock(), linux_release=lambda *_: {'dtb': b''},
                            wifi_country=lambda _: 'US', volatile_data_mib=lambda _: 512, run=command, build_jobs=lambda: "1", publish_boot=Mock()), \
                 patch.dict(sys.modules, trust_gate=gate):
                for persistent in (False, True):
                    pack(root, root, seed, seed, persistent=persistent, memory_map=seed, root_image=seed)
                    argv = command.call_args.args
                    args = argv[argv.index('--boot-args') + 1].split()
                    for option in ('piano-sleep=1', 'native-ufs-suspend=1', 'piano-video-vt=1',
                                   'piano-policy-lid=1', 'piano-sleep-cancel=1', 'native-ufs-suspend-cancel=1'):
                        self.assertIn(option, args)


if __name__ == '__main__':
    unittest.main()
