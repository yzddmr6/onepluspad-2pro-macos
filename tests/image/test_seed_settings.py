#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Data seed: macOS defaults kept (wallpaper, screen saver, lock delay); the keybag-less lock fix; the language."""
import ctypes
import os
from pathlib import Path
import plistlib
import stat
import subprocess
import sys
import tarfile
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'image'))
import seed_settings as seed

HOME = 'Users/erhai'
GUEST = 'private/var/db/dslocal/nodes/Default/computers/guest.plist'
ACCOUNT = 'private/var/db/dslocal/nodes/Default/users/erhai.plist'


SYSTEM_GLOBAL = 'Library/Preferences/.GlobalPreferences.plist'
USER_GLOBAL = HOME + '/Library/Preferences/.GlobalPreferences.plist'
HITOOLBOX = HOME + '/Library/Preferences/com.apple.HIToolbox.plist'
# As in the macOS 27.3 Data template, System/Library/Templates/Data/Library/User Template.
TEMPLATES = {'zh_CN.lproj': {'AppleAntiAliasingThreshold': 4, 'AppleLanguages': ['zh-Hans']},
             'English.lproj': {'AppleAntiAliasingThreshold': 4}, 'Japanese.lproj': {'AppleAntiAliasingThreshold': 4}}
ORIGINALS = {f'Library/User Template/{name}/Library/Preferences/.GlobalPreferences.plist': plistlib.dumps(values)
             for name, values in TEMPLATES.items()}


def seeded(originals=None, **settings):
    entries = seed.files({'user': 'erhai', 'password': 'secret', **settings}, originals or {})
    return {path: (plistlib.loads(data) if path.endswith('.plist') else data, mode, uid, gid)
            for path, data, mode, uid, gid in entries}


class NativeDefaults(unittest.TestCase):
    def test_desktop_keeps_default_media_routing(self):
        overrides = plistlib.loads(seed.launchd_overrides({'auto_login': True}, None))
        self.assertNotIn('com.apple.audiomxd', overrides)
        self.assertIs(overrides['com.apple.watchdogd'], True)

    def test_existing_seed_removes_only_the_old_media_routing_disable(self):
        for auto in (False, True):
            for old in (False, True):
                with self.subTest(auto_login=auto, previous=old):
                    settings = {'auto_login': auto}
                    previous = plistlib.dumps({'com.apple.audiomxd': old, 'other.job': True})
                    updated = seed.launchd_overrides(settings, previous)
                    overrides = plistlib.loads(updated)
                    self.assertIs(overrides.get('com.apple.audiomxd'), None if old else False)
                    self.assertIs(overrides['other.job'], True)
                    self.assertEqual(seed.launchd_overrides(settings, updated), updated)

    def test_wallpaper_screen_saver_and_lock_delay_stay_macos_defaults(self):
        for auto in (True, False):
            entries = seeded(auto_login=auto)
            self.assertFalse([p for p in entries if 'com.apple.wallpaper' in p or p.startswith('private/var/db/Wallpapers')])
            self.assertFalse([p for p in entries if p.endswith('com.apple.screensaver.plist')])

    def test_apsd_stays_enabled_while_cryptexd_stays_disabled(self):
        self.assertNotIn('com.apple.apsd', seed.OFFLINE_SERVICES)
        self.assertNotIn('com.apple.apsd', seed.DESKTOP_DISABLED)
        entries = seeded(auto_login=True)
        disabled, *_ = entries[seed.DISABLED]
        self.assertNotIn('com.apple.apsd', disabled)
        self.assertTrue(disabled['com.apple.security.cryptexd'])
        job, *_ = entries['Library/LaunchDaemons/org.erhai.offline-services.plist']
        self.assertNotIn('com.apple.apsd', job['ProgramArguments'])
        self.assertIn('com.apple.security.cryptexd', job['ProgramArguments'])
        for auto in (False, True):
            for old in (False, True):
                with self.subTest(auto_login=auto, previous=old):
                    settings = {'auto_login': auto}
                    previous = plistlib.dumps({'com.apple.apsd': old, 'other.job': True})
                    updated = seed.launchd_overrides(settings, previous)
                    overrides = plistlib.loads(updated)
                    self.assertIs(overrides.get('com.apple.apsd'), None if old else False)
                    self.assertIs(overrides['other.job'], True)
                    self.assertEqual(seed.launchd_overrides(settings, updated), updated)


