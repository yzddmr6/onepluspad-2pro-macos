// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for IDENTITY.BIN v1/v2 parsing, SipHash-2-4 derivation, CHRP NVRAM injection, and ADT upsert.
#include <assert.h>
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

#define DARWIN_IDENTITY_HOST_TEST 1
#include "DarwinBundle.h"

static void put_u32(UINT8 *p, UINT32 v) { darwin_put_le32(p, v); }

static UINTN append_prop(UINT8 *buf, UINTN off, const char *name, const void *val, UINT32 len)
{
    memset(buf + off, 0, 32);
    size_t nl = strlen(name);
    assert(nl < 32);
    memcpy(buf + off, name, nl);
    put_u32(buf + off + 32, len);
    UINTN pad = (len + 3U) & ~(UINTN)3U;
    memset(buf + off + 36, 0, pad);
    if (len) memcpy(buf + off + 36, val, len);
    return off + 36U + pad;
}

static void build_chrp_nvram(UINT8 *img, UINTN sz)
{
    memset(img, 0, sz);
    // Header 0: "nvram" (32 bytes = 2 blocks)
    img[0] = 0x70; img[2] = 2; img[3] = 0;
    memcpy(img + 4, "nvram", 5);
    img[1] = darwin_chrp_cksum(img);
    // Header 1 at 32: "common" (16 + 2048 = 2064 bytes = 129 blocks)
    UINTN cblocks = (16U + 2048U) / 16U;
    img[32] = 0x70; img[34] = (UINT8)(cblocks & 0xffU); img[35] = (UINT8)(cblocks >> 8);
    memcpy(img + 36, "common", 6);
    img[33] = darwin_chrp_cksum(img + 32);
    // Header 2 at 2096: "free"
    UINTN foff = 32U + 16U + 2048U;
    UINTN fblocks = (sz - foff) / 16U;
    img[foff] = 0x70; img[foff + 2] = (UINT8)(fblocks & 0xffU); img[foff + 3] = (UINT8)(fblocks >> 8);
    memcpy(img + foff + 4, "free", 4);
    img[foff + 1] = darwin_chrp_cksum(img + foff);
    // Initial Adler-32 over [20..sz)
    UINT32 s1 = 1U, s2 = 0U;
    for (UINTN i = 20U; i < sz; ++i) { s1 = (s1 + img[i]) % 65521U; s2 = (s2 + s1) % 65521U; }
    put_u32(img + 16, (s2 << 16) | s1);
}

static UINTN xnu_unescape_chrp(const UINT8 *in, UINTN len, UINT8 *out, UINTN cap)
{
    UINTN n = 0;
    for (UINTN i = 0; i < len;) {
        UINT8 b = in[i++];
        if (b == 0xFFU) {
            assert(i < len);
            UINT8 ctrl = in[i++];
            assert(ctrl != 0x00U);
            UINTN cnt = ctrl & 0x7FU;
            UINT8 v = (ctrl & 0x80U) ? 0xFFU : 0x00U;
            assert(n + cnt <= cap);
            memset(out + n, v, cnt);
            n += cnt;
        } else {
            assert(n < cap);
            out[n++] = b;
        }
    }
    return n;
}

static BOOLEAN walk_adt(const UINT8 *t, UINTN n, UINTN *pos, UINTN d)
{
    if (d > 32U || *pos + 8U > n) return FALSE;
    UINTN p = darwin_le32(t + *pos), c = darwin_le32(t + *pos + 4U), l = 0, pad = 0;
    *pos += 8U;
    for (UINTN i = 0; i < p; ++i) { if (!darwin_adt_prop(t, n, *pos, &l, &pad)) return FALSE; *pos += 36U + pad; }
    for (UINTN i = 0; i < c; ++i) if (!walk_adt(t, n, pos, d + 1U)) return FALSE;
    return TRUE;
}

static const UINT8 *find_adt_root_prop(const UINT8 *tree, UINTN tlen, const char *key, UINTN *out_len)
{
    UINTN pos = 8U, props = darwin_le32(tree), pl = 0, pad = 0;
    for (UINTN i = 0; i < props; ++i) {
        assert(darwin_adt_prop(tree, tlen, pos, &pl, &pad));
        if (strcmp((const char *)(tree + pos), key) == 0) { *out_len = pl; return tree + pos + 36U; }
        pos += 36U + pad;
    }
    return NULL;
}

