# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 yzddmr6
# Origin: https://github.com/yzddmr6/onepluspad-2pro-mainline
# 0d1d32e870c94e5aff06f5b5b01aa5f3372ceaaf, tools/install.py (adapted workflow).
"""Standalone host installation, upgrade and recovery transactions."""
import argparse
from dataclasses import asdict, replace
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import runpy
import shlex
import shutil
import sys
import tarfile
import tempfile
import time
import uuid

from layout import (
    CFG,
    GIB,
    LAYOUT_SYSTEMS,
    LAYOUTS,
    SECTOR,
    TYPES,
    Partition,
    Table,
    commands,
    need,
    parse,
    plan,
    show,
    validate,
)
import identity
import sensors
from sparse import empty_overlay, encode, logical_size
from transport import Fastboot, Serial, preflight, quote

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'boot/menu'))
import config as menu_config  # noqa: E402

TRIPLET = ('boot_a', 'init_boot_a', 'vendor_boot_a')
MEMORY_RULES = REPO / 'tools/erhai-memory.py'
HOOK_TOOL = REPO / 'tools/boot-hook.py'
AVBTOOL = REPO / 'tools/build-support/avbtool.py'
BOARD_TOML = REPO / 'boards/erhai/board.toml'
GOP_TOML = REPO / 'boards/erhai/gop.toml'
STAGE0_META_MAGIC = b'STAGE0-META-V1\0\0'
STAGE0_HANDOFF_BODY_START = 0x48
STAGE0_HANDOFF_BODY_END = 0x80
STAGE0_MAILBOX_BYTES = 4096
BOOT_HEALTHY_MARKER = 'ErhaiBootMailbox: clear-attempts ok'
# XNU 0056 timed warm reset (machine_routines.c). Measured OPD2413 fresh-install first boots (flattening
# 26,879 Data seed pages): WindowServer exec at 41 s, loginwindow at 51-53 s, full desktop at 96-99 s
# (resumed boots reach desktop in 31-39 s). 180 s leaves ~80 s idle desktop headroom after boot-healthy.
TRIAL_RESET_SECONDS = 180
TRIAL_BOOT_ARGS = f'piano-reset-after={TRIAL_RESET_SECONDS}'
# Derived from TRIAL_RESET_SECONDS plus the 120 s RAM-session reconnect ceiling: measured pre-XNU boot
# (ABL + UEFI + 3 s multi-OS menu + DarwinBoot) is ~20 s and warm reset into the RAM installer is <25 s.
TRIAL_RECONNECT_SECONDS = TRIAL_RESET_SECONDS + 120


def parse_mailbox_u64(report):
    mb_match = re.search(r'^MAILBOX_U64=([^\n]*)$', report, re.M)
    try:
        return b''.join(int(w, 16).to_bytes(8, 'little') for w in (mb_match[1].split() if mb_match else ()))
    except (ValueError, OverflowError):
        return b''


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def save_json(path, obj):
    with Path(path).open('x') as stream:
        json.dump(obj, stream, indent=2)
        stream.write('\n')
        stream.flush()
        os.fsync(stream.fileno())


def memory_identity(record):
    """SHA-256 of the RAM layout that tools/erhai-memory.py derives from a memory map (the record its extract()
    returns for a live device tree, or the erhai-memory.json saved from one): the DDR banks, the main range, the
    holes in it and the low runs outside it, which a build compiles into its firmware and device tree."""
    layout = runpy.run_path(str(MEMORY_RULES))['physical_layout'](record['banks'], record['granted'], record['reserved'])
    fields = {name: layout[name] for name in ('banks', 'main', 'excluded', 'outside')}
    return hashlib.sha256(json.dumps(fields, sort_keys=True, separators=(',', ':')).encode()).hexdigest()


