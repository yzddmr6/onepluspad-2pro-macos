#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Install and update on the tablet: the steps tools/build takes for a bundle from the release's prebuilt archives, run in the
installation environment as root, with the system disk assembled in place on the macos partition.

The partition holds the disk as its store (image/system_disk.py): block 0 the header, then the bitmap, then page i of the disk
at block 1 + bitmap blocks + i. Its page area is a loop device here, and the build writes the disk there the way it writes
disk.img on a host (apfs_vm.Local runs the jobs on this kernel), with two differences that keep the store's pages the host's:

- pages [0, WORKSPACE) of the disk are zeroed first and the main container grows only to them while it is filled; the downloads
  live in a scratch ext4 on the rest of the partition, which the container does not reach. A later attempt on the same
  geometry for the same macOS build mounts it again (MARKER), so a failed installation does not download again;
- when the scratch filesystem is gone, system_disk.finish grows the container to the whole partition and writes the end of the
  partition table, and the bitmap marks [0, WORKSPACE) and the pages finish wrote. A clear bit reads as zero, as a hole of
  disk.img does. The bitmap is written before the header, which comes last, as store_image and store_header_image write them.
"""
import ctypes
import errno
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import urllib.request

REPO = Path(__file__).resolve().parents[2]
SUPPORT = REPO / 'tools/build-support'
sys.path.insert(0, str(REPO / 'image'))
import apfs_vm  # noqa: E402
import build_volumes  # noqa: E402
import system_disk  # noqa: E402
import trust_gate  # noqa: E402

PAGE, MIB, GIB = 4096, 1 << 20, 1 << 30
# The pages the system disk fills before finish(): macOS 27.3's (26C62) with the default account ends 22.2 GiB into the disk.
WORKSPACE = 40 * GIB
# The scratch filesystem: Apple's encrypted OS image (10.5 GiB), the OS cryptex encrypted and plain (5.0 GiB), the rest of the
# Apple files and the prebuilt archives unpacked (under 1 GiB), the scan's outputs and the filesystem's own.
SCRATCH = 24 * GIB
CHUNK = 128 * MIB   # an APFS chunk of 4 KiB blocks: the container grows by whole chunks
MODULE = Path('/lib/modules/apfs.ko')
PROGRAMS = Path('/opt/erhai/bin')         # mkapfs, apfsck and macho-inventory built for the tablet
SUMS = Path('/opt/erhai/prebuilt.sha256')  # the release's prebuilt archives: SHA-256, two spaces, file name
APPLE = ('OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS', 'StaticTrustCache', 'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache')
SCAN = 'EFI/DARWIN/scan'   # on the ESP: what an update needs of the installed system's trust (root-inventory.json, ...)
MARKER = 'scratch.json'   # in the scratch filesystem: the geometry and macOS build it was made for
# Each read reports progress: at 25 KB/s (#428) 256 KiB takes about 10 s, setup_server's rate window.
READ = 256 << 10
BLKZEROOUT = 0x127f
PUNCH_HOLE = 0x01 | 0x02   # FALLOC_FL_KEEP_SIZE | FALLOC_FL_PUNCH_HOLE


def _build():
    return runpy.run_path(str(REPO / 'tools/build'))


def _fetch_inputs():
    return runpy.run_path(str(REPO / 'tools/fetch-inputs.py'))


def preflight():
    """Load every module the assembly runs, its cryptography among them: a broken environment stops at the check, before
    the first write."""
    _build()
    _fetch_inputs()


class Progress:
    """Bytes done of a step's total, reported through CALLBACK(step, done, total)."""

    def __init__(self, callback, step, total):
        self.callback, self.step, self.total, self.done = callback or (lambda *a: None), step, total, 0
        self.callback(step, 0, total)

    def add(self, count):
        self.done += count
        self.callback(self.step, min(self.done, self.total), self.total)


