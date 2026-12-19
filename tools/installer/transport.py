# SPDX-License-Identifier: BSD-2-Clause-Patent
"""USB ACM transport; Python standard library only, Linux, macOS and Windows."""
import base64
import binascii
from collections import deque
import glob
import gzip
import os
from pathlib import Path
import plistlib
import shlex
import subprocess
import sys
import time
from xml.parsers.expat import ExpatError
import zlib

if sys.platform == 'win32':
    import win32_serial
else:
    import grp
    import select
    import termios
    import tty


RULE = '70-onepluspad-2pro-macos-installer.rules'
RULE_DIRS = ('/etc/udev/rules.d', '/usr/lib/udev/rules.d', '/lib/udev/rules.d')
RULE_HELP = (f'  sudo install -m 644 tools/installer/{RULE} /etc/udev/rules.d/\n'
             '  sudo udevadm control --reload')
ACCESS_HELP = 'This user cannot open the installer USB serial port. Install the udev rule once, then retry:\n' + RULE_HELP
MODEM_HELP = ('ModemManager is running and would type AT commands into the installer shell. Install the current\n'
              'udev rule, which keeps it away from the tablet, then retry:\n' + RULE_HELP)
# Raw bytes per upload command. Each command starts a few processes on the tablet, about a second in all
# for a 200 MB payload at this size, and one piece still crosses a slow link well within the reply timeout.
CHUNK = 4 << 20


def quote(value):
    return shlex.quote(str(value))


def preflight():
    """Stop before booting the tablet when the serial port would be refused or disturbed on Linux."""
    if sys.platform != 'linux':
        return
    rules = [Path(d, RULE) for d in RULE_DIRS if Path(d, RULE).exists()]
    if modem_manager_running():
        if not any('ID_MM_DEVICE_IGNORE' in r.read_text() for r in rules):
            raise PermissionError(MODEM_HELP)
    if os.geteuid() == 0 or rules:
        return
    try:
        dialout = grp.getgrnam('dialout').gr_gid
    except KeyError:
        return
    if dialout not in os.getgroups():
        raise PermissionError(ACCESS_HELP)


def modem_manager_running():
    """True when a ModemManager process exists (it probes every new ACM port)."""
    for status in Path('/proc').glob('[0-9]*/comm'):
        try:
            if status.read_text().strip() == 'ModemManager':
                return True
        except OSError:
            continue
    return False


def usb_serial(tty):
    """USB serial number of the device behind a Linux tty, or None."""
    try:
        return Path('/sys/class/tty', tty, 'device', '..', 'serial').read_text().strip()
    except OSError:
        return None


def macos_serial_ports(serial):
    """Callouts whose nearest USB device reports the requested serial number."""
    hint = 'Select the installer serial port with --port'
    # Include USB subclasses when walking through hubs to the device owning each callout.
    command = ['/usr/sbin/ioreg', '-alir', '-c', 'IOUSBHostDevice']
    try:
        output = subprocess.check_output(command, stderr=subprocess.PIPE)
    except (OSError, subprocess.CalledProcessError) as error:
        detail = str(error)
        if isinstance(error, subprocess.CalledProcessError) and error.stderr:
            detail = error.stderr.decode(errors='replace').strip() or detail
        raise RuntimeError(f'ioreg: {detail}. {hint}') from None
    try:
        roots = plistlib.loads(output) if output else []
        if not isinstance(roots, list):
            raise plistlib.InvalidFileException('expected a list of USB devices')
    except (ExpatError, ValueError) as error:
        raise RuntimeError(f'ioreg: invalid plist ({error}). {hint}') from None

    ports = set()
    pending = [(root, None) for root in roots]
    while pending:
        entry, owner_serial = pending.pop()
        if 'IOUSBHostDevice' in entry['IOObjectInheritance']:
            owner_serial = entry.get('USB Serial Number')
        if owner_serial == serial and 'IOCalloutDevice' in entry:
            ports.add(entry['IOCalloutDevice'])
        pending.extend((child, owner_serial) for child in entry.get('IORegistryEntryChildren', ()))
    return ports


UDEV = Path('/run/udev/control')  # present while udevd runs: ports are offered once udev is done with them


def installer_ports(serial=None):
    """Ports the RAM installer of tablet `serial` may be on. Its gadget reports the tablet serial number
    (boot/installer/init), which leaves out other ACM devices, such as the macOS debug gadget that
    the trial boot brings up on the same tablet."""
    if sys.platform == 'win32':
        return win32_serial.installer_ports(serial)
    linux = [p for p in glob.glob('/dev/ttyACM*') if serial is None or usb_serial(Path(p).name) == serial]
    if linux and UDEV.exists():
        # udev makes a node's /dev/serial/by-id link after its rules have set the node's group and mode
        # (70-onepluspad-2pro-macos-installer.rules); before that the node is root's alone and opening it fails.
        done = {os.path.realpath(link) for link in glob.glob('/dev/serial/by-id/*')}
        linux = [p for p in linux if p in done]
    macos = glob.glob('/dev/cu.usbmodem*')
    if macos and serial is not None:
        matches = macos_serial_ports(serial)
        macos = [p for p in macos if p in matches]
    return linux + macos


