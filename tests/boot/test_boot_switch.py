#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for tools/boot-switch (config.py delegation, lsblk ESP gate, request write/readback and clear-attempts)."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "boot/menu"))
import config as menu_config  # noqa: E402

MAILBOX_HELPER_C = r"""
#include <stdio.h>
#include <string.h>
#include "handoff.h"

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "seed-guard") == 0) {
        FILE *fp = fopen(argv[2], "r+b");
        if (!fp) return 2;
        stage0_u8 buf[STAGE0_MAILBOX_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        stage0_guard_note_launcher(buf);
        stage0_guard_note_attempt(buf, STAGE0_ID_MACOS);
        stage0_guard_note_attempt(buf, STAGE0_ID_MACOS);
        fseek(fp, 0, SEEK_SET);
        fwrite(buf, 1, sizeof(buf), fp);
        fclose(fp);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "read") == 0) {
        FILE *fp = fopen(argv[2], "rb");
        if (!fp) return 2;
        stage0_u8 buf[STAGE0_MAILBOX_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        fclose(fp);
        unsigned req = 0;
        int has_req = stage0_request_read(buf, &req);
        struct stage0_record g;
        int has_guard = stage0_guard_read(buf, &g);
        stage0_u8 trashed[STAGE0_MAILBOX_BYTES];
        memcpy(trashed, buf, sizeof(trashed));
        memset(trashed + STAGE0_REQUEST_OFFSET, 0xFF, STAGE0_RECORD_BYTES);
        unsigned mirror_req = stage0_request_read_after_reset(trashed);
        if (has_req && mirror_req != req) return 3;
        if (!has_req && mirror_req != STAGE0_ID_NONE) return 4;
        printf("req=%d:%u guard=%d:%u/%u/%u/%u/%u\n",
               has_req, req, has_guard, g.target,
               g.attempts[0], g.attempts[1], g.attempts[2], g.attempts[3]);
        return 0;
    }
    return 2;
}
"""


class BootSwitchTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        cls.work = Path(cls._tmp.name)
        cls.bin = cls.work / "boot-switch"
        subprocess.run(
            [sys.executable, str(REPO / "tools/boot-switch/build.py"), "--host", str(cls.bin),
             str(REPO / "boards/erhai/board.toml"), "-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
            check=True,
        )
        cls.helper = cls.work / "mb_helper"
        helper_src = cls.work / "mb_helper.c"
        helper_src.write_text(MAILBOX_HELPER_C, encoding="utf-8")
        subprocess.run(
            ["cc", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             f"-I{REPO / 'boot/stage0'}", str(helper_src), "-o", str(cls.helper)],
            check=True,
        )

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def run_switch(self, *args, extra_env=None, check: bool = True):
        env = dict(os.environ, BOOT_SWITCH_CONFIG_PY=str(REPO / "boot/menu/config.py"))
        if extra_env:
            env.update(extra_env)
        return subprocess.run([str(self.bin), *args], env=env, text=True, capture_output=True, check=check)

    def test_list_and_default_via_config_py(self):
        cfg = self.work / "unixnu.toml"
        cfg.write_text(
            menu_config.generate_unixnu_toml(("macos", "linux", "android"), default="macos", timeout=3, title="Pad"),
            encoding="utf-8",
        )
        self.assertEqual(self.run_switch("list", "--config", str(cfg)).stdout, "* macos\n  linux\n  android\ntimeout=3\n")

        self.run_switch("default", "ubuntu", "--config", str(cfg))
        self.assertEqual(menu_config.parse_unixnu_toml(cfg.read_text(encoding="utf-8"))["default"], "linux")

        self.run_switch("default", "android", "--config", str(cfg))
        self.assertEqual(menu_config.parse_unixnu_toml(cfg.read_text(encoding="utf-8"))["default"], "android")

        single = self.work / "single.toml"
        single.write_text(menu_config.generate_unixnu_toml(("macos",), title="Pad"), encoding="utf-8")
        self.assertNotEqual(self.run_switch("default", "android", "--config", str(single), check=False).returncode, 0)

    def test_next_write_readback_and_clear_attempts(self):
        mb = self.work / "mailbox.bin"
        mb.write_bytes(b"\x00" * 4096)

        subprocess.run([str(self.helper), "seed-guard", str(mb)], check=True)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=0:0 guard=1:0/0/0/2/0",
        )

        for name, expected_id in (("android", 1), ("ubuntu", 3), ("macos", 2), ("menu", 4)):
            self.run_switch("next", name, "--no-reboot", "--mailbox-file", str(mb))
            self.assertEqual(
                subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
                f"req=1:{expected_id} guard=0:0/0/0/0/0",
            )

        subprocess.run([str(self.helper), "seed-guard", str(mb)], check=True)
        self.run_switch("clear-attempts", "--mailbox-file", str(mb))
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=1:4 guard=0:0/0/0/0/0",
        )

        bad = self.run_switch("next", "windows", "--no-reboot", "--mailbox-file", str(mb), check=False)
        self.assertEqual(bad.returncode, 2)

    def test_lsblk_esp_verification_gate(self):
        fake_bin = self.work / "bin"
        fake_bin.mkdir(exist_ok=True)
        fake_dev = self.work / "fake-esp"
        fake_dev.write_bytes(b"")
        fake_lsblk = fake_bin / "lsblk"

        for line in (
            "7c3457ef-0000-11aa-aa11-00306543ecac macos_esp",
            "c12a7328-f81f-11d2-ba4b-00a0c93ec93b linux_rootfs",
            "",
        ):
            fake_lsblk.write_text(f"#!/bin/sh\nprintf '%s\\n' '{line}'\n", encoding="utf-8")
            fake_lsblk.chmod(0o755)
            res = self.run_switch(
                "list",
                extra_env={"BOOT_SWITCH_ESP_LINK": str(fake_dev), "PATH": f"{fake_bin}:{os.environ['PATH']}"},
                check=False,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("failed lsblk EFI System Partition", res.stderr)


if __name__ == "__main__":
    unittest.main()
