// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#ifndef DARWIN_IDENTITY_HOST_TEST
#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#endif

struct mailbox;
struct boot_bundle;

enum { DARWIN_IDENTITY_V1_BYTES = 32, DARWIN_IDENTITY_V2_BYTES = 64, DARWIN_SERIAL_LEN = 10,
       DARWIN_MLB_LEN = 17, DARWIN_ROM_LEN = 6, DARWIN_ADT_EXTRA_BYTES = 256 };

// This tablet's identity from EFI/DARWIN/IDENTITY.BIN (layout in DarwinBundle.c). Present is FALSE when the file is
// missing or invalid; the device tree then keeps the build's placeholders.
typedef struct {
    BOOLEAN Present;
    UINT8 Ecid[8];      // the property bytes of /chosen/unique-chip-id
    UINT8 WifiMac[6];   // /chosen/mac-address-wifi0
    UINT16 Version;
    CHAR8 Serial[11];   // ADT root /serial-number (NUL-terminated)
    CHAR8 Mlb[18];      // ADT root /mlb-serial-number and NVRAM MLB
} DEVICE_IDENTITY;

static inline UINT32 darwin_le32(const UINT8 *p) { return (UINT32)p[0] | ((UINT32)p[1]<<8) | ((UINT32)p[2]<<16) | ((UINT32)p[3]<<24); }
static inline VOID darwin_put_le32(UINT8 *p, UINT32 v) { p[0]=(UINT8)v; p[1]=(UINT8)(v>>8); p[2]=(UINT8)(v>>16); p[3]=(UINT8)(v>>24); }
static inline UINT64 darwin_rotl64(UINT64 x, UINTN n) { return (x << n) | (x >> (64U - n)); }
static inline BOOLEAN darwin_is_zero(const UINT8 *p, UINTN n) { UINT8 a = 0; for (UINTN i = 0; i < n; ++i) a |= p[i]; return !a; }
static inline UINT32 darwin_crc32(const UINT8 *d, UINTN n) {
    UINT32 c = 0xFFFFFFFFU;
    for (UINTN i = 0; i < n; ++i) { c ^= d[i]; for (UINTN b = 0; b < 8U; ++b) c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U))); }
    return ~c;
}
// SipHash-2-4 over an 8-byte message (Linux lib/siphash.c); matches tools/installer/identity.py.
static inline UINT64 darwin_siphash24_u64(UINT64 k0, UINT64 k1, UINT64 msg) {
    UINT64 v0 = 0x736f6d6570736575ULL ^ k0, v1 = 0x646f72616e646f6dULL ^ k1;
    UINT64 v2 = 0x6c7967656e657261ULL ^ k0, v3 = 0x7465646279746573ULL ^ k1, blks[2] = {msg, 8ULL << 56};
    for (UINTN pass = 0; pass < 3U; ++pass) {
        if (pass < 2U) v3 ^= blks[pass]; else v2 ^= 0xffULL;
        for (UINTN r = 0; r < (pass < 2U ? 2U : 4U); ++r) {
            v0 += v1; v1 = darwin_rotl64(v1, 13) ^ v0; v0 = darwin_rotl64(v0, 32); v2 += v3; v3 = darwin_rotl64(v3, 16) ^ v2;
            v0 += v3; v3 = darwin_rotl64(v3, 21) ^ v0; v2 += v1; v1 = darwin_rotl64(v1, 17) ^ v2; v2 = darwin_rotl64(v2, 32);
        }
        if (pass < 2U) v0 ^= blks[pass];
    }
    return v0 ^ v1 ^ v2 ^ v3;
}
static inline VOID darwin_identity_derive_fields(DEVICE_IDENTITY *out) {
    static const CHAR8 alpha[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    UINT64 k0 = (UINT64)darwin_le32(out->Ecid) | ((UINT64)darwin_le32(out->Ecid + 4) << 32);
    UINT64 k1 = (UINT64)darwin_le32(out->WifiMac) | ((UINT64)out->WifiMac[4] << 32) | ((UINT64)out->WifiMac[5] << 40);
    UINT64 s = darwin_siphash24_u64(k0, k1, 0x73657269616c3031ULL),
           ml = darwin_siphash24_u64(k0, k1, 0x6d6c626465723031ULL), mh = darwin_siphash24_u64(k0, k1, 0x6d6c626465723032ULL);
    for (UINTN i = 0; i < DARWIN_SERIAL_LEN; ++i) out->Serial[i] = alpha[(s >> (i * 5U)) & 31U];
    for (UINTN i = 0; i < DARWIN_MLB_LEN; ++i) out->Mlb[i] = alpha[(((i < 12U ? ml : mh) >> ((i % 12U) * 5U)) & 31U)];
    out->Serial[DARWIN_SERIAL_LEN] = '\0'; out->Mlb[DARWIN_MLB_LEN] = '\0';
}
static inline BOOLEAN darwin_identity_from_adt(const UINT8 ecid[8], const UINT8 mac[6], DEVICE_IDENTITY *out) {
    ZeroMem(out, sizeof(*out));
    if (!ecid || !mac || darwin_is_zero(ecid, 8) || (mac[0] & 1U) || darwin_is_zero(mac, 6)) return FALSE;
    CopyMem(out->Ecid, ecid, 8); CopyMem(out->WifiMac, mac, DARWIN_ROM_LEN); darwin_identity_derive_fields(out);
    out->Present = TRUE; return TRUE;
}
static inline const CHAR8 *darwin_identity_parse(const UINT8 *data, UINTN bytes, DEVICE_IDENTITY *out) {
    ZeroMem(out, sizeof(*out));
    if (bytes != DARWIN_IDENTITY_V1_BYTES && bytes != DARWIN_IDENTITY_V2_BYTES) return "size";
    UINT16 ver = (UINT16)(data[4] | ((UINT16)data[5] << 8));
    if (CompareMem(data, "DRID", 4) || data[6] || data[7] ||
        !((ver == 1U && bytes == DARWIN_IDENTITY_V1_BYTES) || (ver == 2U && bytes == DARWIN_IDENTITY_V2_BYTES))) return "format";
    if (darwin_crc32(data, bytes - 4U) != darwin_le32(data + bytes - 4U)) return "checksum";
    if (!darwin_is_zero(data + 22, 6)) return "format";
    if (darwin_is_zero(data + 8, 8)) return "ECID";
    if ((data[16] & 1U) || darwin_is_zero(data + 16, 6)) return "MAC";
    CopyMem(out->Ecid, data + 8, 8); CopyMem(out->WifiMac, data + 16, DARWIN_ROM_LEN); out->Version = ver;
    if (ver == 1U) {
        darwin_identity_derive_fields(out);
    } else {
        if (!darwin_is_zero(data + 55, 5)) return "format";
        for (UINTN i = 0; i < DARWIN_SERIAL_LEN; ++i)
            if (!((data[28+i] >= '0' && data[28+i] <= '9') || (data[28+i] >= 'A' && data[28+i] <= 'Z'))) return "serial";
        for (UINTN i = 0; i < DARWIN_MLB_LEN; ++i)
            if (!((data[38+i] >= '0' && data[38+i] <= '9') || (data[38+i] >= 'A' && data[38+i] <= 'Z'))) return "MLB";
        CopyMem(out->Serial, data + 28, DARWIN_SERIAL_LEN); CopyMem(out->Mlb, data + 38, DARWIN_MLB_LEN);
    }
    out->Present = TRUE; return NULL;
}
static inline UINT8 darwin_chrp_cksum(const UINT8 h[16]) {
    UINT32 s = h[0]; for (UINTN i = 2U; i < 16U; ++i) s += h[i];
    while (s > 255U) s = (s & 255U) + (s >> 8);
    return (UINT8)s;
}
// Writes 4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB and :ROM into CHRP common NVRAM and updates Adler-32
// (XNU iokit/Kernel/IONVRAM.cpp 0xFF byte-escape and Adler-32 format).
static inline BOOLEAN darwin_nvram_set_identity(UINT8 *nv, UINTN sz, const DEVICE_IDENTITY *id) {
    static const CHAR8 kMlb[] = "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB=";
    static const CHAR8 kRom[] = "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ROM=";
    if (!nv || !id || !id->Present || sz < 64U || sz > 65536U) return FALSE;
    if (nv[0] != 0x70U || nv[1] != darwin_chrp_cksum(nv) || nv[2] != 2U || nv[3] || CompareMem(nv+4, "nvram\0\0\0\0\0\0\0", 12) ||
        nv[32] != 0x70U || nv[33] != darwin_chrp_cksum(nv+32) || CompareMem(nv+36, "common\0\0\0\0\0\0", 12)) return FALSE;
    UINTN cb = ((UINTN)nv[34] | ((UINTN)nv[35] << 8)) * 16U;
    if (cb <= 16U || cb > sz - 32U) return FALSE;
    UINTN end = 32U + cb, cur = 48U, n = 0; BOOLEAN has_mlb = FALSE, has_rom = FALSE;
    while (cur < end && nv[cur]) {
        UINTN nul = cur; while (nul < end && nv[nul]) ++nul;
        if (nul >= end) return FALSE;
        if (nul - cur >= sizeof(kMlb) - 1U && !CompareMem(nv + cur, kMlb, sizeof(kMlb) - 1U)) has_mlb = TRUE;
        if (nul - cur >= sizeof(kRom) - 1U && !CompareMem(nv + cur, kRom, sizeof(kRom) - 1U)) has_rom = TRUE;
        cur = nul + 1U;
    }
    UINT8 add[160];
    if (!has_mlb) { CopyMem(add+n, kMlb, sizeof(kMlb)-1U); n+=sizeof(kMlb)-1U; CopyMem(add+n, id->Mlb, DARWIN_MLB_LEN); n+=DARWIN_MLB_LEN; add[n++]=0; }
    if (!has_rom) {
        CopyMem(add + n, kRom, sizeof(kRom) - 1U); n += sizeof(kRom) - 1U;
        for (UINTN i = 0; i < DARWIN_ROM_LEN; ++i) {
            UINT8 b = id->WifiMac[i];
            if (b == 0x00U || b == 0xFFU) { add[n++] = 0xFFU; add[n++] = b ? 0x81U : 0x01U; } else add[n++] = b;
        }
        add[n++] = 0;
    }
    if (n) { if (n >= end - cur) return FALSE; CopyMem(nv + cur, add, n); ZeroMem(nv + cur + n, end - (cur + n)); }
    UINT32 s1 = 1U, s2 = 0U;
    for (UINTN i = 20U; i < sz; ++i) { s1 = (s1 + nv[i]) % 65521U; s2 = (s2 + s1) % 65521U; }
    darwin_put_le32(nv + 16, (s2 << 16) | s1); return TRUE;
}
static inline BOOLEAN darwin_adt_prop(const UINT8 *t, UINTN n, UINTN pos, UINTN *vl, UINTN *pad) {
    if (pos + 36U > n) return FALSE;
    UINTN l = darwin_le32(t + pos + 32U), p = (l + 3U) & ~(UINTN)3U;
    if (l > n - pos - 36U || p > n - pos - 36U) return FALSE;
    *vl = l; *pad = p; return TRUE;
}
// Inserts or replaces a property on ADT root (/). Apple Silicon publishes both serial-number and mlb-serial-number at root.
static inline BOOLEAN darwin_adt_set_root_property(UINT8 *t, UINTN *tlen, UINTN cap,
                                                   const CHAR8 *key, const UINT8 *val, UINTN vlen) {
    UINTN klen = 0, pl, pad, pos = 8U;
    while (key[klen] && klen < 32U) ++klen;
    if (!t || !tlen || !klen || klen >= 32U || *tlen < 8U || *tlen > cap || vlen > cap) return FALSE;
    UINTN props = darwin_le32(t), np = (vlen + 3U) & ~(UINTN)3U, old_span = 0, new_span = 36U + np;
    for (UINTN i = 0; i < props; ++i) {
        if (!darwin_adt_prop(t, *tlen, pos, &pl, &pad)) return FALSE;
        if (!CompareMem(t + pos, key, klen + 1U)) { old_span = 36U + pad; break; }
        pos += 36U + pad;
    }
    if (new_span > old_span && new_span - old_span > cap - *tlen) return FALSE;
    if (new_span != old_span) CopyMem(t + pos + new_span, t + pos + old_span, *tlen - (pos + old_span));
    ZeroMem(t + pos, new_span); CopyMem(t + pos, key, klen); darwin_put_le32(t + pos + 32U, (UINT32)vlen);
    if (vlen) CopyMem(t + pos + 36U, val, vlen);
    if (!old_span) darwin_put_le32(t, (UINT32)(props + 1U));
    *tlen = *tlen - old_span + new_span; return TRUE;
}
#ifndef DARWIN_IDENTITY_HOST_TEST

// Feeds the Gunyah watchdog: EFI_SUCCESS when the hypervisor accepted it.
EFI_STATUS DarwinPingWatchdog(VOID);

#define DARWIN_PREV_BUNDLE_PATH L"\\EFI\\DARWIN\\BOOT.PREV.BIN"

// Reads only EFI/DARWIN/IDENTITY.BIN from a FAT volume (used when booting an embedded RAM bundle with an ESP).
VOID DarwinReadIdentity(struct mailbox *Box, EFI_HANDLE VolumeHandle, DEVICE_IDENTITY *Identity);

// Reads BundlePath (EFI/DARWIN/BOOT.BIN when NULL or empty) and the identity from the volume into allocated pages.
EFI_STATUS DarwinReadBundle(
    struct mailbox *Box,
    EFI_HANDLE VolumeHandle,
    CONST CHAR16 *BundlePath,
    const struct boot_bundle **Out,
    UINTN *OutPages,
    DEVICE_IDENTITY *Identity);
#endif
