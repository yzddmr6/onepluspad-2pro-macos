#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-build and sign usr/local/bin/{erhai-npu-smoke,erhai-npu-bench,erhai-npu-llm,erhai-npu-n3-verify,erhai-npud,erhai-npu-ctl} for macOS arm64e."""
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent


def build_tool(work: Path, out_dir: Path, name: str, ident: str, srcs: tuple[str, ...],
               sdk: str, cc: str, ld: str, signer: str,
               extra_frameworks: tuple[str, ...] = (),
               extra_libs: tuple[str, ...] = ()) -> None:
    binary = out_dir / name
    objs = []
    for src in srcs:
        obj = work / f'{name}-{Path(src).stem}.o'
        subprocess.run([
            cc, '-target', 'arm64e-apple-macos14.0', '-isysroot', sdk,
            '-std=c11', '-D_DARWIN_C_SOURCE', '-Wall', '-Wextra', '-Werror', '-O2',
            '-I', HERE, '-c', HERE / src, '-o', obj,
        ], check=True)
        objs.append(obj)

    fw_args = ['-framework', 'CoreFoundation', '-framework', 'IOKit']
    for fw in extra_frameworks:
        fw_args.extend(['-framework', fw])

    subprocess.run([
        ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
        '-syslibroot', sdk, '-o', binary, *objs,
        *fw_args, *extra_libs, '-lSystem',
    ], check=True)
    subprocess.run([
        signer, 'sign', '--config-file', '/dev/null',
        '--binary-identifier', ident, binary,
    ], check=True)
    binary.chmod(0o755)


def main():
    work = Path(sys.argv[1])
    sdk = os.environ['SDK']
    cc = os.environ['CC']
    ld = os.environ['LD']
    signer = os.environ['SIGNER']

    out_dir = work / 'install/usr/local/bin'
    out_dir.mkdir(parents=True, exist_ok=True)

    build_tool(work, out_dir, 'erhai-npu-smoke', 'org.erhai.npu-smoke',
               ('libcdsprpc.c', 'erhai-npu-smoke.c'), sdk, cc, ld, signer)
    build_tool(work, out_dir, 'erhai-npu-bench', 'org.erhai.npu-bench',
               ('libcdsprpc.c', 'erhai-npu-bench.c'), sdk, cc, ld, signer)
    build_tool(work, out_dir, 'erhai-npu-llm', 'org.erhai.npu-llm',
               ('libcdsprpc.c', 'erhai-npu-llm.c'), sdk, cc, ld, signer)
    build_tool(work, out_dir, 'erhai-npu-n3-verify', 'org.erhai.npu-n3-verify',
               ('libcdsprpc.c', 'erhai-npu-n3-verify.c'), sdk, cc, ld, signer)
    build_tool(work, out_dir, 'erhai-npud', 'org.erhai.npud',
               ('libcdsprpc.c', 'erhai_mil_graph.c', 'erhai-npud.c'), sdk, cc, ld, signer,
               extra_frameworks=('IOSurface',))
    build_tool(work, out_dir, 'erhai-npu-ctl', 'org.erhai.npu-ctl',
               ('erhai-npu-ctl.c',), sdk, cc, ld, signer,
               extra_frameworks=('IOSurface',))
    build_tool(work, out_dir, 'erhai-npu-mil-bench', 'org.erhai.npu-mil-bench',
               ('erhai_mil_graph.c', 'erhai-npu-mil-bench.c'), sdk, cc, ld, signer,
               extra_frameworks=('IOSurface',))
    build_tool(work, out_dir, 'erhai-npu-hmx-probe', 'org.erhai.npu-hmx-probe',
               ('libcdsprpc.c', 'erhai-npu-hmx-probe.c'), sdk, cc, ld, signer)
    build_tool(work, out_dir, 'erhai-npu-ane-verify', 'org.erhai.npu-ane-verify',
               ('erhai_mil_graph.c', 'erhai-npu-ane-verify.c'), sdk, cc, ld, signer,
               extra_frameworks=('IOSurface',), extra_libs=('-lobjc',))
    build_tool(work, out_dir, 'erhai-npu-foundation-verify', 'org.erhai.npu-foundation-verify',
               ('libcdsprpc.c', 'erhai_mil_graph.c', 'erhai-npu-foundation-verify.c'), sdk, cc, ld, signer,
               extra_frameworks=('IOSurface',), extra_libs=('-lobjc',))


if __name__ == '__main__':
    main()
