// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reads the DarwinBoot bundle and this tablet's identity from a FAT volume, and provides the pure-C v2 identity
// parser, CHRP NVRAM variable writer and ADT root property upsert helper.
#ifndef DARWIN_IDENTITY_HOST_TEST
#include "DarwinBundle.h"
#include "Handoff.h"
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/SimpleFileSystem.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t UINTN;
typedef char CHAR8;
typedef bool BOOLEAN;
typedef void VOID;
#define TRUE true
#define FALSE false
static inline VOID CopyMem(VOID *dst, const VOID *src, UINTN len) { if (len) memmove(dst, src, len); }
static inline VOID ZeroMem(VOID *dst, UINTN len) { if (len) memset(dst, 0, len); }
static inline int CompareMem(const VOID *a, const VOID *b, UINTN len) { return memcmp(a, b, len); }
#include "DarwinBundle.h"
#endif

static UINT32 darwin_le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static VOID darwin_put_le32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
    p[2] = (UINT8)(v >> 16);
    p[3] = (UINT8)(v >> 24);
}

static BOOLEAN darwin_is_zero(const UINT8 *p, UINTN n)
{
    UINT8 a = 0;
    for (UINTN i = 0; i < n; ++i) a |= p[i];
    return !a;
}

static UINT32 darwin_crc32(const UINT8 *d, UINTN n)
{
    UINT32 c = 0xFFFFFFFFU;
    for (UINTN i = 0; i < n; ++i) {
        c ^= d[i];
        for (UINTN b = 0; b < 8U; ++b) c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
    }
    return ~c;
}

static BOOLEAN darwin_is_upper_alnum(UINT8 b)
{
    return (b >= '0' && b <= '9') || (b >= 'A' && b <= 'Z');
}

// EFI/DARWIN/IDENTITY.BIN, written by the host installer (tools/installer/identity.py); 64 bytes (v2 only):
//    0  magic "DRID"
//    4  version, u16 little-endian: 2
//    6  zero (2 bytes)
//    8  ECID: /chosen/unique-chip-id (little-endian u64), not all zero
//   16  Wi-Fi MAC (and NVRAM ROM), first byte first: unicast, not all zero
//   22  zero (6 bytes)
//   28  serial number: 10 uppercase ASCII alphanumeric characters
//   38  MLB: 17 uppercase ASCII alphanumeric characters
//   55  zero (5 bytes)
//   60  CRC-32 (IEEE 802.3) of bytes 0-59, u32 little-endian
// The values identify this tablet: the checkpoints say whether the file was used, never what it holds.
const CHAR8 *darwin_identity_parse(const UINT8 *data, UINTN bytes, DEVICE_IDENTITY *out)
{
    ZeroMem(out, sizeof(*out));
    if (!data || bytes != DARWIN_IDENTITY_V2_BYTES) return "size";
    UINT16 ver = (UINT16)(data[4] | ((UINT16)data[5] << 8));
    if (CompareMem(data, "DRID", 4) || ver != 2U || data[6] || data[7]) return "format";
    if (darwin_crc32(data, DARWIN_IDENTITY_V2_BYTES - 4U) != darwin_le32(data + DARWIN_IDENTITY_V2_BYTES - 4U))
        return "checksum";
    if (!darwin_is_zero(data + 22, 6) || !darwin_is_zero(data + 55, 5)) return "format";
    if (darwin_is_zero(data + 8, 8)) return "ECID";
    if ((data[16] & 1U) || darwin_is_zero(data + 16, 6)) return "MAC";
    for (UINTN i = 0; i < DARWIN_SERIAL_LEN; ++i)
        if (!darwin_is_upper_alnum(data[28U + i])) return "serial";
    for (UINTN i = 0; i < DARWIN_MLB_LEN; ++i)
        if (!darwin_is_upper_alnum(data[38U + i])) return "MLB";
    CopyMem(out->Ecid, data + 8, 8);
    CopyMem(out->WifiMac, data + 16, DARWIN_ROM_LEN);
    CopyMem(out->Serial, data + 28, DARWIN_SERIAL_LEN);
    CopyMem(out->Mlb, data + 38, DARWIN_MLB_LEN);
    out->Serial[DARWIN_SERIAL_LEN] = '\0';
    out->Mlb[DARWIN_MLB_LEN] = '\0';
    out->Present = TRUE;
    return NULL;
}