def zero(path, start, length):
    """Make [START, START + LENGTH) of the block device read as zeros: unmapped where the kernel can guarantee the zeros
    (write-zeroes with unmap), written with zeros otherwise (UFS: no WRITE SAME, so the kernel writes zero pages)."""
    fd = os.open(path, os.O_RDWR | os.O_CLOEXEC)
    try:
        libc = ctypes.CDLL(None, use_errno=True)
        libc.fallocate.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_longlong, ctypes.c_longlong]
        if libc.fallocate(fd, PUNCH_HOLE, start, length) == 0:
            return 'unmap'
        if ctypes.get_errno() not in (errno.EOPNOTSUPP, errno.EINVAL):
            raise OSError(ctypes.get_errno(), f'{path}: fallocate')
        fcntl.ioctl(fd, BLKZEROOUT, struct.pack('<QQ', start, length))
        return 'write'
    finally:
        os.close(fd)


def loop(path, offset, size, read_only=False):
    return subprocess.check_output(['losetup', '--find', '--show', *(['--read-only'] if read_only else []), '--offset',
                                    str(offset), '--sizelimit', str(size), str(path)], text=True).strip()


def detach(device):
    subprocess.run(['losetup', '--detach', device], check=False)


def _have(path, size, sha256):
    """PATH holds SIZE bytes (None: any) of SHA256; a file that does not is removed."""
    path = Path(path)
    if not path.is_file():
        return False
    if (size is None or path.stat().st_size == size) and _sha256(path) == sha256:
        return True
    path.unlink()
    return False