class Installer:
    def __init__(self, args, fastboot=None, serial=None, board_toml=BOARD_TOML, gop_toml=GOP_TOML):
        self.args = args
        self.fb = fastboot or Fastboot(args.serial, args.fastboot)
        self.channel = serial
        self.work = args.work.resolve()
        self.bundle = args.bundle.resolve() if args.bundle else None
        self.manifest = json.loads((self.bundle / 'install.json').read_text()) if self.bundle else None
        # update writes only the ESP: --execute; --erase-android remains its alias.
        self.apply = args.erase_android or args.execute
        self.verified = set()
        self.board_toml = Path(board_toml)
        self.gop_toml = Path(gop_toml)

    def file(self, role):
        entry = self.manifest['files'][role]
        path = self.bundle / entry['name']
        need(path.is_file(), f'Missing {role}: {path}')
        need(path.stat().st_size == entry['bytes'], f'{role} file size differs')
        return path

    def verify_files(self, roles):
        for role in roles:
            if role not in self.verified:
                need(digest(self.file(role)) == self.manifest['files'][role]['sha256'], f'{role} digest differs')
                self.verified.add(role)

    def connect(self, timeout=120):
        need(self.fb.variable('current-slot') == 'a', 'Only active slot A is supported')
        need(self.fb.variable('is-userspace') == 'no', 'Use bootloader fastboot, not fastbootd')
        need(self.fb.variable('unlocked').lower() in ('yes', 'true'), 'Unlock the tablet before installation')
        if not self.args.installer_image:
            self.verify_files(['installer'])
        image = self.args.installer_image or self.file('installer')
        if self.channel is None:
            preflight()
        self.fb.run('boot', image)
        self.wait_ram_session(timeout=timeout)

    def wait_ram_session(self, timeout=120):
        if self.channel is None:
            self.channel = Serial(self.args.port, timeout=timeout)
        raw = self.channel.run('installer-device inspect')
        model = re.search(r'^MODEL=(.*)$', raw, re.M)
        cmdline = re.search(r'^CMDLINE=(.*)$', raw, re.M)
        need(model and (model[1] == 'OnePlus Pad 2 Pro' or ',erhai-' in model[1]), 'Wrong tablet model')
        need(cmdline is not None, 'Missing bootloader identity')
        words = cmdline[1].split()
        need('oplusboot.prjname=' + CFG['project_id'] in words, 'Wrong board project ID')
        need(any(s in words for s in ('oplusboot.serialno=' + self.args.serial, 'androidboot.serialno=' + self.args.serial)),
             'Serial port belongs to a different tablet')
        need('rdinit=/init' in words and 'erhai.installer=1' in words, 'Not running the RAM installer')
        mounts = raw.partition('\nMOUNTS\n')[2]
        need(not re.search(r'^/dev/(?:sd|disk/)', mounts, re.M), 'A storage filesystem is already mounted')
        self.raw = raw
        self.table = parse(raw)
        self.existing = validate(self.table)
        show(self.table)

    def inspect(self):
        if self.args.memory_output:
            save_json(self.args.memory_output, self.live_memory())
            print('Saved board memory grant: ' + str(self.args.memory_output))

    def live_memory(self):
        """This tablet's memory map, extracted from its live device tree."""
        with tempfile.TemporaryDirectory() as temporary:
            fdt = Path(temporary) / 'live.dtb'
            self.channel.download('/sys/firmware/fdt', fdt)
            return runpy.run_path(str(MEMORY_RULES))['extract'](fdt)

    def check_memory(self):
        """The bundle's firmware and device tree carry the memory map it was built with; on a tablet with another
        map (12 GB and 16 GB models, or a map copied from someone else's inputs) macOS would fail at the first
        start after the disk was erased. Read-only, before anything is written."""
        expected = self.manifest.get('memory_sha256')
        need(expected, 'This bundle does not record the memory map it was built for; rebuild it')
        need(memory_identity(self.live_memory()) == expected,
             'This bundle was built for a different memory map than this tablet\'s (memory_sha256); nothing was '
             'written. Remove erhai-memory.json from the build\'s inputs directory and build the bundle again with '
             '--serial, which reads this tablet\'s map')

    def preview(self, command):
        print('PLAN ' + command, flush=True)

    def boot_info(self):
        text = self.channel.run('installer-device boot-info')
        result = {}
        for name in TRIPLET:
            size = re.search(r'^' + name + r' (\d+)$', text, re.M)
            sha = re.search(r'^([a-f0-9]{64})\s+/dev/disk/by-partlabel/' + name + r'$', text, re.M)
            need(size and sha, f'Missing full-partition identity for {name}')
            result[name] = {'bytes': int(size[1]), 'sha256': sha[1]}
        return result

    def backup(self, info):
        # New directory only: failed runs never overwrite a known recovery set.
        backup = self.work / 'backup'
        need(not backup.exists(), 'Backup already exists; choose a new --work directory and retain the old backup')
        backup.mkdir(parents=True)
        self.channel.run('sgdisk --backup=/run/gpt.bin ' + CFG['disk'])
        self.channel.download('/run/gpt.bin', backup / 'gpt.bin')
        need(digest(backup / 'gpt.bin') == self.channel.run('sha256sum /run/gpt.bin').split()[0],
             'GPT backup transfer mismatch; refusing writes')
        (backup / 'table.txt').write_text(self.raw)
        current = backup / 'current'
        current.mkdir()
        for name in TRIPLET:
            path = current / (name + '.img')
            self.channel.download('/dev/disk/by-partlabel/' + name, path)
            need(path.stat().st_size == info[name]['bytes'] and digest(path) == info[name]['sha256'],
                 f'Incomplete {name} backup; refusing writes')
        android = backup / 'android'
        android.mkdir()
        android_info = {}
        if self.args.android_backup:
            source = 'host-archive'
            for name in TRIPLET:
                original = self.args.android_backup / (name + '.img')
                need(original.is_file() and original.stat().st_size == info[name]['bytes'],
                     f'Supply a full original {name}.img in --android-backup')
                shutil.copyfile(original, android / original.name)
        elif self.existing == 'stock':
            # A stock GPT alone does not prove a stock boot. Refuse installer, Linux and Stage 0 markers.
            raw_boot = (current / 'boot_a.img').read_bytes()
            head = raw_boot[:4096]
            need(b'erhai.installer=1' not in head,
                 'boot_a holds the RAM installer that an earlier installation put there before it stopped; it is not '
                 'the original Android boot. Run again with that installation\'s Android backup, '
                 '--android-backup EARLIER_WORK/backup/android, or first flash EARLIER_WORK/backup/current/boot_a.img '
                 'to boot_a')
            need(b'erhai.boot=mainline' not in head, 'Current boot is Linux; supply --android-backup')
            need(STAGE0_META_MAGIC not in raw_boot, 'Current boot already carries Stage 0; supply --android-backup')
            source = 'current-stock-layout'
            for name in TRIPLET:
                os.link(current / (name + '.img'), android / (name + '.img'))
        elif any(p.name == 'linux_rootfs' for p in self.table.parts):
            source = 'erhai-switch-android-archive'
            self.channel.run('installer-device android-archive')
            try:
                for name in TRIPLET:
                    remote = '/run/linux/var/lib/erhai/switch/android/' + name.removesuffix('_a') + '.img'
                    path = android / (name + '.img')
                    self.channel.download(remote, path)
                    expected = self.channel.run('sha256sum ' + quote(remote)).split()[0]
                    need(path.stat().st_size == info[name]['bytes'] and digest(path) == expected,
                         f'Incomplete original {name} backup')
            finally:
                self.channel.run('umount /run/linux')
        else:
            raise ValueError('Reinstallation needs the original --android-backup triplet')
        for name in TRIPLET:
            path = android / (name + '.img')
            android_info[name] = {'bytes': path.stat().st_size, 'sha256': digest(path)}
        save_json(backup / 'backup.json', dict(serial=self.args.serial, disk_guid=self.table.guid,
                  table_sha256=digest(backup / 'table.txt'), gpt_sha256=digest(backup / 'gpt.bin'),
                  current=info, android=android_info, android_source=source))
        return backup

    def validate_bundle(self):
        need(self.manifest and self.manifest.get('format') == 2, 'Expected BM3 installer bundle format 2')
        need(self.manifest.get('layout') in LAYOUTS, 'Bundle layout is missing or unsupported')
        need(self.manifest['data_bytes'] > 0, 'Invalid logical Data size')
        need(logical_size(self.file('root')) == self.manifest['root_bytes'], 'Root logical size differs')
        need(self.file('esp').stat().st_size == GIB, 'Expected a 1 GiB ESP')
        for role in ('stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml'):
            need(role in self.manifest['files'], f'Bundle is missing {role}')
        if 'linux' in LAYOUT_SYSTEMS[self.manifest['layout']]:
            need('ext4_dxe' in self.manifest['files'], 'Linux layout bundle is missing ext4_dxe')

    def compose_boot_target(self, expected_bytes):
        """Build the Stage 0 boot_a image on the host via tools/boot-hook.py before modifying partitions."""
        hook = runpy.run_path(str(HOOK_TOOL))['hook_boot_image']
        target = self.work / 'boot-target.img'
        has_android = 'android' in LAYOUT_SYSTEMS[self.args.layout]
        android_boot = (self.work / 'backup/android/boot_a.img') if has_android else None
        hook(
            android_path=android_boot,
            no_android=not has_android,
            stage0_path=self.file('stage0'),
            uefi_path=self.file('uefi_esp'),
            output_path=target,
            board_path=self.board_toml,
            gop_path=self.gop_toml,
            avbtool_path=AVBTOOL,
        )
        need(target.stat().st_size == expected_bytes,
             f'Hooked boot_a image ({target.stat().st_size} B) differs from boot_a ({expected_bytes} B)')
        return target

    def install(self):
        self.validate_bundle()
        self.check_memory()
        need(self.manifest.get('layout') == self.args.layout, 'Bundle was built for a different layout')
        new = plan(self.table, self.args.layout, self.manifest['root_bytes'], self.manifest['data_bytes'])
        systems = LAYOUT_SYSTEMS[self.args.layout]
        print('Proposed layout (all Android, Linux and macOS user data will be lost):')
        show(new)
        new.parts = [replace(p, guid=str(uuid.uuid4()).upper()) if not p.guid else p for p in new.parts]
        cmd = commands(self.table, new)
        self.preview('installer-device boot-info')
        self.preview_sensor_read()
        self.preview('sgdisk --backup=/run/gpt.bin ' + CFG['disk'])
        self.preview('download /run/gpt.bin -> ' + str(self.work / 'backup/gpt.bin'))
        self.preview('sha256sum /run/gpt.bin')
        for name in TRIPLET:
            self.preview('download /dev/disk/by-partlabel/' + name + ' -> ' +
                         str(self.work / 'backup/current' / (name + '.img')))
        if self.args.android_backup:
            self.preview('copy original host Android triplet -> ' + str(self.work / 'backup/android'))
        elif self.existing == 'stock':
            self.preview('retain current stock triplet -> ' + str(self.work / 'backup/android'))
        elif any(p.name == 'linux_rootfs' for p in self.table.parts):
            self.preview('installer-device android-archive')
            for name in TRIPLET:
                remote = '/run/linux/var/lib/erhai/switch/android/' + name.removesuffix('_a') + '.img'
                self.preview('download ' + remote + ' -> ' + str(self.work / 'backup/android' / (name + '.img')))
                self.preview('sha256sum ' + remote)
            self.preview('umount /run/linux')
        hook_mode = ('--android ' + str(self.work / 'backup/android/boot_a.img')) if 'android' in systems else '--no-android'
        self.preview(f'tools/boot-hook.py {hook_mode} --stage0 stage0.bin --uefi uefi-esp.img -o ' +
                     str(self.work / 'boot-target.img'))
        self.preview('sync; reboot-bootloader; fastboot flash boot_a installer.img; fastboot boot installer.img; '
                     'sha256sum /dev/disk/by-partlabel/boot_a')
        self.preview('installer-device inspect')
        self.preview('blockdev --setrw ' + CFG['disk'])
        self.preview(shlex.join(cmd))
        self.preview('sgdisk --verify ' + CFG['disk'])
        self.preview('installer-device inspect')
        self.preview('sync; reboot-bootloader')
        for part in new.parts[14:]:
            self.preview(shlex.join([*self.fb.base, 'getvar', 'partition-size:' + part.name]))
        for name in ('userdata', 'metadata'):
            self.preview(shlex.join([*self.fb.base, 'erase', name]))
        for name, file in [('macos_esp', self.work / 'esp.sparse'), ('macos_root', self.file('root')),
                           ('macos_data', self.work / 'data-init.sparse')]:
            self.preview(shlex.join([*self.fb.base, '-S', '256M', 'flash', name, str(file)]))
        self.preview_device_files(new)
        self.preview(shlex.join([*self.fb.base, 'boot', str(self.work / 'boot-target.img')]) +
                     ' (verify default system boot via pstore clear-attempts log + mailbox +0x48..+0x7F handoff before flashing boot_a)')
        self.preview(shlex.join([*self.fb.base, '-S', '256M', 'flash', 'boot_a', str(self.work / 'boot-target.img')]) +
                     '; fastboot boot installer.img; sha256sum /dev/disk/by-partlabel/boot_a')
        if 'linux' in systems:
            self.linux_next()
        if not self.apply:
            print('Read-only plan. Add --erase-android to execute this destructive installation.')
            return
        self.verify_files(['root', 'esp', 'stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml'] +
                          (['ext4_dxe'] if 'ext4_dxe' in self.manifest['files'] else []))
        live_sizes = self.boot_info()
        self.work.mkdir(parents=True, exist_ok=True)
        encode(self.file('esp'), self.work / 'esp.sparse', first_lba=new.part('macos_esp').first)
        empty_overlay(self.work / 'data-init.sparse', new.part('macos_data').size, self.manifest['data_bytes'])
        self.sensor_pack()
        self.identity_file()
        backup_dir = self.backup(live_sizes)
        if 'android' in systems:
            record = json.loads((backup_dir / 'backup.json').read_text())
            modified_aux = [
                name for name in ('init_boot_a', 'vendor_boot_a')
                if live_sizes[name]['sha256'] != record['android'][name]['sha256']
            ]
            need(not modified_aux,
                 f'Live {", ".join(modified_aux)} differ from stock Android; this installer does not write those '
                 'partitions. Restore stock Android first (e.g. tools/install restore-android or erhai-switch) before '
                 f'installing --layout {self.args.layout}')
        self.compose_boot_target(live_sizes['boot_a']['bytes'])
        self.state = dict(
            serial=self.args.serial,
            layout=self.args.layout,
            manifest_sha256=digest(self.bundle / 'install.json'),
            boot_bytes=live_sizes['boot_a']['bytes'],
            verified_boot_sha256=None,
            table=asdict(new),
            completed=[],
        )
        self.save_state()
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
        original = self.table
        self.park_boot()
        need(parse(self.channel.run('installer-device inspect')) == original, 'GPT changed since planning')
        self.channel.run('blockdev --setrw ' + CFG['disk'])
        self.channel.run(shlex.join(cmd))
        checked = self.channel.run('sgdisk --verify ' + CFG['disk'])
        need('No problems found' in checked, 'GPT verification failed; keep backup and stop')
        actual = parse(self.channel.run('installer-device inspect'))
        need(actual == new, 'Written GPT differs from plan')
        self.finish_install(new)

    def reconnect(self, timeout=120):
        if self.channel:
            self.channel.close()
            self.channel = None
        self.connect(timeout=timeout)

    def wait_after_trial_boot(self, timeout=TRIAL_RECONNECT_SECONDS):
        if self.channel:
            self.channel.close()
            self.channel = None
        self.wait_ram_session(timeout=timeout)

    def park_boot(self, mismatch_message='boot_a does not hold the RAM installer; the GPT is unchanged, stop'):
        """Put the sealed RAM installer in boot_a before the table changes, then start it again.
        An old system left in boot_a would start after any reset on partitions the new table re-points;
        an erased boot_a is no way out either, as this bootloader then refuses `fastboot boot` (Load
        Error). A reset now starts the read-only RAM installer, whose session ends in fastboot."""
        image = self.args.installer_image or self.file('installer')
        with image.open('rb') as stream:
            stream.seek(-64, os.SEEK_END)
            sealed = stream.read(4) == b'AVBf'
        need(sealed and image.stat().st_size == int(self.fb.variable('partition-size:boot_a'), 16),
             'The RAM installer image must be AVB sealed to fill boot_a')
        self.fb.flash('boot_a', image)
        self.reconnect()
        text = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a')
        need(text.split()[:1] == [digest(image)], mismatch_message)

    def save_state(self):
        path = self.work / 'install-state.json'
        temporary = path.with_suffix('.tmp')
        with temporary.open('w') as stream:
            json.dump(self.state, stream, indent=2)
            stream.flush()
            os.fsync(stream.fileno())
        temporary.replace(path)
        fd = os.open(self.work, os.O_RDONLY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)

    def resume(self):
        self.validate_bundle()
        self.state = json.loads((self.work / 'install-state.json').read_text())
        need(self.state['serial'] == self.args.serial and
             self.state['manifest_sha256'] == digest(self.bundle / 'install.json'),
             'Resume requires the original tablet and bundle')
        self.args.layout = self.state['layout']
        saved = self.state['table']
        new = Table(saved['sectors'], saved['last'], saved['guid'],
                    [Partition(**p) for p in saved['parts']])
        need(self.table == new, 'Live GPT differs from saved plan; restore GPT before continuing')
        need('No problems found' in self.channel.run('sgdisk --verify ' + CFG['disk']),
             'Live GPT is invalid')
        show(new)
        if not self.apply:
            print('Read-only resume plan. Add --erase-android to finish installation.')
            return
        self.verify_files(['root', 'esp', 'stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml'] +
                          (['ext4_dxe'] if 'ext4_dxe' in self.manifest['files'] else []))
        encode(self.file('esp'), self.work / 'esp.sparse', first_lba=new.part('macos_esp').first)
        empty_overlay(self.work / 'data-init.sparse', new.part('macos_data').size, self.manifest['data_bytes'])
        self.compose_boot_target(self.state['boot_bytes'])
        if 'device-files:macos_esp' not in self.state['completed'] and not (self.work / 'sensors/erhai-sensors.pack').is_file():
            self.sensor_pack()
        self.finish_install(new)

    def preview_sensor_read(self):
        self.preview('installer-device sensors')
        self.preview('download /run/sensors/persist.tar -> ' + str(self.work / 'sensors/persist.tar'))
        self.preview('sha256sum /run/sensors/persist.tar')
        self.preview('make-erhai-sensor-pack.py -> ' + str(self.work / 'sensors/erhai-sensors.pack'))

    def sensor_pack(self):
        """This tablet's sensor pack, built on the host from its persist registry and SoC identity; the RAM
        environment mounts persist read-only and ends the read within its own deadline. None, with a warning,
        when the pack cannot be built: macOS still installs and runs, without automatic brightness and rotation."""
        stage = self.work / 'sensors'
        try:
            text = self.channel.run('installer-device sensors', timeout=120)
            shutil.rmtree(stage, ignore_errors=True)
            stage.mkdir(parents=True)
            self.channel.download('/run/sensors/persist.tar', stage / 'persist.tar')
            need(digest(stage / 'persist.tar') == self.channel.run('sha256sum /run/sensors/persist.tar').split()[0],
                 'Sensor registry transfer mismatch')
            return sensors.build(text, stage)
        except (RuntimeError, ValueError, tarfile.TarError) as error:
            shutil.rmtree(stage, ignore_errors=True)
            print('WARNING No sensor pack was built: ' + ' '.join(str(error).split()), flush=True)
            print('WARNING macOS works without it, but automatic brightness and automatic rotation stay off. '
                  'To add it later, run update with this bundle; it builds the pack when the ESP has none:', flush=True)
            print('WARNING   ' + shlex.join(['python3', 'tools/install', 'update', '--serial', self.args.serial,
                                           '--bundle', str(self.bundle), '--work', '/path/to/new-private-work',
                                           '--execute']), flush=True)
            return None

    def identity_file(self):
        """The v2 identity this installation writes to the ESP (tools/installer/identity.py), prepared through
        identity.ensure() and kept in --work/identity."""
        path = self.work / 'identity/IDENTITY.BIN'
        if not path.is_file():
            data = identity.ensure(None)
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open('xb') as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
        return path

    def device_files(self):
        """This tablet's own ESP files, as (host file, ESP path): its identity, and its sensor pack when one was built."""
        pack = self.work / 'sensors/erhai-sensors.pack'
        return [(self.identity_file(), identity.FILE)] + ([(pack, sensors.PACK)] if pack.is_file() else [])

    def preview_device_files(self, table):
        esp = CFG['disk'] + str(table.part('macos_esp').number)
        files = [(self.work / 'identity/IDENTITY.BIN', identity.FILE),
                 (str(self.work / 'sensors/erhai-sensors.pack') + ' (when built)', sensors.PACK)]
        self.preview('fastboot boot installer.img')
        for local, target in files:
            staged = '/run/' + PurePosixPath(target).name
            self.preview(f'upload {local} -> {staged}; sha256sum {staged}')
        self.preview(f'blockdev --setrw {CFG["disk"]}; mount -t vfat -o rw {esp} /run/esp')
        for _, target in files:
            path = '/run/esp/' + target
            self.preview(f'cp /run/{PurePosixPath(target).name} {path}.NEW && sync && mv {path}.NEW {path} && sync; '
                         f'sha256sum {path}')
        self.preview('umount /run/esp; sync; reboot-bootloader')

    def write_device_files(self, table):
        """Add this tablet's files to the freshly written ESP from the RAM installer, which boot_a still holds."""
        self.reconnect()
        self.install_files(self.device_files(), CFG['disk'] + str(table.part('macos_esp').number))
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')

    def install_files(self, files, esp):
        """Write (host file, ESP path) pairs from the RAM installer: each file is staged in RAM and checked before the
        ESP becomes writable, then copied beside its target as .NEW, synced, renamed over it and read back."""
        for local, target in files:
            staged = '/run/' + PurePosixPath(target).name
            self.channel.upload(local, staged)
            need(self.channel.run('sha256sum ' + staged).split()[0] == digest(local), f'{target} transfer mismatch')
        self.channel.run('blockdev --setrw ' + CFG['disk'])
        self.channel.run(f'mkdir -p /run/esp; mount -t vfat -o rw {esp} /run/esp')
        try:
            for local, target in files:
                path = '/run/esp/' + target
                parent = str(PurePosixPath(path).parent)
                self.channel.run(
                    f'mkdir -p {quote(parent)} && cp /run/{PurePosixPath(target).name} {path}.NEW && '
                    f'sync && mv {path}.NEW {path} && sync'
                )
                need(self.channel.run('sha256sum ' + path).split()[0] == digest(local), f'{target} readback mismatch')
        finally:
            self.channel.run('if grep -q " /run/esp " /proc/mounts; then umount /run/esp; fi')

    def verify_boot_target(self, table, boot_target):
        """Boot the hooked boot_a image via `fastboot boot` first and require positive evidence from pstore
        and mailbox +0x48..+0x7F that Stage 0 ran and ErhaiBootMailbox cleared attempts before flashing boot_a."""
        esp = CFG['disk'] + str(table.part('macos_esp').number)
        boot_sha = digest(boot_target)
        trial_toml = self.work / 'unixnu-trial.toml'
        trial_toml.write_text(
            menu_config.generate_unixnu_toml(
                LAYOUT_SYSTEMS[self.args.layout],
                board_config=self.board_toml,
                macos=menu_config.MacosEntry(args=TRIAL_BOOT_ARGS),
            ),
            encoding='utf-8',
        )
        self.reconnect()
        self.install_files([(trial_toml, 'EFI/UniXNU/unixnu.toml')], esp)
        self.channel.run('installer-device clear-boot-state')
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')

        resume_cmd = shlex.join([
            'python3', 'tools/install', 'resume', '--serial', self.args.serial,
            '--bundle', str(self.bundle), '--work', str(self.work), '--erase-android',
        ])
        self.fb.run('boot', boot_target)
        # Timed reset in XNU (or Gunyah watchdog on a hang) returns into boot_a, which still holds installer.img.
        try:
            self.wait_after_trial_boot()
        except TimeoutError as exc:
            raise TimeoutError(
                f'Trial boot did not return to the RAM installer within {TRIAL_RECONNECT_SECONDS} s ({exc}); '
                'boot_a was NOT written and still holds the RAM installer. The tablet is stopped either in the '
                'UniXNU menu, inside macOS (if the timed reset did not fire), or in the RAM installer if its USB '
                'serial did not enumerate. Force a reboot to bootloader fastboot (or let the RAM installer session '
                f'time out into fastboot) and run:\n  {resume_cmd}'
            ) from None
        report = self.channel.run('installer-device check-default-boot')
        try:
            self.install_files([(self.file('unixnu_toml'), 'EFI/UniXNU/unixnu.toml')], esp)
        finally:
            self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')

        mb = parse_mailbox_u64(report)
        console = report.partition('\nCONSOLE\n')[2]
        handoff_written = (
            len(mb) == STAGE0_MAILBOX_BYTES
            and any(mb[STAGE0_HANDOFF_BODY_START:STAGE0_HANDOFF_BODY_END])
        )
        healthy = (
            handoff_written
            and 'DarwinBoot XNU entry' in console
            and 'piano-reset-after:' in console
            and BOOT_HEALTHY_MARKER in console
        )
        need(healthy,
             'Temporary boot of hooked boot_a did not record Stage 0 handoff (+0x48..+0x7F) and '
             'ErhaiBootMailbox clear-attempts in pstore; boot_a was not written')
        need(digest(boot_target) == boot_sha, 'boot-target.img changed during temporary boot')
        return boot_sha

    def flash_verified_boot(self, boot_target):
        """Write the temporary-boot-verified boot_a image once, then read back and compare full SHA-256."""
        want_sha = digest(boot_target)
        need(want_sha == self.state.get('verified_boot_sha256'),
             'boot-target.img changed since temporary boot verification; re-run verify-boot')
        self.fb.flash('boot_a', boot_target)
        self.reconnect()
        got = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[:1]
        if got != [want_sha]:
            resume_cmd = shlex.join([
                'python3', 'tools/install', 'resume', '--serial', self.args.serial,
                '--bundle', str(self.bundle), '--work', str(self.work), '--erase-android',
            ])
            restore_cmd = shlex.join([
                'python3', 'tools/install', 'restore-android', '--serial', self.args.serial,
                '--bundle', str(self.bundle), '--backup', str(self.work / 'backup'), '--erase-android',
            ])
            print('WARNING boot_a readback differed from the verified image; restoring the RAM installer into '
                  'boot_a so fastboot boot stays usable.', flush=True)
            self.channel.reboot_bootloader()
            need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
            self.park_boot(
                mismatch_message='Failed to re-park the RAM installer in boot_a after readback mismatch; '
                                 f'backups are in {self.work / "backup"}'
            )
            self.channel.reboot_bootloader()
            need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
            print('NEXT The tablet is in bootloader fastboot with the verified RAM installer parked in boot_a.')
            print('NEXT Retry flashing boot_a with:\n  ' + resume_cmd)
            print('NEXT Or restore stock Android with:\n  ' + restore_cmd)
            raise ValueError(
                'boot_a readback differed from the written image; the RAM installer was re-parked and verified in '
                f'boot_a and backups are in {self.work / "backup"}. Next, run:\n  {resume_cmd}'
            )
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')

    def finish_install(self, new):
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
        for part in new.parts[14:]:
            size = int(self.fb.variable('partition-size:' + part.name), 16)
            need(size == part.size, f'Fastboot has stale geometry for {part.name}')
        boot_target = self.work / 'boot-target.img'
        if 'verify-boot:boot_a' in self.state['completed'] and 'flash-boot:boot_a' not in self.state['completed']:
            if self.state.get('verified_boot_sha256') != digest(boot_target):
                self.state['completed'] = [k for k in self.state['completed'] if k != 'verify-boot:boot_a']
                self.state['verified_boot_sha256'] = None
                self.save_state()
        actions = [('erase', name, None) for name in ('userdata', 'metadata')]
        actions += [('flash', name, file) for name, file in [
            ('macos_esp', self.work / 'esp.sparse'), ('macos_root', self.file('root')),
            ('macos_data', self.work / 'data-init.sparse')]]
        # The identity always, the sensor pack when it was built: one RAM session for both.
        actions.append(('device-files', 'macos_esp', None))
        actions.append(('verify-boot', 'boot_a', boot_target))
        actions.append(('flash-boot', 'boot_a', boot_target))
        for operation, name, file in actions:
            key = operation + ':' + name
            if key in self.state['completed']:
                continue
            if operation == 'erase':
                self.fb.run('erase', name)
            elif operation == 'device-files':
                self.write_device_files(new)
            elif operation == 'verify-boot':
                self.state['verified_boot_sha256'] = self.verify_boot_target(new, file)
            elif operation == 'flash-boot':
                self.flash_verified_boot(file)
            else:
                self.fb.flash(name, file)
            self.state['completed'].append(key)
            self.save_state()
        print('Installation written and boot_a verified by temporary boot + full readback. Keep the host backup.')
        if 'linux' in LAYOUT_SYSTEMS[self.args.layout]:
            self.linux_next()
        self.fb.run('reboot')

    def linux_next(self):
        print('Linux partitions are created; populate linux_rootfs and linux_data without rewriting boot_a:')
        print('NEXT Stage tools/boot-switch/linux/install (DESTDIR=<mounted-rootfs>) into your Ubuntu rootfs so '
              '/boot/erhai is populated, then erase and flash linux_rootfs and linux_data in fastboot:')
        for name in ('linux_rootfs', 'linux_data'):
            print('  ' + shlex.join([*self.fb.base, 'erase', name]))
            print('  ' + shlex.join([*self.fb.base, '-S', '256M', 'flash', name, f'/path/to/{name}.img']))

    def installed_version(self):
        need(all(any(p.name == name and p.kind == kind for p in self.table.parts)
                 for name, kind in TYPES.items() if name.startswith('macos_')), 'Missing typed macOS partitions')
        text = self.channel.run('installer-device version')
        print('Installed VERSION: ' + text)
        print('Candidate VERSION: ' + self.manifest['version'])
        try:
            installed = json.loads(text)
        except json.JSONDecodeError:
            return None
        if self.manifest.get('project_sha256'):
            before = installed.get('project_sha256') if isinstance(installed, dict) else None
            print('Project image: ' + (before or 'none (components in the Data volume; the image takes their place)') +
                  ' -> ' + self.manifest['project_sha256'])
        return installed

    def update(self):
        """Upgrade ESP components in place (rotating BOOT.PREV.BIN and UniXNU.prev.efi); boot_a is never written."""
        self.validate_bundle()
        self.check_memory()
        installed = self.installed_version()
        esp_device = CFG['disk'] + str(self.table.part('macos_esp').number)
        has_ext4 = 'ext4_dxe' in self.manifest['files']
        managed = [
            ('payload', 'EFI/DARWIN/BOOT.BIN', 'EFI/DARWIN/BOOT.PREV.BIN'),
            ('version', 'EFI/DARWIN/VERSION', None),
            ('uni_xnu_efi', 'EFI/UniXNU/UniXNU.efi', 'EFI/UniXNU/UniXNU.prev.efi'),
        ]
        if has_ext4:
            managed.append(('ext4_dxe', 'EFI/UniXNU/Ext4Dxe.efi', None))

        backup = self.work / 'update-backup' / time.strftime('%Y%m%dT%H%M%SZ', time.gmtime())
        self.preview('download /dev/disk/by-partlabel/boot_a (verify Stage 0 and board UEFI match bundle)')
        self.preview(f'mkdir -p /run/esp; mount -t vfat -o ro {esp_device} /run/esp')
        for _, rel, _ in managed:
            self.preview(f'if [ -f /run/esp/{rel} ]; then sha256sum /run/esp/{rel}; fi')
        self.preview(f'test -f /run/esp/{sensors.PACK}')
        self.preview(f'test -f /run/esp/{identity.FILE}')
        self.preview('umount /run/esp')
        self.preview('when the ESP has no sensor pack:')
        self.preview_sensor_read()
        self.preview('when the ESP identity is absent or v1: ensure v2 ' + str(backup / 'IDENTITY.BIN') +
                     ' (preserving existing ECID/MAC) and write it before boot components')
        for role, rel, prev_rel in managed:
            name = PurePosixPath(rel).name
            self.preview(f'upload {self.file(role)} -> /run/{name}.NEW; sha256sum /run/{name}.NEW')
            if prev_rel:
                self.preview(f'when /run/esp/{rel} changes: cp /run/esp/{rel} /run/esp/{prev_rel}.NEW && sync && '
                             f'mv /run/esp/{prev_rel}.NEW /run/esp/{prev_rel} && sync')
            self.preview(f'cp /run/{name}.NEW /run/esp/{rel}.NEW && sync && mv /run/esp/{rel}.NEW /run/esp/{rel} && sync')
        self.preview('sync; reboot-bootloader; fastboot reboot (boot_a untouched)')
        if not self.apply:
            print('Read-only update plan. Add --execute to write ESP updates; boot_a, Android and Data are untouched.')
            return

        need(isinstance(installed, dict), 'The ESP has no readable VERSION; a boot-only update cannot check compatibility')
        if 'root_code_sha256' in installed and 'root_code_sha256' in self.manifest:
            need(installed['root_code_sha256'] == self.manifest['root_code_sha256'],
                 'The programs on the installed system volume differ from this bundle\'s (root_code_sha256); '
                 'reinstall the system volume')
            if 'root_inputs_sha256' in installed and 'root_inputs_sha256' in self.manifest:
                need(installed['root_inputs_sha256'] == self.manifest['root_inputs_sha256'],
                     'The installed system volume was built from other inputs than this bundle\'s (root_inputs_sha256: '
                     'the Apple images, its files or the scripts that assemble it); reinstall the system volume')
        else:
            need(installed.get('root_sha256') == self.manifest['root_sha256'],
                 'The installed system volume image differs from this bundle\'s (root_sha256; installed before code '
                 'identities were recorded); reinstall the system volume')
        need(installed['data_bytes'] == self.manifest['data_bytes'], 'The logical Data size differs from this bundle\'s')
        self.verify_files([role for role, _, _ in managed] + ['stage0', 'uefi_esp'])

        with tempfile.TemporaryDirectory() as temporary:
            boot_copy = Path(temporary) / 'boot_a.img'
            self.channel.download('/dev/disk/by-partlabel/boot_a', boot_copy)
            expected_boot = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[0]
            need(digest(boot_copy) == expected_boot, 'boot_a transfer mismatch while checking Stage 0')
            matches = runpy.run_path(str(HOOK_TOOL))['matches_stage0_and_uefi']
            ok, reason = matches(
                boot_copy.read_bytes(),
                stage0_path=self.file('stage0'),
                uefi_path=self.file('uefi_esp'),
                board_path=self.board_toml,
                gop_path=self.gop_toml,
            )
            need(ok, f'{reason}; reinstall with this bundle')

        backup.mkdir(parents=True)
        self.channel.run(f'mkdir -p /run/esp; mount -t vfat -o ro {esp_device} /run/esp')
        try:
            present = lambda rel: self.channel.run(f'if [ -f /run/esp/{rel} ]; then echo present; fi') == 'present'
            live = {}
            for role, rel, _ in managed:
                if present(rel):
                    live[role] = self.channel.run(f'sha256sum /run/esp/{rel}').split()[0]
            changed = [(role, rel, prev_rel) for role, rel, prev_rel in managed
                       if live.get(role) != self.manifest['files'][role]['sha256']]
            has_pack, has_identity = present(sensors.PACK), present(identity.FILE)
            existing_identity = None
            if has_identity:
                id_sha = self.channel.run(f'sha256sum /run/esp/{identity.FILE}').split()[0]
                prev_id = backup / 'IDENTITY.BIN.prev'
                self.channel.download('/run/esp/' + identity.FILE, prev_id)
                need(digest(prev_id) == id_sha, f'{identity.FILE} backup transfer mismatch')
                existing_identity = prev_id.read_bytes()
            ensured_identity = identity.ensure(existing_identity)
            identity_changed = ensured_identity != existing_identity
            for role, rel, _ in changed:
                if role in live:
                    dst = backup / PurePosixPath(rel).name
                    self.channel.download('/run/esp/' + rel, dst)
                    need(digest(dst) == live[role], f'{rel} backup transfer mismatch')
            self.channel.run('umount /run/esp')

            pack = None if has_pack else self.sensor_pack()
            # Write the v2 identity before updating the loader and kernel collection, which only accept v2.
            if identity_changed:
                id_path = backup / 'IDENTITY.BIN'
                with id_path.open('xb') as stream:
                    stream.write(ensured_identity)
                    stream.flush()
                    os.fsync(stream.fileno())
                self.install_files([(id_path, identity.FILE)], esp_device)
            if changed:
                for role, rel, _ in changed:
                    staged = '/run/' + PurePosixPath(rel).name + '.NEW'
                    self.channel.upload(self.file(role), staged)
                    need(self.channel.run('sha256sum ' + staged).split()[0] == self.manifest['files'][role]['sha256'],
                         f'{rel} transfer mismatch')
                self.channel.run('blockdev --setrw ' + CFG['disk'])
                self.channel.run(f'mount -t vfat -o rw {esp_device} /run/esp')
                self.channel.run('mkdir -p /run/esp/EFI/DARWIN /run/esp/EFI/UniXNU')
                for role, rel, prev_rel in changed:
                    staged = '/run/' + PurePosixPath(rel).name + '.NEW'
                    if prev_rel and role in live:
                        self.channel.run(
                            f'cp /run/esp/{rel} /run/esp/{prev_rel}.NEW && sync && '
                            f'mv /run/esp/{prev_rel}.NEW /run/esp/{prev_rel} && sync'
                        )
                    self.channel.run(
                        f'cp {staged} /run/esp/{rel}.NEW && sync && mv /run/esp/{rel}.NEW /run/esp/{rel} && sync'
                    )
                    need(self.channel.run(f'sha256sum /run/esp/{rel}').split()[0] ==
                         self.manifest['files'][role]['sha256'], f'{rel} update readback mismatch')
        finally:
            self.channel.run('if grep -q " /run/esp " /proc/mounts; then umount /run/esp; fi')

        if pack:
            self.install_files([(pack, sensors.PACK)], esp_device)
        self.channel.reboot_bootloader()
        identity_note = ('; identity added' if existing_identity is None
                         else ('; identity upgraded to v2' if identity_changed else ''))
        print('ESP boot components ' + ('updated' if changed else 'unchanged') +
              ('; sensor pack added' if pack else '') +
              identity_note +
              '. boot_a, Root and Data were not written.')
        self.fb.run('reboot')

    def restore_android(self):
        backup = self.args.backup.resolve()
        record = json.loads((backup / 'backup.json').read_text())
        need(record['serial'] == self.args.serial and record['disk_guid'] == self.table.guid,
             'Backup belongs to a different tablet or disk')
        need(digest(backup / 'table.txt') == record['table_sha256'] and
             digest(backup / 'gpt.bin') == record['gpt_sha256'], 'GPT backup differs from saved record')
        original = parse((backup / 'table.txt').read_text())
        validate(original)
        need(original.parts[:14] == self.table.parts[:14], 'Protected partitions differ from backup')
        for name in TRIPLET:
            path = backup / 'android' / (name + '.img')
            need(path.stat().st_size == record['android'][name]['bytes'] and
                 digest(path) == record['android'][name]['sha256'], 'Original Android triplet backup differs')
        show(original)
        self.preview('sync; reboot-bootloader; fastboot flash boot_a installer.img; fastboot boot installer.img; '
                     'sha256sum /dev/disk/by-partlabel/boot_a')
        self.preview('upload saved gpt.bin to RAM; sgdisk --load-backup=/run/restore-gpt.bin ' + CFG['disk'])
        self.preview('fastboot erase userdata; fastboot erase metadata')
        for name in ('init_boot_a', 'vendor_boot_a', 'boot_a'):
            self.preview(shlex.join([*self.fb.base, '-S', '256M', 'flash', name, str(backup / 'android' / (name + '.img'))]))
        self.preview('fastboot reboot')
        if not self.apply:
            print('Read-only recovery plan. Add --erase-android to restore and erase Android data.')
            return
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
        self.park_boot()
        self.channel.upload(backup / 'gpt.bin', '/run/restore-gpt.bin')
        need(self.channel.run('sha256sum /run/restore-gpt.bin').split()[0] == record['gpt_sha256'], 'GPT transfer mismatch')
        self.channel.run('blockdev --setrw ' + CFG['disk'])
        self.channel.run('sgdisk --load-backup=/run/restore-gpt.bin ' + CFG['disk'])
        need('No problems found' in self.channel.run('sgdisk --verify ' + CFG['disk']), 'Restored GPT is invalid')
        need(parse(self.channel.run('installer-device inspect')) == original, 'Restored GPT differs')
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
        for name in ('userdata', 'metadata'):
            self.fb.run('erase', name)
        for name in ('init_boot_a', 'vendor_boot_a', 'boot_a'):
            self.fb.flash(name, backup / 'android' / (name + '.img'))
        self.fb.run('reboot')
        print('Original Android boot and saved GPT restored. Complete Android setup again.')
        print('This does not recover erased files or old Linux/macOS filesystems. Keep the bootloader unlocked.')