static UINT8 darwin_chrp_cksum(const UINT8 h[16])
{
    UINT32 s = h[0];
    for (UINTN i = 2U; i < 16U; ++i) s += h[i];
    while (s > 255U) s = (s & 255U) + (s >> 8);
    return (UINT8)s;
}

static UINT32 darwin_adler32(const UINT8 *d, UINTN n)
{
    UINT32 s1 = 1U, s2 = 0U;
    for (UINTN i = 0; i < n; ++i) {
        s1 = (s1 + d[i]) % 65521U;
        s2 = (s2 + s1) % 65521U;
    }
    return (s2 << 16) | s1;
}

// Parses a CHRP NVRAM image (/chosen/nvram-proxy-data), replaces an existing variable or inserts a new one in the
// "common" partition using XNU iokit/Kernel/IONVRAM.cpp 0xFF byte escaping, and updates the Adler-32 over nv[20..sz).
// On parse failure or insufficient bank space, leaves nv untouched and returns FALSE.
BOOLEAN darwin_nvram_set_var(UINT8 *nv, UINTN sz, const CHAR8 *name, const UINT8 *val, UINTN vlen)
{
    if (!nv || !name || !name[0] || (!val && vlen) || sz < 64U || sz > 65536U) return FALSE;
    UINTN nlen = 0;
    while (name[nlen]) {
        if (name[nlen] == '=' || nlen >= sz) return FALSE;
        ++nlen;
    }
    // Validate CHRP "nvram" header (32 bytes = 2 blocks; signature 0x70, checksum at +1, Adler-32 at +16).
    if (nv[0] != 0x70U || nv[1] != darwin_chrp_cksum(nv) || nv[2] != 2U || nv[3] ||
        CompareMem(nv + 4, "nvram\0\0\0\0\0\0\0", 12) ||
        darwin_adler32(nv + 20U, sz - 20U) != darwin_le32(nv + 16U))
        return FALSE;

    // Locate the "common" partition while validating partition framing.
    UINTN data_start = 0, data_end = 0;
    for (UINTN off = 32U; off < sz; ) {
        if (sz - off < 16U) return FALSE;
        const UINT8 *hdr = nv + off;
        if ((hdr[0] != 0x70U && hdr[0] != 0x7FU) || hdr[1] != darwin_chrp_cksum(hdr)) return FALSE;
        UINTN plen = ((UINTN)hdr[2] | ((UINTN)hdr[3] << 8)) * 16U;
        if (plen < 16U || plen > sz - off) return FALSE;
        if (!CompareMem(hdr + 4, "common\0\0\0\0\0\0", 12)) {
            if (hdr[0] != 0x70U || data_start || plen <= 16U) return FALSE;
            data_start = off + 16U;
            data_end = off + plen;
        }
        off += plen;
    }
    if (!data_start) return FALSE;

    // Parse every NUL-terminated key=value entry in "common" before mutating a single byte.
    UINTN cur = data_start, match_start = 0, match_end = 0;
    BOOLEAN found = FALSE;
    while (cur < data_end && nv[cur]) {
        UINTN nul = cur, eq = 0;
        while (nul < data_end && nv[nul]) {
            if (!eq && nv[nul] == '=') eq = nul;
            ++nul;
        }
        if (nul >= data_end || eq <= cur) return FALSE;
        if (eq - cur == nlen && !CompareMem(nv + cur, name, nlen)) {
            if (found) return FALSE;
            found = TRUE;
            match_start = cur;
            match_end = nul + 1U;
        }
        cur = nul + 1U;
    }
    if (!darwin_is_zero(nv + cur, data_end - cur)) return FALSE;
    UINTN used_end = cur;
    UINTN bank_cap = data_end - data_start;

    // Compute exact escaped length and check capacity (must keep at least one terminating 0x00 byte).
    UINTN esc_len = 0;
    for (UINTN i = 0; i < vlen; ++i) {
        UINTN step = (val[i] == 0x00U || val[i] == 0xFFU) ? 2U : 1U;
        if (step > bank_cap - esc_len) return FALSE;
        esc_len += step;
    }
    if (nlen + 2U > bank_cap - esc_len) return FALSE;
    UINTN new_entry = nlen + 1U + esc_len + 1U;
    UINTN old_entry = found ? (match_end - match_start) : 0U;
    UINTN used_before = used_end - data_start;
    if (new_entry > bank_cap - (used_before - old_entry)) return FALSE;
    UINTN new_used = used_before - old_entry + new_entry;
    if (new_used >= bank_cap) return FALSE;

    // Commit in-place: shift tail when replacing with a different length, write entry, zero remainder.
    UINTN write_at = found ? match_start : used_end;
    if (found && new_entry != old_entry)
        CopyMem(nv + match_start + new_entry, nv + match_end, used_end - match_end);
    CopyMem(nv + write_at, name, nlen);
    UINTN p = write_at + nlen;
    nv[p++] = '=';
    for (UINTN i = 0; i < vlen; ++i) {
        UINT8 b = val[i];
        if (b == 0x00U || b == 0xFFU) {
            nv[p++] = 0xFFU;
            nv[p++] = b ? 0x81U : 0x01U;
        } else {
            nv[p++] = b;
        }
    }
    nv[p++] = 0;
    ZeroMem(nv + data_start + new_used, data_end - (data_start + new_used));

    // Recompute Adler-32 over nv[20..sz) and store little-endian at nv[16..19].
    darwin_put_le32(nv + 16, darwin_adler32(nv + 20U, sz - 20U));
    return TRUE;
}

