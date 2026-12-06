#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check, before `tools/build bundle` starts, everything the build would otherwise discover one step at a
time: host programs and libraries, Docker and the privileges of the linker container, KVM, disk space and
the Apple inputs that only the user can download. Every problem is listed at once."""
import ctypes
import ctypes.util
import hashlib
import io
import os
from pathlib import Path
import platform
import runpy
import shutil
import subprocess
import sys
import tarfile
import tomllib

REPO = Path(__file__).resolve().parents[2]
GIB = 1 << 30
# A complete layout output measured 71 GiB; a rebuilt bundle on a finished output about 23 GiB.
FRESH_OUTPUT_GIB = 75
BUNDLE_OUTPUT_GIB = 25
# The two build images (kit, Apple linker) take about 4 GB, plus their build layers.
DOCKER_GIB = 10

# (program, Debian/Ubuntu package, what calls it on the host)
PROGRAMS = [
    ('git', 'git', 'pinned source checkouts'),
    ('patch', 'patch', 'source patch series'),
    ('dpkg-deb', 'dpkg', 'pinned Ubuntu packages'),
    ('tar', 'tar', 'source archives and the APFS helper VM'),
    ('cpio', 'cpio', 'Apple linker extraction and the APFS helper VM'),
    ('make', 'make', 'APFS tools and module'),
    ('cc', 'gcc', 'APFS tools (mkapfs, apfsck)'),
    # The pinned guest kernel headers (pins/image-tools.lock.toml) set CC = gcc-13 for the APFS module.
    ('gcc-13', 'gcc-13', 'APFS module for the pinned helper kernel'),
    ('file', 'file', 'APFS helper VM'),
    ('qemu-system-x86_64', 'qemu-system-x86', 'APFS helper VM'),
    ('mformat', 'mtools', 'install bundle ESP image'),
    ('mmd', 'mtools', 'install bundle ESP image'),
    ('mcopy', 'mtools', 'install bundle ESP image'),
]
# Capability bits in /proc/self/status CapEff.
CAP_SYS_PTRACE = 19
CAP_SYS_ADMIN = 21


DARWIN_PROGRAMS = [
    ('git', 'Xcode Command Line Tools', 'pinned source checkouts'),
    ('patch', 'Xcode Command Line Tools', 'source patch series'),
    ('tar', 'macOS system', 'source archives and APFS volume staging'),
    ('cpio', 'macOS system', 'Apple SDK extraction'),
    ('cc', 'Xcode Command Line Tools', 'native Mach-O trust-gate scanner'),
    ('hdiutil', 'macOS system', 'raw APFS image attachment'),
    ('newfs_apfs', 'macOS system', 'APFS volume formatting'),
    ('mount_apfs', 'macOS system', 'native APFS volume mounting'),
    ('fsck_apfs', 'macOS system', 'APFS volume verification'),
    ('diskutil', 'macOS system', 'APFS volume UUID verification'),
]
DOCKER_MIN_MEM_GIB = 14


def library(name):
    try:
        ctypes.CDLL(ctypes.util.find_library(name) or f'lib{name}.so.1')
        return True
    except OSError:
        return False


def free_gib(path):
    path = Path(path)
    while not path.exists():
        path = path.parent
    stat = os.statvfs(path)
    return stat.f_bavail * stat.f_frsize / GIB, path


def static_busybox():
    busybox = shutil.which('busybox')
    if busybox and shutil.which('file') and 'statically linked' in subprocess.run(['file', '-L', busybox], capture_output=True,
                                                          text=True).stdout:
        return busybox
    return None


def linker_container(busybox):
    """Start a container with the Apple linker container's privileges (tools/build-support/darling.py) and
    read back what it got. The image holds only the host's static busybox, so no registry is needed."""
    tag = 'erhai-build-preflight:busybox'
    archive = io.BytesIO()
    with tarfile.open(fileobj=archive, mode='w') as tar:
        tar.add(busybox, arcname='busybox')
    imported = subprocess.run(['docker', 'import', '-', tag], input=archive.getvalue(), capture_output=True)
    if imported.returncode:
        return f'docker import failed: {imported.stderr.decode(errors="replace").strip()}'
    script = ('/busybox grep -E "^(CapEff|Seccomp):" /proc/self/status && /busybox mkdir -p /mnt && '
              '/busybox mount -t tmpfs none /mnt && echo mount-ok')
    try:
        result = subprocess.run([
            'docker', 'run', '--rm', '--network', 'none', '--memory', '4g', '--memory-swap', '6g', '--cpus', '3',
            '--cap-add', 'SYS_ADMIN', '--cap-add', 'SYS_PTRACE', '--security-opt', 'seccomp=unconfined',
            '--security-opt', 'apparmor=unconfined', '--ulimit', 'nofile=524288:524288',
            '--tmpfs', f'/home/builder:rw,uid={os.getuid()},size=768m', tag, '/busybox', 'sh', '-c', script],
            capture_output=True, text=True)
    finally:
        subprocess.run(['docker', 'image', 'rm', '-f', tag], capture_output=True)
    if result.returncode and 'CapEff' not in result.stdout:
        return f'the container did not start: {(result.stderr or result.stdout).strip()}'
    status = dict(line.split(':', 1) for line in result.stdout.splitlines() if ':' in line)
    caps = int(status.get('CapEff', '0').strip(), 16)
    missing = [name for name, bit in (('SYS_ADMIN', CAP_SYS_ADMIN), ('SYS_PTRACE', CAP_SYS_PTRACE))
               if not caps >> bit & 1]
    if missing:
        return 'the container lacks ' + ', '.join(missing)
    if status.get('Seccomp', '').strip() != '0':
        return 'seccomp=unconfined did not take effect'
    if 'mount-ok' not in result.stdout:
        return f'a mount inside the container failed: {result.stderr.strip()}'
    return None