class ScreenLock(unittest.TestCase):
    def assertForcesMigrationOff(self, record):
        flags, = record['mcx_flags']
        self.assertEqual(plistlib.loads(flags.encode()), {'has_mcx_settings': True})
        settings, = record['mcx_settings']
        self.assertTrue(settings.startswith('<?xml'))
        forced = plistlib.loads(settings.encode())['mcx_application_data']['com.apple.loginwindow']['Forced']
        self.assertEqual(forced, [{'mcx_preference_settings': {'oneTimeSSMigrationComplete': False}}])

    def test_keybag_less_lock_uses_the_stock_delay(self):
        for auto in (True, False):
            entries = seeded(auto_login=auto)
            guest, mode, uid, gid = entries[GUEST]
            self.assertEqual((mode, uid, gid), (0o600, 0, 0))
            self.assertEqual(guest['name'], ['guest'])
            self.assertForcesMigrationOff(guest)
            self.assertFalse({'mcx_settings', 'mcx_flags'} & set(entries[ACCOUNT][0]))
            self.assertFalse(any(path.startswith('Library/Managed Preferences/com.apple.loginwindow') for path in entries))


class Language(unittest.TestCase):
    ABC = {'InputSourceKind': 'Keyboard Layout', 'KeyboardLayout ID': 252, 'KeyboardLayout Name': 'ABC'}

    def test_default_is_simplified_chinese_with_pinyin(self):
        entries = seeded(ORIGINALS, auto_login=True)
        system, *owner = entries[SYSTEM_GLOBAL]
        self.assertEqual(owner, [0o644, 0, 0])
        self.assertEqual(system, {'AppleLanguages': ['zh-Hans-CN', 'en-CN'], 'AppleLocale': 'zh_CN'})
        account, *owner = entries[USER_GLOBAL]
        self.assertEqual(owner, [0o600, 501, 20])
        # The template's own values stay; the language and region are the seed's.
        self.assertEqual(account, {'AppleAntiAliasingThreshold': 4, 'AppleLanguages': ['zh-Hans-CN', 'en-CN'],
                                   'AppleLocale': 'zh_CN'})
        sources, *owner = entries[HITOOLBOX]
        self.assertEqual(owner, [0o600, 501, 20])
        self.assertEqual(sources, {
            'AppleEnabledInputSources': [
                self.ABC,
                {'Bundle ID': 'com.apple.inputmethod.SCIM', 'InputSourceKind': 'Keyboard Input Method'},
                {'Bundle ID': 'com.apple.inputmethod.SCIM', 'Input Mode': 'com.apple.inputmethod.SCIM.ITABC',
                 'InputSourceKind': 'Input Mode'}],
            'AppleSelectedInputSources': [self.ABC],
            'AppleCurrentKeyboardLayoutInputSourceID': 'com.apple.keylayout.ABC'})
        self.assertEqual(seed.user_templates({'user': 'erhai'})[0], 'zh_CN.lproj')

    def test_recipe_language(self):
        for settings, languages, locale, template in (
                ({'language': 'en'}, ['en-US'], 'en_US', 'English.lproj'),
                ({'language': 'en', 'locale': 'en_GB'}, ['en-GB'], 'en_GB', 'en_GB.lproj'),
                ({'language': 'ja', 'locale': 'ja_JP'}, ['ja-JP', 'en-JP'], 'ja_JP', 'Japanese.lproj')):
            with self.subTest(settings):
                entries = seeded(ORIGINALS, **settings)
                expected = {'AppleLanguages': languages, 'AppleLocale': locale}
                self.assertEqual(entries[SYSTEM_GLOBAL][0], expected)
                self.assertEqual(entries[USER_GLOBAL][0], {'AppleAntiAliasingThreshold': 4, **expected})
                self.assertNotIn(HITOOLBOX, entries)
                self.assertIn(template, seed.user_templates({'user': 'erhai', **settings}))
        with self.assertRaises(ValueError):
            seeded(language='ja')

    def test_setup_assistant_chooses_when_it_runs(self):
        entries = seeded(skip_setup=False)
        self.assertFalse({SYSTEM_GLOBAL, USER_GLOBAL, HITOOLBOX} & set(entries))
        self.assertEqual(seed.user_templates({'user': 'erhai', 'skip_setup': False}), [])


