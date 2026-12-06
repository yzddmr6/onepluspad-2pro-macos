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

#define SDAM_FIXTURE_BYTES 128u
#define SDAM_BASE          0x60u

static int buf_read8(void *ctx, stage0_u8 reg, stage0_u8 *val)
{
    const stage0_u8 *buf = (const stage0_u8 *)ctx;
    if (reg >= SDAM_FIXTURE_BYTES) return -1;
    *val = buf[reg];
    return 0;
}

static int buf_write8(void *ctx, stage0_u8 reg, stage0_u8 val)
{
    stage0_u8 *buf = (stage0_u8 *)ctx;
    if (reg < STAGE0_SDAM_MIN_OFFSET || reg >= SDAM_FIXTURE_BYTES) return -1;
    buf[reg] = val;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "seed-guard") == 0) {
        FILE *fp = fopen(argv[2], "r+b");
        if (!fp) return 2;
        stage0_u8 buf[SDAM_FIXTURE_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        struct stage0_sdam_io io = { buf_read8, buf_write8, buf, SDAM_BASE };
        struct stage0_guard g = { 1u, 1u, 2u, 3u };
        if (stage0_sdam_guard_write(&io, &g) != 0) { fclose(fp); return 2; }
        fseek(fp, 0, SEEK_SET);
        fwrite(buf, 1, sizeof(buf), fp);
        fclose(fp);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "read") == 0) {
        FILE *fp = fopen(argv[2], "rb");
        if (!fp) return 2;
        stage0_u8 buf[SDAM_FIXTURE_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        fclose(fp);
        struct stage0_sdam_io io = { buf_read8, buf_write8, buf, SDAM_BASE };
        unsigned req = 0;
        int has_req = stage0_sdam_request_read(&io, &req);
        struct stage0_guard g;
        int has_guard = stage0_sdam_guard_read(&io, &g);
        printf("req=%d:%u guard=%d:%u/%u/%u/%u\n",
               has_req, req, has_guard, g.launcher, g.boot_bin, g.macos, g.linux_os);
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

    @staticmethod
    def _make_sdam_blob(periph_type=0x04):
        buf = bytearray(128)
        buf[0x44] = periph_type
        return bytes(buf)

    def test_next_write_readback_and_clear_attempts(self):
        mb = self.work / "sdam2.bin"
        mb.write_bytes(self._make_sdam_blob())

        subprocess.run([str(self.helper), "seed-guard", str(mb)], check=True)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=0:0 guard=1:1/1/2/3",
        )

        for name, expected_id in (("android", 1), ("ubuntu", 3), ("macos", 2), ("menu", 4)):
            self.run_switch("next", name, "--no-reboot", "--mailbox-file", str(mb))
            self.assertEqual(
                subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
                f"req=1:{expected_id} guard=0:0/0/0/0",
            )

        subprocess.run([str(self.helper), "seed-guard", str(mb)], check=True)
        self.run_switch("clear-attempts", "--mailbox-file", str(mb))
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=1:4 guard=0:0/0/0/0",
        )

        bad_type = self.work / "not-sdam.bin"
        bad_type.write_bytes(self._make_sdam_blob(periph_type=0x00))
        bad_sdam = self.run_switch("next", "macos", "--no-reboot", "--mailbox-file", str(bad_type), check=False)
        self.assertNotEqual(bad_sdam.returncode, 0)
        self.assertIn("failed SDAM type check", bad_sdam.stderr)

        bad = self.run_switch("next", "windows", "--no-reboot", "--mailbox-file", str(mb), check=False)
        self.assertEqual(bad.returncode, 2)

    def test_sdam_sysfs_discovery(self):
        sysfs = self.work / "sysfs"
        nvmem_root = sysfs / "nvmem"
        nvmem_root.mkdir(parents=True)

        def add_sdam(idx, pmic_compat, node_name, periph_type=0x04):
            dt_pmic = sysfs / "dt" / f"pmic_{idx}"
            dt_node = dt_pmic / node_name
            dt_node.mkdir(parents=True)
            (dt_pmic / "compatible").write_bytes(pmic_compat.encode("ascii") + b"\0")
            dev = nvmem_root / f"spmi_sdam{idx}"
            dev.mkdir()
            (dev / "of_node").symlink_to(dt_node)
            nvmem = dev / "nvmem"
            nvmem.write_bytes(self._make_sdam_blob(periph_type))
            return nvmem

        wrong_pmic = add_sdam(0, "qcom,pm8550\0qcom,spmi-pmic", "nvram@7100")
        wrong_sdam = add_sdam(1, "qcom,pmk8550\0qcom,spmi-pmic", "nvram@7000")
        good_sdam = add_sdam(2, "qcom,pmk8550\0qcom,spmi-pmic", "nvram@7100")

        subprocess.run([str(self.helper), "seed-guard", str(good_sdam)], check=True)
        self.run_switch("next", "linux", "--no-reboot", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)})
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(good_sdam)], text=True).strip(),
            "req=1:3 guard=0:0/0/0/0",
        )
        subprocess.run([str(self.helper), "seed-guard", str(good_sdam)], check=True)
        self.run_switch("clear-attempts", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)})
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(good_sdam)], text=True).strip(),
            "req=1:3 guard=0:0/0/0/0",
        )
        self.assertEqual(wrong_pmic.read_bytes(), self._make_sdam_blob())
        self.assertEqual(wrong_sdam.read_bytes(), self._make_sdam_blob())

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