static BOOLEAN darwin_adt_prop(const UINT8 *t, UINTN n, UINTN pos, UINTN *vl, UINTN *pad)
{
    if (pos + 36U > n) return FALSE;
    UINTN l = darwin_le32(t + pos + 32U), p = (l + 3U) & ~(UINTN)3U;
    if (l > n - pos - 36U || p > n - pos - 36U) return FALSE;
    *vl = l;
    *pad = p;
    return TRUE;
}

// Inserts or replaces a property on ADT root (/). Apple Silicon publishes both serial-number and mlb-serial-number
// at root.
BOOLEAN darwin_adt_set_root_property(UINT8 *t, UINTN *tlen, UINTN cap,
                                     const CHAR8 *key, const UINT8 *val, UINTN vlen)
{
    UINTN klen = 0, pl, pad, pos = 8U;
    if (!t || !tlen || !key || (!val && vlen)) return FALSE;
    while (key[klen] && klen < 32U) ++klen;
    if (!klen || klen >= 32U || *tlen < 8U || *tlen > cap || vlen > cap) return FALSE;
    UINTN props = darwin_le32(t), np = (vlen + 3U) & ~(UINTN)3U, old_span = 0, new_span = 36U + np;
    for (UINTN i = 0; i < props; ++i) {
        if (!darwin_adt_prop(t, *tlen, pos, &pl, &pad)) return FALSE;
        if (!CompareMem(t + pos, key, klen + 1U)) {
            old_span = 36U + pad;
            break;
        }
        pos += 36U + pad;
    }
    if (new_span > old_span && new_span - old_span > cap - *tlen) return FALSE;
    if (new_span != old_span) CopyMem(t + pos + new_span, t + pos + old_span, *tlen - (pos + old_span));
    ZeroMem(t + pos, new_span);
    CopyMem(t + pos, key, klen);
    darwin_put_le32(t + pos + 32U, (UINT32)vlen);
    if (vlen) CopyMem(t + pos + 36U, val, vlen);
    if (!old_span) darwin_put_le32(t, (UINT32)(props + 1U));
    *tlen = *tlen - old_span + new_span;
    return TRUE;
}