class MediaRoutingFeatureFlag(unittest.TestCase):
    PLIST = 'Library/Preferences/FeatureFlags/Domain/MediaExperience.plist'
    DIRS = ('Library/Preferences/FeatureFlags', 'Library/Preferences/FeatureFlags/Domain')

    def test_seeded_unconditionally_with_explicit_0755_directories(self):
        for settings in ({}, {'user': 'erhai', 'password': 'secret', 'auto_login': False},
                         {'user': 'erhai', 'password': 'secret', 'auto_login': True}):
            with self.subTest(settings=settings):
                entries = {path: (data, mode, uid, gid) for path, data, mode, uid, gid in seed.files(settings, {})}
                for directory in self.DIRS:
                    data, mode, uid, gid = entries[directory]
                    self.assertEqual((data, mode, uid, gid), (b'', seed.DIRECTORY, 0, 0))
                data, mode, uid, gid = entries[self.PLIST]
                self.assertEqual((mode, uid, gid), (0o644, 0, 0))
                self.assertEqual(plistlib.loads(data), {'MoveMXRoutingToAudiomxdOnMac': {'Enabled': False}})

    def test_overlay_tar_preserves_0755_directories_under_strict_umask_and_verifies(self):
        import apfs_macos
        import build_volumes
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            archive = tmp / 'overlay.tar'
            build_volumes.overlay(archive, 'Data', {}, {}, {})
            with tarfile.open(archive) as tar:
                members = {m.name: m for m in tar.getmembers()}
                for directory in self.DIRS:
                    self.assertIn(directory, members)
                    self.assertTrue(members[directory].isdir())
                    self.assertEqual((members[directory].mode, members[directory].uid, members[directory].gid),
                                     (0o755, 0, 0))
                self.assertIn(self.PLIST, members)
                self.assertTrue(members[self.PLIST].isfile())
                self.assertEqual((members[self.PLIST].mode, members[self.PLIST].uid, members[self.PLIST].gid),
                                 (0o644, 0, 0))
            dst = tmp / 'root'
            dst.mkdir()
            old_umask = os.umask(0o077)
            try:
                subprocess.run(['tar', '-C', str(dst), '-xpf', str(archive)], check=True)
            finally:
                os.umask(old_umask)
            for directory in self.DIRS:
                st = (dst / directory).lstat()
                self.assertTrue(stat.S_ISDIR(st.st_mode))
                self.assertEqual(stat.S_IMODE(st.st_mode), 0o755)
            # Re-verify directory checking in apfs_macos._verify_overlay() with non-root local uid/gid.
            uid, gid = os.getuid(), os.getgid()
            local_archive = tmp / 'local.tar'
            with tarfile.open(archive) as src, tarfile.open(local_archive, 'w') as out:
                for member in src.getmembers():
                    member.uid, member.gid = uid, gid
                    out.addfile(member, src.extractfile(member) if member.isfile() else None)
            apfs_macos._verify_overlay(local_archive, dst)
            # Confirm _verify_overlay() rejects a wrong directory mode (would fail if isdir() check were missing).
            os.chmod(dst / self.DIRS[1], 0o700)
            with self.assertRaisesRegex(RuntimeError, 'mode mismatch'):
                apfs_macos._verify_overlay(local_archive, dst)

    @unittest.skipUnless(sys.platform == 'darwin', 'requires macOS FeatureFlagsSupport.framework and libxpc')
    def test_macos_featureflags_parsers_disable_move_mx_routing(self):
        entries = {path: data for path, data, _, _, _ in seed.files({}, {})}
        raw = entries[self.PLIST]
        # 1. Verify libsystem_featureflags's plist parser (xpc_create_from_plist) decodes the
        # exact domain dictionary and boolean false value.
        libsystem = ctypes.CDLL('/usr/lib/libSystem.B.dylib')
        libsystem.xpc_create_from_plist.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
        libsystem.xpc_create_from_plist.restype = ctypes.c_void_p
        libsystem.xpc_dictionary_get_dictionary.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        libsystem.xpc_dictionary_get_dictionary.restype = ctypes.c_void_p
        libsystem.xpc_dictionary_get_value.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        libsystem.xpc_dictionary_get_value.restype = ctypes.c_void_p
        libsystem.xpc_get_type.argtypes = [ctypes.c_void_p]
        libsystem.xpc_get_type.restype = ctypes.c_void_p
        libsystem.xpc_bool_get_value.argtypes = [ctypes.c_void_p]
        libsystem.xpc_bool_get_value.restype = ctypes.c_bool
        libsystem.xpc_release.argtypes = [ctypes.c_void_p]
        xobj = libsystem.xpc_create_from_plist(raw, len(raw))
        self.assertTrue(xobj, 'xpc_create_from_plist rejected generated MediaExperience.plist')
        try:
            feature = libsystem.xpc_dictionary_get_dictionary(xobj, b'MoveMXRoutingToAudiomxdOnMac')
            self.assertTrue(feature, 'missing MoveMXRoutingToAudiomxdOnMac dictionary in XPC plist')
            enabled = libsystem.xpc_dictionary_get_value(feature, b'Enabled')
            self.assertTrue(enabled, 'missing Enabled value in XPC plist')
            xpc_type_bool = ctypes.addressof(ctypes.c_void_p.in_dll(libsystem, '_xpc_type_bool'))
            self.assertEqual(libsystem.xpc_get_type(enabled), xpc_type_bool)
            self.assertFalse(libsystem.xpc_bool_get_value(enabled))
        finally:
            libsystem.xpc_release(xobj)

        # 2. Verify Apple's boot-time FeatureFlagsSupport.framework FFConfiguration resolves a
        # synthetic FeatureComplete baseline (1 = enabled) to disabled (0) with our seeded plist.
        # Constants from /usr/libexec/init_featureflags (macOS 27.3 26C5035r): level 4 at
        # 0x10000111c (mov w4, #0x4 before stateForFeature:domain:level:); FFFeatureStateEnabled
        # == 1, FFFeatureStateDisabled == 0 (cmp x0, #0x1 on [state value]).
        try:
            ctypes.CDLL('/System/Library/PrivateFrameworks/FeatureFlagsSupport.framework/Versions/A/FeatureFlagsSupport')
        except OSError:
            self.skipTest('FeatureFlagsSupport.framework unavailable on this macOS host')
        objc = ctypes.CDLL('/usr/lib/libobjc.A.dylib')
        objc.objc_getClass.argtypes = [ctypes.c_char_p]
        objc.objc_getClass.restype = ctypes.c_void_p
        objc.sel_registerName.argtypes = [ctypes.c_char_p]
        objc.sel_registerName.restype = ctypes.c_void_p
        objc.class_getInstanceVariable.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        objc.class_getInstanceVariable.restype = ctypes.c_void_p
        objc.class_respondsToSelector.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        objc.class_respondsToSelector.restype = ctypes.c_bool
        objc.ivar_getOffset.argtypes = [ctypes.c_void_p]
        objc.ivar_getOffset.restype = ctypes.c_ssize_t
        msg = ctypes.cast(objc.objc_msgSend, ctypes.c_void_p).value

        def call(restype, *argtypes):
            return ctypes.CFUNCTYPE(restype, *argtypes)(msg)

        def sel(name):
            return objc.sel_registerName(name.encode())

        def nsstr(text):
            return call(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p)(
                objc.objc_getClass(b'NSString'), sel('stringWithUTF8String:'), text.encode())

        def nsarray(items):
            arr = call(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)(
                objc.objc_getClass(b'NSMutableArray'), sel('array'))
            add = call(None, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)
            for item in items:
                add(arr, sel('addObject:'), item)
            return arr

        cls = objc.objc_getClass(b'FFConfiguration')
        if not cls or not objc.class_respondsToSelector(cls, sel('initPrivateForBootTask')):
            self.skipTest('FFConfiguration initPrivateForBootTask unavailable on this macOS host')
        ivar = objc.class_getInstanceVariable(cls, b'searchPaths')
        if not ivar:
            self.skipTest('FFConfiguration searchPaths ivar unavailable on this macOS host')
        offset = objc.ivar_getOffset(ivar)
        self.assertGreater(offset, 0)

        def eval_state(search_dirs):
            cfg = call(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)(
                call(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)(cls, sel('alloc')),
                sel('initPrivateForBootTask'))
            self.assertTrue(cfg, 'FFConfiguration initPrivateForBootTask returned nil')
            old = ctypes.c_uint64.from_address(cfg + offset).value
            paths = nsarray([nsstr(str(d)) for d in search_dirs])
            call(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)(paths, sel('retain'))
            ctypes.c_uint64.from_address(cfg + offset).value = paths
            if old:
                call(None, ctypes.c_void_p, ctypes.c_void_p)(old, sel('release'))
            try:
                state = call(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_long)(
                    cfg, sel('stateForFeature:domain:level:'),
                    nsstr('MoveMXRoutingToAudiomxdOnMac'), nsstr('MediaExperience'), 4)
                self.assertTrue(state, 'stateForFeature:domain:level: returned nil')
                return call(ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p)(state, sel('value'))
            finally:
                call(None, ctypes.c_void_p, ctypes.c_void_p)(cfg, sel('release'))

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            unified = root / 'unified'
            system = root / 'system'
            empty_prefs = root / 'empty-prefs'
            prefs = root / 'prefs'
            for d in (unified, system, empty_prefs, prefs):
                (d / 'Domain').mkdir(parents=True)
            (system / 'Domain/MediaExperience.plist').write_bytes(
                plistlib.dumps({'MoveMXRoutingToAudiomxdOnMac': {'DevelopmentPhase': 'FeatureComplete'}},
                               fmt=plistlib.FMT_XML))
            (prefs / 'Domain/MediaExperience.plist').write_bytes(raw)
            self.assertEqual(eval_state([unified, system, empty_prefs]), 1)
            self.assertEqual(eval_state([unified, system, prefs]), 0)


if __name__ == '__main__':
    unittest.main()
