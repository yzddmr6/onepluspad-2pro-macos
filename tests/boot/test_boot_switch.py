#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for tools/boot-switch (config.py delegation, lsblk ESP gate, request write/readback and clear-attempts)."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "boot/menu"))
import config as menu_config  # noqa: E402

BOARD_STAGE0 = tomllib.loads((REPO / "boards/erhai/board.toml").read_text(encoding="utf-8"))["boot"]["stage0"]
SDAM_OFFSET = int(BOARD_STAGE0["sdam_offset"])
SDAM_STAGE_OFFSET = int(BOARD_STAGE0["sdam_stage_offset"])
SDAM_OF_SUFFIX = BOARD_STAGE0["sdam_of_suffix"]
SDAM_HEADER_OFFSET = int(BOARD_STAGE0["sdam_header_offset"])
SDAM_HEADER_VALUE = int(BOARD_STAGE0["sdam_header_value"])

MAILBOX_HELPER_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stage0/handoff.h"
#include "guard/boot_guard.h"

#define SDAM_FIXTURE_BYTES 128u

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

static int file_read(void *ctx, unsigned slot, boot_guard_u8 record[BOOT_GUARD_RECORD_BYTES])
{
    FILE *fp = ctx;
    if (fseek(fp, (long)slot * BOOT_GUARD_SLOT_BYTES, SEEK_SET) != 0) return -1;
    return fread(record, 1, BOOT_GUARD_RECORD_BYTES, fp) == BOOT_GUARD_RECORD_BYTES ? 0 : -1;
}

