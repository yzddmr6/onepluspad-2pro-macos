#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the host tools, SDK overlay, platform archives and native kernel."""
import hashlib
import json
import lzma
import os
from pathlib import Path
import runpy
import shutil
import struct
import sys
import subprocess
import tomllib

PROJECT = Path('/project')
WORK = Path.cwd()
FILES = Path('/build/downloads')
X = WORK / 'out/x12377'
LINUX = WORK / 'toolchains/linux'
PIN = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
ENV = runpy.run_path(str(WORK / 'scripts/setup-env.py'))
LOCK = ENV['LOCK']
JOBS = os.environ['JOBS']


def run(*args, **kwargs):
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def install_runtime():
    apple = PIN['cltools']
    package = json.loads((WORK / 'compat/xnu-linux/linux/appleclang-sources.json').read_text())['apple']
    target = LINUX / 'appleclang/apple-tools'
    target.mkdir(parents=True)
    with (FILES / apple['filename']).open('rb') as stream:
        stream.seek(package['payload_offset'])
        if stream.read(4) != b'pbzx':
            raise ValueError('Unexpected CLTools payload')
        flags, = struct.unpack('>Q', stream.read(8))
        with subprocess.Popen(['cpio', '-id', '--quiet', apple['runtime'], './' + apple['runtime']],
                              cwd=target, stdin=subprocess.PIPE) as unpack:
            while flags & 0x1000000:
                flags, length = struct.unpack('>QQ', stream.read(16))
                data = stream.read(length)
                unpack.stdin.write(lzma.decompress(data) if data.startswith(b'\xfd7zXZ\x00') else data)
            unpack.stdin.close()
            if unpack.wait():
                raise RuntimeError('CLTools extraction failed')
    with (target / apple['runtime']).open('rb') as stream:
        if hashlib.file_digest(stream, 'sha256').hexdigest() != apple['runtime_sha256']:
            raise ValueError('Unexpected CLTools kernel runtime')


def build_tools():
    cctools = LINUX / 'cctools-work/cctools'
    if ((LINUX / 'bin26/linux-toolchain.json').is_file()
            and (LINUX / 'appleclang/apple-tools' / PIN['cltools']['runtime']).is_file()
            and (cctools / 'include/foreign/libc.h').is_file()
            and (cctools / 'libmacho/.libs/libmacho.a').is_file()
            and (cctools / 'libstuff/.libs/libstuff.a').is_file()):
        return
    sdk = WORK / LOCK['toolchain']['sdk']
    LINUX.mkdir(parents=True, exist_ok=True)
    # setup-linux.py installs the openstep_parser wheel it finds here after checking its SHA-256.
    wheel = PROJECT / 'tools/build-support/openstep_parser-2.0.3-py3-none-any.whl'
    shutil.copyfile(wheel, LINUX / wheel.name)
    tool_env = dict(os.environ, PATH='/usr/lib/ccache:' + os.environ.get('PATH', ''))
    run('python3', WORK / 'compat/xnu-linux/scripts/setup-linux.py', 'build',
        '--sources', WORK / 'toolchains/linux-sources', '--output', LINUX, '--sdk', sdk,
        '--llvm-bin', '/usr/lib/llvm-21/bin', '--jobs', JOBS, env=tool_env)
    config = json.loads((LINUX / 'bin/linux-toolchain.json').read_text())
    config.update(LOCK['toolchain']['bin26'])
    bin26 = LINUX / 'bin26'
    bin26.mkdir()
    for name in ('xcrun', 'target-clang', 'target-clang++', 'target-iig', 'plutil', 'ditto'):
        (bin26 / name).symlink_to(WORK / 'compat/xnu-linux/linux/darwin-tool.py')
    (bin26 / 'linux-toolchain.json').write_text(json.dumps(config))
    install_runtime()


def build_headers():
    ENV['gunyah_mk']()
    ENV['fakeroot'](X / 'fakeroot', int(JOBS))
    if (X / 'kdk').is_dir() and any((X / 'kdk').rglob('*.h')):
        return
    tmp = X / 'build/tmp'
    tmp.mkdir(exist_ok=True)
    run('python3', PROJECT / 'tools/build-support/kdk-headers.py', '--dmg', FILES / PIN['kdk']['filename'],
        X / 'kdk', env=dict(os.environ, TMPDIR=str(tmp)))


