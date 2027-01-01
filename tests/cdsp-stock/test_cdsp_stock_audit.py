#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host test for tools/cdsp-stock-audit.py, using synthetic FAT and ext4 images."""
from pathlib import Path
import json
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools/cdsp-stock-audit.py"


def lfn_entries(name: str) -> bytes:
    encoded = name.encode("utf-16le") + b"\x00\x00"
    encoded += b"\xff" * ((26 - len(encoded) % 26) % 26)
    chunks = [encoded[i:i + 26] for i in range(0, len(encoded), 26)]
    out = b""
    for index, chunk in enumerate(reversed(chunks), 1):
        seq = len(chunks) - index + 1
        if index == 1:
            seq |= 0x40
        entry = bytearray(32)
        entry[0] = seq
        entry[11] = 0x0F
        entry[1:11] = chunk[0:10]
        entry[14:26] = chunk[10:22]
        entry[28:32] = chunk[22:26]
        out += entry
    return bytes(out)


def short_entry(name: str, attr: int, cluster: int, size: int) -> bytes:
    entry = bytearray(32)
    if "." in name and len(name.split(".")[0]) <= 8:
        stem, ext = name.split(".", 1)
    else:
        stem, ext = name, ""
    entry[0:8] = stem.upper().ljust(8).encode()
    entry[8:11] = ext.upper().ljust(3).encode()
    entry[11] = attr
    struct.pack_into("<H", entry, 20, cluster >> 16)
    struct.pack_into("<H", entry, 26, cluster & 0xFFFF)
    struct.pack_into("<I", entry, 28, size)
    return bytes(entry)


def dir_record(name: str, attr: int, cluster: int, size: int) -> bytes:
    # Always store the long name so the case of image/cdsp.mdt survives.
    return lfn_entries(name) + short_entry("LONG~1", attr, cluster, size)


def build_fat(files: dict[str, bytes]) -> bytes:
    bps = 512
    spc = 64
    reserved = 1
    fats = 1
    root_entries = 64
    spf = 64
    cluster_size = bps * spc
    root_off = (reserved + fats * spf) * bps
    data_off = root_off + root_entries * 32

    # Group files by directory.
    tree: dict[str, dict[str, bytes]] = {"": {}}
    for path, data in files.items():
        parts = path.split("/")
        if len(parts) == 1:
            tree[""][parts[0]] = data
        else:
            tree.setdefault(parts[0], {})[parts[1]] = data

    clusters: dict[int, bytes] = {}
    next_cluster = 2
    fat = {}

    def alloc(data: bytes) -> int:
        nonlocal next_cluster
        if not data:
            return 0
        start = next_cluster
        chunks = [data[i:i + cluster_size] for i in range(0, len(data), cluster_size)]
        for i, chunk in enumerate(chunks):
            clusters[next_cluster] = chunk.ljust(cluster_size, b"\0")
            fat[next_cluster] = next_cluster + 1 if i + 1 < len(chunks) else 0xFFFF
            next_cluster += 1
        return start

    dir_clusters = {}
    for dirname, members in tree.items():
        if dirname == "":
            continue
        body = b""
        for name, data in members.items():
            cluster = alloc(data)
            body += dir_record(name, 0x20, cluster, len(data))
        body += b"\0" * 32
        dir_clusters[dirname] = (alloc(body), body)

    root = b""
    for name, data in tree[""].items():
        cluster = alloc(data)
        root += dir_record(name, 0x20, cluster, len(data))
    for dirname, (cluster, _body) in dir_clusters.items():
        root += dir_record(dirname, 0x10, cluster, 0)
    root += b"\0" * 32

    image = bytearray(data_off + (next_cluster + 2) * cluster_size)
    image[11:13] = struct.pack("<H", bps)
    image[13] = spc
    image[14:16] = struct.pack("<H", reserved)
    image[16] = fats
    image[17:19] = struct.pack("<H", root_entries)
    image[22:24] = struct.pack("<H", spf)
    image[510:512] = b"\x55\xaa"
    fat_bytes = bytearray(spf * bps)
    struct.pack_into("<H", fat_bytes, 0, 0xFFF8)
    struct.pack_into("<H", fat_bytes, 2, 0xFFFF)
    for cluster, value in fat.items():
        struct.pack_into("<H", fat_bytes, cluster * 2, value)
    image[reserved * bps:reserved * bps + len(fat_bytes)] = fat_bytes
    image[root_off:root_off + len(root)] = root
    for cluster, data in clusters.items():
        offset = data_off + (cluster - 2) * cluster_size
        image[offset:offset + len(data)] = data
    return bytes(image)


def extent_leaf(blocks: list[int]) -> bytes:
    node = bytearray(12 + 12 * len(blocks))
    struct.pack_into("<HHHH", node, 0, 0xF30A, len(blocks), len(blocks), 0)
    for i, block in enumerate(blocks):
        base = 12 + i * 12
        struct.pack_into("<I", node, base, i)
        struct.pack_into("<H", node, base + 4, 1)
        struct.pack_into("<H", node, base + 6, block >> 32)
        struct.pack_into("<I", node, base + 8, block & 0xFFFFFFFF)
    return bytes(node)


