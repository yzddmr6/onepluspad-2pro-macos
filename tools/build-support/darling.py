#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the pinned Apple ld-classic for an isolated Linux cross-compiler."""
from contextlib import contextmanager
import hashlib
import json
import lzma
import os
from pathlib import Path
import runpy
import shlex
import shutil
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import tomllib

PROJECT = Path(__file__).resolve().parents[2]
PIN = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())


def linker_identity():
    if sys.platform != 'darwin':
        return json.dumps([PIN['cltools'], PIN['darling']], sort_keys=True).encode()
    bridge = PROJECT / 'tools/build-support/darling_macos.py'
    ld = runpy.run_path(str(bridge))['find_ld_classic']()
    if ld is None:
        raise RuntimeError('install Xcode Command Line Tools with ld-classic')
    state = hashlib.sha256(bridge.read_bytes())
    state.update(subprocess.check_output(['/usr/bin/xcrun', 'clang', '--version']))
    for path in (ld, *(ld.parents[1] / 'lib' / name for name in ('libtapi.dylib', 'libswiftDemangle.dylib'))):
        if path.is_file():
            with path.open('rb') as stream:
                state.update(hashlib.file_digest(stream, 'sha256').digest())
    return state.digest()


def linker_tools(output, inputs, stage_file):
    directory = output / 'graphics-tools'
    directory.mkdir(exist_ok=True)
    builder = output / 'turnip/builder'
    compat = builder / 'compat/xnu-linux'
    stage_file(PIN['cltools'], inputs, directory / PIN['cltools']['filename'])
    meta = json.loads((compat / 'linux/appleclang-sources.json').read_text())['apple']
    image = PIN['darling']['image']
    if subprocess.run(['docker', 'image', 'inspect', image], capture_output=True).returncode:
        stage_file(PIN['darling'], inputs, directory / PIN['darling']['filename'])
        subprocess.run([sys.executable, compat / 'scripts/setup-appleclang.py', 'image',
                        '--directory', directory, '--image', image], check=True)
    installed = directory / 'apple-tools'
    linker = installed / 'Library/Developer/CommandLineTools/usr/bin/ld-classic'
    stamp = installed / '.cltools.sha256'
    if not linker.is_file() or not stamp.is_file() or stamp.read_text() != PIN['cltools']['sha256']:
        shutil.rmtree(installed, ignore_errors=True)
        with tempfile.TemporaryDirectory(dir=directory) as temp:
            with (directory / meta['file']).open('rb') as package:
                package.seek(meta['payload_offset'])
                if package.read(4) != b'pbzx':
                    raise ValueError('Unexpected CLTools payload')
                flags, = struct.unpack('>Q', package.read(8))
                members = ['Library/Developer/CommandLineTools/usr/' + path for path in ('bin/ld-classic', 'lib/lib*.dylib')]
                names = members + ['./' + name for name in members]
                with subprocess.Popen(['cpio', '-id', '--quiet', '--no-absolute-filenames', *names],
                                      cwd=temp, stdin=subprocess.PIPE) as unpack:
                    while flags & 0x1000000:
                        flags, length = struct.unpack('>QQ', package.read(16))
                        data = package.read(length)
                        unpack.stdin.write(lzma.decompress(data) if data.startswith(b'\xfd7zXZ\x00') else data)
                    unpack.stdin.close()
                    if unpack.wait():
                        raise ValueError('CLTools linker extraction failed')
            (Path(temp) / '.cltools.sha256').write_text(PIN['cltools']['sha256'])
            shutil.move(temp, installed)
    return image, installed


def argument(value):
    for prefix in ('', '-F', '-L'):
        if value.startswith(prefix + '/build/') or value.startswith(prefix + '/project/'):
            return prefix + '/Volumes/SystemRoot' + value[len(prefix):]
    return value


@contextmanager
def linker(output, inputs, stage_file):
    image, tools = linker_tools(output, inputs, stage_file)
    # ld-classic and the Linux compiler share only the output tree, project sources and a link-request socket.
    # The Docker daemon socket stays on the host.
    runtime = subprocess.check_output([
        'docker', 'run', '--rm', '-d', '--platform', 'linux/amd64', '--network', 'none', '--memory', '4g',
        '--memory-swap', '6g', '--cpus', '3', '--cap-add', 'SYS_ADMIN', '--cap-add', 'SYS_PTRACE',
        '--security-opt', 'seccomp=unconfined', '--security-opt', 'apparmor=unconfined',
        '--ulimit', 'nofile=524288:524288', '--tmpfs', f'/home/builder:rw,uid={os.getuid()},size=768m',
        '-v', f'{tools}:/opt/apple:ro', '-v', f'{output}:/build', '-v', f'{PROJECT}:/project:ro', image
    ], text=True).strip()

    class Handler(socketserver.StreamRequestHandler):
        def handle(self):
            try:
                cwd, args = json.loads(self.rfile.readline())
                clt = '/Volumes/SystemRoot/opt/apple/Library/Developer/CommandLineTools/usr'
                command = (f'cd {shlex.quote(argument(cwd))} && DYLD_LIBRARY_PATH={clt}/lib exec ' +
                           shlex.join([clt + '/bin/ld-classic', *(argument(a) for a in args)]))
                process = subprocess.run(['docker', 'exec', '-i', runtime, 'darling', 'shell', '/bin/bash',
                                          '--noprofile', '--norc', '-c', command], text=True,
                                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                result = [process.returncode, process.stdout]
            except Exception as exc:
                result = [1, f'ld-classic: {exc}\n']
            self.wfile.write(json.dumps(result).encode())

    try:
        with tempfile.TemporaryDirectory(prefix='erhai-ld-') as directory:
            with socketserver.UnixStreamServer(str(Path(directory) / 'ld.sock'), Handler) as server:
                thread = threading.Thread(target=server.serve_forever)
                thread.start()
                try:
                    yield directory
                finally:
                    server.shutdown()
                    thread.join()
    finally:
        subprocess.run(['docker', 'stop', '-t', '3', runtime], check=True, stdout=subprocess.DEVNULL)
