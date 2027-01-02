# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The installed system disk in a larger macos partition that starts earlier on the tablet's disk.

The new partition overlaps the old one. Its store is written whole into the space given up before the old one: the blocks the two
containers use, what growing the main container changes, the disk's own partition table, the bitmap and the header. All of it is
known before the first write, and refused when the installed system reads a block of it. So the tablet starts the old system until
its partition table names the new partitions, and the new one from then on; no write in between has to be carried on or undone.
"""
import hashlib
import json
import os
import struct

import system_disk
from system_disk import MIB, PAGE

COPY = 1024   # pages read and written at once (4 MiB)
SEED = '<8sIIQQ'   # packed_ramdisk.py: magic, version, page bytes, disk bytes, extents


def meet(runs, others):
    """The first of the sorted RUNS (first, count) that shares a block with one of OTHERS, also sorted, or None."""
    others, at = list(others), 0
    for first, count in runs:
        while at < len(others) and sum(others[at]) <= first:
            at += 1
        if at < len(others) and others[at][0] < first + count:
            return first, count
    return None


def used_runs(txn):
    """The runs of blocks the container of TXN uses: all but the free ones."""
    at, end = 0, system_disk.volume_tools().u64(txn.sb, 40)
    for first, count in txn.unused_runs():
        if at < first:
            yield at, first - at
        at = first + count
    if at < end:
        yield at, end - at


def data_base(first, pages):
    """Block of page zero after the store header and bitmap in a partition starting at FIRST."""
    return first + 1 + system_disk.bitmap_blocks(pages)


def move_end(read, pages):
    """The end of the installed data and a function giving the end including growth, both in pages of the system disk."""
    tools, main = system_disk.volume_tools(), system_disk.main_window()
    with system_disk.SystemUpdate.refusal():
        store = system_disk.Store(read, pages)
        txn = tools.Transaction(store.window(main))
        end = main + max(map(sum, used_runs(txn)))
        chunk = tools.grow.unused_chunk([data for _, data in txn.cibs], txn.per_chunk)
        if chunk is None:
            # Growth fills out a partial, untouched last chunk before appending whole ones.
            chunk = len(txn.chunks) - (not txn.chunk(len(txn.chunks) - 1)[4])
        pool = main + chunk * txn.per_chunk
        count, cibs = txn.ip_count, len(txn.cibs)

    def needed(new_pages):
        # grow_internal_pool writes the old pool, one bitmap and the additional chunk-info blocks here.
        blocks = system_disk.geometry(new_pages * PAGE)[1][1] // PAGE
        extra = tools.grow.spaceman_expect(PAGE, blocks)['cibs'] - cibs
        return max(end, pool + count + 1 + extra)
    return end, needed


class Changes(dict):
    """The memory map grow_container() works on: blocks read through READ(block), changed ones kept here, {block: bytes}."""

    def __init__(self, read):
        super().__init__()
        self.read = read

    def __getitem__(self, where):
        block = where.start // PAGE
        return super().__getitem__(block) if block in self else self.read(block)

    def __setitem__(self, where, data):
        super().__setitem__(where.start // PAGE, bytes(data))


class StoreMove:
    """The store on the macos partition OLD of DISK, an open file of the whole disk, written to the partition NEW; both (first
    block, blocks) of 4 KiB. KEPT: other runs of blocks in use until the table changes; BESIDE: others that are written before."""

    def __init__(self, disk, old, new, kept=(), beside=()):
        self.fd, self.old, self.new = disk.fileno(), old, new
        old_pages, self.pages = (system_disk.store_pages(blocks * PAGE) for _, blocks in (old, new))
        if new[0] >= old[0] or self.pages <= old_pages:
            raise ValueError('the macos partition can only start earlier and grow')
        self.tools, self.main = system_disk.volume_tools(), system_disk.main_window()
        with system_disk.SystemUpdate.refusal():
            self.store = self.store_at(old[0], old_pages)
            table = system_disk.gpt_pages(old_pages * PAGE, 0)
            if any(self.store.window(0).read([page])[page] != data for page, data in table.items() if page < MIB // PAGE):
                raise ValueError('the partition table inside the macos partition is not the one the installer wrote')
            window = self.store.window(self.main)
            self.before = self.tools.Transaction(window)
            isc = self.tools.Transaction(self.store.window(MIB // PAGE))
            self.runs = [(first + start, count) for first, txn in ((MIB // PAGE, isc), (self.main, self.before))
                         for start, count in used_runs(txn)]
            image = object.__new__(self.tools.Image)
            image.map, image.changed = Changes(lambda block: window.read([block])[block]), set()
            self.tools.grow.grow_container(image, system_disk.geometry(self.pages * PAGE)[1][1] // PAGE)
        self.base = data_base(new[0], self.pages)
        self.changes = {**{self.main + block: data for block, data in image.map.items()}, **system_disk.gpt_pages(self.pages * PAGE, 0)}
        writes = sorted([*beside, (new[0], self.base - new[0]), *((self.base + first, count) for first, count in self.runs),
                         *((self.base + page, 1) for page in self.changes)])
        old_base = old[0] + self.store.block(0)
        # The old table's copy at the end of the disk is not counted: macOS reads it only where the first is damaged.
        in_use = sorted([(old[0], old_base - old[0]), (old_base, MIB // PAGE), *kept,
                         *((old_base + first, count) for first, count in self.runs)])
        self.used = sum(count for _, count in self.runs) * PAGE
        if met := meet(writes, in_use):
            last = self.base + sum(self.runs[-1])
            free = min(first for first, _ in in_use if first >= new[0]) - new[0]
            raise ValueError(f'macOS uses its disk up to {(last - self.base) * PAGE / 2**30:.1f} GiB and is given {free * PAGE / 2**30:.1f} '
                             f'GiB before it, too little to be written there whole (block {met[0]}). Nothing was written')

    def store_at(self, first, pages):
        return system_disk.Store(lambda blocks: {b: self.read(first + b, 1) for b in blocks}, pages)

    def read(self, block, count):
        data = os.pread(self.fd, count * PAGE, block * PAGE)
        if len(data) != count * PAGE:
            raise OSError(f'short read at block {block}')
        return data

    def write(self, block, data):
        if os.pwrite(self.fd, data, block * PAGE) != len(data):
            raise OSError(f'short write at block {block}')

    def pieces(self):
        for first, count in self.runs:
            for at in range(first, first + count, COPY):
                yield at, min(COPY, first + count - at)

    def installed(self, page, count):
        """COUNT pages of the installed disk; one the store does not hold reads as zeros."""
        if all(self.store.has(page + i) for i in range(count)):
            return self.read(self.old[0] + self.store.block(page), count)
        found = self.store.window(page).read(range(count))
        return b''.join(found[i] for i in range(count))

    def copy(self, wrote=lambda pages: None):
        """The pages in use, and their digest against what the disk returns for the copy."""
        digest, copied = hashlib.sha256(), hashlib.sha256()
        for page, count in self.pieces():
            data = self.installed(page, count)
            digest.update(data)
            self.write(self.base + page, data)
            wrote(count)
        os.fsync(self.fd)
        os.posix_fadvise(self.fd, self.base * PAGE, self.pages * PAGE, os.POSIX_FADV_DONTNEED)
        for page, count in self.pieces():
            copied.update(self.read(self.base + page, count))
            wrote(count)
        if copied.digest() != digest.digest():
            raise OSError('the copy of the system disk reads back differently')

    def finish(self):
        """What growing changes, the disk's partition table, the bitmap and the header, read back and checked."""
        bitmap = bytearray((self.base - self.new[0] - 1) * PAGE)
        for first, count in [*self.runs, *((page, 1) for page in self.changes)]:
            self.tools.set_bits(bitmap, first, count, 1)
        header = system_disk.store_header(self.pages, int.from_bytes(bitmap, 'little').bit_count())
        writes = [*((self.base + page, data) for page, data in self.changes.items()), (self.new[0] + 1, bitmap), (self.new[0], header)]
        for block, data in writes:
            self.write(block, data)
        os.fsync(self.fd)
        os.posix_fadvise(self.fd, self.new[0] * PAGE, (self.base - self.new[0] + self.pages) * PAGE, os.POSIX_FADV_DONTNEED)
        if any(self.read(block, len(data) // PAGE) != data for block, data in writes):
            raise OSError('the grown system disk reads back differently')
        self.check()

    def check(self):
        """The new store opens, its container counts its blocks right, and the ones in use are those of the installed container, with
        the internal pool at its new place. apfsck cannot say so here: it does not know every record macOS 27 writes."""
        with system_disk.SystemUpdate.refusal():
            after = self.tools.Transaction(self.store_at(self.new[0], self.pages).window(self.main))
            used = bytearray(b''.join(self.before.bitmaps).ljust(len(after.bitmaps) * PAGE, b'\0'))
            self.tools.set_bits(used, self.before.ip_base, self.before.ip_count, 0)
            self.tools.set_bits(used, after.ip_base, after.ip_count, 1)
            if used != b''.join(after.bitmaps):
                raise ValueError('the grown container does not use the blocks the installed one uses')


def copy_blocks(fd, run, target):
    """Copy the RUN (first block, blocks) of the disk to TARGET, outside it, and read it back."""
    first, count = run
    for at in range(0, count, COPY):
        size = min(COPY, count - at) * PAGE
        data = os.pread(fd, size, (first + at) * PAGE)
        if len(data) != size or os.pwrite(fd, data, (target + at) * PAGE) != size:
            raise OSError(f'short copy at block {first + at}')
    os.fsync(fd)
    os.posix_fadvise(fd, target * PAGE, count * PAGE, os.POSIX_FADV_DONTNEED)
    for at in range(0, count, COPY):
        size = min(COPY, count - at) * PAGE
        if os.pread(fd, size, (first + at) * PAGE) != os.pread(fd, size, (target + at) * PAGE):
            raise OSError(f'the copy of block {first + at} reads back differently')


def ext4_size(start):
    """The ext4 file system on the partition that begins with START: (blocks, bytes in one), (0, 0) for a blank partition; any other
    file system is refused."""
    if not any(start):
        return 0, 0
    superblock = start[1024:2048]
    if superblock[0x38:0x3a] != b'\x53\xef':
        raise ValueError('linux_data holds something other than an ext4 file system, whose size is not known here. Nothing was written')
    low, = struct.unpack_from('<I', superblock, 0x4)
    shift, = struct.unpack_from('<I', superblock, 0x18)
    high, = struct.unpack_from('<I', superblock, 0x150)
    return high << 32 | low, 1024 << shift


def set_hidden_sectors(fd, first):
    """The first block of the disk in the boot sector of the FAT32 file system at it, and in the boot sector's copy."""
    sector = bytearray(os.pread(fd, PAGE, first * PAGE))
    copy, = struct.unpack_from('<H', sector, 50)   # BPB_BkBootSec
    if sector[82:87] != b'FAT32' or struct.unpack_from('<H', sector, 11)[0] != PAGE or not copy:
        raise ValueError('the ESP is not the FAT32 file system the installer makes')
    for block in (first, first + copy):
        sector = bytearray(os.pread(fd, PAGE, block * PAGE))
        struct.pack_into('<I', sector, 28, first)   # BPB_HiddSec
        os.pwrite(fd, sector, block * PAGE)
    os.fsync(fd)


def resize_files(esp, old, new):
    """The system disk's size, NEW bytes in place of OLD, in every file of ESP that has it: the boot bundles, what the update reads."""
    for name in ('BOOT.BIN', 'BOOT.PREV.BIN'):
        if (esp / 'EFI/DARWIN' / name).is_file():
            with (esp / 'EFI/DARWIN' / name).open('r+b') as bundle:
                set_disk_bytes(bundle, old, new)
    version, record = esp / 'EFI/DARWIN/VERSION', esp / 'EFI/DARWIN/scan/disk.json'
    fields, disk = json.loads(version.read_text()), json.loads(record.read_text())
    fields['disk_bytes'] = new
    disk['main']['size'] = system_disk.geometry(new)[1][1]
    version.write_text(json.dumps(fields, sort_keys=True) + '\n')
    record.write_text(json.dumps(disk, indent=2) + '\n')


def set_disk_bytes(bundle, old, new):
    """Give the empty seed in BUNDLE (BOOT.BIN, open for writing) the size NEW in place of OLD: the driver opens a store only with
    the seed of its size."""
    kernel, tree, _, _ = struct.unpack('<4I', bundle.read(16))
    at = 1040 + kernel + tree
    bundle.seek(at)
    if struct.unpack(SEED, bundle.read(struct.calcsize(SEED))) != (b'DBRDISK1', 1, PAGE, old, 0):
        raise ValueError(f'{bundle.name}: not the boot bundle of a system disk of {old} bytes')
    bundle.seek(at + 16)
    bundle.write(struct.pack('<Q', new))