#ifndef DARWIN_IDENTITY_HOST_TEST
EFI_STATUS DarwinPingWatchdog(VOID)
{
    // Gunyah watchdog PING, the same SMC32 function used by the arm64 entry.
    ARM_SMC_ARGS args = {0};
    args.Arg0 = 0x86000007U;
    ArmCallSmc(&args);
    return (UINT32)args.Arg0 == 0 ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

static VOID FileMark(struct mailbox *box, const CHAR8 *name, UINT64 value)
{
    CHAR8 line[92];
    AsciiSPrint(line, sizeof(line), "ESP %a=%Lx ticks=%Lu\n", name, value, counter() - box->armed_at);
    checkpoint(box, line);
}

static VOID ReadIdentity(struct mailbox *box, EFI_FILE_PROTOCOL *root, DEVICE_IDENTITY *identity)
{
    EFI_FILE_PROTOCOL *file;
    UINT8 data[DARWIN_IDENTITY_V2_BYTES + 1];
    UINTN read = sizeof(data);
    CHAR8 line[64];
    EFI_STATUS status = root->Open(root, &file, L"\\EFI\\DARWIN\\IDENTITY.BIN", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(status)) {
        AsciiSPrint(line, sizeof(line), "ESP identity absent status=%Lx\n", (UINT64)status);
        checkpoint(box, line);
        return;
    }
    status = file->Read(file, &read, data);
    file->Close(file);
    const CHAR8 *problem = EFI_ERROR(status) ? "read" : darwin_identity_parse(data, read, identity);
    if (problem) {
        AsciiSPrint(line, sizeof(line), "ESP identity ignored: %a\n", problem);
        checkpoint(box, line);
        return;
    }
    checkpoint(box, "ESP identity v2 loaded\n");
}

static VOID ReadIdentityFromHandle(struct mailbox *box, EFI_HANDLE handle, DEVICE_IDENTITY *identity)
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    EFI_FILE_PROTOCOL *root = NULL;
    if (!handle || EFI_ERROR(gBS->HandleProtocol(handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&fs)) ||
        EFI_ERROR(fs->OpenVolume(fs, &root)))
        return;
    ReadIdentity(box, root, identity);
    root->Close(root);
}

VOID DarwinReadIdentity(struct mailbox *box, EFI_HANDLE volumeHandle, DEVICE_IDENTITY *identity)
{
    ZeroMem(identity, sizeof(*identity));
    if (volumeHandle) {
        ReadIdentityFromHandle(box, volumeHandle, identity);
        return;
    }
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    if (EFI_ERROR(gBS->LocateHandleBuffer(ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &count, &handles)))
        return;
    for (UINTN i = 0; i < count && !identity->Present; ++i)
        ReadIdentityFromHandle(box, handles[i], identity);
    FreePool(handles);
}

