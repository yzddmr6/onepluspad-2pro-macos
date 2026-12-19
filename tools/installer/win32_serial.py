# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Windows Win32 USB ACM serial discovery (SetupAPI/cfgmgr32) and overlapped I/O; stdlib only."""
import ctypes
import math
import re
import time

DWORD = ctypes.c_uint32
WORD = ctypes.c_uint16
BYTE = ctypes.c_uint8
HANDLE = ctypes.c_void_p
BOOL = ctypes.c_int
ULONG_PTR = ctypes.c_size_t
LONG = ctypes.c_int32

# winbase.h DCB bit layout: fBinary (bit 0), fDtrControl=DTR_CONTROL_ENABLE (bits 4..5),
# fRtsControl=RTS_CONTROL_ENABLE (bits 12..13); hardware/software flow-control bits stay 0.
DCB_BINARY = 1 << 0
DCB_DTR_ENABLE = 1 << 4
DCB_RTS_ENABLE = 1 << 12
DCB_RAW_8N1_FLAGS = DCB_BINARY | DCB_DTR_ENABLE | DCB_RTS_ENABLE

# Win32 header constants: handleapi.h, winnt.h, fileapi.h, winbase.h, winerror.h, synchapi.h,
# setupapi.h, cfgmgr32.h, winreg.h.
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value  # handleapi.h
GENERIC_READ = 0x80000000                          # winnt.h
GENERIC_WRITE = 0x40000000                         # winnt.h
MAXDWORD = 0xFFFFFFFF                              # winnt.h
KEY_READ = 0x20019                                 # winnt.h
OPEN_EXISTING = 3                                  # fileapi.h
FILE_FLAG_OVERLAPPED = 0x40000000                  # winbase.h
NOPARITY = 0                                       # winbase.h
ONESTOPBIT = 0                                     # winbase.h
PURGE_ALL = 0x000F                                 # winbase.h (PURGE_TX/RX ABORT|CLEAR)
CE_RXOVER = 0x0001                                 # winbase.h
CE_OVERRUN = 0x0002                                # winbase.h
INFINITE = 0xFFFFFFFF                              # winbase.h / synchapi.h
WAIT_OBJECT_0 = 0x00000000                         # winbase.h / synchapi.h
WAIT_TIMEOUT = 0x00000102                          # winerror.h / synchapi.h
ERROR_NO_MORE_ITEMS = 259                          # winerror.h
ERROR_IO_PENDING = 997                             # winerror.h
DIGCF_PRESENT = 0x00000002                         # setupapi.h
DICS_FLAG_GLOBAL = 0x00000001                      # setupapi.h
DIREG_DEV = 0x00000001                             # setupapi.h
CR_SUCCESS = 0                                     # cfgmgr32.h
MAX_DEVICE_ID_LEN = 200                            # cfgmgr32.h
REG_SZ = 1                                         # winnt.h

# winbase.h SetupComm: advisory driver RX queue sized above usbser.sys's small default so unpaced
# multi-MB gzip|base64 downloads do not overrun; 64 KiB read/write transfers stay within common
# Windows USB bulk transfer sizes (avoids ERROR_OPERATION_ABORTED on 1 MiB reads over SuperSpeed).
RX_QUEUE_BYTES = 4 << 20
IO_CHUNK_BYTES = 65536
COM_NAME = re.compile(r'^COM\d+$')


class GUID(ctypes.Structure):
    _fields_ = [
        ('Data1', DWORD),
        ('Data2', WORD),
        ('Data3', WORD),
        ('Data4', BYTE * 8),
    ]


# devguid.h GUID_DEVCLASS_PORTS {4d36e978-e325-11ce-bfc1-08002be10318}.
GUID_DEVCLASS_PORTS = GUID(0x4D36E978, 0xE325, 0x11CE, (BYTE * 8)(0xBF, 0xC1, 0x08, 0x00, 0x2B, 0xE1, 0x03, 0x18))


class SP_DEVINFO_DATA(ctypes.Structure):
    _fields_ = [
        ('cbSize', DWORD),
        ('ClassGuid', GUID),
        ('DevInst', DWORD),
        ('Reserved', ULONG_PTR),
    ]