class Serial:
    def __init__(self, path=None, timeout=120, serial=None):
        deadline = time.monotonic() + timeout
        self.win_port = None
        while True:
            if sys.platform == 'win32':
                paths = ([path] if win32_serial.port_exists(path) else []) if path else installer_ports(serial)
            else:
                paths = [path] if path else installer_ports(serial)
                paths = [p for p in paths if Path(p).exists()]
            if len(paths) > 1:
                raise ValueError('Multiple serial devices; select one with --port')
            if paths:
                if sys.platform != 'win32':
                    break
                try:
                    self.win_port = win32_serial.Win32Serial(paths[0])
                    break
                except FileNotFoundError:
                    # SetupAPI reports a newly enumerated COM port slightly before usbser.sys publishes \\.\COMx.
                    pass
            if time.monotonic() >= deadline:
                raise TimeoutError('Installer USB serial did not appear')
            time.sleep(1)
        if sys.platform != 'win32':
            try:
                self.fd = os.open(paths[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            except PermissionError:
                raise PermissionError(ACCESS_HELP) from None
            tty.setraw(self.fd)
            settings = termios.tcgetattr(self.fd)
            settings[4] = settings[5] = termios.B115200
            termios.tcsetattr(self.fd, termios.TCSANOW, settings)
        self.partial = b''
        self.lines = deque()
        self.sequence = 0

    def close(self):
        if self.win_port is not None:
            self.win_port.close()
        else:
            os.close(self.fd)

    def write(self, data, deadline):
        if self.win_port is not None:
            self.win_port.write(data, deadline)
            return
        view = memoryview(data)
        while view:
            if not select.select([], [self.fd], [], max(0, deadline - time.monotonic()))[1]:
                raise TimeoutError('Serial write timed out')
            view = view[os.write(self.fd, view):]

    def line(self, deadline):
        while not self.lines:
            if self.win_port is not None:
                chunk = self.win_port.read(deadline)
            else:
                if not select.select([self.fd], [], [], max(0, deadline - time.monotonic()))[0]:
                    raise TimeoutError('Serial response timed out')
                chunk = os.read(self.fd, 1 << 20)
                if not chunk:
                    raise ConnectionError('Installer serial disconnected')
            *complete, self.partial = (self.partial + chunk).split(b'\n')
            self.lines.extend(complete)
        return self.lines.popleft().rstrip(b'\r')

    def run(self, command, timeout=180, label=None, data=None, quiet=False):
        """Run one shell command on the tablet. With data, the command prints READY and then reads the data from
        its standard input: nothing follows the command line until the shell has passed it on, as a shell may
        read ahead of the line it was asked for."""
        self.sequence += 1
        token = f'I{self.sequence}'
        if not quiet:
            print('SERIAL ' + (label or command), flush=True)
        deadline = time.monotonic() + timeout
        self.write((token + ' ' + command + '\n').encode(), deadline)
        output = bytearray()
        started = False
        while True:
            line = self.line(deadline)
            if line == f'BEGIN {token}'.encode():
                started = True
                continue
            if not started:
                continue
            if data is not None and line == b'READY':
                self.write(data, deadline)
                data = None
                continue
            if line.startswith(f'END {token} '.encode()):
                if int(line.split()[-1]):
                    raise RuntimeError(output.decode(errors='replace'))
                # Replies are text, but some carry logs, such as the last boot's console, with stray bytes.
                return output.decode(errors='replace').strip()
            output += line + b'\n'

    def download(self, remote, local):
        """Copy a tablet file or partition to the host, compressed on the tablet: partitions are mostly
        padding and payloads mostly compressible, so a few times less crosses the line."""
        encoded = self.run(f'gzip -c <{quote(remote)} | base64', timeout=600, label=f'download {remote} -> {local}')
        try:
            data = gzip.decompress(base64.b64decode(encoded))
        except (binascii.Error, EOFError, OSError, zlib.error) as error:
            raise RuntimeError(f'Download of {remote} failed: {error}') from None
        with Path(local).open('xb') as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())

    def upload(self, local, remote):
        """Stream a host file to the tablet in CHUNK pieces, each compressed and base64 encoded. One command per
        piece reads exactly the text sent after its READY (head -c), so there is one exchange per piece, not per
        line. The text has no spaces: should a reader stop early, what the shell reads of the rest as a command
        line has no command in it. The caller checks the whole file's digest on the tablet."""
        size = Path(local).stat().st_size
        print(f'SERIAL upload {local} -> {remote} ({size} bytes)', flush=True)
        self.run(f': > {quote(remote)}', quiet=True)
        sent = shown = 0
        with Path(local).open('rb') as stream:
            while chunk := stream.read(CHUNK):
                text = base64.b64encode(gzip.compress(chunk, compresslevel=1, mtime=0)) + b'\n'
                self.run(f"printf 'READY\\n'; head -c {len(text)} | base64 -d | gunzip -c >> {quote(remote)}",
                         data=text, quiet=True)
                sent += len(chunk)
                if sent * 10 // size > shown:
                    shown = sent * 10 // size
                    print(f'SERIAL upload {sent * 100 // size}% ({sent} of {size} bytes)', flush=True)

    def reboot_bootloader(self):
        # ACK before reboot; do not require a reply over a disappearing USB link.
        self.run('sync; (sleep 1; reboot-bootloader) >/dev/null 2>&1 &')


class Fastboot:
    def __init__(self, serial, executable='fastboot'):
        self.base = [executable, '-s', serial]

    def run(self, *args):
        command = [*self.base, *map(str, args)]
        print('HOST ' + shlex.join(command), flush=True)
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, encoding='utf-8', errors='replace',
                                timeout=1800 if 'flash' in args else 120)
        # Print before raising: the bootloader's reason for a refusal is only in this output.
        print(result.stdout.strip(), flush=True)
        result.check_returncode()
        return result.stdout

    def variable(self, name):
        import re
        out = self.run('getvar', name)
        match = re.search(r'(?:^|\s)' + re.escape(name) + r':\s*(\S+)', out)
        if not match:
            raise RuntimeError('Missing fastboot variable ' + name)
        return match[1]

    def flash(self, name, path):
        self.run('-S', '256M', 'flash', name, path)