static EFI_STATUS ReadBundle(struct mailbox *box, EFI_FILE_PROTOCOL *file, const struct boot_bundle **out, UINTN *outPages)
{
    UINT64 fileSize;
    EFI_STATUS status = file->SetPosition(file, MAX_UINT64);
    if (!EFI_ERROR(status)) status = file->GetPosition(file, &fileSize);
    if (!EFI_ERROR(status)) status = file->SetPosition(file, 0);
    if (EFI_ERROR(status)) return status;
    FileMark(box, "size", fileSize);
    struct boot_bundle header;
    if (fileSize < sizeof(header) || fileSize > MAX_UINTN - EFI_PAGE_MASK) return EFI_BAD_BUFFER_SIZE;
    UINTN read = sizeof(header);
    status = file->Read(file, &read, &header);
    if (EFI_ERROR(status)) return status;
    if (read != sizeof(header)) return EFI_END_OF_FILE;
    FileMark(box, "header", read);
    // Each length is u32; widening before addition covers their full sum.
    UINT64 wanted = (UINT64)sizeof(header) + header.kernel_bytes + header.tree_bytes +
                    header.seed_bytes + header.trust_bytes;
    if (wanted != fileSize || !header.kernel_bytes || !header.tree_bytes ||
        !ScanMem8(header.command_line, sizeof(header.command_line), 0))
        return EFI_COMPROMISED_DATA;
    UINTN pages = EFI_SIZE_TO_PAGES((UINTN)fileSize);
    FileMark(box, "pages", pages);
    struct boot_bundle *buffer = AllocatePages(pages);
    FileMark(box, "allocation", (UINTN)buffer);
    if (!buffer) return EFI_OUT_OF_RESOURCES;
    CopyMem(buffer, &header, sizeof(header));
    UINTN pos = sizeof(header);
    UINT64 pingAt = counter(), interval = frequency() * 10;
    UINTN nextMark = 0;
    while (pos < fileSize) {
        // Complete bounded reads before feeding the 30 s bark / 32 s bite.
        // A stalled request cannot prolong the firmware watchdog.
        UINTN count = MIN((UINTN)fileSize - pos, (UINTN)SIZE_1MB);
        read = count;
        status = file->Read(file, &read, (UINT8 *)buffer + pos);
        if (!EFI_ERROR(status) && read != count) status = EFI_END_OF_FILE;
        if (EFI_ERROR(status)) break;
        pos += read;
        if (pos >= nextMark || pos == fileSize) {
            FileMark(box, "read", pos);
            nextMark = ((pos / SIZE_32MB) + 1) * SIZE_32MB;
        }
        if (counter() - pingAt >= interval) {
            status = DarwinPingWatchdog();
            if (EFI_ERROR(status)) break;
            pingAt = counter();
        }
    }
    if (EFI_ERROR(status)) {
        FreePages(buffer, pages);
    } else {
        *out = buffer;
        if (outPages) *outPages = pages;
    }
    return status;
}

EFI_STATUS DarwinReadBundle(
    struct mailbox *box,
    EFI_HANDLE volumeHandle,
    CONST CHAR16 *bundlePath,
    const struct boot_bundle **out,
    UINTN *outPages,
    DEVICE_IDENTITY *identity)
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    EFI_FILE_PROTOCOL *root = NULL;
    EFI_FILE_PROTOCOL *file = NULL;
    CONST CHAR16 *path = (bundlePath && bundlePath[0]) ? bundlePath : L"\\EFI\\DARWIN\\BOOT.BIN";

    *out = NULL;
    if (outPages) *outPages = 0;
    ZeroMem(identity, sizeof(*identity));
    if (!volumeHandle) return EFI_NOT_FOUND;

    EFI_STATUS status = gBS->HandleProtocol(volumeHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&fs);
    if (!EFI_ERROR(status)) status = fs->OpenVolume(fs, &root);
    if (EFI_ERROR(status)) return status;

    ReadIdentity(box, root, identity);
    status = root->Open(root, &file, (CHAR16 *)path, EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR(status)) {
        checkpoint(box, "ESP file open\n");
        status = DarwinPingWatchdog();
        FileMark(box, "first ping", status);
        if (!EFI_ERROR(status)) status = ReadBundle(box, file, out, outPages);
        FileMark(box, "reader returned", status);
        EFI_STATUS closed = file->Close(file);
        FileMark(box, "file closed", closed);
        if (!EFI_ERROR(status)) status = closed;
    }
    root->Close(root);
    return status;
}
#endif