class DCB(ctypes.Structure):
    _fields_ = [
        ('DCBlength', DWORD),
        ('BaudRate', DWORD),
        ('fFlags', DWORD),
        ('wReserved', WORD),
        ('XonLim', WORD),
        ('XoffLim', WORD),
        ('ByteSize', BYTE),
        ('Parity', BYTE),
        ('StopBits', BYTE),
        ('XonChar', ctypes.c_char),
        ('XoffChar', ctypes.c_char),
        ('ErrorChar', ctypes.c_char),
        ('EofChar', ctypes.c_char),
        ('EvtChar', ctypes.c_char),
        ('wReserved1', WORD),
    ]


class COMMTIMEOUTS(ctypes.Structure):
    _fields_ = [
        ('ReadIntervalTimeout', DWORD),
        ('ReadTotalTimeoutMultiplier', DWORD),
        ('ReadTotalTimeoutConstant', DWORD),
        ('WriteTotalTimeoutMultiplier', DWORD),
        ('WriteTotalTimeoutConstant', DWORD),
    ]


class COMSTAT(ctypes.Structure):
    _fields_ = [
        ('fFlags', DWORD),
        ('cbInQue', DWORD),
        ('cbOutQue', DWORD),
    ]


class OVERLAPPED(ctypes.Structure):
    _fields_ = [
        ('Internal', ULONG_PTR),
        ('InternalHigh', ULONG_PTR),
        ('Offset', DWORD),
        ('OffsetHigh', DWORD),
        ('hEvent', HANDLE),
    ]


_DLLS = None


def _win32_dlls():
    global _DLLS
    if _DLLS is not None:
        return _DLLS
    k32 = ctypes.WinDLL('kernel32', use_last_error=True)
    k32.CreateFileW.argtypes = [ctypes.c_wchar_p, DWORD, DWORD, ctypes.c_void_p, DWORD, DWORD, HANDLE]
    k32.CreateFileW.restype = HANDLE
    k32.CloseHandle.argtypes = [HANDLE]
    k32.CloseHandle.restype = BOOL
    k32.SetupComm.argtypes = [HANDLE, DWORD, DWORD]
    k32.SetupComm.restype = BOOL
    k32.GetCommState.argtypes = [HANDLE, ctypes.POINTER(DCB)]
    k32.GetCommState.restype = BOOL
    k32.SetCommState.argtypes = [HANDLE, ctypes.POINTER(DCB)]
    k32.SetCommState.restype = BOOL
    k32.SetCommTimeouts.argtypes = [HANDLE, ctypes.POINTER(COMMTIMEOUTS)]
    k32.SetCommTimeouts.restype = BOOL
    k32.PurgeComm.argtypes = [HANDLE, DWORD]
    k32.PurgeComm.restype = BOOL
    k32.ClearCommError.argtypes = [HANDLE, ctypes.POINTER(DWORD), ctypes.POINTER(COMSTAT)]
    k32.ClearCommError.restype = BOOL
    k32.ReadFile.argtypes = [HANDLE, ctypes.c_void_p, DWORD, ctypes.POINTER(DWORD), ctypes.POINTER(OVERLAPPED)]
    k32.ReadFile.restype = BOOL
    k32.WriteFile.argtypes = [HANDLE, ctypes.c_void_p, DWORD, ctypes.POINTER(DWORD), ctypes.POINTER(OVERLAPPED)]
    k32.WriteFile.restype = BOOL
    k32.CreateEventW.argtypes = [ctypes.c_void_p, BOOL, BOOL, ctypes.c_wchar_p]
    k32.CreateEventW.restype = HANDLE
    k32.ResetEvent.argtypes = [HANDLE]
    k32.ResetEvent.restype = BOOL
    k32.WaitForSingleObject.argtypes = [HANDLE, DWORD]
    k32.WaitForSingleObject.restype = DWORD
    k32.GetOverlappedResult.argtypes = [HANDLE, ctypes.POINTER(OVERLAPPED), ctypes.POINTER(DWORD), BOOL]
    k32.GetOverlappedResult.restype = BOOL
    k32.CancelIo.argtypes = [HANDLE]
    k32.CancelIo.restype = BOOL

    setupapi = ctypes.WinDLL('setupapi', use_last_error=True)
    setupapi.SetupDiGetClassDevsW.argtypes = [ctypes.POINTER(GUID), ctypes.c_wchar_p, HANDLE, DWORD]
    setupapi.SetupDiGetClassDevsW.restype = HANDLE
    setupapi.SetupDiEnumDeviceInfo.argtypes = [HANDLE, DWORD, ctypes.POINTER(SP_DEVINFO_DATA)]
    setupapi.SetupDiEnumDeviceInfo.restype = BOOL
    setupapi.SetupDiOpenDevRegKey.argtypes = [HANDLE, ctypes.POINTER(SP_DEVINFO_DATA), DWORD, DWORD, DWORD, DWORD]
    setupapi.SetupDiOpenDevRegKey.restype = HANDLE
    setupapi.SetupDiDestroyDeviceInfoList.argtypes = [HANDLE]
    setupapi.SetupDiDestroyDeviceInfoList.restype = BOOL

    cfgmgr32 = ctypes.WinDLL('cfgmgr32', use_last_error=True)
    cfgmgr32.CM_Get_Device_IDW.argtypes = [DWORD, ctypes.c_wchar_p, DWORD, DWORD]
    cfgmgr32.CM_Get_Device_IDW.restype = DWORD
    cfgmgr32.CM_Get_Parent.argtypes = [ctypes.POINTER(DWORD), DWORD, DWORD]
    cfgmgr32.CM_Get_Parent.restype = DWORD

    advapi32 = ctypes.WinDLL('advapi32', use_last_error=True)
    advapi32.RegQueryValueExW.argtypes = [
        HANDLE, ctypes.c_wchar_p, ctypes.c_void_p, ctypes.POINTER(DWORD), ctypes.c_void_p, ctypes.POINTER(DWORD),
    ]
    advapi32.RegQueryValueExW.restype = LONG
    advapi32.RegCloseKey.argtypes = [HANDLE]
    advapi32.RegCloseKey.restype = LONG

    _DLLS = (k32, setupapi, cfgmgr32, advapi32)
    return _DLLS