def _sha256(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _fresh(*directories):
    for directory in directories:
        shutil.rmtree(directory, ignore_errors=True)
        directory.mkdir(parents=True)


def mount_scratch(device, directory, key):
    """Mount the scratch filesystem DEVICE on DIRECTORY: the one a previous attempt made for KEY when it checks clean,
    a new one otherwise. Returns 'reused' or 'new'."""
    marker = Path(directory) / MARKER
    if subprocess.run(['e2fsck', '-p', device], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode in (0, 1) \
            and subprocess.run(['mount', '-t', 'ext4', device, directory], stderr=subprocess.DEVNULL).returncode == 0:
        try:
            if json.loads(marker.read_text()) == key:
                return 'reused'
        except (OSError, ValueError):
            pass
        subprocess.run(['umount', directory], check=True)
    subprocess.run(['mkfs.ext4', '-q', '-F', '-O', '^has_journal', '-E', 'nodiscard,lazy_itable_init=1', '-m', '0', device],
                   check=True)
    subprocess.run(['mount', '-t', 'ext4', device, directory], check=True)
    marker.write_text(json.dumps(key) + '\n')
    return 'new'


def _get(url, destination, progress, sha256=None):
    """URL (or a local path) into DESTINATION, checked against SHA256."""
    digest = hashlib.sha256()
    with (open(url, 'rb') if not re.match(r'https?://', str(url)) else urllib.request.urlopen(url, timeout=120)) as stream, \
            open(destination, 'wb') as out:
        while block := stream.read(READ):
            out.write(block)
            digest.update(block)
            progress.add(len(block))
    if sha256 and digest.hexdigest() != sha256:
        Path(destination).unlink()
        raise ValueError(f'{url}: SHA-256 {digest.hexdigest()}, expected {sha256}')
    return destination


def prebuilt(source, sums, cache, output, progress=None):
    """The release's prebuilt archives from SOURCE (a release download URL or a directory), checked against SUMS (the
    installation environment's list), unpacked into OUTPUT as tools/build's hydrate leaves them."""
    module = runpy.run_path(str(SUPPORT / 'prebuilt.py'))
    want = {}
    for line in Path(sums).read_text().splitlines():
        match = re.fullmatch(r'([0-9a-f]{64}) [ *](\S+)', line.strip())
        if match:
            want[match[2]] = match[1]
    names = list(module['ARCHIVE_NAMES'].values())
    if missing := [n for n in names if n not in want]:
        raise ValueError(f'{sums} lists no {", ".join(missing)}')
    sizes = {}
    for name in names:
        local = Path(source) / name
        sizes[name] = local.stat().st_size if local.is_file() else None
    progress = progress or Progress(None, 'download', sum(s or 0 for s in sizes.values()))
    cache.mkdir(parents=True, exist_ok=True)
    for name in names:
        if _have(cache / name, None, want[name]):
            progress.add((cache / name).stat().st_size)
            continue
        url = f'{str(source).rstrip("/")}/{name}' if re.match(r'https?://', str(source)) else Path(source) / name
        _get(url, cache / name, progress, want[name])
    module['unpack'](cache, output)
    return output


def apple_members(build):
    lock = tomllib.loads((REPO / 'pins/apple.lock.toml').read_text())
    pin = tomllib.loads((REPO / 'pins/kernel-build.lock.toml').read_text())['desktop_collection']
    members = {m['component']: m for m in lock['member'] if m['source'] == build and m['component'] in APPLE}
    members['KernelCache'] = next(m for m in lock['member'] if m['source'] == build and m['file'] == pin['member'])
    return lock['source'][build], members


def download_member(source, member, directory, progress, mirror=None):
    """One IPSW member into DIRECTORY (its stored bytes, then the inflated or checked content), from Apple's server or, for a
    test, from MIRROR (a directory holding the members by their file names). A member already there is kept when it
    hashes to its pin; a partial download resumes."""
    final = directory / member['file']
    if _have(final, member['bytes'], member['sha256']):
        progress.add(member['compressed'])
        return final
    if mirror:
        _get(Path(mirror) / member['file'], final, progress, member['sha256'])
        return final
    fetch = _fetch_inputs()
    part = directory / (member['file'] + '.part.json')
    done = threading.Event()
    result = {}

    def run():
        try:
            result['part'] = fetch['download'](source, member, directory, 4)
        except BaseException as error:   # noqa: BLE001 - carried to the caller
            result['error'] = error
        done.set()
    threading.Thread(target=run, daemon=True).start()
    reported = 0
    while not done.wait(1):
        try:
            got = len(json.loads(part.read_text()).get('done', [])) * fetch['CHUNK']
        except (OSError, ValueError):
            continue
        if got > reported:
            progress.add(min(got, member['compressed']) - reported)
            reported = min(got, member['compressed'])
    if 'error' in result:
        raise result['error']
    progress.add(member['compressed'] - reported)
    content, digest = fetch['finish'](member, result['part'], final)
    if digest != member['sha256']:
        # A chunk that resumed wrong would fail every later attempt the same way: the next one starts the member afresh.
        for path in (content, result['part'], part):
            path.unlink(missing_ok=True)
        raise ValueError(f'{member["file"]}: SHA-256 {digest}, pinned {member["sha256"]}')
    os.replace(content, final)
    result['part'].unlink(missing_ok=True)
    part.unlink(missing_ok=True)
    return final


def decrypt(member, archive, target, offset=0, mirror=None):
    """An Apple Encrypted Archive member into TARGET at OFFSET (a file, or the system disk itself), checked against its pin."""
    aea = runpy.run_path(str(REPO / 'tools/apple_aea.py'))
    _, _, values = aea['metadata'](archive)
    key_file = Path(mirror or '/nonexistent') / 'keys' / (member['file'] + '.fcs.pem')
    pem = key_file.read_bytes() if key_file.is_file() else aea['fcs_key_pem'](values)
    if hashlib.sha256(pem).hexdigest() != member['fcs_key_sha256']:
        raise ValueError(f'{member["file"]}: the FCS key is not the pinned one')
    size, digest = aea['decrypt'](archive, target, aea['archive_key'](values, pem), offset=offset,
                                  workers=min(4, os.cpu_count() or 1))
    if (size, digest) != (member['plain_bytes'], member['plain_sha256']):
        raise ValueError(f'{member["plain"]}: {size} bytes, SHA-256 {digest}; pinned {member["plain_bytes"]}, '
                         f'{member["plain_sha256"]}')


def project_image(tools, recipe, work):
    """The packed project image (build_volumes.py Project), in WORK."""
    from packed_ramdisk import pack
    profile = tomllib.loads(recipe.read_text())
    profile['base'] = recipe.parent
    with tempfile.TemporaryDirectory(dir=work) as folder:
        tmp = Path(folder)
        disk = tmp / 'project.img'
        build_volumes.empty(disk, build_volumes.project_size_mib(profile) << 20)
        apfs_vm.run([tools.mkapfs(), '-L', 'Project', '-u', build_volumes.UUID['Project'], disk])
        build_volumes.project(tools, disk, tmp, profile)
        packed = work / 'scratch-project.img'
        packed.unlink(missing_ok=True)
        pack(disk, packed)
    return packed


def collection(output):
    """The kernel collection of the prebuilt kernel and drivers with Apple's (KernelCache, decompressed into driver-inputs)."""
    subprocess.run([sys.executable, REPO / 'tools/build-support/collection.py', output, '--persistent-data'], check=True,
                   env=dict(os.environ, PYTHONDONTWRITEBYTECODE='1'), stdout=subprocess.DEVNULL)
    return output / 'kernelcollection-persistent.bin'


def base_collection(kernelcache, output):
    pin = tomllib.loads((REPO / 'pins/kernel-build.lock.toml').read_text())['desktop_collection']
    target = output / 'driver-inputs/desktop_collection.bin'
    target.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, SUPPORT / 'decompress-kernelcache.py', kernelcache, target, '--sha256', pin['sha256']],
                   check=True, stdout=subprocess.DEVNULL)


