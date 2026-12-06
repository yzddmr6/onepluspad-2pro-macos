#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read SM8750 s2idle SDAM2 poll forensics, PON, and AOSS reset reasons on Linux."""

import argparse
from pathlib import Path
import glob
import json
import re
import struct
import sys
import tomllib

DEFAULT_BOARD = Path(__file__).resolve().parent.parent / "boards" / "erhai" / "board.toml"
DEFAULT_SDAM_OFFSET = 0x68
DEFAULT_REBOOT_REASON_OFFSET = 0x48
SDAM_NVMEM_MIN = 0x40
SDAM_NVMEM_MAX = 0x7F

# PMK8550 GEN3 PON (pon_hlos@1300 / pon_pbs@800) regmap status register offsets (drivers/power/reset/qcom-pon.c, pm8941-pwrkey.c).
PON_REG_NAMES = {
    0x08: "PON_REASON1",
    0x09: "PON_WARM_RESET_REASON1",
    0x0A: "PON_ON_REASON",
    0x0C: "POFF_REASON1",
    0x0E: "PON_OFF_REASON",
    0x10: "FAULT_REASON1",
    0x11: "FAULT_REASON2",
    0x12: "S3_RESET_REASON",
    0x8F: "PON_SOFT_RB_SPARE",
    0x1308: "PON_REASON1",
    0x1309: "PON_WARM_RESET_REASON1",
    0x130A: "PON_ON_REASON",
    0x130C: "POFF_REASON1",
    0x130E: "PON_OFF_REASON",
    0x1310: "FAULT_REASON1",
    0x1311: "FAULT_REASON2",
    0x1312: "S3_RESET_REASON",
    0x138F: "PON_SOFT_RB_SPARE",
}


def load_board_sleep_config(board_path: Path | None) -> tuple[int, int]:
    """Return (sdam_poll_offset, reboot_reason_offset) from board.toml [sleep]."""
    if board_path is None or not board_path.exists():
        return DEFAULT_SDAM_OFFSET, DEFAULT_REBOOT_REASON_OFFSET
    with board_path.open("rb") as f:
        data = tomllib.load(f)
    sleep = data.get("sleep", {})
    poll_off = int(sleep.get("sdam_poll_offset", DEFAULT_SDAM_OFFSET))
    reboot_off = int(sleep.get("reboot_reason", DEFAULT_REBOOT_REASON_OFFSET))
    return poll_off, reboot_off


def find_sdam2_nvmem(nvmem_root: Path = Path("/sys/bus/nvmem/devices")) -> Path | None:
    """Locate the PMK8550 SDAM2 (nvram@7100 / sdam@7100) nvmem binary file."""
    if not nvmem_root.exists():
        return None
    for dev in sorted(nvmem_root.iterdir()):
        nvmem = dev / "nvmem"
        if not nvmem.exists():
            continue
        of_name_file = dev / "of_node" / "name"
        of_node = dev / "of_node"
        resolved = str(of_node.resolve()) if of_node.exists() else ""
        name = of_name_file.read_bytes().rstrip(b"\x00").decode("ascii", "replace") if of_name_file.exists() else ""
        if "@7100" in resolved or name in ("nvram@7100", "sdam@7100", "nvram", "sdam"):
            if "@7100" in resolved or (dev / "of_node" / "reboot-reason@48").exists():
                return nvmem
    return None


def read_sdam2(path: Path) -> bytes:
    """SDAM2 bytes indexed by register offset: 0x40..0x7f as read, 0x00..0x3f as zero. Linux qcom-spmi-sdam serves only
    0x40..0x7f and fails a read that starts below 0x40 (EINVAL), so the file is read from 0x40, never from 0."""
    with open(path, "rb", buffering=0) as f:
        f.seek(SDAM_NVMEM_MIN)
        window = f.read(SDAM_NVMEM_MAX + 1 - SDAM_NVMEM_MIN)
    return bytes(SDAM_NVMEM_MIN) + window