def _win_error(code):
    if hasattr(ctypes, 'WinError'):
        return ctypes.WinError(code)
    if code == 5:  # winerror.h ERROR_ACCESS_DENIED
        return PermissionError(code, f'Win32 error {code}')
    return OSError(code, f'Win32 error {code}')


def _usb_serial_from_devinst(cfgmgr32, devinst):
    """USB serial of a present COM port devnode: direct USB\\VID_...\\<serial>, or its parent for &MI_."""
    buf = ctypes.create_unicode_buffer(MAX_DEVICE_ID_LEN)
    if cfgmgr32.CM_Get_Device_IDW(devinst, buf, len(buf), 0) != CR_SUCCESS:
        return None
    parts = buf.value.split('\\')
    if len(parts) < 3 or parts[0].upper() != 'USB':
        return None
    if '&MI_' in parts[1].upper():
        parent = DWORD(0)
        if cfgmgr32.CM_Get_Parent(ctypes.byref(parent), devinst, 0) != CR_SUCCESS:
            return None
        if cfgmgr32.CM_Get_Device_IDW(parent.value, buf, len(buf), 0) != CR_SUCCESS:
            return None
        parts = buf.value.split('\\')
        if len(parts) < 3 or parts[0].upper() != 'USB' or '&MI_' in parts[1].upper():
            return None
    # Windows synthesizes instance IDs containing '&' (e.g. 5&1234&0&1) when a USB device has no iSerialNumber.
    return None if '&' in parts[2] else parts[2]


