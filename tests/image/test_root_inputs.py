#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""System volume identity: the desktop build rebuilds root.img when its inputs change and records the identity;
the install bundle takes the recorded value."""
import hashlib
import json
from pathlib import Path
import re
import runpy
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'image'))
import root_inputs

ROOT_FILES = ('systemos.img', 'root.img', 'root.json')
OTHER_FILES = ('data.img', 'scratch-data.img', 'project.img', 'scratch-project.img')


class RootInputs(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.desktop = runpy.run_path(str(REPO / 'tools/build-support/desktop.py'))
        self.pack = runpy.run_path(str(REPO / 'tools/installer-pack'))

    def volumes(self):
        """A desktop directory as the volume build leaves it, with recipe stamps for Data and the project image."""
        directory = self.root / 'desktop'
        work = directory / 'volumes'
        work.mkdir(parents=True, exist_ok=True)
        for name in ROOT_FILES + OTHER_FILES:
            (work / name).write_bytes(name.encode())
        image = hashlib.sha256((work / 'root.img').read_bytes()).hexdigest()
        (work / 'root.json').write_text(json.dumps(dict(image_sha256=image)))
        digests = dict(Data='d' * 64, SystemOS='s' * 64, Project='p' * 64)
        for volume in ('Data', 'Project'):
            (directory / f'{volume.lower()}-recipe.sha256').write_text(digests[volume])
        return directory, work, digests, image

    def test_changed_inputs_rebuild_the_root_and_the_bundle_takes_the_recorded_value(self):
        directory, work, digests, image = self.volumes()
        built = root_inputs.identity(digests['SystemOS'])
        root_inputs.record(work, built)
        self.desktop['drop_stale'](directory, digests, built)
        self.assertTrue(all((work / name).is_file() for name in ROOT_FILES + OTHER_FILES + (root_inputs.STAMP,)))
        # What installer-pack puts in the bundle is the value the build wrote, bound to this root.img.
        self.assertEqual(self.pack['recorded_inputs'](work / root_inputs.STAMP, image), built)
        with self.assertRaisesRegex(ValueError, 'describes another image'):
            self.pack['recorded_inputs'](work / root_inputs.STAMP, '0' * 64)
        # A layout script, an Apple image pin and the SystemOS files are inputs: each change makes the root stale.
        copy = self.root / 'repo'
        for name in ('pins', 'image'):
            shutil.copytree(REPO / name, copy / name, ignore=shutil.ignore_patterns('__pycache__'))
        with patch.object(root_inputs, 'REPO', copy):
            self.assertEqual(root_inputs.identity(digests['SystemOS']), built)
            if sys.platform == 'darwin':
                script = copy / 'image/system-macos.toml'
                script.write_text(script.read_text().replace('sbin/mount.real', 'sbin/mount.example'))
            else:
                script = copy / 'image/system-template.sh'
                script.write_text(script.read_text() + 'mkdir -p System/Library/Example\n')
            changed_script = root_inputs.identity(digests['SystemOS'])
            script.write_text((REPO / 'image' / script.name).read_text())
            lock = copy / 'pins/apple.lock.toml'
            pin = re.search(r'plain_sha256 = "([0-9a-f]{64})"', lock.read_text())[1]
            lock.write_text(lock.read_text().replace(pin, '0' * 64))
            changed_pin = root_inputs.identity(digests['SystemOS'])
        changed_files = root_inputs.identity('t' * 64)
        self.assertEqual(len({built, changed_script, changed_pin, changed_files}), 4)
        for changed in (changed_script, changed_pin, changed_files):
            directory, work, digests, image = self.volumes()
            root_inputs.record(work, built)
            self.desktop['drop_stale'](directory, digests, changed)
            self.assertFalse(any((work / name).exists() for name in ROOT_FILES + (root_inputs.STAMP,)))
            self.assertTrue(all((work / name).is_file() for name in OTHER_FILES))
        # A volume directory from before the record has no identity: its root is rebuilt, and a bundle refuses it.
        directory, work, digests, image = self.volumes()
        self.desktop['drop_stale'](directory, digests, built)
        self.assertFalse((work / 'root.img').exists())
        with self.assertRaisesRegex(ValueError, 'No root-inputs.json beside root.img'):
            self.pack['recorded_inputs'](work / root_inputs.STAMP, image)


if __name__ == '__main__':
    unittest.main()