static int file_write(void *ctx, unsigned slot, const boot_guard_u8 record[BOOT_GUARD_RECORD_BYTES])
{
    FILE *fp = ctx;
    boot_guard_u8 block[BOOT_GUARD_SLOT_BYTES] = { 0 };
    memcpy(block, record, BOOT_GUARD_RECORD_BYTES);
    if (fseek(fp, (long)slot * BOOT_GUARD_SLOT_BYTES, SEEK_SET) != 0) return -1;
    return fwrite(block, 1, sizeof(block), fp) == sizeof(block) ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "seed-guard") == 0) {
        FILE *fp = fopen(argv[2], "r+b");
        if (!fp) return 2;
        struct boot_guard_io io = { file_read, file_write, fp };
        struct boot_guard g = { 1u, 1u, 2u, 3u };
        int rc = boot_guard_write(&io, &g);
        fclose(fp);
        return rc == 0 ? 0 : 2;
    }
    if (argc == 4 && strcmp(argv[1], "read") == 0) {
        FILE *fp = fopen(argv[2], "rb");
        if (!fp) return 2;
        stage0_u8 buf[SDAM_FIXTURE_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        fclose(fp);
        struct stage0_sdam_io io = { buf_read8, buf_write8, buf, SDAM_BASE };
        unsigned req = 0;
        int has_req = stage0_sdam_request_read(&io, &req);
        fp = fopen(argv[3], "rb");
        if (!fp) return 2;
        struct boot_guard_io gio = { file_read, NULL, fp };
        struct boot_guard g;
        boot_guard_read(&gio, &g);
        fclose(fp);
        printf("req=%d:%u guard=%u/%u/%u/%u\n", has_req, req, g.launcher, g.boot_bin, g.macos, g.linux_os);
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "write-stage") == 0) {
        unsigned val = (unsigned)strtoul(argv[3], NULL, 0);
        FILE *fp = fopen(argv[2], "r+b");
        if (!fp) return 2;
        stage0_u8 buf[SDAM_FIXTURE_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        struct stage0_sdam_io io = { buf_read8, buf_write8, buf, SDAM_BASE };
        if (stage0_sdam_stage_write(&io, SDAM_STAGE_BASE, (stage0_u8)val) != 0) { fclose(fp); return 1; }
        fseek(fp, 0, SEEK_SET);
        fwrite(buf, 1, sizeof(buf), fp);
        fclose(fp);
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
             f"-DSDAM_BASE={SDAM_OFFSET:#x}u",
             f"-DSDAM_STAGE_BASE={SDAM_STAGE_OFFSET:#x}u",
             f"-I{REPO / 'boot'}", str(helper_src), "-o", str(cls.helper)],
            check=True,
        )

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def setUp(self):
        self.nv = self.work / f"{self._testMethodName}.nvram"
        self.nv.write_bytes(bytes(2 * 4096))

    def run_switch(self, *args, extra_env=None, check: bool = True):
        # The boot guard goes to this test's macos_nvram image unless the test names one.
        if args and args[0] in ("next", "clear-attempts", "dump") and "--nvram-file" not in args:
            args = (*args, "--nvram-file", str(self.nv))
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
        self.assertNotEqual(self.run_switch("default", "fastboot", "--config", str(cfg), check=False).returncode, 0)

    def test_debug_via_config_py(self):
        cfg = self.work / "debug-unixnu.toml"
        plain = menu_config.generate_unixnu_toml(("macos", "linux"), title="Pad")
        cfg.write_text(plain, encoding="utf-8")
        self.assertEqual(self.run_switch("debug", "status", "--config", str(cfg)).stdout, "off\n")
        self.run_switch("debug", "on", "--config", str(cfg))
        self.assertTrue(menu_config.debug_channel(cfg.read_text(encoding="utf-8")))
        self.assertEqual(self.run_switch("debug", "status", "--config", str(cfg)).stdout, "on\n")
        self.run_switch("debug", "off", "--config", str(cfg))
        self.assertEqual(cfg.read_text(encoding="utf-8"), plain)
        for args in (("debug", "maybe", "--config", str(cfg)), ("debug",)):
            self.assertEqual(self.run_switch(*args, check=False).returncode, 2)
        self.assertEqual(cfg.read_text(encoding="utf-8"), plain)

    @staticmethod
    def _make_sdam_blob(periph_type=SDAM_HEADER_VALUE):
        buf = bytearray(128)
        buf[SDAM_HEADER_OFFSET] = periph_type
        return bytes(buf)

    def test_next_write_readback_and_clear_attempts(self):
        mb = self.work / "sdam2.bin"
        mb.write_bytes(self._make_sdam_blob())

        subprocess.run([str(self.helper), "seed-guard", str(self.nv)], check=True)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb), str(self.nv)], text=True).strip(),
            "req=0:0 guard=1/1/2/3",
        )

        for name, expected_id in (("android", 1), ("ubuntu", 3), ("macos", 2), ("menu", 4), ("fastboot", 5)):
            self.run_switch("next", name, "--no-reboot", "--mailbox-file", str(mb))
            self.assertEqual(
                subprocess.check_output([str(self.helper), "read", str(mb), str(self.nv)], text=True).strip(),
                f"req=1:{expected_id} guard=0/0/0/0",
            )

        dumped = self.run_switch("dump", "--mailbox-file", str(mb)).stdout
        self.assertIn(f"offset=0x{SDAM_OFFSET:02x}\n", dumped)
        self.assertIn("mailbox=05fa\n", dumped)
        self.assertIn("guard=launcher:0 boot_bin:0 macos:0 linux:0 slot:1 sequence:2\n", dumped)
        self.assertRegex(dumped, r"(?m)^sdam=[0-9a-f]{128}$")

        subprocess.run([str(self.helper), "seed-guard", str(self.nv)], check=True)
        self.run_switch("clear-attempts", "--mailbox-file", str(mb))
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb), str(self.nv)], text=True).strip(),
            "req=1:5 guard=0/0/0/0",
        )

        bad_type = self.work / "not-sdam.bin"
        bad_type.write_bytes(self._make_sdam_blob(periph_type=0x00))
        bad_sdam = self.run_switch("next", "macos", "--no-reboot", "--mailbox-file", str(bad_type), check=False)
        self.assertNotEqual(bad_sdam.returncode, 0)
        self.assertIn("failed SDAM header check", bad_sdam.stderr)

        bad_dump = self.run_switch("dump", "--mailbox-file", str(bad_type), check=False)
        self.assertNotEqual(bad_dump.returncode, 0)
        self.assertIn("failed SDAM header check", bad_dump.stderr)

        bad = self.run_switch("next", "windows", "--no-reboot", "--mailbox-file", str(mb), check=False)
        self.assertEqual(bad.returncode, 2)

    def test_sdam_sysfs_discovery(self):
        sysfs = self.work / "sysfs"
        nvmem_root = sysfs / "nvmem"
        nvmem_root.mkdir(parents=True)
        dt_base = sysfs / "firmware/devicetree/base/soc@0/spmi@c400000"

        def add_sdam(idx, rel_path, periph_type=SDAM_HEADER_VALUE):
            dt_node = dt_base / rel_path
            dt_node.mkdir(parents=True)
            dev = nvmem_root / f"spmi_sdam{idx}"
            dev.mkdir()
            (dev / "of_node").symlink_to(dt_node)
            nvmem = dev / "nvmem"
            nvmem.write_bytes(self._make_sdam_blob(periph_type))
            return nvmem

        # Real sysfs DT nodes have no `compatible` file under pmic@0; matching uses
        # the resolved of_node suffix (`pmic@0/nvram@7100`) and header byte (0x44 == 0x04).
        wrong_pmic = add_sdam(0, "pmic@1/nvram@7100")
        wrong_sdam = add_sdam(1, "pmic@0/nvram@7000")
        wrong_hdr = add_sdam(2, f"alt/{SDAM_OF_SUFFIX}", periph_type=0x02)
        good_sdam = add_sdam(3, SDAM_OF_SUFFIX)

        subprocess.run([str(self.helper), "seed-guard", str(self.nv)], check=True)
        self.run_switch("next", "linux", "--no-reboot", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)})
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(good_sdam), str(self.nv)], text=True).strip(),
            "req=1:3 guard=0/0/0/0",
        )
        dumped = self.run_switch("dump", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)}).stdout
        self.assertIn("mailbox=03fc\n", dumped)

        subprocess.run([str(self.helper), "seed-guard", str(self.nv)], check=True)
        self.run_switch("clear-attempts", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)})
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(good_sdam), str(self.nv)], text=True).strip(),
            "req=1:3 guard=0/0/0/0",
        )
        self.assertEqual(wrong_pmic.read_bytes(), self._make_sdam_blob())
        self.assertEqual(wrong_sdam.read_bytes(), self._make_sdam_blob())
        self.assertEqual(wrong_hdr.read_bytes(), self._make_sdam_blob(periph_type=0x02))

        # Sysfs discovery for read-only 2-byte boot-stage readout.
        blob = bytearray(good_sdam.read_bytes())
        blob[SDAM_STAGE_OFFSET] = 0xB3
        blob[SDAM_STAGE_OFFSET + 1] = 0xB4
        good_sdam.write_bytes(bytes(blob))
        out = self.run_switch("boot-stage", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)}).stdout.strip()
        self.assertEqual(out, f"boot-stage: previous=xnu (0xb4) current=darwinboot (0xb3) offset=0x{SDAM_STAGE_OFFSET:02x}")
        self.assertEqual(good_sdam.read_bytes()[SDAM_STAGE_OFFSET], 0xB3)
        self.assertEqual(good_sdam.read_bytes()[SDAM_STAGE_OFFSET + 1], 0xB4)

        # A matching of_node suffix with header != 0x04 must never be selected.
        bad_root = self.work / "nvmem-bad-hdr"
        bad_root.mkdir()
        bad_dt = self.work / "dt-bad" / SDAM_OF_SUFFIX
        bad_dt.mkdir(parents=True)
        bad_dev = bad_root / "spmi_sdam0"
        bad_dev.mkdir()
        (bad_dev / "of_node").symlink_to(bad_dt)
        bad_nvmem = bad_dev / "nvmem"
        bad_nvmem.write_bytes(self._make_sdam_blob(periph_type=0x02))
        rejected = self.run_switch("next", "linux", "--no-reboot",
                                   extra_env={"BOOT_SWITCH_NVMEM_DIR": str(bad_root)}, check=False)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("not found", rejected.stderr)
        self.assertEqual(bad_nvmem.read_bytes(), self._make_sdam_blob(periph_type=0x02))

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
            self.assertIn("failed lsblk type c12a7328-f81f-11d2-ba4b-00a0c93ec93b", res.stderr)

        # The boot guard is written only to a partition named macos_nvram with the project's NVRAM type GUID.
        fake_nvram = self.work / "fake-nvram"
        fake_nvram.write_bytes(bytes(2 * 4096))
        for line in (
            "c12a7328-f81f-11d2-ba4b-00a0c93ec93b macos_nvram",
            "7e0056a9-c6bc-4a77-bdba-d5535f1c827b macos_esp",
            "",
        ):
            fake_lsblk.write_text(f"#!/bin/sh\nprintf '%s\\n' '{line}'\n", encoding="utf-8")
            res = subprocess.run(
                [str(self.bin), "clear-attempts"],
                env=dict(os.environ, BOOT_SWITCH_NVRAM_LINK=str(fake_nvram), PATH=f"{fake_bin}:{os.environ['PATH']}"),
                text=True, capture_output=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("failed lsblk type 7e0056a9-c6bc-4a77-bdba-d5535f1c827b / 'macos_nvram' check", res.stderr)
        self.assertEqual(fake_nvram.read_bytes(), bytes(2 * 4096))

    def test_boot_stage_read_rotation_and_foreign_guard(self):
        mb = self.work / "stage-sdam2.bin"
        mb.write_bytes(self._make_sdam_blob())

        # --no-clear is removed; CLI must reject it.
        rejected = self.run_switch("boot-stage", "--no-clear", "--mailbox-file", str(mb), check=False)
        self.assertNotEqual(rejected.returncode, 0)

        # Empty (0x00, 0x00): reports previous=none current=none and leaves bytes untouched.
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=none (0x00) current=none (0x00) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )

        # Consecutive persistent boots: boot 1 stops at 0xB3, boot 2 Stage 0 rotates 0xB3 into +1.
        for code in (0xB1, 0xB2, 0xB3):
            subprocess.run([str(self.helper), "write-stage", str(mb), hex(code)], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=none (0x00) current=darwinboot (0xb3) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )
        subprocess.run([str(self.helper), "write-stage", str(mb), "0xB1"], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=darwinboot (0xb3) current=stage0 (0xb1) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )

        # Same-boot duplicate 0xB2 writes do not rotate +1, then reaching 0xB4 keeps +1=0xB3.
        for code in (0xB2, 0xB2, 0xB3, 0xB4):
            subprocess.run([str(self.helper), "write-stage", str(mb), hex(code)], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=darwinboot (0xb3) current=xnu (0xb4) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )

        # Temporary fastboot boot (no Stage 0): +0=0xB4, launcher writes 0xB2 -> +1=0xB4, +0=0xB2.
        subprocess.run([str(self.helper), "write-stage", str(mb), "0xB2"], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=xnu (0xb4) current=uefi (0xb2) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )
        # Re-writing 0xB2 in the same temp boot keeps +1=0xB4 intact.
        subprocess.run([str(self.helper), "write-stage", str(mb), "0xB2"], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=xnu (0xb4) current=uefi (0xb2) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )

        # Reading does not alter SDAM bytes or adjacent mailbox bytes.
        blob = bytearray(self._make_sdam_blob())
        blob[SDAM_OFFSET] = 0x02
        blob[SDAM_STAGE_OFFSET] = 0xB2
        blob[SDAM_STAGE_OFFSET + 1] = 0xB3
        mb.write_bytes(bytes(blob))
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=darwinboot (0xb3) current=uefi (0xb2) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )
        after = mb.read_bytes()
        self.assertEqual(after[SDAM_STAGE_OFFSET], 0xB2)
        self.assertEqual(after[SDAM_STAGE_OFFSET + 1], 0xB3)
        self.assertEqual(after[SDAM_OFFSET], 0x02)

        # Foreign bytes in +0 or +1 are reported as foreign and writes leave both bytes untouched.
        for off_idx in (0, 1):
            blob = bytearray(self._make_sdam_blob())
            blob[SDAM_STAGE_OFFSET] = 0x5A if off_idx == 0 else 0xB2
            blob[SDAM_STAGE_OFFSET + 1] = 0xB1 if off_idx == 0 else 0x5A
            mb.write_bytes(bytes(blob))
            for stage_val in ("0xB1", "0xB3"):
                res = subprocess.run([str(self.helper), "write-stage", str(mb), stage_val])
                self.assertNotEqual(res.returncode, 0)
            after_foreign = mb.read_bytes()
            self.assertEqual(after_foreign[SDAM_STAGE_OFFSET], blob[SDAM_STAGE_OFFSET])
            self.assertEqual(after_foreign[SDAM_STAGE_OFFSET + 1], blob[SDAM_STAGE_OFFSET + 1])
            expected_prev = "stage0 (0xb1)" if off_idx == 0 else "foreign (0x5a)"
            expected_cur = "foreign (0x5a)" if off_idx == 0 else "uefi (0xb2)"
            self.assertEqual(
                self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
                f"boot-stage: previous={expected_prev} current={expected_cur} offset=0x{SDAM_STAGE_OFFSET:02x}",
            )

    def test_installed_os_inventory_from_device_tree(self):
        dt = self.work / "fake-dt"
        chosen = dt / "chosen"
        chosen.mkdir(parents=True)
        prop = chosen / "erhai,installed-os"

        cfg = self.work / "inv-unixnu.toml"
        cfg.write_text(
            menu_config.generate_unixnu_toml(("macos", "linux", "android"), default="macos", timeout=3, title="Pad"),
            encoding="utf-8",
        )
        mb = self.work / "inv-sdam2.bin"
        mb.write_bytes(self._make_sdam_blob())
        env = {"BOOT_SWITCH_DT_DIR": str(dt)}

        # macOS + Linux only (0x0c = (1<<2) | (1<<3)): android is filtered out of list and rejected by default/next.
        prop.write_bytes(struct.pack(">I", (1 << 2) | (1 << 3)))
        self.assertEqual(
            self.run_switch("list", "--config", str(cfg), extra_env=env).stdout,
            "* macos\n  linux\ntimeout=3\n",
        )

        rej_def = self.run_switch("default", "android", "--config", str(cfg), extra_env=env, check=False)
        self.assertNotEqual(rej_def.returncode, 0)
        self.assertIn("not installed", rej_def.stderr)
        self.assertEqual(menu_config.parse_unixnu_toml(cfg.read_text(encoding="utf-8"))["default"], "macos")

        self.run_switch("default", "ubuntu", "--config", str(cfg), extra_env=env)
        self.assertEqual(menu_config.parse_unixnu_toml(cfg.read_text(encoding="utf-8"))["default"], "linux")

        rej_next = self.run_switch("next", "android", "--no-reboot", "--mailbox-file", str(mb), extra_env=env, check=False)
        self.assertNotEqual(rej_next.returncode, 0)
        self.assertIn("not installed", rej_next.stderr)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb), str(self.nv)], text=True).strip(),
            "req=0:0 guard=0/0/0/0",
        )

        # Installed OS and `menu` are accepted by `next`.
        self.run_switch("next", "macos", "--no-reboot", "--mailbox-file", str(mb), extra_env=env)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb), str(self.nv)], text=True).strip(),
            "req=1:2 guard=0/0/0/0",
        )
        self.run_switch("next", "menu", "--no-reboot", "--mailbox-file", str(mb), extra_env=env)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb), str(self.nv)], text=True).strip(),
            "req=1:4 guard=0/0/0/0",
        )

        # Empty mask (0): list omits all OS entries; next rejects macos/linux/android.
        prop.write_bytes(struct.pack(">I", 0))
        self.assertEqual(self.run_switch("list", "--config", str(cfg), extra_env=env).stdout, "timeout=3\n")
        for target in ("macos", "linux", "android"):
            res = self.run_switch("next", target, "--no-reboot", "--mailbox-file", str(mb), extra_env=env, check=False)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("not installed", res.stderr)

        # Malformed (non-4-byte) erhai,installed-os fails closed.
        prop.write_bytes(b"\x00\x0c")
        for args in (
            ("list", "--config", str(cfg)),
            ("default", "macos", "--config", str(cfg)),
            ("next", "macos", "--no-reboot", "--mailbox-file", str(mb)),
        ):
            res = self.run_switch(*args, extra_env=env, check=False)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("expected 4 bytes", res.stderr)

        # sync-desktop-links manages /run/erhai/boot/<os> TryExec symlinks matching the .desktop files.
        sync_tool = REPO / "tools/boot-switch/linux/sync-desktop-links"
        run_dir = self.work / "run-boot"
        prop.write_bytes(struct.pack(">I", (1 << 2) | (1 << 3)))  # macOS + Linux, no Android
        subprocess.run(
            [sys.executable, str(sync_tool), "--dt-prop", str(prop), "--run-dir", str(run_dir), "--target", str(self.bin)],
            check=True,
        )
        self.assertEqual(os.readlink(run_dir / "macos"), str(self.bin))
        self.assertFalse((run_dir / "android").exists())

        prop.write_bytes(struct.pack(">I", (1 << 1) | (1 << 3)))  # Android + Linux, no macOS
        subprocess.run(
            [sys.executable, str(sync_tool), "--dt-prop", str(prop), "--run-dir", str(run_dir), "--target", str(self.bin)],
            check=True,
        )
        self.assertFalse((run_dir / "macos").exists())
        self.assertEqual(os.readlink(run_dir / "android"), str(self.bin))

        self.assertIn("TryExec=/run/erhai/boot/macos",
                      (REPO / "tools/boot-switch/linux/org.erhai.boot.macos.desktop").read_text(encoding="utf-8"))
        self.assertIn("TryExec=/run/erhai/boot/android",
                      (REPO / "tools/boot-switch/linux/org.erhai.boot.android.desktop").read_text(encoding="utf-8"))

    def test_linux_install_removes_retired_coexistence_artifacts(self):
        install_script = REPO / "tools/boot-switch/linux/install"
        subprocess.run(["sh", "-n", str(install_script)], check=True)

        destdir = self.work / "install-destdir"
        retired_files = (
            destdir / "usr/lib/erhai/switch/ubuntu-set.d/50-erhai-macos",
            destdir / "usr/share/applications/org.erhai.macos.restart.desktop",
            destdir / "usr/share/polkit-1/actions/org.erhai.macos.restart.policy",
            destdir / "usr/libexec/erhai-macos/restart",
            destdir / "usr/libexec/erhai-macos/reboot-macos",
            destdir / "usr/lib/erhai/coexist/compose-coexist",
            destdir / "usr/lib/erhai/coexist/avbtool.py",
        )
        for path in retired_files:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("legacy\n", encoding="utf-8")

        env = dict(os.environ, DESTDIR=str(destdir), BOOT_SWITCH_BIN=str(self.bin))
        subprocess.run(["sh", str(install_script)], env=env, check=True)

        for path in retired_files:
            self.assertFalse(path.exists(), f"retired file remained: {path}")
        self.assertFalse((destdir / "usr/libexec/erhai-macos").exists())
        self.assertFalse((destdir / "usr/lib/erhai/coexist").exists())

        installed_files = (
            destdir / "usr/bin/boot-switch",
            destdir / "usr/share/applications/org.erhai.boot.macos.desktop",
            destdir / "usr/share/applications/org.erhai.boot.android.desktop",
            destdir / "usr/share/polkit-1/actions/org.erhai.boot.switch.policy",
            destdir / "usr/lib/erhai/boot-switch/config.py",
            destdir / "usr/lib/erhai/boot-switch/stage-uefi-linux",
            destdir / "usr/lib/erhai/boot-switch/sync-desktop-links",
        )
        for path in installed_files:
            self.assertTrue(path.is_file(), f"missing installed file: {path}")
        self.assertEqual(
            os.readlink(destdir / "usr/lib/erhai/switch/ubuntu-set.d/50-erhai-uefi"),
            "/usr/lib/erhai/boot-switch/stage-uefi-linux",
        )

        subprocess.run(["sh", str(install_script), "--uninstall"], env=env, check=True)
        for path in installed_files:
            self.assertFalse(path.exists(), f"file remained after uninstall: {path}")
        self.assertFalse((destdir / "usr/lib/erhai/switch/ubuntu-set.d/50-erhai-uefi").is_symlink())

    def test_linux_install_requires_dpkg_divert_for_dpkg_destdir(self):
        install_script = REPO / "tools/boot-switch/linux/install"
        destdir = self.work / "install-missing-divert-destdir"
        (destdir / "var/lib/dpkg").mkdir(parents=True)
        legacy = destdir / "usr/share/applications/erhai-switch-to-android.desktop"
        content = "[Desktop Entry]\nName=Switch to Android\n"
        legacy.parent.mkdir(parents=True)
        legacy.write_text(content, encoding="utf-8")

        no_divert_bin = self.work / "no-divert-bin"
        no_divert_bin.mkdir()
        for tool in ("dirname", "mkdir", "install", "ln", "rm", "python3", "readlink", "cp", "mv", "sync"):
            found = shutil.which(tool)
            if found:
                (no_divert_bin / tool).symlink_to(found)
        sh_path = shutil.which("sh")
        env = dict(os.environ, DESTDIR=str(destdir), BOOT_SWITCH_BIN=str(self.bin), PATH=str(no_divert_bin))

        for extra_args in ((), ("--uninstall",)):
            res = subprocess.run([sh_path, str(install_script), *extra_args], env=env, text=True, capture_output=True)
            self.assertNotEqual(res.returncode, 0, f"expected failure without dpkg-divert for {extra_args or 'install'}")
            self.assertIn("dpkg-divert", res.stderr)
            self.assertEqual(legacy.read_text(encoding="utf-8"), content)
            self.assertFalse((destdir / "usr/bin/boot-switch").exists(), "install mutated DESTDIR before preflight failed")

    def test_linux_install_diverts_legacy_android_desktop_in_destdir(self):
        if shutil.which("dpkg-divert") is None:
            self.skipTest("dpkg-divert not available on host")
        install_script = REPO / "tools/boot-switch/linux/install"
        destdir = self.work / "install-divert-destdir"
        (destdir / "var/lib/dpkg").mkdir(parents=True)
        legacy = destdir / "usr/share/applications/erhai-switch-to-android.desktop"
        diverted = destdir / "usr/share/applications/erhai-switch-to-android.desktop.distrib"
        diversions_file = destdir / "var/lib/dpkg/diversions"
        content = "[Desktop Entry]\nName=Switch to Android\n"
        expected_stanza = [
            "/usr/share/applications/erhai-switch-to-android.desktop",
            "/usr/share/applications/erhai-switch-to-android.desktop.distrib",
            "erhai-boot-switch",
        ]
        legacy.parent.mkdir(parents=True)
        legacy.write_text(content, encoding="utf-8")

        env = dict(os.environ, DESTDIR=str(destdir), BOOT_SWITCH_BIN=str(self.bin))
        subprocess.run(["sh", str(install_script)], env=env, check=True)
        self.assertFalse(legacy.exists(), "legacy Android desktop entry was not diverted")
        self.assertEqual(diverted.read_text(encoding="utf-8"), content)
        self.assertEqual(diversions_file.read_text(encoding="utf-8").splitlines(), expected_stanza)

        # Re-running install must be idempotent without duplicating the diversion stanza.
        subprocess.run(["sh", str(install_script)], env=env, check=True)
        self.assertFalse(legacy.exists())
        self.assertEqual(diverted.read_text(encoding="utf-8"), content)
        self.assertEqual(diversions_file.read_text(encoding="utf-8").splitlines(), expected_stanza)

        # --uninstall restores the original file and removes the diversion.
        subprocess.run(["sh", str(install_script), "--uninstall"], env=env, check=True)
        self.assertEqual(legacy.read_text(encoding="utf-8"), content)
        self.assertFalse(diverted.exists(), "diverted .distrib file remained after uninstall")
        self.assertEqual(diversions_file.read_text(encoding="utf-8").splitlines(), [])


if __name__ == "__main__":
    unittest.main()
