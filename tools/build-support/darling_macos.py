# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Native ld-classic for Docker Desktop's network-isolated compiler."""
import json
import os
from pathlib import Path
import re
import shlex
import socketserver
import subprocess
import sys
import tempfile
import threading


def find_ld_classic():
    result = subprocess.run(['/usr/bin/xcrun', '--find', 'ld-classic'], capture_output=True, text=True)
    if result.returncode == 0:
        path = Path(result.stdout.strip())
        if path.is_file():
            return path.resolve()
    return None


def mapped_path(value, cwd, roots, *, writable=False):
    path = Path(cwd) / value
    for guest, host in roots.items():
        if path.is_relative_to(guest) and (not writable or guest == '/build'):
            resolved = (host / path.relative_to(guest)).resolve()
            if resolved.is_relative_to(host):
                return resolved
    raise ValueError(f'path outside permitted build roots: {value}')


def expand_responses(args, cwd, roots, active=()):
    # Read in the compiler container, where the source mount is read-only.
    for arg in args:
        if arg.startswith('@') and not arg.startswith('@rpath/'):
            path = mapped_path(arg[1:], cwd, roots)
            if path in active:
                raise ValueError(f'recursive response file: {path}')
            yield from expand_responses(shlex.split(path.read_text()), cwd, roots, (*active, path))
        else:
            yield arg


def relay(command):
    """Keep the socket in the Linux VM. Docker stdin/stdout carry only link messages."""
    class Handler(socketserver.StreamRequestHandler):
        def handle(self):
            try:
                cwd, args = json.loads(self.rfile.readline())
                roots = {root: Path(root) for root in ('/build', '/project')}
                args = list(expand_responses(args, cwd, roots))
                print(json.dumps([cwd, args]), flush=True)
                reply = sys.stdin.buffer.readline()
                if not reply:
                    raise EOFError('host linker disconnected')
            except Exception as exc:
                reply = json.dumps([1, str(exc)]).encode()
            self.wfile.write(reply)

    with socketserver.UnixStreamServer('/link-service/ld.sock', Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        return subprocess.run(command, stdin=subprocess.DEVNULL, stdout=sys.stderr).returncode


_FLAGS = {'-dynamic', '-dylib', '-bundle', '-dead_strip', '-dead_strip_dylibs', '-S', '-v',
          '-fatal_warnings', '-no_weak_imports', '-no_warn_duplicate_libraries', '-headerpad_max_install_names',
          '-demangle', '-export_dynamic', '-pie', '-no_deduplicate', '-search_paths_first'}
_VALUES = {'-arch': 1, '-e': 1, '-framework': 1, '-platform_version': 3, '-macosx_version_min': 1,
           '-undefined': 1, '-compatibility_version': 1, '-current_version': 1}


def link_args(args, cwd, roots):
    result = []
    it = iter(args)
    for arg in it:
        if arg in _FLAGS or re.fullmatch(r'-l[A-Za-z][A-Za-z0-9+.]*', arg):
            result.append(arg)
        elif arg in _VALUES:
            result.append(arg)
            for _ in range(_VALUES[arg]):
                value = next(it)
                if not re.fullmatch(r'[\w.+]+', value):
                    raise ValueError(f'invalid {arg} operand: {value}')
                result.append(value)
        elif arg == '-mllvm' and next(it) == '-enable-linkonceodr-outlining':
            result.extend([arg, '-enable-linkonceodr-outlining'])
        elif arg in ('-install_name', '-dylib_install_name'):
            name = next(it)
            if not re.fullmatch(r'@rpath/[\w.+-]+', name):
                raise ValueError(f'invalid install name: {name}')
            result.extend([arg, name])
        elif arg in ('-o', '-syslibroot', '-force_load', '-L', '-F', '-exported_symbols_list'):
            result.extend([arg, str(mapped_path(next(it), cwd, roots, writable=arg == '-o'))])
        elif arg.startswith(('-F', '-L')):
            result.append(arg[:2] + str(mapped_path(arg[2:], cwd, roots)))
        elif arg.startswith(('-', '@')):
            raise ValueError(f'unsupported linker argument: {arg}')
        else:
            result.append(str(mapped_path(arg, cwd, roots)))
    return result


# Enforce the same roots at open time, including SDK symlinks, inputs referenced
# by object files and implicit linker outputs. Only toolchain code can execute.
_PROFILE = '''(version 1)
(deny default)
(import "dyld-support.sb")
(allow sysctl-read)
(allow file-read-metadata)
(allow process-exec (literal (param "LD")))
(allow file-read* file-map-executable (subpath "/System/Library") (subpath "/usr/lib")
       (subpath (param "TOOLCHAIN")))
(allow file-read* (subpath (param "PROJECT")) (subpath (param "OUTPUT")) (literal (param "RSP")))
(allow file-write* (subpath (param "OUTPUT")))
'''


def link(ld, output, project, cwd, args):
    roots = {'/build': output, '/project': project}
    work = mapped_path(cwd, '/', roots, writable=True)
    args = link_args(args, cwd, roots)
    # Keep large Mesa link invocations below ARG_MAX. ld64 accepts quoted words.
    with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8') as rsp:
        rsp.write(shlex.join(args))
        rsp.flush()
        cmd = ['/usr/bin/sandbox-exec', '-D', f'LD={ld}', '-D', f'TOOLCHAIN={ld.parents[1]}',
               '-D', f'PROJECT={project}', '-D', f'OUTPUT={output}', '-D', f'RSP={Path(rsp.name).resolve()}',
               '-p', _PROFILE, ld, '@' + rsp.name]
        proc = subprocess.run(cmd, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              env={'ZERO_AR_DATE': '1'}, text=True, errors='replace')
        return [proc.returncode, proc.stdout]


def compile(docker, image, command, output, project):
    output, project = Path(output).resolve(), Path(project).resolve()
    if project.is_relative_to(output) or output.is_relative_to(project):
        raise ValueError('the build output and the source tree must be disjoint')
    ld = find_ld_classic()
    if ld is None:
        raise RuntimeError('install Xcode Command Line Tools with ld-classic')
    args = [*docker, '-i', '--tmpfs', f'/link-service:uid={os.getuid()},mode=0700', image, 'python3',
            '/project/tools/build-support/darling_macos.py', *command]
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
        for line in proc.stdout:
            try:
                cwd, argv = json.loads(line)
                result = link(ld, output, project, cwd, argv)
            except Exception as exc:
                result = [1, f'ld-classic: {exc}\n']
            proc.stdin.write(json.dumps(result) + '\n')
            proc.stdin.flush()
        if proc.wait():
            raise subprocess.CalledProcessError(proc.returncode, args)


if __name__ == '__main__':
    sys.exit(relay(sys.argv[1:]))
