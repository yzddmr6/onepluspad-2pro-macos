#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Inventory the stock CDSP inputs of one tablet image, without copying them into the repository.

The compute DSP firmware is the split image in the modem partition (image/cdsp.mdt, image/cdsp.bNN,
image/cdsp_dtb.mdt). The unsigned FastRPC shell used to load a user process is not there: on this
board it is cdsp/fastrpc_shell_unsigned_3 in the dsp partition. Neither file is shipped in this
repository. This tool reads those two partition images, prints the member paths, sizes and SHA-256
digests, and asks the existing MDT parser whether the firmware fits the CDSP reservations in
boards/erhai/board.toml.

It does not start the DSP, and it does not say that one model's firmware matches another's.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import tomllib

DSP_DIR = "cdsp"
SHELL = "cdsp/fastrpc_shell_unsigned_3"


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class FatError(ValueError):
    pass


def read_fat(image: bytes) -> dict[str, bytes]:
    if len(image) < 512 or image[510:512] != b"\x55\xaa":
        raise FatError("not a FAT image")
    bps = struct.unpack_from("<H", image, 11)[0]
    spc = image[13]
    reserved = struct.unpack_from("<H", image, 14)[0]
    fats = image[16]
    root_entries = struct.unpack_from("<H", image, 17)[0]
    spf = struct.unpack_from("<H", image, 22)[0]
    if bps not in (512, 1024, 2048, 4096) or spc == 0 or fats == 0 or spf == 0 or root_entries == 0:
        raise FatError("unsupported FAT layout")
    fat_off = reserved * bps
    fat = image[fat_off:fat_off + spf * bps]
    root_off = (reserved + fats * spf) * bps
    root_bytes = root_entries * 32
    data_off = root_off + ((root_bytes + bps - 1) // bps) * bps
    cluster_size = bps * spc
    if data_off > len(image) or len(fat) < spf * bps:
        raise FatError("truncated FAT image")

    def chain(start: int) -> bytes:
        chunks = []
        seen = set()
        cluster = start
        while 2 <= cluster < 0xFFF8:
            if cluster in seen:
                raise FatError("FAT loop")
            seen.add(cluster)
            offset = data_off + (cluster - 2) * cluster_size
            part = image[offset:offset + cluster_size]
            if len(part) != cluster_size:
                raise FatError("cluster outside the image")
            chunks.append(part)
            if cluster * 2 + 2 > len(fat):
                raise FatError("FAT entry outside the table")
            cluster = struct.unpack_from("<H", fat, cluster * 2)[0]
        if start >= 2 and cluster < 0xFFF8:
            raise FatError(f"invalid FAT cluster {cluster:#x}")
        return b"".join(chunks)

    files: dict[str, bytes] = {}

    def walk(data: bytes, prefix: str) -> None:
        lfn: dict[int, bytes] = {}
        for index in range(0, len(data), 32):
            entry = data[index:index + 32]
            if len(entry) < 32 or entry[0] == 0:
                break
            if entry[0] == 0xE5:
                lfn = {}
                continue
            attr = entry[11]
            if attr == 0x0F:
                lfn[entry[0] & 0x1F] = entry[1:11] + entry[14:26] + entry[28:32]
                continue
            if attr & 0x08:
                lfn = {}
                continue
            name = entry[:8].decode("ascii", "replace").rstrip()
            ext = entry[8:11].decode("ascii", "replace").rstrip()
            if entry[12] & 0x08:
                name = name.lower()
            if entry[12] & 0x10:
                ext = ext.lower()
            if ext:
                name += "." + ext
            if lfn:
                raw = b"".join(lfn[key] for key in sorted(lfn))
                name = raw.decode("utf-16le").split("\0")[0].rstrip("\uffff")
            lfn = {}
            if name in (".", ".."):
                continue
            cluster = (struct.unpack_from("<H", entry, 20)[0] << 16) | struct.unpack_from("<H", entry, 26)[0]
            size = struct.unpack_from("<I", entry, 28)[0]
            path = f"{prefix}/{name}" if prefix else name
            if attr & 0x10:
                walk(chain(cluster) if cluster >= 2 else b"", path)
            else:
                content = chain(cluster)[:size] if size and cluster >= 2 else b""
                if len(content) != size:
                    raise FatError(f"{path}: short file")
                files[path] = content

    walk(image[root_off:root_off + root_bytes], "")
    return files


class Ext4Error(ValueError):
    pass


def read_ext4_dir(image: bytes, directory: str) -> dict[str, bytes]:
    if len(image) < 2048:
        raise Ext4Error("truncated ext4 image")
    sb = 1024
    if struct.unpack_from("<H", image, sb + 0x38)[0] != 0xEF53:
        raise Ext4Error("not an ext4 image")
    log_block = struct.unpack_from("<I", image, sb + 0x18)[0]
    block_size = 1024 << log_block
    inode_size = struct.unpack_from("<H", image, sb + 0x58)[0] or 128
    incompat = struct.unpack_from("<I", image, sb + 0x60)[0]
    if incompat & ~0x42:
        raise Ext4Error(f"unsupported ext4 incompat features {incompat:#x}")
    desc_size = struct.unpack_from("<H", image, sb + 0xFE)[0] if incompat & 0x80 else 32
    if desc_size < 32:
        desc_size = 32
    first_data = struct.unpack_from("<I", image, sb + 0x14)[0]
    gd_block = first_data + 1
    inode_table = struct.unpack_from("<I", image, gd_block * block_size + 8)[0]

    def inode(number: int) -> bytes:
        if number < 1:
            raise Ext4Error("invalid inode")
        offset = inode_table * block_size + (number - 1) * inode_size
        data = image[offset:offset + inode_size]
        if len(data) != inode_size:
            raise Ext4Error("inode outside the image")
        return data

    def extent_blocks(node: bytes) -> list[int]:
        magic, entries, _max, depth = struct.unpack_from("<HHHH", node, 0)
        if magic != 0xF30A:
            raise Ext4Error("inode is not extent-mapped")
        blocks: list[int] = []
        if depth == 0:
            for i in range(entries):
                base = 12 + i * 12
                length = struct.unpack_from("<H", node, base + 4)[0] & 0x7FFF
                start = struct.unpack_from("<I", node, base + 8)[0] | (struct.unpack_from("<H", node, base + 6)[0] << 32)
                blocks.extend(range(start, start + length))
            return blocks
        for i in range(entries):
            base = 12 + i * 12
            leaf = struct.unpack_from("<I", node, base + 4)[0] | (struct.unpack_from("<H", node, base + 8)[0] << 32)
            child = image[leaf * block_size:leaf * block_size + block_size]
            if len(child) != block_size:
                raise Ext4Error("extent block outside the image")
            blocks.extend(extent_blocks(child))
        return blocks

    def inode_bytes(number: int) -> bytes:
        raw = inode(number)
        flags = struct.unpack_from("<I", raw, 32)[0]
        size = struct.unpack_from("<I", raw, 4)[0] | (struct.unpack_from("<I", raw, 108)[0] << 32)
        if not flags & 0x80000:
            raise Ext4Error("inode does not use extents")
        chunks = []
        for block in extent_blocks(raw[40:100]):
            start = block * block_size
            part = image[start:start + block_size]
            if len(part) != block_size:
                raise Ext4Error("file block outside the image")
            chunks.append(part)
        return b"".join(chunks)[:size]

    def listdir(number: int) -> dict[str, tuple[int, int]]:
        data = inode_bytes(number)
        found: dict[str, tuple[int, int]] = {}
        offset = 0
        while offset + 8 <= len(data):
            ino, rec_len, name_len, file_type = struct.unpack_from("<IHBB", data, offset)
            if rec_len < 8:
                break
            name = data[offset + 8:offset + 8 + name_len].decode("utf-8", "replace")
            if ino and name not in (".", ".."):
                found[name] = (ino, file_type)
            offset += rec_len
        return found

    current = 2
    for part in [piece for piece in directory.split("/") if piece]:
        entries = listdir(current)
        if part not in entries:
            raise Ext4Error(f"missing directory {directory}")
        current = entries[part][0]
    files = {}
    for name, (ino, file_type) in listdir(current).items():
        if file_type == 1:
            files[f"{directory}/{name}"] = inode_bytes(ino)
    return files


def reserved(board: dict, name: str) -> tuple[int, int]:
    for row in board["sensors"]["reserved"]:
        if row[0] == name:
            return int(row[1]), int(row[2])
    raise KeyError(name)


def check_mdt(directory: Path, stem: str, base: int, size: int, helper: Path) -> str:
    result = subprocess.run(
        [str(helper), str(directory), stem, hex(base), hex(size)],
        text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    line = (result.stdout or result.stderr).strip()
    if result.returncode:
        raise RuntimeError(line or f"{stem}: MDT check failed")
    return line


def build_helper(out: Path) -> Path:
    root = Path(__file__).resolve().parents[1]
    helper = out / "cdsp-mdt-check"
    subprocess.run(
        ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1",
         "-I", str(root / "drivers/common/mdt"),
         str(root / "tools/cdsp-mdt-check.c"),
         str(root / "drivers/common/mdt/QcomMdt.c"),
         "-o", str(helper)],
        check=True,
    )
    return helper


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--modem", required=True, type=Path, help="stock modem partition image")
    parser.add_argument("--dsp", required=True, type=Path, help="stock dsp partition image")
    parser.add_argument("--board", type=Path, default=Path(__file__).resolve().parents[1] / "boards/erhai/board.toml")
    parser.add_argument("--extract", type=Path, help="optional directory for the inventoried files; keep it outside the repository")
    args = parser.parse_args(argv)

    board = tomllib.loads(args.board.read_text())
    modem = read_fat(args.modem.read_bytes())
    dsp = read_ext4_dir(args.dsp.read_bytes(), DSP_DIR)
    selected = {name: data for name, data in modem.items()
                if name == "verinfo/ver_info.txt" or name.startswith("image/cdsp")}
    if "image/cdsp.mdt" not in selected or "image/cdsp_dtb.mdt" not in selected:
        print("FAIL: modem image has no image/cdsp.mdt or image/cdsp_dtb.mdt", file=sys.stderr)
        return 1
    if SHELL not in dsp:
        print(f"FAIL: dsp image has no {SHELL}", file=sys.stderr)
        return 1

    report = {"modem": [], "dsp": [], "mdt": []}
    for name in sorted(selected):
        report["modem"].append({"path": name, "size": len(selected[name]), "sha256": sha256(selected[name])})
    for name in sorted(dsp):
        report["dsp"].append({"path": name, "size": len(dsp[name]), "sha256": sha256(dsp[name])})

    version = None
    if "verinfo/ver_info.txt" in selected:
        try:
            version = json.loads(selected["verinfo/ver_info.txt"]).get("Image_Build_IDs", {}).get("cdsp")
        except json.JSONDecodeError:
            version = None
    report["cdsp_build_id"] = version

    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        image_dir = tmp_path / "image"
        image_dir.mkdir()
        for name, data in selected.items():
            if name.startswith("image/"):
                (image_dir / Path(name).name).write_bytes(data)
        helper = build_helper(tmp_path)
        cdsp_base, cdsp_size = reserved(board, "cdsp")
        dtb_base, dtb_size = reserved(board, "q6-cdsp-dtb")
        report["mdt"].append(check_mdt(image_dir, "cdsp", cdsp_base, cdsp_size, helper))
        report["mdt"].append(check_mdt(image_dir, "cdsp_dtb", dtb_base, dtb_size, helper))

    if args.extract:
        for name, data in selected.items():
            dest = args.extract / "modem" / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
        for name, data in dsp.items():
            dest = args.extract / "dsp" / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)

    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except (FatError, Ext4Error, RuntimeError, KeyError, OSError) as exc:
        print(exc if str(exc).startswith("FAIL") else f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
