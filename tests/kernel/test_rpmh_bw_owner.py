# SPDX-License-Identifier: APSL-2.0
"""Compile the patched piano_pm.c DRV2 section with host MMIO and IRQ primitives."""
from pathlib import Path
import os
import subprocess
import sys

arm64, out = map(Path, sys.argv[1:3])
media = ["-DPIANO_RPMH_MM_VOTES", "-I", sys.argv[3]] if len(sys.argv) == 4 else []
source = (arm64 / "piano_pm.c").read_text()
owner = source[source.index("#define PIANO_RPMH_LOCK_TAG"):source.index("static struct piano_rpmh_suspend_snap")]
# The host supplies loads/stores. The following display readers are used only by
# the hardware diagnostics outside this compilation unit.
start = owner.index("static inline uint32_t\npiano_rsc_rd32(")
end = owner.index("static inline uint32_t\npiano_tcs_off(", start)
(out / "rpmh_owner.inc").write_text(owner[:start] + owner[end:])
binary = out / "test-rpmh-bw-owner"
subprocess.run([
    os.environ.get("CC", "cc"), "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
    *media, "-I", str(arm64), "-I", str(arm64.parent), "-I", str(out),
    str(Path(__file__).with_suffix(".c")), "-o", str(binary)
], check=True)
if media:
    subprocess.run([str(binary.resolve()), "camera-mm1-release"], check=True)
    sys.exit(0)
subprocess.run([str(binary.resolve())], check=True)
subprocess.run([str(binary.resolve()), "first-adoption"], check=True)
subprocess.run([str(binary.resolve()), "late-arc"], check=True)
subprocess.run([str(binary.resolve()), "adsp-capacity"], check=True)