def compile_platform_object(name, source, obj_name='native-obj'):
    """Compile a single platform driver object using the kernel's C++ recipe through ccache."""
    tree = X / 'build/xnu' / obj_name / 'DEVELOPMENT_ARM64_BCM2837'
    record = json.JSONDecoder().raw_decode((tree / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text())[0]
    source = Path(source).resolve()
    out = X / 'native-kexts' / name
    out.mkdir(parents=True, exist_ok=True)
    destination = out / (source.stem + '.o')
    command, arguments, index = ['/usr/bin/ccache'], record['arguments'], 0
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(destination)]
            index += 1
        elif value in ('-MF', '-MJ', '-MT', '-MQ'):
            index += 1
        elif value == '-Xclang' and arguments[index + 1].startswith('-W'):
            index += 1
        elif value not in ('-MD', '-MMD', '-MP', '-g') and not value.startswith('-W'):
            command.append(value)
        index += 1
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator',
                '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier', '-Wno-missing-designated-field-initializers']
    env = dict(os.environ, CCC_OVERRIDE_OPTIONS='+-Wno-error=missing-designated-field-initializers')
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True, env=env)
    if result.returncode:
        sys.exit(result.stdout + result.stderr)
    (out / 'objects.json').write_text(json.dumps([str(destination)], indent=1) + '\n')
    print(f'{name}: 1 object(s) in {out}')