def build_ext4(files: dict[str, bytes]) -> bytes:
    block = 4096
    image = bytearray(block * 32)
    sb = 1024
    struct.pack_into("<I", image, sb + 0x18, 2)  # 4096-byte blocks
    struct.pack_into("<I", image, sb + 0x14, 0)
    struct.pack_into("<H", image, sb + 0x38, 0xEF53)
    struct.pack_into("<H", image, sb + 0x58, 128)
    struct.pack_into("<I", image, sb + 0x60, 0x42)
    # group descriptor at block 1, inode table at block 2
    struct.pack_into("<I", image, block + 8, 2)

    def put_inode(number: int, data: bytes, blocks: list[int], directory: bool) -> None:
        raw = bytearray(128)
        mode = 0x41ED if directory else 0x81A4
        struct.pack_into("<H", raw, 0, mode)
        struct.pack_into("<I", raw, 4, len(data))
        struct.pack_into("<I", raw, 32, 0x80000)
        raw[40:40 + len(extent_leaf(blocks))] = extent_leaf(blocks)
        offset = 2 * block + (number - 1) * 128
        image[offset:offset + 128] = raw
        cursor = 0
        for b in blocks:
            image[b * block:(b + 1) * block] = data[cursor:cursor + block].ljust(block, b"\0")
            cursor += block

    def dir_bytes(entries: list[tuple[int, str, int]]) -> bytes:
        out = bytearray()
        for i, (ino, name, kind) in enumerate(entries):
            encoded = name.encode()
            rec_len = (8 + len(encoded) + 3) & ~3
            if i + 1 == len(entries):
                rec_len = block - len(out)
            out += struct.pack("<IHBB", ino, rec_len, len(encoded), kind) + encoded
            out += b"\0" * (rec_len - 8 - len(encoded))
        return bytes(out)

    # inode 2 root, inode 3 cdsp, files from inode 4
    file_items = list(files.items())
    root = dir_bytes([(2, ".", 2), (2, "..", 2), (3, "cdsp", 2)])
    put_inode(2, root, [4], True)
    cdsp_entries = [(3, ".", 2), (2, "..", 2)]
    next_block = 6
    next_inode = 4
    for name, data in file_items:
        blocks_needed = max(1, (len(data) + block - 1) // block)
        blocks = list(range(next_block, next_block + blocks_needed))
        next_block += blocks_needed
        put_inode(next_inode, data, blocks, False)
        cdsp_entries.append((next_inode, name, 1))
        next_inode += 1
    put_inode(3, dir_bytes(cdsp_entries), [5], True)
    return bytes(image)


def minimal_mdt(load_size: int = 0x1000) -> tuple[bytes, bytes]:
    # ELF32, three program headers: headers, hash, one relocatable load segment.
    phnum = 3
    header_size = 52 + 32 * phnum
    ehdr = bytearray(52)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 1
    ehdr[5] = 1
    struct.pack_into("<I", ehdr, 28, 52)
    struct.pack_into("<H", ehdr, 42, 32)
    struct.pack_into("<H", ehdr, 44, phnum)

    def phdr(p_type, offset, paddr, filesz, memsz, flags):
        return struct.pack("<IIIIIIII", p_type, offset, paddr, paddr, filesz, memsz, flags, 0x1000)

    hash_size = 16
    headers = bytes(ehdr)
    headers += phdr(0, 0, 0, header_size, header_size, 0)
    headers += phdr(1, header_size + hash_size, 0x1000, load_size, load_size, 0x08000000)
    headers += phdr(1, header_size, 0, hash_size, hash_size, 0x02000000)
    headers += b"\0" * (header_size - len(headers))
    mdt = headers + b"H" * hash_size
    blob = b"\xA5" * load_size
    return mdt, blob


class StockAuditTest(unittest.TestCase):
    def run_tool(self, modem: bytes, dsp: bytes) -> subprocess.CompletedProcess:
        with tempfile.TemporaryDirectory() as tmp:
            modem_path = Path(tmp) / "modem.img"
            dsp_path = Path(tmp) / "dsp.img"
            modem_path.write_bytes(modem)
            dsp_path.write_bytes(dsp)
            return subprocess.run(
                [sys.executable, str(TOOL), "--modem", str(modem_path), "--dsp", str(dsp_path)],
                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )

    def stock(self, shell: bool = True, load_size: int = 0x1000):
        mdt, blob = minimal_mdt(load_size)
        dtb, dtb_blob = minimal_mdt(0x800)
        modem_files = {
            "image/cdsp.mdt": mdt,
            "image/cdsp.b01": blob,
            "image/cdsp.b02": b"H" * 16,
            "image/cdsp_dtb.mdt": dtb,
            "image/cdsp_dtb.b01": dtb_blob,
            "image/cdsp_dtb.b02": b"H" * 16,
            "verinfo/ver_info.txt": b'{"Image_Build_IDs":{"cdsp":"CDSP.TEST"}}\n',
        }
        dsp_files = {"fastrpc_shell_unsigned_3": b"shell"} if shell else {"other.so": b"x"}
        return build_fat(modem_files), build_ext4(dsp_files)

    def test_inventories_modem_firmware_and_dsp_shell(self):
        modem, dsp = self.stock()
        result = self.run_tool(modem, dsp)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        report = json.loads(result.stdout)
        modem_paths = {row["path"] for row in report["modem"]}
        self.assertIn("image/cdsp.mdt", modem_paths)
        self.assertIn("verinfo/ver_info.txt", modem_paths)
        dsp_paths = {row["path"] for row in report["dsp"]}
        self.assertIn("cdsp/fastrpc_shell_unsigned_3", dsp_paths)
        self.assertEqual(report["cdsp_build_id"], "CDSP.TEST")
        self.assertTrue(all(line.startswith("OK ") for line in report["mdt"]))

    def test_missing_shell_fails(self):
        modem, dsp = self.stock(shell=False)
        result = self.run_tool(modem, dsp)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("fastrpc_shell_unsigned_3", result.stderr)

    def test_firmware_larger_than_reservation_fails(self):
        modem, dsp = self.stock(load_size=0x2000000)
        result = self.run_tool(modem, dsp)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("FAIL", result.stderr + result.stdout)


if __name__ == "__main__":
    unittest.main()
