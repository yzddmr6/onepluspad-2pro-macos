# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apply the pinned Mesa series and test the actual IR3 writer and Turnip loader."""
import argparse
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import tomllib

REPO = Path(__file__).resolve().parents[2]


def span(text, start, end):
    return text[text.index(start):text.index(end, text.index(start))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--no-sanitize', action='store_true')
    parser.add_argument('--a830-pack', type=Path, help='also check an offline A830 device export')
    parser.add_argument('--source-id', help='expected compiler identity of the device export')
    args = parser.parse_args()
    if args.a830_pack and not re.fullmatch('[0-9a-f]{64}', args.source_id or ''):
        parser.error('--a830-pack needs its independent --source-id')
    out = Path(os.environ['OUT']).resolve()
    mesa = out / 'mesa'
    mesa.mkdir()
    pin = tomllib.loads((REPO / 'pins/kernel-build.lock.toml').read_text())['mesa']['commit']
    with subprocess.Popen(['git', '-C', os.environ['MESA_SOURCE'], 'archive', pin], stdout=subprocess.PIPE) as src:
        subprocess.run(['tar', '-x', '-C', mesa], stdin=src.stdout, check=True)
        assert src.wait() == 0
    for patch in sorted((REPO / 'userland/turnip/patches').glob('*.patch')):
        subprocess.run(['patch', '--batch', '--forward', '--fuzz=0', '-p1', '-d', mesa, '-i', patch],
                       check=True)

    # Use the production function bodies with a minimal stand-in for Vulkan device state.
    vulkan = mesa / 'src/freedreno/vulkan'
    codec = (vulkan / 'tu_builtin_cache.cc').read_text()
    (out / 'builtin_codec.inc').write_text(
        codec[codec.index('static constexpr unsigned variant_count'):])
    device = (vulkan / 'tu_device.h').read_text()
    common = (vulkan / 'tu_common.h').read_text()
    (out / 'global_shader.inc').write_text(
        span(common, '#define MAX_RTS ', '\n') + '\n' +
        span(device, '#define TU_BLIT_SHADER_SIZE ', '\n') + '\n' +
        span(device, 'enum global_shader {', 'struct tu_memory_heap'))

    fixture = args.a830_pack.read_bytes() if args.a830_pack else b'\0'
    (out / 'test_pack.inc').write_text(
        ('#define TEST_A830_PACK\n' if args.a830_pack else '') +
        '#define TU_BUILTIN_SOURCE_ID "' + (args.source_id or '10' * 32) + '"\n' +
        'static const uint8_t tu_builtin_pack_bytes[] = {' + ','.join(map(str, fixture)) + '};\n')
    build = out / 'build'
    flags = '-ffunction-sections -fdata-sections -fno-sanitize-recover=all'
    subprocess.run(['meson', 'setup', '--wrap-mode=nodownload', build, mesa,
                    '-Dgallium-drivers=', '-Dvulkan-drivers=', '-Dtools=freedreno', '-Dplatforms=',
                    '-Dglx=disabled', '-Degl=disabled', '-Dgbm=disabled', '-Dopengl=false', '-Dllvm=disabled',
                    '-Dshader-cache=disabled', '-Dexpat=disabled', '-Dlibunwind=disabled', '-Dlmsensors=disabled',
                    '-Db_sanitize=' + ('none' if args.no_sanitize else 'address,undefined'), '-Db_lundef=false', f'-Dc_args={flags}', f'-Dcpp_args={flags}'],
                   check=True)
    compile_db = json.loads((build / 'compile_commands.json').read_text())
    writer = next(entry for entry in compile_db if entry['file'].endswith('/ir3_disk_cache.cpp'))
    ir3_objects = Path(writer['output']).parent
    # ir3_compiler.c's NIR lowering reads nir_intrinsic_infos; clang keeps that section under --gc-sections.
    intrinsics = next(entry for entry in compile_db if entry['file'].endswith('/nir_intrinsics.c'))['output']
    objects = [writer['output'], ir3_objects / 'ir3_compiler.c.o', ir3_objects / 'ir3_shader_bisect.c.o', intrinsics,
               'src/freedreno/common/libfreedreno_common.a.p/freedreno_dev_info.c.o',
               'src/util/libmesa_util.a', 'src/util/blake3/libblake3.a']
    subprocess.run(['ninja', '-C', build, '-j4', *objects, ir3_objects / 'ir3_nir.c.o'], check=True)
    command = shlex.split(writer['command'])
    # Keep Mesa's generated headers and defines, but apply strict warnings to the
    # test and extracted codec without promoting warnings from upstream headers.
    test_flags = [arg for arg in command[:command.index('-MD')] if not arg.startswith('-W')]
    test_flags = ['-isystem' + arg[2:] if arg.startswith('-I') else arg for arg in test_flags]
    test = out / 'test'
    pack = out / 'exported-pack'
    subprocess.run([*test_flags, '-UNDEBUG', '-Wall', '-Wextra', '-Werror', '-I', out, '-Wl,--gc-sections',
                    '-Wl,--wrap=realloc,--wrap=rzalloc_size,--wrap=ralloc_memdup',
                    REPO / 'tests/turnip/test_builtin_variant.cpp', *objects, '-o', test], cwd=build, check=True)
    subprocess.run([test, pack], check=True)
    print('Turnip builtin pack writer, loader, fallback and allocation tests passed')


if __name__ == '__main__':
    main()