def boot_files(build, output, anchor, inventory, seed, trust, project, layout, destination):
    """BOOT.BIN and the boot_a image of the ESP route (tools/build pack_boot --esp, the parts from the prebuilt archives)."""
    names = runpy.run_path(str(REPO / 'tools/boot-build-kc.py'))
    abl = output / 'boot-inputs/erhai-abl.dtb'
    if build['digest'](abl) != build['PIN']['linux_boot']['dtb_sha256']:
        raise ValueError(f'{abl}: not the pinned bootloader DTB')
    system = next(v for v in layout['main']['volumes'] if v['role'] == 1)
    destination.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, REPO / 'tools/boot-build-kc.py', '--kc', output / 'kernelcollection-persistent.bin',
                    '--fd', output / 'erhai-esp.fd', '--dtb', abl, '--abl-splash-region',
                    '--shim', output / 'boot-inputs' / names['ESP_SHIM'], '--board-dtb', output / 'boot-inputs' / names['BOARD_DTB'],
                    '--root-image', anchor, '--trust-inventory', inventory, '--root-volume-uuid', system['uuid'],
                    '--data-seed', seed, '--trust-cache', trust, '--project-image', project,
                    '--boot-args', build['boot_arguments'](output, True, reset_after=0),
                    '--output', destination / 'boot.img', '--esp-bundle', destination / 'BOOT.BIN'],
                   check=True, env=dict(os.environ, PYTHONDONTWRITEBYTECODE='1'), stdout=subprocess.DEVNULL)
    return destination / 'BOOT.BIN', destination / 'boot.img'


def bind(path, anchor):
    """Bind an inventory to ANCHOR, the file that stands for the system disk once it is a partition (trust_gate binds by stat)."""
    record = json.loads(Path(path).read_text())
    record.update(trust_gate.root_binding(anchor))
    trust_gate.write_inventory(Path(path), record)
    return record


def version_record(records, logical, project):
    """EFI/DARWIN/VERSION, as tools/installer-pack writes it."""
    roots = sorted(records, key=lambda r: (r['path'], r['cpu'], r['subtype']))
    return dict(version=(REPO / 'VERSION').read_text().strip(), disk_bytes=logical,
                root_code_sha256=hashlib.sha256(json.dumps(roots, sort_keys=True, separators=(',', ':')).encode()).hexdigest(),
                project_sha256=hashlib.sha256(Path(project).read_bytes()).hexdigest())


def _layouts():
    return runpy.run_path(str(REPO / 'boot/menu/config.py'))['LAYOUTS']


def desktop_dir(output):
    """Where tools/build desktop keeps the desktop's recipe, which the boot arguments read (the Wi-Fi country)."""
    (output / 'desktop').mkdir(exist_ok=True)
    return output / 'desktop'