static void test_identity_v1_v2(void)
{
    // Official SipHash-2-4 8-byte vector (key 00..0f, msg 00..07).
    assert(darwin_siphash24_u64(0x0706050403020100ULL, 0x0f0e0d0c0b0a0908ULL, 0x0706050403020100ULL) ==
           0x93f5f5799a932462ULL);

    // Exact Python parity v1 blob (ecid=0102030405060708, mac=0200ff345678).
    const UINT8 v1[32] = {
        0x44,0x52,0x49,0x44, 0x01,0x00, 0x00,0x00,
        0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,
        0x02,0x00,0xff,0x34,0x56,0x78,
        0x00,0x00,0x00,0x00,0x00,0x00,
        0x39,0xa1,0x13,0xa0
    };
    DEVICE_IDENTITY id;
    assert(darwin_identity_parse(v1, sizeof(v1), &id) == NULL);
    assert(id.Present && id.Version == 1U);
    assert(memcmp(id.Ecid, v1 + 8, 8) == 0);
    assert(memcmp(id.WifiMac, v1 + 16, 6) == 0);
    assert(strcmp(id.Serial, "6V1SFJQC5N") == 0);
    assert(strcmp(id.Mlb, "MF0011MG5PA90HWD7") == 0);

    // Embedded fallback derivation from ADT ECID + Wi-Fi MAC matches v1 derivation bit-for-bit.
    DEVICE_IDENTITY adt_id;
    assert(darwin_identity_from_adt(v1 + 8, v1 + 16, &adt_id));
    assert(adt_id.Present && adt_id.Version == 0U);
    assert(strcmp(adt_id.Serial, id.Serial) == 0);
    assert(strcmp(adt_id.Mlb, id.Mlb) == 0);
    const UINT8 zero8[8] = {0}, mcast[6] = {0x03, 0, 0, 0, 0, 1};
    assert(!darwin_identity_from_adt(zero8, v1 + 16, &adt_id) && !adt_id.Present);
    assert(!darwin_identity_from_adt(v1 + 8, mcast, &adt_id) && !adt_id.Present);
    assert(!darwin_identity_from_adt(v1 + 8, zero8, &adt_id) && !adt_id.Present);

    // Exact Python parity v2 blob.
    const UINT8 v2[64] = {
        0x44,0x52,0x49,0x44, 0x02,0x00, 0x00,0x00,
        0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,
        0x02,0x00,0xff,0x34,0x56,0x78,
        0x00,0x00,0x00,0x00,0x00,0x00,
        'A','B','C','D','E','F','G','H','1','2',
        '1','2','3','4','5','6','7','8','9','0','A','B','C','D','E','F','G',
        0x00,0x00,0x00,0x00,0x00,
        0x41,0xb7,0x02,0xec
    };
    assert(darwin_identity_parse(v2, sizeof(v2), &id) == NULL);
    assert(id.Present && id.Version == 2U);
    assert(strcmp(id.Serial, "ABCDEFGH12") == 0);
    assert(strcmp(id.Mlb, "1234567890ABCDEFG") == 0);

    // Every single byte flip in v1 or v2 must fail.
    UINT8 mut[65];
    for (UINTN i = 0; i < 32U; ++i) {
        memcpy(mut, v1, 32U);
        mut[i] ^= 1U;
        assert(darwin_identity_parse(mut, 32U, &id) != NULL && !id.Present);
    }
    for (UINTN i = 0; i < 64U; ++i) {
        memcpy(mut, v2, 64U);
        mut[i] ^= 1U;
        assert(darwin_identity_parse(mut, 64U, &id) != NULL && !id.Present);
    }
    // Wrong sizes and invalid fields with recomputed CRC.
    assert(strcmp(darwin_identity_parse(v1, 31U, &id), "size") == 0);
    assert(strcmp(darwin_identity_parse(v2, 63U, &id), "size") == 0);
    assert(strcmp(darwin_identity_parse(mut, 65U, &id), "size") == 0);

    memcpy(mut, v2, 64U); mut[28] = 'a'; put_u32(mut + 60, darwin_crc32(mut, 60U));
    assert(strcmp(darwin_identity_parse(mut, 64U, &id), "serial") == 0);

    memcpy(mut, v2, 64U); mut[40] = '-'; put_u32(mut + 60, darwin_crc32(mut, 60U));
    assert(strcmp(darwin_identity_parse(mut, 64U, &id), "MLB") == 0);

    memcpy(mut, v2, 64U); mut[55] = 1U; put_u32(mut + 60, darwin_crc32(mut, 60U));
    assert(strcmp(darwin_identity_parse(mut, 64U, &id), "format") == 0);

    memcpy(mut, v2, 64U); memset(mut + 8, 0, 8); put_u32(mut + 60, darwin_crc32(mut, 60U));
    assert(strcmp(darwin_identity_parse(mut, 64U, &id), "ECID") == 0);

    memcpy(mut, v2, 64U); mut[16] |= 1U; put_u32(mut + 60, darwin_crc32(mut, 60U));
    assert(strcmp(darwin_identity_parse(mut, 64U, &id), "MAC") == 0);

    // Collision-free deterministic derivation across 256 distinct tablets.
    char serials[256][11], mlbs[256][18];
    for (UINTN i = 0; i < 256U; ++i) {
        UINT8 b[32];
        memcpy(b, v1, 32U);
        put_u32(b + 8, (UINT32)(i + 1U));
        b[17] = (UINT8)i;
        put_u32(b + 28, darwin_crc32(b, 28U));
        assert(darwin_identity_parse(b, 32U, &id) == NULL && id.Present);
        memcpy(serials[i], id.Serial, 11);
        memcpy(mlbs[i], id.Mlb, 18);
        for (UINTN j = 0; j < i; ++j) {
            assert(strcmp(serials[i], serials[j]) != 0);
            assert(strcmp(mlbs[i], mlbs[j]) != 0);
        }
    }
}