def cli(argv=None):
    p = argparse.ArgumentParser(description='Standalone Erhai installer. Default: read-only plan.')
    p.add_argument('action', nargs='?', choices=('inspect', 'install', 'resume', 'update', 'restore-android'), default='install')
    p.add_argument('--serial', required=True)
    p.add_argument('--bundle', type=Path, help='Local bundle produced by tools/installer-pack')
    p.add_argument('--layout', choices=LAYOUTS, default='macos')
    p.add_argument('--work', type=Path, default=Path('erhai-install'), help='Private host backup and scratch directory')
    p.add_argument('--backup', type=Path, help='Saved backup directory for restore-android')
    p.add_argument('--android-backup', type=Path, help='Original full boot_a.img/init_boot_a.img/vendor_boot_a.img')
    p.add_argument('--installer-image', type=Path, help='RAM image, required for restore without a bundle')
    p.add_argument('--memory-output', type=Path, help='inspect: export this tablet memory map for the build')
    p.add_argument('--port', help='Optional USB ACM path; auto-detected when exactly one exists')
    p.add_argument('--fastboot', default='fastboot', help='Fastboot executable')
    p.add_argument('--erase-android', action='store_true', help='Execute the printed transaction (install/restore destroy data)')
    p.add_argument('--execute', action='store_true', help='update: write the printed ESP changes')
    args = p.parse_args(argv)
    if args.action in ('install', 'resume', 'update') and not args.bundle:
        p.error('--bundle is required')
    if args.action == 'inspect' and not (args.bundle or args.installer_image):
        p.error('inspect needs --installer-image or --bundle')
    if args.action == 'inspect' and (args.erase_android or args.execute):
        p.error('inspect is always read-only; omit --erase-android and --execute')
    if args.execute and args.action != 'update':
        p.error('--execute applies to update; install, resume and restore-android need --erase-android')
    if args.action == 'restore-android' and (not args.backup or not (args.bundle or args.installer_image)):
        p.error('restore-android needs --backup and --bundle or --installer-image')
    if not re.fullmatch(r'[A-Za-z0-9_-]+', args.serial):
        p.error('Invalid serial')
    os.umask(0o077)
    app = Installer(args)
    if app.apply and app.manifest and args.action in ('install', 'resume', 'update'):
        # Hash the bundle (the root image alone is tens of GB) before the RAM installer's session timer starts.
        app.verify_files([role for role in ('root', 'esp', 'payload', 'version', 'stage0', 'uefi_esp',
                                            'uni_xnu_efi', 'ext4_dxe', 'unixnu_toml')
                          if role in app.manifest['files']])
    try:
        app.connect()
        getattr(app, args.action.replace('-', '_'))()
        if not app.apply:
            app.channel.reboot_bootloader()
            need(app.fb.variable('current-slot') == 'a', 'RAM session did not return to slot-A fastboot')
            print('Returned to fastboot without issuing storage write commands.')
    finally:
        if app.channel:
            app.channel.close()


if __name__ == '__main__':
    cli()
