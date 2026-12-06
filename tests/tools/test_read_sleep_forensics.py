#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for tools/read-sleep-forensics.py."""

import errno
import importlib.util
import io
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

REPO = Path(__file__).resolve().parent.parent.parent
TOOL = REPO / "tools" / "read-sleep-forensics.py"

SPEC = importlib.util.spec_from_file_location("read_sleep_forensics", TOOL)
assert SPEC is not None and SPEC.loader is not None
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class ReadSleepForensicsTest(unittest.TestCase):
    def test_board_toml_offset(self) -> None:
        poll_off, reboot_off = MOD.load_board_sleep_config(REPO / "boards" / "erhai" / "board.toml")
        self.assertEqual(poll_off, 0x68)
        self.assertEqual(reboot_off, 0x48)

    def test_sysfs_discovery_and_json_cli(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            nvmem_dev = root / "nvmem" / "spmi_sdam2"
            of_node = root / "dt" / "nvram@7100"
            (of_node / "reboot-reason@48").mkdir(parents=True)
            (of_node / "name").write_bytes(b"nvram\x00")
            nvmem_dev.mkdir(parents=True)
            (nvmem_dev / "of_node").symlink_to(of_node)

            buf = bytearray(0x80)
            buf[0x48] = 0x05
            struct.pack_into("<II", buf, 0x68, 103, 14)
            (nvmem_dev / "nvmem").write_bytes(bytes(buf))

            debugfs = root / "debug"
            pon_dir = debugfs / "regmap" / "spmi0-00-pon@1300"
            pon_dir.mkdir(parents=True)
            (pon_dir / "registers").write_text("1308: 80\n1309: 02\n130c: 20\n1310: 00\n", encoding="utf-8")
            (debugfs / "qcom_aoss_reset").write_text("watchdog_reset\n", encoding="utf-8")

            cmdline = root / "cmdline"
            cmdline.write_text("root=/dev/sda1 androidboot.bootreason=reboot\n", encoding="utf-8")

            proc = subprocess.run(
                [
                    sys.executable,
                    str(TOOL),
                    "--nvmem-root", str(root / "nvmem"),
                    "--debugfs-root", str(debugfs),
                    "--proc-cmdline", str(cmdline),
                    "--json",
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            payload = json.loads(proc.stdout)
            self.assertEqual(payload["sdam2"]["poll_offset"], 0x68)
            self.assertEqual(payload["sdam2"]["elapsed_s"], 103)
            self.assertEqual(payload["sdam2"]["poll_count"], 14)
            self.assertEqual(payload["sdam2"]["reboot_reason"], 0x05)
            self.assertEqual(payload["pon"]["values"]["PON_REASON1 (0x1308)"], "0x80")
            self.assertEqual(payload["pon"]["values"]["PON_WARM_RESET_REASON1 (0x1309)"], "0x02")
            self.assertEqual(payload["pon"]["values"]["POFF_REASON1 (0x130c)"], "0x20")
            self.assertIn("qcom_aoss_reset=watchdog_reset", payload["aoss"]["reasons"])

    def test_reads_sdam2_from_0x40_only(self) -> None:
        """Like Linux qcom-spmi-sdam: a read that starts below 0x40 fails with EINVAL."""
        buf = bytearray(0x80)
        struct.pack_into("<II", buf, 0x68, 101, 10)
        buf[0x48] = 0x01

        class Sdam(io.BytesIO):
            def read(self, size=-1):
                if self.tell() < 0x40:
                    raise OSError(errno.EINVAL, "Invalid SDAM offset")
                return super().read(size)

        with mock.patch.object(MOD, "open", lambda *_a, **_k: Sdam(bytes(buf)), create=True):
            data = MOD.read_sdam2(Path("nvmem"))
        info = MOD.decode_sdam2(data, 0x68, 0x48)
        self.assertEqual((info["elapsed_s"], info["poll_count"], info["reboot_reason"]), (101, 10, 0x01))

    def test_rejects_short_sdam_image(self) -> None:
        with self.assertRaises(ValueError):
            MOD.decode_sdam2(b"\x00" * 0x6A, 0x68, 0x48)


if __name__ == "__main__":
    unittest.main()