static void test_chrp_nvram(void)
{
    DEVICE_IDENTITY id;
    memset(&id, 0, sizeof(id));
    id.Present = TRUE; id.Version = 2U;
    // MAC deliberately includes 0x00 and 0xFF to test XNU IODTNVRAM 0xFF RLE escaping.
    const UINT8 mac[6] = {0x02, 0x00, 0xFF, 0x34, 0x56, 0x00};
    memcpy(id.WifiMac, mac, 6);
    memcpy(id.Mlb, "1234567890ABCDEFG", 18);

    UINT8 nv[8192];
    build_chrp_nvram(nv, sizeof(nv));
    // Pre-seed an existing variable in common partition to verify preservation.
    const char existing[] = "boot-args=-v";
    memcpy(nv + 48, existing, sizeof(existing));
    assert(darwin_nvram_set_identity(nv, sizeof(nv), &id));

    // Verify Adler-32 matches independent calculation.
    UINT32 s1 = 1U, s2 = 0U;
    for (UINTN i = 20U; i < sizeof(nv); ++i) { s1 = (s1 + nv[i]) % 65521U; s2 = (s2 + s1) % 65521U; }
    assert(darwin_le32(nv + 16) == ((s2 << 16) | s1));

    // Parse entries in common partition [48..2096).
    const UINT8 *p = nv + 48;
    assert(strcmp((const char *)p, "boot-args=-v") == 0);
    p += strlen((const char *)p) + 1;
    assert(strcmp((const char *)p, "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB=1234567890ABCDEFG") == 0);
    p += strlen((const char *)p) + 1;
    const char rom_prefix[] = "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ROM=";
    assert(memcmp(p, rom_prefix, sizeof(rom_prefix) - 1U) == 0);
    const UINT8 *raw_rom = p + sizeof(rom_prefix) - 1U;
    UINTN esc_len = strlen((const char *)raw_rom);
    assert(esc_len == 9U); // 3 normal bytes + 3 escaped pairs (0x00, 0xFF, 0x00)
    UINT8 decoded[16];
    assert(xnu_unescape_chrp(raw_rom, esc_len, decoded, sizeof(decoded)) == 6U);
    assert(memcmp(decoded, mac, 6) == 0);
    p += strlen((const char *)p) + 1;
    assert(*p == 0);

    // Idempotency: second call does not duplicate entries or change buffer.
    UINT8 snap[8192];
    memcpy(snap, nv, sizeof(nv));
    assert(darwin_nvram_set_identity(nv, sizeof(nv), &id));
    assert(memcmp(snap, nv, sizeof(nv)) == 0);

    // Reject corrupted header, short buffer, and full common partition.
    UINT8 bad[8192];
    memcpy(bad, nv, sizeof(bad)); bad[1] ^= 1U;
    assert(!darwin_nvram_set_identity(bad, sizeof(bad), &id));
    assert(!darwin_nvram_set_identity(nv, 32U, &id));

    build_chrp_nvram(bad, sizeof(bad));
    memset(bad + 48, 'x', 2040);
    bad[48 + 2040] = 0;
    assert(!darwin_nvram_set_identity(bad, sizeof(bad), &id));
}