def boot_a(output, boot, out):
    """The parts of boot_a, named as an install bundle names them."""
    shutil.copyfile(boot, out / 'uefi-esp.img')
    shutil.copyfile(output / 'stage0.bin', out / 'stage0.bin')
    return {'uefi_esp': out / 'uefi-esp.img', 'stage0': out / 'stage0.bin'}


def split_recipe(recipe, work):
    """Only Data needs the account. Keep it out of the scratch filesystem and the ESP."""
    if not recipe:
        return None, {}
    settings = tomllib.loads(Path(recipe).read_text())['settings']
    region = work / 'region.toml'
    lines = [f'{k} = {json.dumps(settings[k])}' for k in ('language', 'locale', 'time_zone') if k in settings]
    region.write_text('[settings]\n' + '\n'.join(lines) + '\n')
    return region, settings


def esp_tree(esp, layout_name, output, payload, version, scan):
    """The files the ESP holds (tools/installer-pack esp.fat), and SCAN {name: path} under EFI/DARWIN/scan."""
    menu = runpy.run_path(str(REPO / 'boot/menu/config.py'))
    systems = menu['LAYOUTS'][layout_name]
    for directory in ('EFI/DARWIN', 'EFI/UniXNU', SCAN):
        (esp / directory).mkdir(parents=True, exist_ok=True)
    shutil.copyfile(payload, esp / 'EFI/DARWIN/BOOT.BIN')
    (esp / 'EFI/DARWIN/VERSION').write_text(json.dumps(version, sort_keys=True) + '\n')
    (esp / 'EFI/UniXNU/unixnu.toml').write_text(menu['generate_unixnu_toml'](systems), encoding='utf-8')
    for name in ('UniXNU.efi', *(('Ext4Dxe.efi',) if 'linux' in systems else ())):
        shutil.copyfile(output / name, esp / 'EFI/UniXNU' / name)
    for name, path in scan.items():
        shutil.copyfile(path, esp / SCAN / name)