def decode_sdam2(data: bytes, poll_offset: int, reboot_offset: int) -> dict:
    """Decode little-endian (elapsed_s, poll_count) and reboot_reason from SDAM2 nvmem."""
    if poll_offset < SDAM_NVMEM_MIN or poll_offset + 8 > SDAM_NVMEM_MAX + 1:
        raise ValueError(f"SDAM poll offset {poll_offset:#x} outside nvmem window 0x40..0x7f")
    if len(data) < poll_offset + 8:
        raise ValueError(f"SDAM2 image too short ({len(data)} bytes) for offset {poll_offset:#x}")
    elapsed_s, poll_count = struct.unpack_from("<II", data, poll_offset)
    reboot_reason = data[reboot_offset] if len(data) > reboot_offset else None
    raw_hex = data[poll_offset:poll_offset + 8].hex()
    return {
        "poll_offset": poll_offset,
        "elapsed_s": elapsed_s,
        "poll_count": poll_count,
        "raw_hex": raw_hex,
        "reboot_reason_offset": reboot_offset,
        "reboot_reason": reboot_reason,
    }


def parse_regmap_registers(text: str) -> dict[str, str]:
    """Parse Linux debugfs regmap `registers` lines or key=value reset files."""
    parsed: dict[str, str] = {}
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        m = re.match(r"^(?:0x)?([0-9a-fA-F]+)\s*:\s*(?:0x)?([0-9a-fA-F]+)$", line)
        if m:
            reg = int(m.group(1), 16)
            val = int(m.group(2), 16)
            label = PON_REG_NAMES.get(reg)
            if label:
                parsed[f"{label} ({reg:#x})"] = f"{val:#04x}"
            continue
        if ":" in line or "=" in line:
            parsed[line] = ""
    return parsed


def read_pon_reasons(pon_path: Path | None, debugfs_root: Path = Path("/sys/kernel/debug")) -> dict:
    """Read PON power-on/power-off/fault registers when debugfs or a dump file is readable."""
    candidates: list[Path] = []
    if pon_path is not None:
        candidates.append(pon_path)
    else:
        for pattern in (
            str(debugfs_root / "regmap" / "*pon*" / "registers"),
            str(debugfs_root / "regmap" / "*1300*" / "registers"),
            str(debugfs_root / "pmic_pon*"),
            str(debugfs_root / "qcom-pon*"),
        ):
            candidates.extend(Path(p) for p in sorted(glob.glob(pattern)))
    entries: dict[str, str] = {}
    sources: list[str] = []
    for path in candidates:
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        sources.append(str(path))
        reg_vals = parse_regmap_registers(text)
        if reg_vals:
            entries.update(reg_vals)
        elif text.strip():
            entries[path.name] = " | ".join(line.strip() for line in text.splitlines()[:16] if line.strip())
    return {"sources": sources, "values": entries}


def read_aoss_reasons(aoss_path: Path | None, debugfs_root: Path = Path("/sys/kernel/debug"),
                      proc_cmdline: Path = Path("/proc/cmdline")) -> dict:
    """Read AOSS/SMEM/kernel boot reset reason when present."""
    sources: list[str] = []
    notes: list[str] = []
    candidates: list[Path] = []
    if aoss_path is not None:
        candidates.append(aoss_path)
    else:
        for pattern in (
            str(debugfs_root / "qcom_aoss*"),
            str(debugfs_root / "qcom_smem*"),
            str(debugfs_root / "msm_reset_reason*"),
            "/sys/devices/soc0/*reason*",
        ):
            candidates.extend(Path(p) for p in sorted(glob.glob(pattern)))
    for path in candidates:
        if path.is_dir():
            for child in sorted(path.iterdir()):
                if child.is_file():
                    try:
                        txt = child.read_text(encoding="utf-8", errors="replace").strip()
                    except OSError:
                        continue
                    if txt:
                        sources.append(str(child))
                        notes.append(f"{child.name}={txt}")
        elif path.is_file():
            try:
                txt = path.read_text(encoding="utf-8", errors="replace").strip()
            except OSError:
                continue
            if txt:
                sources.append(str(path))
                notes.append(f"{path.name}={txt}")
    if aoss_path is None and proc_cmdline.exists():
        try:
            cmd = proc_cmdline.read_text(encoding="utf-8", errors="replace")
        except OSError:
            cmd = ""
        m = re.search(r"androidboot\.bootreason=([^\s]+)", cmd)
        if m:
            sources.append(str(proc_cmdline))
            notes.append(f"bootreason={m.group(1)}")
    return {"sources": sources, "reasons": notes}


