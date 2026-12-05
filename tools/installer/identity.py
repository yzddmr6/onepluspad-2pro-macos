# SPDX-License-Identifier: BSD-2-Clause-Patent
"""This tablet's identity on the ESP: ECID, Wi-Fi MAC/ROM, serial number and MLB.

Invariant: changing ECID invalidates all Apple-side state tied to this tablet
(IOPlatformUUID, Bluetooth link keys, Data Protection Keychain, FairPlay/ADI
state), so update must never regenerate ECID when an identity file exists.

The build carries placeholders, so one bundle installs on any number of tablets.
XNU derives IOPlatformUUID and the Bluetooth address from /chosen/unique-chip-id;
the Wi-Fi drivers read /chosen/mac-address-wifi0; DarwinLoader also publishes
root /serial-number, /mlb-serial-number, and CHRP NVRAM MLB/ROM (ROM reuses the
6-byte Wi-Fi MAC).

Version 2 layout (64 bytes), read by boot/darwin/DarwinBundle.c:

  offset  bytes  field
       0      4  magic "DRID"
       4      2  version, little-endian: 2
       6      2  zero
       8      8  ECID: /chosen/unique-chip-id (little-endian u64), not all zero
      16      6  Wi-Fi MAC (and NVRAM ROM), first byte first: unicast, not all zero
      22      6  zero
      28     10  serial number: 10 uppercase ASCII alphanumeric characters
      38     17  MLB: 17 uppercase ASCII alphanumeric characters
      55      5  zero
      60      4  CRC-32 (IEEE 802.3, as zlib.crc32) of bytes 0-59, little-endian
"""
import secrets
import struct
import zlib

FILE = 'EFI/DARWIN/IDENTITY.BIN'
MAGIC = b'DRID'
VERSION = 2
VERSION_V1 = 1
BYTES = 64
BYTES_V1 = 32
SERIAL_LEN = 10
MLB_LEN = 17
ALPHABET = '0123456789ABCDEFGHJKMNPQRSTVWXYZ'
_VALID = frozenset(b'0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ')


def _check_ecid_mac(ecid, mac):
    if len(ecid) != 8 or not any(ecid):
        raise ValueError('The ECID must be 8 bytes, not all zero')
    if len(mac) != 6 or mac[0] & 1 or not any(mac):
        raise ValueError('The Wi-Fi MAC must be a 6-byte unicast address')


def _check_token(value, length, label):
    raw = value.encode('ascii') if isinstance(value, str) else bytes(value)
    if len(raw) != length or any(b not in _VALID for b in raw):
        raise ValueError(f'The {label} must be {length} uppercase ASCII alphanumeric characters')
    return raw


def _random_token(length):
    return ''.join(secrets.choice(ALPHABET) for _ in range(length))


def pack(ecid, mac, serial, mlb):
    """Pack a 64-byte version 2 IDENTITY.BIN record."""
    _check_ecid_mac(ecid, mac)
    serial_bytes = _check_token(serial, SERIAL_LEN, 'serial')
    mlb_bytes = _check_token(mlb, MLB_LEN, 'MLB')
    body = (MAGIC + struct.pack('<HH', VERSION, 0) + bytes(ecid) + bytes(mac)
            + bytes(6) + serial_bytes + mlb_bytes + bytes(5))
    return body + struct.pack('<I', zlib.crc32(body))


def unpack(data):
    """Return (ECID, MAC, serial, MLB) of a valid v2 file; ValueError otherwise."""
    if len(data) != BYTES or data[:4] != MAGIC:
        raise ValueError('Not a version 2 identity file')
    ver, res = struct.unpack_from('<HH', data, 4)
    if ver != VERSION or res or any(data[22:28]) or any(data[55:60]):
        raise ValueError('Not a version 2 identity file')
    if struct.unpack_from('<I', data, 60)[0] != zlib.crc32(data[:60]):
        raise ValueError('Identity file checksum differs')
    ecid, mac = bytes(data[8:16]), bytes(data[16:22])
    _check_ecid_mac(ecid, mac)
    serial = _check_token(data[28:38], SERIAL_LEN, 'serial').decode('ascii')
    mlb = _check_token(data[38:55], MLB_LEN, 'MLB').decode('ascii')
    return ecid, mac, serial, mlb


def _unpack_v1(data):
    if len(data) != BYTES_V1 or data[:4] != MAGIC:
        raise ValueError('Not a version 1 identity file')
    ver, res = struct.unpack_from('<HH', data, 4)
    if ver != VERSION_V1 or res or any(data[22:28]):
        raise ValueError('Not a version 1 identity file')
    if struct.unpack_from('<I', data, 28)[0] != zlib.crc32(data[:28]):
        raise ValueError('Identity file checksum differs')
    ecid, mac = bytes(data[8:16]), bytes(data[16:22])
    _check_ecid_mac(ecid, mac)
    return ecid, mac


def ensure(existing=None):
    """Return a valid 64-byte v2 identity, keeping every existing field and filling missing ones.

    - None: generate random ECID, locally administered unicast MAC, serial and MLB.
    - Valid v2: return unchanged.
    - Valid v1: preserve ECID and MAC, generate random serial and MLB, return v2.
    - Anything else: raise ValueError (never silently regenerate ECID).
    """
    if existing is None:
        ecid = bytes(8)
        while not any(ecid):
            ecid = secrets.token_bytes(8)
        mac = bytearray(secrets.token_bytes(6))
        mac[0] = (mac[0] | 0x02) & ~0x01
        return pack(ecid, bytes(mac), _random_token(SERIAL_LEN), _random_token(MLB_LEN))
    raw = bytes(existing)
    if len(raw) == BYTES:
        unpack(raw)
        return raw
    if len(raw) == BYTES_V1:
        ecid, mac = _unpack_v1(raw)
        return pack(ecid, mac, _random_token(SERIAL_LEN), _random_token(MLB_LEN))
    raise ValueError('Existing identity file has an unrecognized size or format')