static void test_adt_upsert(void)
{
    // Build ADT: root (2 props, 3 kids: "dummy" with 1 child, "chosen" with 1 child, "tail").
    UINT8 tree[1024];
    memset(tree, 0, sizeof(tree));
    UINTN off = 0;
    put_u32(tree + off, 2); put_u32(tree + off + 4, 3); off += 8;
    off = append_prop(tree, off, "name", "device-tree", 12);
    off = append_prop(tree, off, "model", "Mac17,11", 9);
    // Child 0: dummy (1 prop, 1 nested child) to verify /chosen lookup skips subtrees cleanly.
    put_u32(tree + off, 1); put_u32(tree + off + 4, 1); off += 8;
    off = append_prop(tree, off, "name", "dummy", 6);
    put_u32(tree + off, 1); put_u32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "nested", 7);
    // Child 1: chosen (2 props, 1 child)
    put_u32(tree + off, 2); put_u32(tree + off + 4, 1); off += 8;
    off = append_prop(tree, off, "name", "chosen", 7);
    const UINT8 ecid[8] = {1,2,3,4,5,6,7,8};
    off = append_prop(tree, off, "unique-chip-id", ecid, 8);
    put_u32(tree + off, 1); put_u32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "memory-map", 11);
    // Child 2: tail
    put_u32(tree + off, 1); put_u32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "tail", 5);

    UINTN tlen = off, cap = off + DARWIN_ADT_EXTRA_BYTES;
    assert(cap <= sizeof(tree));

    // Insert root serial-number and root mlb-serial-number (matching Apple Silicon IODeviceTree:/).
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "serial-number", (const UINT8 *)"ABCDEFGH12", 11U));
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number", (const UINT8 *)"1234567890ABCDEFG", 18U));
    assert(tlen == off + 48U + 56U);
    assert(darwin_le32(tree) == 4U);

    UINTN len = 0;
    const UINT8 *v = find_adt_root_prop(tree, tlen, "serial-number", &len);
    assert(v && len == 11U && strcmp((const char *)v, "ABCDEFGH12") == 0);
    v = find_adt_root_prop(tree, tlen, "mlb-serial-number", &len);
    assert(v && len == 18U && strcmp((const char *)v, "1234567890ABCDEFG") == 0);
    // Trailing structure (/dummy, /chosen, /tail) remains intact and walkable.
    UINTN walk = 0;
    assert(walk_adt(tree, tlen, &walk, 0) && walk == tlen);

    // Replace existing property in-place (same size, growing, shrinking).
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "serial-number", (const UINT8 *)"ZZZZZZZZ99", 11U));
    v = find_adt_root_prop(tree, tlen, "serial-number", &len);
    assert(v && len == 11U && strcmp((const char *)v, "ZZZZZZZZ99") == 0);
    UINTN before_grow = tlen;
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number", (const UINT8 *)"LONGERMLBVALUE0123456789", 25U));
    assert(tlen == before_grow + 8U);
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number", (const UINT8 *)"1234567890ABCDEFG", 18U));
    assert(tlen == before_grow);
    walk = 0;
    assert(walk_adt(tree, tlen, &walk, 0) && walk == tlen);

    // Reject capacity overflow, empty/overlong keys, and truncated ADT.
    assert(!darwin_adt_set_root_property(tree, &tlen, tlen + 16U, "extra-key", (const UINT8 *)"x", 2U));
    assert(!darwin_adt_set_root_property(tree, &tlen, cap, "", (const UINT8 *)"x", 2U));
    assert(!darwin_adt_set_root_property(tree, &tlen, cap, "01234567890123456789012345678901", (const UINT8 *)"x", 2U));
    UINTN trunc = 4U;
    assert(!darwin_adt_set_root_property(tree, &trunc, cap, "k", (const UINT8 *)"v", 2U));
}

int main(void)
{
    test_identity_v1_v2();
    test_chrp_nvram();
    test_adt_upsert();
    return 0;
}