def apple_members(output, inputs, pin):
    """The pinned Apple members this build still has to download, and whether any needs AEA decryption."""
    lock = tomllib.loads((REPO / 'pins/apple.lock.toml').read_text())
    components = runpy.run_path(str(REPO / 'tools/build-support/volumes.py'))['COMPONENTS']
    version = pin['desktop_collection']['build']
    wanted = []
    for reference in (pin['display_reference'], pin['desktop_collection']):
        wanted.append((reference['build'], reference['member'], output / 'driver-inputs/apple', False))
    for member in lock['member']:
        if member['source'] == version and member['component'] in components:
            wanted.append((version, member.get('plain', member['file']), output / 'desktop/volumes/apple',
                           'plain' in member))
    return [(name, aea) for build, name, cache, aea in wanted
            if not (inputs / 'apple' / build / name).is_file() and not (cache / build / name).is_file()]


def check(output, inputs, memory_map, serial, pin, digest):
    problems = []
    macos = sys.platform == 'darwin'
    if not macos and platform.machine() != 'x86_64':
        problems.append(f'host: x86_64 Linux or macOS is required; this is {sys.platform} {platform.machine()}')
    if sys.version_info < (3, 12):
        problems.append(f'host: Python 3.12 or newer is required; this is {platform.python_version()}')
    absent = {}
    for name, package, use in (DARWIN_PROGRAMS if macos else PROGRAMS):
        if not shutil.which(name):
            absent.setdefault((package, use), []).append(name)
    for (package, use), names in absent.items():
        source_hint = package if macos else f'Debian/Ubuntu package {package}'
        problems.append(f'host: {", ".join(names)} not found ({use}; {source_hint})')
    busybox = None
    if macos:
        darling_macos = runpy.run_path(str(REPO / 'tools/build-support/darling_macos.py'))
        if darling_macos['find_ld_classic']() is None:
            problems.append('host: Apple ld-classic not found (links Turnip and Metal userland; '
                            'install Xcode Command Line Tools with xcode-select --install)')
        if os.geteuid() != 0 and not shutil.which('sudo'):
            problems.append('host: sudo not found (needed to preserve root:wheel ownership when staging APFS volumes)')
    else:
        if shutil.which('tar') and 'GNU tar' not in subprocess.run(['tar', '--version'], capture_output=True,
                                                                   text=True).stdout:
            problems.append('host: tar is not GNU tar (the APFS helper VM copies it to keep owners and hard links)')
        busybox = static_busybox()
        if not busybox:
            problems.append('host: a statically linked busybox is needed (APFS helper VM; Debian/Ubuntu package '
                            'busybox-static)')
        if not library('elf'):
            problems.append('host: libelf.so.1 not found (objtool of the pinned helper kernel headers; '
                            'Debian/Ubuntu package libelf1t64 or libelf1)')
        if not os.access('/dev/kvm', os.R_OK | os.W_OK):
            problems.append('host: /dev/kvm is missing or not readable and writable by this user (APFS helper VM; '
                            'enable virtualization and add the user to the kvm group)')
        if (os.cpu_count() or 0) < 8:
            problems.append(f'host: the RAM installer and bundle containers request 8 CPUs '
                            f'(docker run --cpus 8) and Docker refuses more than this host has ({os.cpu_count()})')
    if not memory_map.is_file():
        if not serial:
            problems.append(f'input: no memory map at {memory_map}: put the tablet in bootloader fastboot and '
                            'add --serial SERIAL, or read it from Ubuntu on the tablet (docs/BUILD.md)')
        elif not shutil.which('fastboot'):
            pkg = 'brew install android-platform-tools' if macos else 'Debian/Ubuntu package fastboot'
            problems.append(f'host: fastboot not found (reads the memory map from the tablet; {pkg})')

    downloads = apple_members(output, inputs, pin)
    if downloads:
        try:
            import cryptography  # noqa: F401  tools/fetch-inputs.py imports it before any Apple download
        except ImportError:
            pkg = 'pip install cryptography' if macos else 'Debian/Ubuntu package python3-cryptography'
            problems.append(f'host: Python package cryptography not found (downloads {len(downloads)} Apple '
                            f'members such as {downloads[0][0]}; {pkg})')
        encrypted = [name for name, aea in downloads if aea]
        has_lzfse = library('lzfse') or (macos and library('compression'))
        if encrypted and not has_lzfse:
            problems.append('host: liblzfse not found (decrypts ' + ', '.join(encrypted) +
                            '; Debian/Ubuntu package liblzfse1)')

    sdk_tool = f'tools/apple-sdk --inputs {inputs} XCODE.xip'
    kernel_built = (output / 'builder/out/k27/kernel.macho').is_file()
    for key, xcode in (('mac_sdk', '26.1'), *([] if kernel_built else [('sdk', '26.5')])):
        entry = pin[key]
        settings = inputs / entry['directory'] / 'SDKSettings.json'
        if not settings.is_file():
            problems.append(f'input: {entry["directory"]} missing from {inputs}: download Xcode {xcode} '
                            f'({entry["url"]}, Apple Developer sign-in) and run {sdk_tool}')
        elif digest(settings) != entry['settings_sha256']:
            problems.append(f'input: {settings} is not the one of Xcode {xcode} (SHA-256 differs from '
                            'pins/kernel-build.lock.toml); move it away and run ' + sdk_tool)
    if not kernel_built:
        kdk = pin['kdk']
        path = inputs / kdk['filename']
        if not path.is_file():
            problems.append(f'input: {kdk["filename"]} missing from {inputs}: download {kdk["url"]} '
                            '(Apple Developer sign-in) and put the .dmg there unchanged')
        elif digest(path) != kdk['sha256']:
            problems.append(f'input: {path} differs from the pinned SHA-256 {kdk["sha256"]}; download it again')

    docker = shutil.which('docker')
    recipe = hashlib.sha256((REPO / 'tools/build-support/Dockerfile').read_bytes()).hexdigest()[:16]
    if not pin['container']['image'].endswith(':' + recipe):
        problems.append(f'project: pins/kernel-build.lock.toml [container] image must end in :{recipe}, '
                        'the start of the SHA-256 of tools/build-support/Dockerfile')
    if not docker:
        problems.append('host: docker not found (every compiler runs in a pinned local container)')
    else:
        info = subprocess.run(['docker', 'info', '--format', '{{.DockerRootDir}}\n{{.NCPU}}\n{{.MemTotal}}'],
                              capture_output=True, text=True)
        if info.returncode:
            reason = (info.stderr.strip().splitlines() or ['no answer'])[-1]
            hint = 'start Docker Desktop or OrbStack' if macos else 'start it, or add the user to the docker group and log in again'
            problems.append(f'host: the Docker daemon is not usable by this user: {reason} ({hint})')
        else:
            lines = info.stdout.strip().splitlines()
            root = Path(lines[0]) if lines else Path('/')
            vm_cpus = int(lines[1]) if len(lines) > 1 and lines[1].isdigit() else 0
            vm_mem = int(lines[2]) if len(lines) > 2 and lines[2].isdigit() else 0
            if macos:
                if vm_cpus and vm_cpus < 8:
                    problems.append(f'host: Docker VM has {vm_cpus} CPUs; raise it to at least 8 CPUs in Docker Desktop / OrbStack settings')
                if vm_mem and vm_mem < DOCKER_MIN_MEM_GIB * GIB:
                    problems.append(f'host: Docker VM has {vm_mem / GIB:.1f} GiB RAM; raise it to at least {DOCKER_MIN_MEM_GIB} GiB in Docker Desktop / OrbStack settings')
            images = subprocess.run(['docker', 'image', 'inspect', pin['container']['image']],
                                    capture_output=True).returncode == 0
            if not images and root.is_dir():
                space, where = free_gib(root)
                if space < DOCKER_GIB:
                    problems.append(f'disk: {where} (Docker) has {space:.0f} GiB free; the build images need '
                                    f'about {DOCKER_GIB} GiB')
            if not macos and busybox:
                failure = linker_container(busybox)
                if failure:
                    problems.append('host: Docker cannot run the Apple linker container with SYS_ADMIN, '
                                    f'SYS_PTRACE and seccomp=unconfined: {failure} (rootless Docker and Podman '
                                    'may refuse these; use the system Docker daemon)')

    needed = BUNDLE_OUTPUT_GIB if (output / 'desktop/volumes/root.img').is_file() else FRESH_OUTPUT_GIB
    space, where = free_gib(output)
    if space < needed:
        problems.append(f'disk: {where} has {space:.0f} GiB free; this build needs about {needed} GiB')
    return problems