def collect_forensics(args: argparse.Namespace) -> dict:
    """Gather SDAM2 poll forensics, PMIC PON registers, and AOSS reset reasons."""
    poll_off, reboot_off = load_board_sleep_config(args.board)
    if args.offset is not None:
        poll_off = args.offset

    sdam_path = args.sdam_file or find_sdam2_nvmem(args.nvmem_root)
    sdam_info: dict | None = None
    sdam_error: str | None = None
    if sdam_path is None:
        sdam_error = f"PMK8550 SDAM2 nvmem not found under {args.nvmem_root}"
    else:
        try:
            data = read_sdam2(sdam_path)
            sdam_info = decode_sdam2(data, poll_off, reboot_off)
            sdam_info["source"] = str(sdam_path)
        except (OSError, ValueError) as exc:
            sdam_error = f"{sdam_path}: {exc}"

    pon_info = read_pon_reasons(args.pon_file, args.debugfs_root)
    aoss_info = read_aoss_reasons(args.aoss_file, args.debugfs_root, args.proc_cmdline)
    return {
        "sdam2": sdam_info,
        "sdam2_error": sdam_error,
        "pon": pon_info,
        "aoss": aoss_info,
    }


def format_report(report: dict) -> str:
    """Format collected sleep forensics as human-readable lines."""
    lines: list[str] = []
    sdam = report["sdam2"]
    if sdam is not None:
        rr = f"{sdam['reboot_reason']:#04x}" if sdam["reboot_reason"] is not None else "n/a"
        lines.append(
            f"SDAM2 ({sdam['source']} @ {sdam['poll_offset']:#x}): "
            f"elapsed_s={sdam['elapsed_s']}s, poll_count={sdam['poll_count']}, "
            f"raw={sdam['raw_hex']}, reboot_reason@{sdam['reboot_reason_offset']:#x}={rr}"
        )
    else:
        lines.append(f"SDAM2: unavailable ({report['sdam2_error']})")

    pon = report["pon"]
    if pon["values"]:
        vals = ", ".join(f"{k}={v}" if v else k for k, v in pon["values"].items())
        lines.append(f"PON ({', '.join(pon['sources'])}): {vals}")
    else:
        lines.append("PON: unavailable (debugfs unreadable or pon regmap missing)")

    aoss = report["aoss"]
    if aoss["reasons"]:
        lines.append(f"AOSS/Boot ({', '.join(aoss['sources'])}): {', '.join(aoss['reasons'])}")
    else:
        lines.append("AOSS/Boot: unavailable")
    return "\n".join(lines)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", type=Path, default=DEFAULT_BOARD,
                        help="board.toml providing [sleep].sdam_poll_offset")
    parser.add_argument("--offset", type=lambda v: int(v, 0), default=None,
                        help="override SDAM2 byte offset (default from board.toml)")
    parser.add_argument("--sdam-file", type=Path, default=None,
                        help="explicit SDAM2 nvmem file or raw binary dump")
    parser.add_argument("--nvmem-root", type=Path, default=Path("/sys/bus/nvmem/devices"),
                        help="sysfs nvmem devices directory")
    parser.add_argument("--pon-file", type=Path, default=None,
                        help="explicit PON regmap registers or status dump")
    parser.add_argument("--aoss-file", type=Path, default=None,
                        help="explicit AOSS/SMEM reset reason file or directory")
    parser.add_argument("--debugfs-root", type=Path, default=Path("/sys/kernel/debug"),
                        help="Linux debugfs mount point")
    parser.add_argument("--proc-cmdline", type=Path, default=Path("/proc/cmdline"),
                        help="kernel cmdline file for fallback bootreason")
    parser.add_argument("--json", action="store_true",
                        help="emit JSON instead of text")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    report = collect_forensics(args)
    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print(format_report(report))
    return 0 if report["sdam2"] is not None else 1


if __name__ == "__main__":
    sys.exit(main())