def build_kernel(incremental=False):
    output = WORK / 'out/k27'
    obj = X / 'build/xnu/native-obj'
    if not incremental:
        shutil.copytree(WORK / 'k27/iig', obj, copy_function=shutil.copy)
    platform = X / 'un/build/platform-12377-arm64e'
    options = PROJECT / 'kernel/patches/xnu-12377.121.6/platform/armdt-options.patch'
    applied = subprocess.run(['patch', '--dry-run', '--reverse', '--force', '--batch', '--fuzz=0', '-p1', '-i', str(options)],
                             cwd=X / 'un', stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if applied.returncode:
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-i', options, cwd=X / 'un')
        for stale in (platform / 'ArmDTPlatform').rglob('*.a'):
            stale.unlink()
        for stale in (X / 'un').rglob('*.o'):
            if 'ArmDTPlatform' in str(stale):
                stale.unlink()
    archives = [platform / name / f'lib{name}.a' for name in ('ArmDTPlatform', 'ArmCpu')]
    # The native Mach-O segments fit the gaps in the mac17j collection.
    offsets = PIN['mac17j_segments']
    layout = ' '.join(f'-Wl,-segaddr,{name},{0xfffffff007004000 + offset:#x}' for name, offset in offsets.items())
    sleep_cfg = tomllib.loads((PROJECT / 'boards/erhai/board.toml').read_text())['sleep']
    sdam_off = sleep_cfg['sdam_poll_offset']
    if not (0x40 <= sdam_off <= 0x78):
        raise ValueError(f'sleep.sdam_poll_offset {sdam_off:#x} outside SDAM2 nvmem window 0x40..0x78')
    cflags = ('-DXNU_NATIVE_CS_HASH_CACHE=1 -DXNU_VM_GUEST=0 -DXNU_OWNER_UNION_SYSTEMOS=1 '
              '-DXNU_OWNER_DATA_MOUNT=1 -DXNU_NATIVE_RAM_BLOCK=1 -DXNU_OWNER_CACHE_MOUNT=1 '
              '-DXNU_OWNER_BOOT_MANIFEST=1 -DXNU_OWNER_CACHE_STARTUP=1 '
              f'-DPIANO_SLEEP_SDAM_OFFSET={sdam_off:#x} -ffile-prefix-map=/build/builder/=')
    firehose = X / 'fakeroot/usr/local/lib/kernel-arm64e'
    linker = f'-Wl,-no_fixup_chains -Wl,-threaded_starts_section -Wl,-oso_prefix,{WORK}/ -L{firehose} -lfirehose_kernel'
    identity = runpy.run_path(str(PROJECT / 'tools/project_identity.py'))
    xnu_version = tomllib.loads((PROJECT / 'pins/kernel.lock.toml').read_text())['xnu']['version']
    env = dict(os.environ, KERNEL_BUILDER='yzddmr6',
               KERNEL_BUILD_OBJROOT=f"onepluspad-2pro-macos-{identity['version']()}/{xnu_version}",
               XNU_ARCH='arm64e', XNU_OBJ='native', XNU_ARM_DT_PLATFORM='1',
               XNU_ARMCPU='1', XNU_TREE='../k27/xnu', KDK='kdk', XNU_SOURCE_CORECRYPTO14='0',
               CCC_OVERRIDE_OPTIONS='+-Wno-error=missing-designated-field-initializers',
               XNU_DEPLOYMENT_TARGET_FLAGS='-miphoneos-version-min=26.0 -DXNU_TARGET_OS_OSX',
               XNU_EXTRA_CFLAGS=cflags, XNU_LD_ARCHIVES=linker,
               XNU_KC_SEGADDRS=f'-Wl,-rename_section,__TEXT,__cstring,__TEXT_EXEC,__cstring {layout}')
    # VERSION is outside the XNU tree, so make cannot track this input itself.
    (obj / 'DEVELOPMENT_ARM64_BCM2837/version.c').unlink(missing_ok=True)
    command = ['bash', WORK / 'k27/x12377/build-kernel.sh']
    # The first link lacks these two archives. Its object recipes compile their sources.
    if not incremental:
        log = output / 'bootstrap.log'
        with log.open('w') as stream:
            result = subprocess.run(command, env=env, stdout=stream, stderr=subprocess.STDOUT)
        if result.returncode and not (obj / 'DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').is_file():
            raise RuntimeError(f'XNU bootstrap failed; see {log}')
    for name, script in [('ArmDTPlatform', 'rtc'), ('ArmCpu', 'cpu')]:
        (platform / name).mkdir(parents=True, exist_ok=True)
        recipe = (WORK / f'k27/build-platform-{script}.sh').read_text()
        recipe = recipe.replace('--obj k27-obj', '--obj native-obj')
        recipe = recipe.replace('python3 scripts/build-native-kext.py',
                                'python3 /project/tools/build-support/kernel.py --platform-compile')
        if name == 'ArmDTPlatform':
            # The power patch includes excludeList() as unchanged context.
            power = WORK / 'patches/drivers/ArmDTPlatform-power-hierarchy.patch'
            adjusted = WORK / 'k27/ArmDTPlatform-power-hierarchy.patch'
            adjusted.write_text(power.read_text().replace('  return "()";', '  return "(\'options\')";'))
            recipe = recipe.replace('patches/drivers/ArmDTPlatform-power-hierarchy.patch', str(adjusted))

        # Preserve the upstream script directory used to resolve its source tree.
        adapted = WORK / f'k27/build-native-{script}.sh'
        adapted.write_text(recipe)
        run('bash', adapted)
    env.update(XNU_LD_ARCHIVES=linker + ''.join(f' -Wl,-force_load,{a}' for a in archives),
               XNU_ARCHIVE_DEPS=' '.join(map(str, archives)))
    log = output / 'kernel.log'
    with log.open('w') as stream:
        run(*command, env=env, stdout=stream, stderr=subprocess.STDOUT)
    kernel = output / 'kernel.next.macho'
    shutil.copyfile(obj / 'DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf', kernel)
    kernel.replace(output / 'kernel.macho')


if __name__ == '__main__':
    if len(sys.argv) >= 4 and sys.argv[1] == '--platform-compile':
        obj_name = sys.argv[5] if len(sys.argv) >= 6 and sys.argv[4] == '--obj' else 'native-obj'
        compile_platform_object(sys.argv[2], sys.argv[3], obj_name)
    else:
        incremental = sys.argv[1:] == ['--incremental']
        if not incremental:
            build_tools()
            build_headers()
        build_kernel(incremental)
