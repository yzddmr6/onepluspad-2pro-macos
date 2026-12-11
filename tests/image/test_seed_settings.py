#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Data seed: macOS defaults kept (wallpaper, screen saver, lock delay); the keybag-less lock fix; the language."""
from pathlib import Path
import plistlib
import sys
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

    def test_apsd_and_cryptexd_stay_enabled(self):
        for auto in (False, True):
            entries = seeded(auto_login=auto)
            self.assertNotIn('Library/LaunchDaemons/org.erhai.offline-services.plist', entries)
            self.assertNotIn('Library/Scripts/erhai-offline-services.sh', entries)
            if auto:
                disabled, *_ = entries[seed.DISABLED]
                self.assertNotIn('com.apple.apsd', disabled)
                self.assertNotIn('com.apple.security.cryptexd', disabled)
            else:
                self.assertNotIn(seed.DISABLED, entries)
        stale = {seed.DISABLED: plistlib.dumps({'com.apple.apsd': True, 'com.apple.security.cryptexd': True})}
        reseeded, *_ = seeded(stale, auto_login=True)[seed.DISABLED]
        self.assertNotIn('com.apple.apsd', reseeded)
        self.assertNotIn('com.apple.security.cryptexd', reseeded)
        for service in ('com.apple.apsd', 'com.apple.security.cryptexd'):
            for auto in (False, True):
                for old in (False, True):
                    with self.subTest(service=service, auto_login=auto, previous=old):
                        settings = {'auto_login': auto}
                        previous = plistlib.dumps({service: old, 'other.job': True})
                        updated = seed.launchd_overrides(settings, previous)
                        overrides = plistlib.loads(updated)
                        self.assertIs(overrides.get(service), None if old else False)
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


if __name__ == '__main__':
    unittest.main()
