#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build boot-switch from boards/<board>/board.toml (--host for local host/Linux, default for container cross-build)."""
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tomllib

ROOT = Path(__file__).resolve().parent
REPO = ROOT.parents[1]


def board_defines(board_path: Path) -> list[str]:
    cfg = tomllib.loads(board_path.read_text(encoding="utf-8"))
    stage0 = cfg.get("boot", {}).get("stage0", {})
    ppid = stage0.get("sdam_ppid")
    off = stage0.get("sdam_offset")
    esp = cfg.get("boot", {}).get("menu", {}).get("esp_label") or (
        runpy.run_path(str(REPO / "tools/installer/layout.py"))["ESP_NAME"]
    )
    return [
        f"-DBOOT_SWITCH_SDAM_PPID={ppid:#x}U",
        f"-DBOOT_SWITCH_SDAM_OFFSET={off:#x}U",
        f"-DBOOT_SWITCH_DEFAULT_ESP={json.dumps(esp)}",
    ]


def main() -> int:
    if len(sys.argv) >= 3 and sys.argv[1] == "--host":
        out_bin = Path(sys.argv[2]).resolve()
        board = Path(sys.argv[3]).resolve() if len(sys.argv) >= 4 else (REPO / "boards/erhai/board.toml")
        extra = sys.argv[4:]
        out_bin.parent.mkdir(parents=True, exist_ok=True)
        cc = os.environ.get("CC", "cc")
        subprocess.run([cc, "-std=c11", "-D_GNU_SOURCE", "-O2", "-Wall", "-Wextra", "-Werror",
                        *board_defines(board), *extra, ROOT / "boot-switch.c", "-o", out_bin], check=True)
        return 0

    if len(sys.argv) < 2 or len(sys.argv) > 3:
        sys.exit("usage: build.py [--host OUT_BIN [BOARD_TOML] [CFLAGS...]] | OUTPUT_DIR [BOARD_TOML]")
    out = Path(sys.argv[1]).resolve()
    board = Path(sys.argv[2]).resolve() if len(sys.argv) == 3 else (REPO / "boards/erhai/board.toml")
    defs = board_defines(board)
    out.mkdir(parents=True, exist_ok=True)

    sdk = os.environ.get("MACOS_SDK") or os.environ["SDK"]
    cc = os.environ.get("CC", "/usr/lib/llvm-21/bin/clang")
    ld = os.environ.get("LD") or (str(REPO / "tools/build-support/darwin-ld")
                                  if Path("/link-service/ld.sock").exists() else "/usr/lib/llvm-21/bin/ld64.lld")
    signer = os.environ["SIGNER"]

    macos_obj = out / "boot-switch-macos.o"
    macos_bin = out / "boot-switch-macos"
    install_bin = out / "install/usr/local/bin/boot-switch"
    install_bin.parent.mkdir(parents=True, exist_ok=True)

    subprocess.run([cc, "-target", "arm64e-apple-macos14.0", "-isysroot", sdk, "-std=c11", "-D_DARWIN_C_SOURCE",
                    "-O2", "-Wall", "-Wextra", "-Werror", *defs, "-c", ROOT / "boot-switch.c", "-o", macos_obj], check=True)
    subprocess.run([ld, "-arch", "arm64e", "-platform_version", "macos", "14.0", "26.1", "-syslibroot", sdk,
                    "-o", macos_bin, macos_obj, "-framework", "IOKit", "-framework", "CoreFoundation", "-lSystem"], check=True)
    subprocess.run([signer, "sign", "--config-file", "/dev/null", "--binary-identifier", "org.erhai.boot-switch", macos_bin], check=True)
    shutil.copyfile(macos_bin, install_bin)
    install_bin.chmod(0o755)

    if Path("/usr/aarch64-linux-gnu/include/bits/wordsize.h").is_file():
        subprocess.run([cc, "--target=aarch64-linux-gnu", "--gcc-toolchain=/usr", "-std=c11", "-D_GNU_SOURCE",
                        "-O2", "-Wall", "-Wextra", "-Werror", *defs, ROOT / "boot-switch.c",
                        "-o", out / "boot-switch-linux"], check=True)

    trust = runpy.run_path(str(REPO / "userland/camera/trust.py"))
    (out / "cdhash.txt").write_text(trust["cdhash"](macos_bin).hex() + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
