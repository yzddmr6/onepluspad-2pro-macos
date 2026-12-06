#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""erhai-persist.sh: idempotent persistent-Data upgrade migration for com.apple.apsd."""
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / 'image/erhai-persist.sh'

STUBS = {
    'scutil': '#!/bin/sh\necho "Studio Tablet"\n',
    'ioreg': '#!/bin/sh\nexit 0\n',
    'nvram': '#!/bin/sh\nexit 0\n',
    'sysctl': '#!/bin/sh\necho 11111111-2222-3333-4444-555555555555\n',
    'sleep': '#!/bin/sh\nkill -TERM $PPID\nexit 0\n',
    'launchctl': r'''#!/bin/sh
printf '%s\n' "$*" >> "$STUB_STATE/launchctl.calls"
case "$1" in
enable)
    [ "$STUB_ENABLE_FAIL" = 1 ] && exit 1
    exit 0 ;;
print)
    [ "$STUB_APSD_LOADED" = 1 ] && exit 0
    exit 113 ;;
bootstrap)
    [ "$STUB_BOOTSTRAP_FAIL" = 1 ] && exit 1
    exit 0 ;;
esac
exit 2
''',
}

PLUTIL_STUB = f'''#!{sys.executable}
import os, pathlib, plistlib, sys

args = sys.argv[1:]
with open(os.environ['STUB_STATE'] + '/plutil.calls', 'a', encoding='utf-8') as f:
    f.write(' '.join(args) + '\\n')
if os.environ.get('STUB_PLUTIL_FAIL') == '1':
    sys.exit(1)
if len(args) != 5 or args[0] != '-convert' or args[2] != '-o':
    sys.exit(2)
fmt_name, out_path, in_path = args[1], args[3], args[4]
if fmt_name == 'binary1' and os.environ.get('STUB_PLUTIL_FAIL_BIN') == '1':
    sys.exit(1)
data = plistlib.loads(pathlib.Path(in_path).read_bytes())
fmt = plistlib.FMT_XML if fmt_name == 'xml1' else plistlib.FMT_BINARY
pathlib.Path(out_path).write_bytes(plistlib.dumps(data, fmt=fmt))
'''

HOST_TOOLS = (
    '/bin/mkdir', '/bin/chmod', '/bin/cat', '/bin/rm', '/bin/mv',
    '/usr/bin/awk', '/usr/bin/sed', '/usr/bin/cut', '/usr/bin/tr',
    '/usr/bin/head', '/usr/bin/touch', '/usr/bin/cmp',
)


def rewrite_script(stub, root):
    mapping = [
        ('/usr/sbin/scutil', f'{stub}/scutil'),
        ('/usr/sbin/ioreg', f'{stub}/ioreg'),
        ('/usr/sbin/nvram', f'{stub}/nvram'),
        ('/usr/sbin/sysctl', f'{stub}/sysctl'),
        ('/bin/sleep', f'{stub}/sleep'),
        ('/bin/launchctl', f'{stub}/launchctl'),
        ('/usr/bin/plutil', f'{stub}/plutil'),
        ('/private/var/db/erhai-persist', f'{root}/db/erhai-persist'),
        ('/private/var/db/erhai-clock', f'{root}/db/erhai-clock'),
        ('/Library/LaunchDaemons/org.erhai.offline-services.plist', f'{root}/Library/LaunchDaemons/org.erhai.offline-services.plist'),
        ('/System/Library/LaunchDaemons/com.apple.apsd.plist', f'{root}/System/Library/LaunchDaemons/com.apple.apsd.plist'),
    ]
    for path in HOST_TOOLS:
        if not Path(path).exists():
            resolved = shutil.which(Path(path).name)
            if resolved:
                mapping.append((path, resolved))
    text = SCRIPT.read_text(encoding='utf-8')
    for old, new in mapping:
        text = text.replace(old, new)
    return text


def make_offline_plist(services):
    return {
        'Label': 'org.erhai.offline-services',
        'RunAtLoad': True,
        'ProgramArguments': ['/bin/sh', '/Library/Scripts/erhai-offline-services.sh', *services],
        'StandardErrorPath': '/dev/console',
    }