def store_commit(partition, pages, present_pages):
    """The bitmap marking PRESENT_PAGES (a set and a [0, n) prefix), then the header: the store opens only once both are in."""
    prefix, extra = present_pages
    bitmap = bytearray(system_disk.bitmap_blocks(pages) * PAGE)
    bitmap[:prefix // 8] = b'\xff' * (prefix // 8)
    for page in [*range(prefix // 8 * 8, prefix), *extra]:
        bitmap[page >> 3] |= 1 << (page & 7)
    present = sum(bin(b).count('1') for b in bitmap)   # int.bit_count needs 3.10; this is fine for a ~3 MiB bitmap
    fd = os.open(partition, os.O_RDWR | os.O_CLOEXEC)
    try:
        os.pwrite(fd, bytes(bitmap), PAGE)
        os.fsync(fd)
        os.pwrite(fd, system_disk.store_header(pages, present), 0)
        os.fsync(fd)
    finally:
        os.close(fd)
    return present


def assemble(device, layout, recipe, downloads, progress=None, *, out=None, model=None, prebuilt_source=None, sums=SUMS,
             apple_mirror=None, module=MODULE, programs=PROGRAMS):
    """Download the Apple files and the prebuilt archives and assemble the system disk on the macos partition DEVICE (a
    block device) for install layout LAYOUT; RECIPE: the settings-only recipe from tools/installer/tablet.py, None for the default
    account. DOWNLOADS: an empty directory where the scratch filesystem is mounted. PROGRESS(step, done, total): 'download' in
    bytes, then 'assemble' in its steps. MODEL: the tablet's (its Wi-Fi firmware; None: the board's). PREBUILT_SOURCE: the
    release's download URL by default; APPLE_MIRROR: a directory of the IPSW members, for a test. MODULE: apfs.ko for this
    kernel; PROGRAMS: the directory of mkapfs, apfsck and macho-inventory. OUT (a new directory in memory by default) receives
    esp/, every file the ESP holds, and the boot_a parts. Returns {'esp': that tree, 'files': {'stage0', 'uefi_esp'}, 'version':
    EFI/DARWIN/VERSION's record, 'stats': what it measured}."""
    began = time.monotonic()
    build = _build()
    partition = device
    out, downloads = Path(out or tempfile.mkdtemp(prefix='erhai-assembly-')), Path(downloads)
    out.mkdir(parents=True, exist_ok=True)
    partition_bytes = system_disk.size_of(partition)
    pages = system_disk.store_pages(partition_bytes)
    logical = pages * PAGE
    first = 1 + system_disk.bitmap_blocks(pages)
    workspace = min(WORKSPACE, logical) // PAGE
    _, main = system_disk.geometry(logical)
    grown = (workspace * PAGE - main[0]) // CHUNK * CHUNK
    tail = partition_bytes - (first + workspace) * PAGE
    if tail < SCRATCH:
        raise ValueError(f'the macos partition of {partition_bytes} bytes leaves {tail} for the downloads, {SCRATCH} needed')
    stats = dict(partition_bytes=partition_bytes, logical=logical, workspace=workspace * PAGE, grown=grown)
    # 1. No header (a store stopped from here on does not open), [0, WORKSPACE) zeros, the scratch filesystem on the rest.
    subprocess.run(['blockdev', '--setrw', partition], check=True)   # the installation environment starts disks read-only
    fd = os.open(partition, os.O_RDWR | os.O_CLOEXEC)
    try:
        os.pwrite(fd, bytes(PAGE), 0)
        os.fsync(fd)
    finally:
        os.close(fd)
    stats['zeroed'] = zero(partition, first * PAGE, workspace * PAGE)
    disk = loop(partition, first * PAGE, logical)
    scratch = loop(partition, (first + workspace) * PAGE, tail)
    mounted = False
    try:
        downloads.mkdir(parents=True, exist_ok=True)
        ipsw_build = build['PIN']['desktop_collection']['build']
        stats['scratch'] = mount_scratch(scratch, downloads, dict(offset=(first + workspace) * PAGE, bytes=tail,
                                                                  macos=ipsw_build))
        mounted = True
        work, output, cache = downloads / 'work', downloads / 'build', downloads / 'apple'
        _fresh(work, output)
        cache.mkdir(exist_ok=True)
        tools = apfs_vm.Local(work, module, programs)
        # 2. Downloads: the prebuilt archives, Apple's OS image (decrypted straight into the main container's place), the rest.
        # What a previous attempt finished is kept: the OS image (decrypted again, the zeroing cleared its place) and the
        # other members as their plain images.
        version = (REPO / 'VERSION').read_text().strip()
        source = prebuilt_source or f'{runpy.run_path(str(SUPPORT / "prebuilt.py"))["DEFAULT_RELEASE_BASE"]}/v{version}'
        ipsw, members = apple_members(ipsw_build)
        prebuilt_bytes = sum((Path(source) / n).stat().st_size for n in runpy.run_path(str(SUPPORT / 'prebuilt.py'))
                             ['ARCHIVE_NAMES'].values()) if Path(str(source)).is_dir() else 50 * MIB
        fetched = Progress(progress, 'download', prebuilt_bytes + sum(m['compressed'] for m in members.values()))
        prebuilt(source, sums, downloads / 'prebuilt', output, fetched)
        runpy.run_path(str(SUPPORT / 'wifi.py'))['place_firmware'](output / 'wifi/install', model)
        images = {}
        for component in ('OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS', 'StaticTrustCache', 'Cryptex1,SystemTrustCache',
                          'Cryptex1,AppTrustCache', 'KernelCache'):
            member = members[component]
            plain = cache / member['plain'] if member.get('plain') and component != 'OS' else None
            if plain and _have(plain, member['plain_bytes'], member['plain_sha256']):
                fetched.add(member['compressed'])
                images[component] = plain
                continue
            archive = download_member(ipsw, member, cache, fetched, apple_mirror)
            if component == 'OS':
                decrypt(member, archive, disk, main[0], apple_mirror)
                images[component] = None
            elif plain:
                decrypt(member, archive, plain, 0, apple_mirror)
                archive.unlink()
                images[component] = plain
            else:
                images[component] = archive
        stats['downloaded'] = fetched.done
        stats['download_s'] = round(time.monotonic() - began)
        # The assembly's stages begin once the downloads are in: the step shown moves on only now.
        steps = Progress(progress, 'assemble', 8)
        steps.add(1)
        # 3. The system disk: the desktop's recipe, the volumes (tools/build desktop), Apple's trust cache.
        assembling = time.monotonic()
        region, settings = split_recipe(recipe, work)
        profile = runpy.run_path(str(SUPPORT / 'desktop.py'))['desktop_recipe'](output, region, desktop_dir(output))
        recipe_data = tomllib.loads(profile.read_text())
        recipe_data['settings'].update(settings)
        recipe_data['base'] = profile.parent
        layout_record = build_volumes.system(tools, Path(disk), logical, images.get, recipe_data, False, tmp=work,
                                             grown=grown)
        steps.add(1)
        anchor = work / 'disk.json'
        anchor.write_text(json.dumps(layout_record, indent=2) + '\n')
        seed = work / 'scratch-disk.img'
        system_disk.empty_seed(seed, logical)
        apple = runpy.run_path(str(REPO / 'image/apple_trust.py'))['apple_bundle'](
            cache, [m for m in members.values() if m['component'] in APPLE])
        (work / 'apple.trustcache').write_bytes(apple)
        project = project_image(tools, profile, work)
        steps.add(1)
        # 4. The trust scan of the final volumes, bound to disk.json (it stands for the disk), the trust cache.
        scanner = Path(programs) / 'macho-inventory'
        inventory = trust_gate.scan(disk, seed, work, scanner, project_image=project, tools=tools, layout=layout_record)
        bind(work / 'root-inventory.json', anchor)
        inventory = bind(work / 'inventory.json', anchor)
        trust = work / 'graphics.trustcache'
        trust.write_bytes(trust_gate.make_trust(inventory['records'], apple))
        stats['scan_s'] = round(time.monotonic() - assembling)
        steps.add(1)
        # 5. The kernel collection and BOOT.BIN.
        base_collection(images['KernelCache'], output)
        collection(output)
        payload, boot = boot_files(build, output, anchor, work / 'inventory.json', seed, trust, project, layout_record, work)
        steps.add(1)
        roots = json.loads((work / 'root-inventory.json').read_text())['records']
        record = version_record(roots, logical, project)
        scan = {'root-inventory.json': work / 'root-inventory.json', 'apple.trustcache': work / 'apple.trustcache',
                'disk.json': anchor}
        if region:
            scan['recipe.toml'] = region
        esp_tree(out / 'esp', layout, output, payload, record, scan)
        files = boot_a(output, boot, out)
        stats['assemble_s'] = round(time.monotonic() - assembling)
        # The container takes the scratch region next: nothing there is a download any more.
        (downloads / MARKER).unlink()
        subprocess.run(['umount', downloads], check=True)
        mounted = False
        detach(scratch)
        scratch = None
        steps.add(1)
        # 6. The container grows to its partition; apfsck over the final disk; the bitmap, then the header.
        written = system_disk.finish(disk, tools.mkapfs())
        final = system_disk.volumes(disk, tools.mkapfs())
        (out / 'esp' / SCAN / 'disk.json').write_text(json.dumps(final, indent=2) + '\n')
        stats['finish_pages'] = len(written)
        with tempfile.TemporaryDirectory() as folder:   # the jobs' directory went with the scratch filesystem
            build_volumes.check(apfs_vm.Local(folder, module, programs), disk, final, Path(folder))
        steps.add(1)
        detach(disk)
        disk = None
        stats['present'] = store_commit(partition, pages, (workspace, {p for p in written if p >= workspace}))
        steps.add(1)
    finally:
        if mounted:
            subprocess.run(['umount', '-l', downloads], check=False)
        for device in (scratch, disk):
            if device:
                detach(device)
    stats['total_s'] = round(time.monotonic() - began)
    return dict(esp=out / 'esp', files=files, version=record, stats=stats)


def update(esp, layout, downloads, progress=None, *, out=None, model=None, prebuilt_source=None, sums=SUMS,
           apple_mirror=None, module=MODULE, programs=PROGRAMS):
    """An update that keeps macOS: only the kernel collection member and the prebuilt archives are downloaded, into DOWNLOADS
    (memory); the trust cache is the installed system's scan (ESP's EFI/DARWIN/scan, with the installation's recipe) with the
    new project image's. The system disk is neither mounted nor read. ESP: the mounted ESP, read only. Returns {'files':
    {'payload', 'version', 'uni_xnu_efi', 'stage0', 'uefi_esp', and 'ext4_dxe' for a LAYOUT with Linux}, 'version': the
    record}, the files in OUT (a new directory in memory by default). Arguments otherwise as assemble()."""
    build = _build()
    esp, downloads = Path(esp), Path(downloads)
    out = Path(out or tempfile.mkdtemp(prefix='erhai-update-'))
    out.mkdir(parents=True, exist_ok=True)
    work, output = downloads / 'work', downloads / 'build'
    _fresh(work, output)
    tools = apfs_vm.Local(work, module, programs)
    installed = json.loads((esp / 'EFI/DARWIN/VERSION').read_text())
    version = (REPO / 'VERSION').read_text().strip()
    source = prebuilt_source or f'{runpy.run_path(str(SUPPORT / "prebuilt.py"))["DEFAULT_RELEASE_BASE"]}/v{version}'
    ipsw, members = apple_members(build['PIN']['desktop_collection']['build'])
    kernelcache = members['KernelCache']
    fetched = Progress(progress, 'download', 50 * MIB + kernelcache['compressed'])
    prebuilt(source, sums, downloads / 'prebuilt', output, fetched)
    runpy.run_path(str(SUPPORT / 'wifi.py'))['place_firmware'](output / 'wifi/install', model)
    archive = download_member(ipsw, kernelcache, downloads, fetched, apple_mirror)
    anchor = work / 'disk.json'
    shutil.copyfile(esp / SCAN / 'disk.json', anchor)
    layout_record = json.loads(anchor.read_text())
    for name in ('root-inventory.json', 'apple.trustcache'):
        shutil.copyfile(esp / SCAN / name, work / name)
    bind(work / 'root-inventory.json', anchor)
    seed = work / 'scratch-disk.img'
    system_disk.empty_seed(seed, installed['disk_bytes'])
    recipe = esp / SCAN / 'recipe.toml'
    profile = runpy.run_path(str(SUPPORT / 'desktop.py'))['desktop_recipe'](output, recipe if recipe.is_file() else None,
                                                                            desktop_dir(output))
    project = project_image(tools, profile, work)
    scanner = Path(programs) / 'macho-inventory'
    inventory = trust_gate.scan(anchor, seed, work, scanner, root_inventory=work / 'root-inventory.json', project_image=project,
                                tools=tools)
    trust = work / 'graphics.trustcache'
    trust.write_bytes(trust_gate.make_trust(inventory['records'], (work / 'apple.trustcache').read_bytes()))
    base_collection(archive, output)
    archive.unlink()
    collection(output)
    payload, boot = boot_files(build, output, anchor, work / 'inventory.json', seed, trust, project, layout_record, work)
    roots = json.loads((work / 'root-inventory.json').read_text())['records']
    record = version_record(roots, installed['disk_bytes'], project)
    files = boot_a(output, boot, out)
    shutil.copyfile(payload, out / 'BOOT.BIN')
    (out / 'VERSION').write_text(json.dumps(record, sort_keys=True) + '\n')
    files.update(payload=out / 'BOOT.BIN', version=out / 'VERSION')
    names = dict(uni_xnu_efi='UniXNU.efi', **({'ext4_dxe': 'Ext4Dxe.efi'} if 'linux' in _layouts()[layout] else {}))
    for role, name in names.items():
        shutil.copyfile(output / name, out / name)
        files[role] = out / name
    return dict(files=files, version=record)