def _query_port_name(advapi32, hkey):
    val_type = DWORD(0)
    size = DWORD(0)
    if advapi32.RegQueryValueExW(hkey, 'PortName', None, ctypes.byref(val_type), None, ctypes.byref(size)) != 0:
        return None
    if val_type.value != REG_SZ or size.value < 2:
        return None
    buf = ctypes.create_unicode_buffer(size.value // 2 + 1)
    size.value = ctypes.sizeof(buf)
    if advapi32.RegQueryValueExW(hkey, 'PortName', None, ctypes.byref(val_type), buf, ctypes.byref(size)) != 0:
        return None
    port = buf.value.upper()
    return port if COM_NAME.fullmatch(port) else None


def _present_port_entries(api=None):
    """List of (port_name, usb_serial_or_none) for every currently present GUID_DEVCLASS_PORTS device."""
    hint = 'Select the installer serial port with --port'
    _, setupapi, cfgmgr32, advapi32 = _win32_dlls() if api is None else api
    hdev = setupapi.SetupDiGetClassDevsW(ctypes.byref(GUID_DEVCLASS_PORTS), None, None, DIGCF_PRESENT)
    if hdev in (None, INVALID_HANDLE_VALUE):
        raise RuntimeError(f'SetupDiGetClassDevsW failed (Win32 error {ctypes.get_last_error()}). {hint}')
    entries = []
    try:
        index = 0
        while True:
            info = SP_DEVINFO_DATA()
            info.cbSize = ctypes.sizeof(SP_DEVINFO_DATA)
            if not setupapi.SetupDiEnumDeviceInfo(hdev, index, ctypes.byref(info)):
                err = ctypes.get_last_error()
                if err != ERROR_NO_MORE_ITEMS:
                    raise RuntimeError(f'SetupDiEnumDeviceInfo failed (Win32 error {err}). {hint}')
                break
            index += 1
            hkey = setupapi.SetupDiOpenDevRegKey(hdev, ctypes.byref(info), DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ)
            if hkey in (None, INVALID_HANDLE_VALUE):
                continue
            try:
                port = _query_port_name(advapi32, hkey)
                if port is None:
                    continue
            finally:
                advapi32.RegCloseKey(hkey)
            entries.append((port, _usb_serial_from_devinst(cfgmgr32, info.DevInst)))
    finally:
        setupapi.SetupDiDestroyDeviceInfoList(hdev)
    return entries


def normalize_port(port):
    """Canonical uppercase COMx name (accepts COM4 or \\\\.\\COM4)."""
    return port.removeprefix('\\\\.\\').upper()


def port_exists(port, api=None):
    """True when `port` is among currently present GUID_DEVCLASS_PORTS devices."""
    target = normalize_port(port)
    return any(name == target for name, _ in _present_port_entries(api))


def installer_ports(serial=None, api=None):
    """Currently present COM ports whose USB device reports `serial` (all present COM ports if None)."""
    entries = _present_port_entries(api)
    if serial is None:
        return sorted({port for port, _ in entries})
    target = serial.lower()
    return sorted({port for port, dev_serial in entries if dev_serial and dev_serial.lower() == target})


class Win32Serial:
    """Raw 115200 8N1 Win32 COM port using FILE_FLAG_OVERLAPPED and exact deadline waits."""

    def __init__(self, port, k32=None):
        self._k32 = _win32_dlls()[0] if k32 is None else k32
        self._handle = INVALID_HANDLE_VALUE
        self._event = None
        # fileapi.h CreateFileW: ports above COM9 require the \\.\ device namespace prefix.
        device = port if port.startswith('\\\\.\\') else f'\\\\.\\{port}'
        handle = self._k32.CreateFileW(
            device, GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, None,
        )
        if handle in (None, INVALID_HANDLE_VALUE):
            raise _win_error(ctypes.get_last_error())
        try:
            if not self._k32.SetupComm(handle, RX_QUEUE_BYTES, IO_CHUNK_BYTES):
                raise _win_error(ctypes.get_last_error())
            dcb = DCB()
            dcb.DCBlength = ctypes.sizeof(DCB)
            if not self._k32.GetCommState(handle, ctypes.byref(dcb)):
                raise _win_error(ctypes.get_last_error())
            dcb.BaudRate = 115200
            dcb.fFlags = DCB_RAW_8N1_FLAGS
            dcb.ByteSize = 8
            dcb.Parity = NOPARITY
            dcb.StopBits = ONESTOPBIT
            if not self._k32.SetCommState(handle, ctypes.byref(dcb)):
                raise _win_error(ctypes.get_last_error())
            # winbase.h COMMTIMEOUTS: (MAXDWORD, MAXDWORD, MAXDWORD - 1) makes overlapped ReadFile return
            # buffered bytes immediately or wait atomically for the first arriving byte without WaitCommEvent;
            # actual deadlines are enforced by WaitForSingleObject + CancelIo.
            timeouts = COMMTIMEOUTS(MAXDWORD, MAXDWORD, MAXDWORD - 1, 0, 0)
            if not self._k32.SetCommTimeouts(handle, ctypes.byref(timeouts)):
                raise _win_error(ctypes.get_last_error())
            if not self._k32.PurgeComm(handle, PURGE_ALL):
                raise _win_error(ctypes.get_last_error())
            event = self._k32.CreateEventW(None, True, False, None)
            if not event:
                raise _win_error(ctypes.get_last_error())
        except Exception:
            self._k32.CloseHandle(handle)
            raise
        self._handle = handle
        self._event = event
        self._rx_buf = ctypes.create_string_buffer(IO_CHUNK_BYTES)

    def close(self):
        if self._event:
            self._k32.CloseHandle(self._event)
            self._event = None
        if self._handle not in (None, INVALID_HANDLE_VALUE):
            self._k32.CloseHandle(self._handle)
            self._handle = INVALID_HANDLE_VALUE

    def _cancel_and_reap(self, ov):
        self._k32.CancelIo(self._handle)
        transferred = DWORD(0)
        self._k32.GetOverlappedResult(self._handle, ctypes.byref(ov), ctypes.byref(transferred), True)

    def _wait_overlapped(self, ov, deadline, timeout_msg, io_msg):
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                self._cancel_and_reap(ov)
                raise TimeoutError(timeout_msg)
            # synchapi.h WaitForSingleObject: INFINITE (0xFFFFFFFF) disables timeout; cap each slice below it.
            wait_ms = min(INFINITE - 1, math.ceil(remaining * 1000))
            result = self._k32.WaitForSingleObject(self._event, wait_ms)
            if result == WAIT_OBJECT_0:
                transferred = DWORD(0)
                if not self._k32.GetOverlappedResult(self._handle, ctypes.byref(ov), ctypes.byref(transferred), False):
                    raise ConnectionError(f'{io_msg} (Win32 error {ctypes.get_last_error()})')
                return transferred.value
            if result == WAIT_TIMEOUT:
                if time.monotonic() < deadline:
                    continue
                self._cancel_and_reap(ov)
                raise TimeoutError(timeout_msg)
            self._cancel_and_reap(ov)
            raise ConnectionError(f'{io_msg} (Win32 wait {result:#x})')

    def write(self, data, deadline):
        raw = bytes(data)
        offset = 0
        total = len(raw)
        while offset < total:
            if time.monotonic() >= deadline:
                raise TimeoutError('Serial write timed out')
            piece = raw[offset:offset + IO_CHUNK_BYTES]
            if not self._k32.ResetEvent(self._event):
                raise ConnectionError(f'Installer serial write failed (Win32 error {ctypes.get_last_error()})')
            ov = OVERLAPPED(hEvent=self._event)
            written = DWORD(0)
            if not self._k32.WriteFile(self._handle, piece, len(piece), ctypes.byref(written), ctypes.byref(ov)):
                err = ctypes.get_last_error()
                if err != ERROR_IO_PENDING:
                    raise ConnectionError(f'Installer serial write failed (Win32 error {err})')
                count = self._wait_overlapped(ov, deadline, 'Serial write timed out', 'Installer serial write failed')
            else:
                count = written.value
            if count == 0:
                raise ConnectionError('Installer serial write made no progress')
            offset += count

    def read(self, deadline):
        errors = DWORD(0)
        stat = COMSTAT()
        while True:
            if not self._k32.ClearCommError(self._handle, ctypes.byref(errors), ctypes.byref(stat)):
                raise ConnectionError(f'Installer serial disconnected (Win32 error {ctypes.get_last_error()})')
            if errors.value & (CE_RXOVER | CE_OVERRUN):
                raise ConnectionError(f'Installer serial RX overrun (comm error {errors.value:#x})')
            if time.monotonic() >= deadline:
                raise TimeoutError('Serial response timed out')
            if not self._k32.ResetEvent(self._event):
                raise ConnectionError(f'Installer serial disconnected (Win32 error {ctypes.get_last_error()})')
            ov = OVERLAPPED(hEvent=self._event)
            nread = DWORD(0)
            if not self._k32.ReadFile(self._handle, self._rx_buf, len(self._rx_buf), ctypes.byref(nread), ctypes.byref(ov)):
                err = ctypes.get_last_error()
                if err != ERROR_IO_PENDING:
                    raise ConnectionError(f'Installer serial disconnected (Win32 error {err})')
                count = self._wait_overlapped(ov, deadline, 'Serial response timed out', 'Installer serial disconnected')
            else:
                count = nread.value
            if count > 0:
                return self._rx_buf.raw[:count]
