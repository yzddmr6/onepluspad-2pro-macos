# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Drive the standalone exporter through the same C entry points it calls on the tablet."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from tests.turnip.test_builtin_shader_pack import REPO, SOURCE_ID, TURNIP, embedded_bytes, pack_body, with_digest

TOOL = REPO / 'tools/erhai-turnip-export'
MOCK_ICD = Path(__file__).with_name('mock_export_icd.c')


class ExportToolTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.work = Path(self.tmp.name)
        self.library = self.work / 'libvulkan_freedreno.dylib'
        self.sidecar = self.work / 'tu-builtin-source-id'
        self.sidecar.write_text(SOURCE_ID + '\n')
        self.output = self.work / 'builtins.pack'
        self.pack = with_digest(pack_body())
        (self.work / 'fixture.h').write_text(
            'static const unsigned char pack[] = {' + ','.join(map(str, self.pack)) + '};\n')

    def build_icd(self, export=0, validate=0, extra=()):
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
                        '-I', self.work, f'-DEXPORT_RESULT={export}', f'-DVALIDATE_RESULT={validate}',
                        *extra, MOCK_ICD, '-o', self.library], check=True)

    def cli(self, *args):
        return subprocess.run([TOOL, *args], capture_output=True, text=True)

    def test_export_and_embed(self):
        self.build_icd()
        self.output.write_bytes(b'previous')
        result = self.cli(self.library, self.output)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(SOURCE_ID, result.stdout)
        header = self.work / 'builtin.h'
        self.assertEqual(TURNIP.generate_builtin_pack_header(self.output.read_bytes(), SOURCE_ID, header),
                         str(header))
        self.assertEqual(embedded_bytes(header), self.pack)

    def test_usage_and_write_failure(self):
        self.assertEqual(self.cli().returncode, 2)
        self.build_icd()
        self.output.mkdir()
        before = set(self.work.iterdir())
        result = self.cli(self.library, self.output)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertTrue(self.output.is_dir())
        self.assertEqual(set(self.work.iterdir()), before)

    def test_errors_preserve_previous_output(self):
        self.output.write_bytes(b'previous')
        for name, options, source_id, message in [
                ('incomplete', {'export': 5}, SOURCE_ID, 'VkResult 5'),
                ('invalid', {'validate': -3}, SOURCE_ID, 'tu_validate_builtin_shader_pack: VkResult -3'),
                ('missing symbol', {'extra': ['-Dtu_validate_builtin_shader_pack=unused']},
                 SOURCE_ID, 'tu_validate_builtin_shader_pack'),
                ('wrong build', {}, 'ab' * 32, 'source ID')]:
            with self.subTest(name=name):
                self.build_icd(**options)
                self.sidecar.write_text(source_id + '\n')
                result = self.cli(self.library, self.output)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertEqual(self.output.read_bytes(), b'previous')
