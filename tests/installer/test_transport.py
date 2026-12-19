#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise real host framing against a PTY and a command-recording executable."""
import base64
import contextlib
import ctypes
import gzip
import io
import json
import os
from pathlib import Path
import plistlib
try:
    import pty
except ImportError:
    pty = None
import shlex
import subprocess
import sys
import tempfile
import threading
import time
import types
import unittest
import unittest.mock

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
import transport
from transport import Fastboot, Serial
import win32_serial


def usb_device(serial, *ports, children=(), kind='IOUSBHostDevice'):
    entry = {'IOObjectClass': kind, 'IOObjectInheritance': ['IOUSBDevice', 'IOUSBHostDevice'],
             'IORegistryEntryChildren': list(children)}
    if kind != 'IOUSBHostDevice':
        entry['IOObjectInheritance'].append(kind)
    if serial is not None:
        entry['USB Serial Number'] = serial
    for port in ports:
        client = {'IOObjectInheritance': ['IOSerialBSDClient'], 'IOCalloutDevice': port}
        driver = {'IOObjectInheritance': ['AppleUSBACMData'], 'IORegistryEntryChildren': [client]}
        entry['IORegistryEntryChildren'].append(
            {'IOObjectInheritance': ['IOUSBHostInterface'], 'IORegistryEntryChildren': [driver]})
    return entry


class TransportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Scratch files live under out/, which a clean checkout does not have.
        (REPO / 'out').mkdir(exist_ok=True)

    @unittest.skipIf(pty is None, 'POSIX PTY test')
    def test_serial_roundtrip_and_exit_status(self):
        master, slave = pty.openpty()
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / 'input.bin'
            # Two and a half pieces: incompressible bytes, then a padded image's zeros and text.
            source.write_bytes(os.urandom(transport.CHUNK) + bytes(transport.CHUNK) + bytes(range(256)) * 8192)
            upload = root / 'upload.bin'
            output = root / 'output.bin'
            # The actual target server is POSIX shell; run it through bash so the
            # host checks framing, terminal echo and exit propagation unchanged.
            server = REPO / 'boot/installer/server'
            command = ['bash', str(server)]
            if sys.platform == 'darwin':
                # The RAM image puts every BusyBox applet in /bin. macOS splits
                # the same utilities between /bin and /usr/bin.
                command = ['bash', '-c', server.read_text().replace('PATH=/bin ', 'PATH=/bin:/usr/bin ')]
            process = subprocess.Popen(command,
                                       stdin=master, stdout=master, stderr=master,
                                       start_new_session=True)
            try:
                log = io.StringIO()
                with contextlib.redirect_stdout(log):
                    serial = Serial(os.ttyname(slave))
                    self.assertEqual(serial.run("printf 'first\\nsecond\\n'"), 'first\nsecond')
                    self.assertEqual(serial.run("printf 'log \\356 byte'"), 'log \ufffd byte')
                    before = serial.sequence
                    serial.upload(source, str(upload))
                    # One command clears the target, then one per piece; the line is framed again right after.
                    self.assertEqual(serial.sequence - before, 1 + 3)
                    self.assertEqual(upload.read_bytes(), source.read_bytes())
                    self.assertEqual(serial.run('echo after'), 'after')
                    serial.download(str(upload), output)
                    self.assertEqual(source.read_bytes(), output.read_bytes())
                    with self.assertRaises(RuntimeError):
                        serial.run('exit 7')
                    with self.assertRaisesRegex(RuntimeError, 'Download of .* failed'):
                        serial.download(str(root / 'missing'), root / 'missing.out')
                    serial.close()
                # The log names the transfer once and then reports progress only.
                uploads = [line for line in log.getvalue().splitlines() if line.startswith('SERIAL upload')]
                self.assertEqual(uploads[0], f'SERIAL upload {source} -> {upload} ({source.stat().st_size} bytes)')
                self.assertEqual([line.split()[2] for line in uploads[1:]], ['40%', '80%', '100%'])
            finally:
                process.terminate()
                process.wait(timeout=5)
                os.close(master)
                os.close(slave)

    def test_installer_port_is_chosen_by_tablet_serial(self):
        # The trial boot's macOS debug gadget adds ACM ports with its own serial number next to the installer's.
        ports = {'/dev/ttyACM0': 'ERHAIDBG', '/dev/ttyACM1': 'ERHAIDBG', '/dev/ttyACM2': '28330443'}
        with unittest.mock.patch.object(transport.sys, 'platform', 'linux'), \
                unittest.mock.patch.object(transport.glob, 'glob', lambda p: sorted(ports) if 'ttyACM' in p else []), \
                unittest.mock.patch.object(transport, 'UDEV', Path('/nonexistent/udev')), \
                unittest.mock.patch.object(transport, 'usb_serial', lambda tty: ports['/dev/' + tty]):
            self.assertEqual(transport.installer_ports('28330443'), ['/dev/ttyACM2'])
            self.assertEqual(transport.installer_ports(None), sorted(ports))

    def test_installer_port_waits_for_udev(self):
        # 12-10: a freshly booted RAM installer's node was opened before udev had given it the plugdev group (EACCES).
        # With udevd running, a node counts once its /dev/serial/by-id link exists, which udev makes after the rules.
        links = {'/dev/serial/by-id/usb-Linux_USB_gadget_Erhai_RAM_installer_28330443-if00': '/dev/ttyACM2'}
        found = {'/dev/ttyACM*': ['/dev/ttyACM2'], '/dev/serial/by-id/*': []}
        with tempfile.TemporaryDirectory() as tmp, \
                unittest.mock.patch.object(transport.sys, 'platform', 'linux'), \
                unittest.mock.patch.object(transport, 'UDEV', Path(tmp)), \
                unittest.mock.patch.object(transport.glob, 'glob', lambda p: found.get(p, [])), \
                unittest.mock.patch.object(transport.os.path, 'realpath', lambda p: links.get(p, p)), \
                unittest.mock.patch.object(transport, 'usb_serial', lambda tty: '28330443'):
            self.assertEqual(transport.installer_ports('28330443'), [])
            found['/dev/serial/by-id/*'] = sorted(links)
            self.assertEqual(transport.installer_ports('28330443'), ['/dev/ttyACM2'])

    def test_macos_installer_port_is_chosen_by_usb_device_serial(self):
        ram = '/dev/cu.usbmodemdecafbad1'
        other = '/dev/cu.usbmodemdecafbad11'
        serialless = '/dev/cu.usbmodemfeedface1'
        debug = [f'/dev/cu.usbmodemERHAIDBG{i}' for i in (1, 3, 5)]
        ports = [*debug, ram, other, serialless]
        registry = plistlib.dumps([
            usb_device('ERHAIDBG', *debug),
            # A downstream device must override the upstream hub's serial, even when it has none.
            usb_device('feedface', children=(
                usb_device('decafbad', ram, kind='FixtureUSBHostDevice'),
                usb_device(None, serialless, kind='FixtureUSBHostDevice'),
            )),
            usb_device('decafbad1', other),
        ])
        with unittest.mock.patch.object(transport.sys, 'platform', 'darwin'), \
                unittest.mock.patch.object(transport.glob, 'glob', lambda p: ports if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output', return_value=registry) as ioreg:
            self.assertEqual(transport.installer_ports(None), ports)
            ioreg.assert_not_called()
            self.assertEqual(transport.installer_ports('decafbad'), [ram])
            self.assertEqual(transport.installer_ports('decafbad1'), [other])
            self.assertEqual(transport.installer_ports('feedface'), [])
            self.assertEqual(transport.installer_ports('missing'), [])
            ioreg.reset_mock()
            self.assertEqual(transport.installer_ports(), ports)
            ioreg.assert_not_called()

    def test_macos_registry_errors_explain_the_port_override(self):
        with unittest.mock.patch.object(transport.sys, 'platform', 'darwin'), \
                unittest.mock.patch.object(transport.glob, 'glob',
                                           lambda p: ['/dev/cu.usbmodemfixture1'] if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output') as ioreg:
            ioreg.return_value = b''
            self.assertEqual(transport.installer_ports('fixture'), [])
            for data in (b'not a plist', b'<?xml version="1.0"?><plist><array>', plistlib.dumps({})):
                with self.subTest(data=data):
                    ioreg.return_value = data
                    with self.assertRaisesRegex(RuntimeError, r'ioreg: invalid plist.*--port'):
                        transport.installer_ports('fixture')
            for error, detail in ((subprocess.CalledProcessError(1, 'ioreg', output=b'', stderr=b'access denied'),
                                   'access denied'), (OSError('launch failed'), 'launch failed')):
                with self.subTest(error=error):
                    ioreg.side_effect = error
                    with self.assertRaisesRegex(RuntimeError, f'ioreg: {detail}.*--port'):
                        transport.installer_ports('fixture')

    @unittest.skipIf(sys.platform == 'win32', 'POSIX termios test')
    def test_macos_serial_waits_past_debug_ports_for_the_ram_installer(self):
        ram = '/dev/cu.usbmodemdecafbad1'
        debug = [f'/dev/cu.usbmodemERHAIDBG{i}' for i in (1, 3, 5)]
        ports = iter([debug, [*debug, ram]])
        debug_device = usb_device('ERHAIDBG', *debug)
        registries = [plistlib.dumps([debug_device]), plistlib.dumps([debug_device, usb_device('decafbad', ram)])]
        with unittest.mock.patch.object(transport.glob, 'glob', lambda p: next(ports) if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output', side_effect=registries), \
                unittest.mock.patch.object(transport.Path, 'exists', return_value=True), \
                unittest.mock.patch.object(transport.time, 'sleep') as sleep, \
                unittest.mock.patch.object(transport.os, 'open', return_value=42) as open_port, \
                unittest.mock.patch.object(transport.tty, 'setraw'), \
                unittest.mock.patch.object(transport.termios, 'tcgetattr', return_value=[0] * 7), \
                unittest.mock.patch.object(transport.termios, 'tcsetattr'):
            Serial(serial='decafbad')
            sleep.assert_called_once_with(1)
            open_port.assert_called_once_with(ram, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)

    @unittest.skipIf(sys.platform == 'win32', 'POSIX shebang test')
    def test_fastboot_executable_records_exact_argv(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fake = root / 'fake-fastboot'
            log = root / 'commands.jsonl'
            fake.write_text('#!' + sys.executable + '\nimport sys,json\n'
                            'with open(' + repr(str(log)) + ', "a") as out: out.write(json.dumps(sys.argv[1:])+"\\n")\n'
                            'print("(bootloader) current-slot: a\\nOKAY")\n')
            fake.chmod(0o755)
            fb = Fastboot('FIXTURE', str(fake))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(fb.variable('current-slot'), 'a')
                fb.flash('macos', root / 'disk image.sparse')
            commands = [json.loads(line) for line in log.read_text().splitlines()]
            self.assertEqual(commands, [['-s', 'FIXTURE', 'getvar', 'current-slot'],
                              ['-s', 'FIXTURE', '-S', '256M', 'flash', 'macos', str(root / 'disk image.sparse')]])

    def test_windows_installer_port_is_chosen_by_usb_serial(self):
        # Synthetic SetupAPI / cfgmgr32 / advapi32 fixture covering direct USB serial,
        # usbccgp composite &MI_ child -> parent resolution, hub isolation and debug gadget filtering.
        devices = [
            ('COM3', 10, {10: r'USB\VID_2D79&PID_0003&MI_01\7&1111&0&0001',
                          11: r'USB\VID_2D79&PID_0003\OTHERDEV'}, {10: 11}),
            ('COM5', 20, {20: r'USB\VID_1209&PID_0001&MI_00\6&2222&0&0000',
                          21: r'USB\VID_1209&PID_0001\ERHAIDBG'}, {20: 21}),
            ('COM4', 30, {30: r'USB\VID_1D6B&PID_0104&MI_00\6&3333&0&0000',
                          31: r'USB\VID_1D6B&PID_0104\DECAFBAD'}, {30: 31}),
            ('COM12', 40, {40: r'USB\VID_1D6B&PID_0104\FEEDFACE'}, {}),
            # A device with no serial under a hub must not inherit the hub's serial.
            ('COM7', 50, {50: r'USB\VID_1D6B&PID_0104&MI_00\6&4444&0&0000',
                          51: r'USB\VID_1D6B&PID_0104\5&9999&0&1',
                          52: r'USB\VID_05E3&PID_0610\HUBSERIAL'}, {50: 51, 51: 52}),
        ]
        dev_ids = {}
        parents = {}
        reg_ports = {}
        for port, devinst, id_map, parent_map in devices:
            dev_ids.update(id_map)
            parents.update(parent_map)
            reg_ports[1000 + devinst] = port

        class FakeSetupApi:
            def __init__(self, fail_get=False, enum_err=259):
                self.fail_get = fail_get
                self.enum_err = enum_err
                self.destroyed = 0
                self.last_error = 0

            def SetupDiGetClassDevsW(self, guid_ptr, enum, hwnd, flags):
                if self.fail_get:
                    self.last_error = 5
                    return win32_serial.INVALID_HANDLE_VALUE
                if flags != 0x02:
                    raise AssertionError(f'expected DIGCF_PRESENT (0x2), got {flags:#x}')
                return 0x5555

            def SetupDiEnumDeviceInfo(self, hdev, index, info_ptr):
                if index >= len(devices):
                    self.last_error = self.enum_err
                    return 0
                info_ptr._obj.DevInst = devices[index][1]
                return 1

            def SetupDiOpenDevRegKey(self, hdev, info_ptr, scope, profile, key_type, sam):
                return 1000 + info_ptr._obj.DevInst

            def SetupDiDestroyDeviceInfoList(self, hdev):
                self.destroyed += 1
                return 1

        class FakeCfgMgr32:
            def CM_Get_Device_IDW(self, devinst, buf, buf_len, flags):
                if devinst not in dev_ids:
                    return 1
                buf.value = dev_ids[devinst]
                return 0

            def CM_Get_Parent(self, parent_ptr, devinst, flags):
                if devinst not in parents:
                    return 1
                parent_ptr._obj.value = parents[devinst]
                return 0

        class FakeAdvApi32:
            def __init__(self):
                self.closed = 0

            def RegQueryValueExW(self, hkey, name, reserved, typ_ptr, buf, size_ptr):
                if name != 'PortName' or hkey not in reg_ports:
                    return 2
                port = reg_ports[hkey]
                typ_ptr._obj.value = 1  # REG_SZ
                need = (len(port) + 1) * 2
                if buf is None:
                    size_ptr._obj.value = need
                    return 0
                buf.value = port
                size_ptr._obj.value = need
                return 0

            def RegCloseKey(self, hkey):
                self.closed += 1
                return 0

        setup = FakeSetupApi()
        adv = FakeAdvApi32()
        api = (None, setup, FakeCfgMgr32(), adv)
        with unittest.mock.patch.object(win32_serial.ctypes, 'get_last_error',
                                        side_effect=lambda: setup.last_error, create=True):
            self.assertEqual(win32_serial.installer_ports('decafbad', api=api), ['COM4'])
            self.assertEqual(win32_serial.installer_ports('FEEDFACE', api=api), ['COM12'])
            self.assertEqual(win32_serial.installer_ports('HUBSERIAL', api=api), [])
            self.assertEqual(win32_serial.installer_ports('5&9999&0&1', api=api), [])
            self.assertEqual(win32_serial.installer_ports('MISSING', api=api), [])
            self.assertEqual(win32_serial.installer_ports(None, api=api), ['COM12', 'COM3', 'COM4', 'COM5', 'COM7'])
            self.assertTrue(win32_serial.port_exists(r'\\.\com12', api=api))
            self.assertFalse(win32_serial.port_exists('COM9', api=api))
        self.assertEqual(setup.destroyed, 8)
        self.assertEqual(adv.closed, 8 * len(devices))

        fail_setup = FakeSetupApi(fail_get=True)
        with unittest.mock.patch.object(win32_serial.ctypes, 'get_last_error',
                                        side_effect=lambda: fail_setup.last_error, create=True):
            with self.assertRaisesRegex(RuntimeError, r'SetupDiGetClassDevsW.*--port'):
                win32_serial.installer_ports('decafbad', api=(None, fail_setup, FakeCfgMgr32(), adv))

        bad_enum = FakeSetupApi(enum_err=1784)
        with unittest.mock.patch.object(win32_serial.ctypes, 'get_last_error',
                                        side_effect=lambda: bad_enum.last_error, create=True):
            with self.assertRaisesRegex(RuntimeError, r'SetupDiEnumDeviceInfo.*--port'):
                win32_serial.installer_ports('decafbad', api=(None, bad_enum, FakeCfgMgr32(), adv))

    def test_windows_serial_port_configures_overlapped_io_and_handles_errors(self):
        class FakeKernel32:
            def __init__(self):
                self.opened = None
                self.open_flags = None
                self.queues = None
                self.dcb = None
                self.timeouts = None
                self.purged = None
                self.closed = []
                self.written = []
                self.read_sizes = []
                self.in_chunks = [b'BEGIN I1\n', b'ok\nEND I1 0\n']
                self.pending_read = False
                self.pending_write = False
                self.pending_bytes = 0
                self.create_err = 0
                self.setup_comm_ok = True
                self.comm_errors = 0
                self.wait_result = 0
                self.cancelled = 0
                self.reaped = 0
                self.last_error = 0

            def CreateFileW(self, name, access, share, sec, disp, flags, template):
                self.opened = name
                self.open_flags = flags
                if self.create_err:
                    self.last_error = self.create_err
                    return win32_serial.INVALID_HANDLE_VALUE
                return 0x100

            def SetupComm(self, handle, rx, tx):
                self.queues = (rx, tx)
                if not self.setup_comm_ok:
                    self.last_error = 87
                    return 0
                return 1

            def GetCommState(self, handle, dcb_ptr):
                return 1

            def SetCommState(self, handle, dcb_ptr):
                dcb = dcb_ptr._obj
                self.dcb = (dcb.DCBlength, dcb.BaudRate, dcb.fFlags, dcb.ByteSize, dcb.Parity, dcb.StopBits)
                return 1

            def SetCommTimeouts(self, handle, to_ptr):
                to = to_ptr._obj
                self.timeouts = (
                    ctypes.sizeof(to),
                    to.ReadIntervalTimeout, to.ReadTotalTimeoutMultiplier, to.ReadTotalTimeoutConstant,
                    to.WriteTotalTimeoutMultiplier, to.WriteTotalTimeoutConstant,
                )
                return 1

            def PurgeComm(self, handle, flags):
                self.purged = flags
                return 1

            def CreateEventW(self, sec, manual, initial, name):
                return 0x200

            def ResetEvent(self, event):
                return 1

            def ClearCommError(self, handle, err_ptr, stat_ptr):
                err_ptr._obj.value = self.comm_errors
                stat_ptr._obj.cbInQue = len(self.in_chunks[0]) if self.in_chunks else 0
                return 1

            def WaitForSingleObject(self, event, ms):
                return self.wait_result

            def GetOverlappedResult(self, handle, ov_ptr, transferred_ptr, wait):
                if wait:
                    self.reaped += 1
                    transferred_ptr._obj.value = 0
                    return 1
                transferred_ptr._obj.value = self.pending_bytes
                return 1

            def CancelIo(self, handle):
                self.cancelled += 1
                return 1

            def WriteFile(self, handle, buf, count, written_ptr, ov_ptr):
                self.written.append(bytes(buf[:count]))
                if self.pending_write:
                    self.pending_bytes = count
                    self.last_error = 997
                    return 0
                written_ptr._obj.value = count
                return 1

            def ReadFile(self, handle, buf, count, read_ptr, ov_ptr):
                self.read_sizes.append(count)
                if self.pending_read:
                    chunk = self.in_chunks.pop(0) if self.in_chunks else b''
                    if chunk:
                        ctypes.memmove(buf, chunk, len(chunk))
                    self.pending_bytes = len(chunk)
                    self.last_error = 997
                    return 0
                chunk = self.in_chunks.pop(0)
                ctypes.memmove(buf, chunk, len(chunk))
                read_ptr._obj.value = len(chunk)
                return 1

            def CloseHandle(self, handle):
                self.closed.append(handle)
                return 1

        k32 = FakeKernel32()
        with unittest.mock.patch.object(win32_serial.ctypes, 'get_last_error',
                                        side_effect=lambda: k32.last_error, create=True):
            port = win32_serial.Win32Serial('COM12', k32=k32)
            self.assertEqual(k32.opened, r'\\.\COM12')
            self.assertEqual(k32.open_flags, 0x40000000)
            self.assertEqual(k32.dcb, (28, 115200, 0x1011, 8, 0, 0))
            self.assertEqual(k32.timeouts, (20, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE, 0, 0))
            self.assertEqual(k32.purged, 0x000F)

            # Overlapped ERROR_IO_PENDING write path splits payload cleanly.
            k32.pending_write = True
            payload = b'A' * 70000
            port.write(payload, time.monotonic() + 5)
            self.assertEqual([len(c) for c in k32.written], [65536, 70000 - 65536])
            self.assertEqual(b''.join(k32.written), payload)

            # Overlapped ERROR_IO_PENDING read path delivers chunk via GetOverlappedResult.
            k32.pending_read = True
            self.assertEqual(port.read(time.monotonic() + 5), b'BEGIN I1\n')
            self.assertEqual(k32.read_sizes, [65536])

            # RX overrun reported by ClearCommError raises instead of silently dropping bytes.
            k32.comm_errors = 0x0001
            with self.assertRaisesRegex(ConnectionError, 'RX overrun'):
                port.read(time.monotonic() + 5)
            k32.comm_errors = 0

            # WAIT_FAILED cancels AND reaps the pending overlapped IRP before unwinding.
            k32.wait_result = 0xFFFFFFFF
            with self.assertRaisesRegex(ConnectionError, 'Win32 wait'):
                port.read(time.monotonic() + 5)
            self.assertEqual((k32.cancelled, k32.reaped), (1, 1))

            port.close()
            port.close()
            self.assertEqual(k32.closed, [0x200, 0x100])

            # SetupComm failure closes the opened handle without leaking it.
            fail_k32 = FakeKernel32()
            fail_k32.setup_comm_ok = False
            with unittest.mock.patch.object(win32_serial.ctypes, 'get_last_error',
                                            side_effect=lambda: fail_k32.last_error, create=True):
                with self.assertRaises(OSError):
                    win32_serial.Win32Serial('COM4', k32=fail_k32)
            self.assertEqual(fail_k32.closed, [0x100])

            # ERROR_ACCESS_DENIED (5) on CreateFileW raises PermissionError on both Linux and Windows.
            deny_k32 = FakeKernel32()
            deny_k32.create_err = 5
            with unittest.mock.patch.object(win32_serial.ctypes, 'get_last_error',
                                            side_effect=lambda: deny_k32.last_error, create=True):
                with self.assertRaises(PermissionError):
                    win32_serial.Win32Serial('COM4', k32=deny_k32)

    def test_windows_serial_waits_for_port_and_runs_protocol(self):
        payload = gzip.compress(b'hello-win32-installer', mtime=0)
        b64 = base64.b64encode(payload)

        class FakeWinPort:
            def __init__(self):
                self.sent = []
                self.chunks = [b'BEGIN I1\n' + b64 + b'\nEND I1 0\n']
                self.closed = False

            def write(self, data, deadline):
                self.sent.append(bytes(data))

            def read(self, deadline):
                return self.chunks.pop(0)

            def close(self):
                self.closed = True

        fake_port = FakeWinPort()
        present = iter([False, True])
        fake_mod = types.SimpleNamespace(
            installer_ports=lambda serial: ['COM4'] if serial == 'decafbad' else [],
            port_exists=lambda port: next(present),
            Win32Serial=lambda port: fake_port,
        )
        with unittest.mock.patch.object(transport.sys, 'platform', 'win32'), \
                unittest.mock.patch.object(transport, 'win32_serial', fake_mod, create=True), \
                unittest.mock.patch.object(transport.time, 'sleep') as sleep, \
                tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / 'out.bin'
            with contextlib.redirect_stdout(io.StringIO()):
                ch = Serial(path='COM4', serial='decafbad')
                ch.download('/run/test', out)
                ch.close()
            sleep.assert_called_once_with(1)
            self.assertEqual(out.read_bytes(), b'hello-win32-installer')
            self.assertTrue(fake_port.closed)

        # Auto-discovery opens without redundant port_exists() calls and propagates PermissionError immediately.
        port_exists_called = []
        deny_mod = types.SimpleNamespace(
            installer_ports=lambda serial: ['COM4'],
            port_exists=lambda port: port_exists_called.append(port) or True,
            Win32Serial=lambda port: (_ for _ in ()).throw(PermissionError('Access is denied')),
        )
        with unittest.mock.patch.object(transport.sys, 'platform', 'win32'), \
                unittest.mock.patch.object(transport, 'win32_serial', deny_mod, create=True), \
                unittest.mock.patch.object(transport.time, 'sleep') as sleep:
            with self.assertRaises(PermissionError):
                Serial(serial='decafbad')
            sleep.assert_not_called()
            self.assertEqual(port_exists_called, [])

        # Transient FileNotFoundError right after SetupAPI reports the port retries until \\.\COMx appears.
        race_port = FakeWinPort()
        attempts = [0]

        def open_with_race(port):
            attempts[0] += 1
            if attempts[0] == 1:
                raise FileNotFoundError(2, 'The system cannot find the file specified')
            return race_port

        race_mod = types.SimpleNamespace(
            installer_ports=lambda serial: ['COM4'],
            port_exists=lambda port: True,
            Win32Serial=open_with_race,
        )
        with unittest.mock.patch.object(transport.sys, 'platform', 'win32'), \
                unittest.mock.patch.object(transport, 'win32_serial', race_mod, create=True), \
                unittest.mock.patch.object(transport.time, 'sleep') as sleep:
            ch = Serial(serial='decafbad', timeout=5)
            ch.close()
        self.assertEqual(attempts[0], 2)
        sleep.assert_called_once_with(1)
        self.assertTrue(race_port.closed)

        # Persistent FileNotFoundError honors the deadline and raises TimeoutError.
        gone_mod = types.SimpleNamespace(
            installer_ports=lambda serial: ['COM4'],
            port_exists=lambda port: True,
            Win32Serial=lambda port: (_ for _ in ()).throw(FileNotFoundError(2, 'missing')),
        )
        with unittest.mock.patch.object(transport.sys, 'platform', 'win32'), \
                unittest.mock.patch.object(transport, 'win32_serial', gone_mod, create=True), \
                unittest.mock.patch.object(transport.time, 'sleep') as sleep:
            with self.assertRaisesRegex(TimeoutError, 'Installer USB serial did not appear'):
                Serial(serial='decafbad', timeout=0)
            sleep.assert_not_called()


if __name__ == '__main__':
    unittest.main()