class ApsdUpgradeMigration(unittest.TestCase):
    def run_persist(self, tmp, *, apsd_loaded=False, enable_fail=False, bootstrap_fail=False,
                    plutil_fail=False, plutil_fail_bin=False):
        stub, root, state = tmp / 'stub', tmp / 'root', tmp / 'state'
        env = {
            'PATH': '/usr/bin:/bin:/usr/sbin:/sbin',
            'LC_ALL': 'C',
            'STUB_STATE': str(state),
            'STUB_APSD_LOADED': '1' if apsd_loaded else '0',
            'STUB_ENABLE_FAIL': '1' if enable_fail else '0',
            'STUB_BOOTSTRAP_FAIL': '1' if bootstrap_fail else '0',
            'STUB_PLUTIL_FAIL': '1' if plutil_fail else '0',
            'STUB_PLUTIL_FAIL_BIN': '1' if plutil_fail_bin else '0',
        }
        proc = subprocess.run(['/bin/sh', str(tmp / 'persist.sh')], env=env,
                              capture_output=True, text=True, timeout=30)
        lcalls = (state / 'launchctl.calls').read_text(encoding='utf-8').splitlines() if (state / 'launchctl.calls').exists() else []
        pcalls = (state / 'plutil.calls').read_text(encoding='utf-8').splitlines() if (state / 'plutil.calls').exists() else []
        return proc, lcalls, pcalls

    def setup_env(self, tmp, *, offline_services=None, raw_offline=None, has_apsd_plist=True, already_migrated=False):
        stub, root, state = tmp / 'stub', tmp / 'root', tmp / 'state'
        for p in (stub, root / 'db/erhai-persist', root / 'Library/LaunchDaemons',
                  root / 'System/Library/LaunchDaemons', state):
            p.mkdir(parents=True, exist_ok=True)
        for cmd, body in STUBS.items():
            (stub / cmd).write_text(body, encoding='utf-8')
            (stub / cmd).chmod(0o755)
        (stub / 'plutil').write_text(PLUTIL_STUB, encoding='utf-8')
        (stub / 'plutil').chmod(0o755)
        (root / 'db/erhai-persist/named').touch()
        if already_migrated:
            (root / 'db/erhai-persist/apsd-migrated').touch()
        offline = root / 'Library/LaunchDaemons/org.erhai.offline-services.plist'
        if raw_offline is not None:
            offline.write_bytes(raw_offline)
        elif offline_services is not None:
            offline.write_bytes(plistlib.dumps(make_offline_plist(offline_services), fmt=plistlib.FMT_BINARY))
            offline.chmod(0o644)
        apsd = root / 'System/Library/LaunchDaemons/com.apple.apsd.plist'
        if has_apsd_plist:
            apsd.write_bytes(plistlib.dumps({'Label': 'com.apple.apsd'}, fmt=plistlib.FMT_XML))
        (tmp / 'persist.sh').write_text(rewrite_script(stub, root), encoding='utf-8')
        return root, state, offline, apsd

    def test_migrates_legacy_data_volume_and_is_idempotent(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            root, state, offline, apsd = self.setup_env(
                tmp, offline_services=('com.apple.security.cryptexd', 'com.apple.apsd'))
            proc, lcalls, pcalls = self.run_persist(tmp, apsd_loaded=False)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertTrue((root / 'db/erhai-persist/apsd-migrated').exists())
            self.assertEqual(stat.S_IMODE(offline.stat().st_mode), 0o644)
            updated = plistlib.loads(offline.read_bytes())
            self.assertEqual(updated['Label'], 'org.erhai.offline-services')
            self.assertIs(updated['RunAtLoad'], True)
            self.assertEqual(updated['StandardErrorPath'], '/dev/console')
            self.assertEqual(updated['ProgramArguments'], [
                '/bin/sh', '/Library/Scripts/erhai-offline-services.sh', 'com.apple.security.cryptexd'])
            self.assertEqual(lcalls, [
                'enable system/com.apple.apsd',
                'print system/com.apple.apsd',
                f'bootstrap system {apsd}',
            ])
            self.assertFalse(any('cryptexd' in c for c in lcalls))
            self.assertEqual(len(pcalls), 2)

            # Second boot: marker present -> zero launchctl and zero plutil calls.
            (state / 'launchctl.calls').unlink()
            (state / 'plutil.calls').unlink()
            proc2, lcalls2, pcalls2 = self.run_persist(tmp, apsd_loaded=True)
            self.assertEqual(proc2.returncode, 0)
            self.assertEqual(lcalls2, [])
            self.assertEqual(pcalls2, [])

    def test_already_loaded_apsd_skips_bootstrap(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            root, _, offline, _ = self.setup_env(
                tmp, offline_services=('com.apple.security.cryptexd', 'com.apple.apsd'))
            proc, lcalls, _ = self.run_persist(tmp, apsd_loaded=True)
            self.assertEqual(proc.returncode, 0)
            self.assertTrue((root / 'db/erhai-persist/apsd-migrated').exists())
            self.assertEqual(lcalls, ['enable system/com.apple.apsd', 'print system/com.apple.apsd'])
            self.assertNotIn('com.apple.apsd', plistlib.loads(offline.read_bytes())['ProgramArguments'])

    def test_fresh_seed_without_apsd_never_calls_launchctl_or_rewrites(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            root, _, offline, _ = self.setup_env(tmp, offline_services=('com.apple.security.cryptexd',))
            before = offline.read_bytes()
            proc, lcalls, pcalls = self.run_persist(tmp)
            self.assertEqual(proc.returncode, 0)
            self.assertEqual(offline.read_bytes(), before)
            self.assertEqual(lcalls, [])
            self.assertEqual(len(pcalls), 1)
            self.assertTrue((root / 'db/erhai-persist/apsd-migrated').exists())

    def test_absent_offline_plist_marks_without_invoking_tools(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            root, _, _, _ = self.setup_env(tmp, offline_services=None)
            proc, lcalls, pcalls = self.run_persist(tmp)
            self.assertEqual(proc.returncode, 0)
            self.assertEqual(lcalls, [])
            self.assertEqual(pcalls, [])
            self.assertTrue((root / 'db/erhai-persist/apsd-migrated').exists())

    def test_launchctl_enable_failure_preserves_plist_and_retries_next_boot(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            root, state, offline, apsd = self.setup_env(
                tmp, offline_services=('com.apple.security.cryptexd', 'com.apple.apsd'))
            before = offline.read_bytes()
            proc, lcalls, _ = self.run_persist(tmp, enable_fail=True)
            self.assertEqual(proc.returncode, 0)
            self.assertFalse((root / 'db/erhai-persist/apsd-migrated').exists())
            self.assertEqual(offline.read_bytes(), before)
            self.assertEqual(lcalls, ['enable system/com.apple.apsd'])

            # Next boot succeeds and completes both enable and plist rewrite.
            (state / 'launchctl.calls').unlink()
            proc2, lcalls2, _ = self.run_persist(tmp, enable_fail=False)
            self.assertEqual(proc2.returncode, 0)
            self.assertTrue((root / 'db/erhai-persist/apsd-migrated').exists())
            self.assertEqual(lcalls2, [
                'enable system/com.apple.apsd',
                'print system/com.apple.apsd',
                f'bootstrap system {apsd}',
            ])
            self.assertEqual(plistlib.loads(offline.read_bytes())['ProgramArguments'], [
                '/bin/sh', '/Library/Scripts/erhai-offline-services.sh', 'com.apple.security.cryptexd'])

    def test_corrupt_plist_leaves_file_untouched_and_defers_marker(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            root, _, offline, _ = self.setup_env(tmp, raw_offline=b'not-a-valid-plist')
            proc, lcalls, _ = self.run_persist(tmp, plutil_fail=True)
            self.assertEqual(proc.returncode, 0)
            self.assertEqual(offline.read_bytes(), b'not-a-valid-plist')
            self.assertEqual(lcalls, [])
            self.assertFalse((root / 'db/erhai-persist/apsd-migrated').exists())


if __name__ == '__main__':
    unittest.main()
