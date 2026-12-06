# SPDX-License-Identifier: BSD-2-Clause-Patent
"""This tablet's identity on the ESP: the ECID and Wi-Fi address the loader writes into the Apple device tree.

The build carries placeholders for both, so one bundle installs on any number of tablets. XNU derives the
hardware UUID (IOPlatformUUID) and the Bluetooth address from /chosen/unique-chip-id; the Wi-Fi drivers take
/chosen/mac-address-wifi0. The file layout, 32 bytes, read by boot/darwin/DarwinBundle.c:

  offset  bytes  field
       0      4  magic "DRID"
       4      2  version, little-endian: 1
       6      2  zero
       8      8  ECID: the property bytes of /chosen/unique-chip-id (a little-endian u64), not all zero
      16      6  Wi-Fi MAC, first byte first: unicast, not all zero
      22      6  zero
      28      4  CRC-32 (IEEE 802.3, as zlib.crc32) of bytes 0-27, little-endian

Version 2 (64 bytes, version = 2) replaces bytes 28-31 with a 10-char serial (28..37), 17-char MLB (38..54),
5 zero bytes (55..59), and CRC-32 over bytes 0-59 at 60..63; ROM uses the 6-byte Wi-Fi MAC.
"""
import secrets
import struct
import zlib

FILE = 'EFI/DARWIN/IDENTITY.BIN'
MAGIC = b'DRID'
VERSION, VERSION_V2, BYTES, BYTES_V2, SERIAL_LEN, MLB_LEN = 1, 2, 32, 64, 10, 17
ALPHABET = '0123456789ABCDEFGHJKMNPQRSTVWXYZ'
_VALID = frozenset(b'0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ')


def _siphash24_u64(k0, k1, msg):
    """SipHash-2-4 over an 8-byte message (Linux lib/siphash.c; matches boot/darwin/DarwinBundle.h)."""
    m = (1 << 64) - 1
    v0, v1, v2, v3 = 0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1
    for blk, rounds in ((msg, 2), (8 << 56, 2), (None, 4)):
        if blk is None: v2 ^= 0xff
        else: v3 ^= blk
        for _ in range(rounds):
            v0 = (v0 + v1) & m; v1 = (((v1 << 13) | (v1 >> 51)) & m) ^ v0; v0 = ((v0 << 32) | (v0 >> 32)) & m
            v2 = (v2 + v3) & m; v3 = (((v3 << 16) | (v3 >> 48)) & m) ^ v2
            v0 = (v0 + v3) & m; v3 = (((v3 << 21) | (v3 >> 43)) & m) ^ v0
            v2 = (v2 + v1) & m; v1 = (((v1 << 17) | (v1 >> 47)) & m) ^ v2; v2 = ((v2 << 32) | (v2 >> 32)) & m
        if blk is not None: v0 ^= blk
    return v0 ^ v1 ^ v2 ^ v3


def _derive(ecid, mac, tags, length):
    pack(ecid, mac)
    k0, k1 = struct.unpack('<Q', ecid)[0], int.from_bytes(mac, 'little')
    w = [_siphash24_u64(k0, k1, tag) for tag in tags]
    return ''.join(ALPHABET[(w[i // 12] >> ((i % 12) * 5)) & 31] for i in range(length))

def derive_serial(ecid, mac): return _derive(ecid, mac, (0x73657269616c3031,), SERIAL_LEN)
def derive_mlb(ecid, mac): return _derive(ecid, mac, (0x6d6c626465723031, 0x6d6c626465723032), MLB_LEN)

def _check_token(value, length, label):
    raw = value.encode('ascii') if isinstance(value, str) else bytes(value)
    if len(raw) != length or any(b not in _VALID for b in raw):
        raise ValueError(f'The {label} must be {length} uppercase ASCII alphanumeric characters')
    return raw

def pack(ecid, mac):
    if len(ecid) != 8 or not any(ecid):
        raise ValueError('The ECID must be 8 bytes, not all zero')
    if len(mac) != 6 or mac[0] & 1 or not any(mac):
        raise ValueError('The Wi-Fi MAC must be a 6-byte unicast address')
    body = MAGIC + struct.pack('<HH', VERSION, 0) + bytes(ecid) + bytes(mac) + bytes(6)
    return body + struct.pack('<I', zlib.crc32(body))

def pack_v2(ecid, mac, serial=None, mlb=None):
    pack(ecid, mac)
    s = _check_token(derive_serial(ecid, mac) if serial is None else serial, SERIAL_LEN, 'serial')
    m = _check_token(derive_mlb(ecid, mac) if mlb is None else mlb, MLB_LEN, 'MLB')
    body = MAGIC + struct.pack('<HH', VERSION_V2, 0) + bytes(ecid) + bytes(mac) + bytes(6) + s + m + bytes(5)
    return body + struct.pack('<I', zlib.crc32(body))

def unpack_details(data):
    """(version, ECID, MAC, serial, MLB, ROM) of a valid v1 or v2 file; ValueError otherwise."""
    if len(data) not in (BYTES, BYTES_V2) or data[:4] != MAGIC: raise ValueError('Not a valid identity file')
    ver, res = struct.unpack_from('<HH', data, 4)
    end = len(data) - 4
    if res or (ver, len(data)) not in ((VERSION, BYTES), (VERSION_V2, BYTES_V2)): raise ValueError('Unsupported version')
    if struct.unpack_from('<I', data, end)[0] != zlib.crc32(data[:end]) or any(data[22:28]): raise ValueError('Bad CRC')
    ecid, mac = bytes(data[8:16]), bytes(data[16:22])
    pack(ecid, mac)
    if ver == VERSION: return ver, ecid, mac, derive_serial(ecid, mac), derive_mlb(ecid, mac), mac
    if any(data[55:60]): raise ValueError('Identity file v2 padding must be zero')
    return (ver, ecid, mac, _check_token(data[28:38], SERIAL_LEN, 'serial').decode('ascii'),
            _check_token(data[38:55], MLB_LEN, 'MLB').decode('ascii'), mac)

def unpack(data):
    """(ECID, MAC) of a valid v1 or v2 file; ValueError otherwise."""
    return unpack_details(data)[1:3]


def generate():
    """A random v2 identity with OS-entropy ECID, locally administered unicast MAC/ROM, serial and MLB."""
    ecid = bytes(8)
    while not any(ecid):
        ecid = secrets.token_bytes(8)
    mac = bytearray(secrets.token_bytes(6))
    mac[0] = (mac[0] | 0x02) & ~0x01
    return pack_v2(ecid, bytes(mac), ''.join(secrets.choice(ALPHABET) for _ in range(SERIAL_LEN)),
                   ''.join(secrets.choice(ALPHABET) for _ in range(MLB_LEN)))
