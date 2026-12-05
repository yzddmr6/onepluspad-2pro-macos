// SPDX-License-Identifier: BSD-2-Clause-Patent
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

#ifndef DARWIN_IDENTITY_HOST_TEST
#define DARWIN_IDENTITY_HOST_TEST
#endif
#include "DarwinBundle.h"

static UINT32 get_le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static void put_le32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
    p[2] = (UINT8)(v >> 16);
    p[3] = (UINT8)(v >> 24);
}

static UINT32 crc32_ieee(const UINT8 *d, UINTN n)
{
    UINT32 c = 0xFFFFFFFFU;
    for (UINTN i = 0; i < n; ++i) {
        c ^= d[i];
        for (UINTN b = 0; b < 8U; ++b) c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
    }
    return ~c;
}

static UINT32 adler32_check(const UINT8 *d, UINTN n)
{
    UINT32 s1 = 1U, s2 = 0U;
    for (UINTN i = 0; i < n; ++i) {
        s1 = (s1 + d[i]) % 65521U;
        s2 = (s2 + s1) % 65521U;
    }
    return (s2 << 16) | s1;
}

static void chrp_header(UINT8 *dst, UINT8 sig, const char *name, UINTN size)
{
    memset(dst, 0, 16);
    dst[0] = sig;
    dst[2] = (UINT8)((size / 16U) & 0xFFU);
    dst[3] = (UINT8)((size / 16U) >> 8);
    memcpy(dst + 4, name, strlen(name));
    UINT32 s = dst[0];
    for (UINTN i = 2U; i < 16U; ++i) s += dst[i];
    while (s > 255U) s = (s & 255U) + (s >> 8);
    dst[1] = (UINT8)s;
}

static void build_chrp_nvram(UINT8 *nv, UINTN sz, UINT8 free_sig)
{
    memset(nv, 0, sz);
    chrp_header(nv, 0x70U, "nvram", 32U);
    chrp_header(nv + 32U, 0x70U, "common", 16U + 2048U);
    UINTN free_at = 32U + 16U + 2048U;
    chrp_header(nv + free_at, free_sig, "free", sz - free_at);
    put_le32(nv + 16U, adler32_check(nv + 20U, sz - 20U));
}

// Mirror of XNU iokit/Kernel/IONVRAM.cpp unescapeBytesToData().
static UINTN xnu_unescape_chrp(const UINT8 *in, UINTN in_len, UINT8 *out, UINTN out_cap)
{
    UINTN pos = 0;
    for (UINTN i = 0; i < in_len; ) {
        if (in[i] == 0xFFU) {
            assert(i + 1U < in_len);
            UINT8 ctrl = in[i + 1U];
            UINT8 val = (ctrl & 0x80U) ? 0xFFU : 0x00U;
            UINTN cnt = ctrl & 0x7FU;
            assert(cnt > 0 && pos + cnt <= out_cap);
            for (UINTN k = 0; k < cnt; ++k) out[pos++] = val;
            i += 2U;
        } else {
            assert(pos < out_cap);
            out[pos++] = in[i++];
        }
    }
    return pos;
}

static const UINT8 *find_nvram_raw(const UINT8 *nv, const char *name, UINTN *raw_len)
{
    UINTN nlen = strlen(name);
    UINTN cur = 48U, end = 48U + 2048U;
    while (cur < end && nv[cur]) {
        UINTN nul = cur;
        while (nul < end && nv[nul]) ++nul;
        assert(nul < end);
        if (nul - cur > nlen && memcmp(nv + cur, name, nlen) == 0 && nv[cur + nlen] == '=') {
            *raw_len = nul - (cur + nlen + 1U);
            return nv + cur + nlen + 1U;
        }
        cur = nul + 1U;
    }
    return NULL;
}

static void pack_v2(UINT8 out[64], const UINT8 ecid[8], const UINT8 mac[6], const char *serial, const char *mlb)
{
    memset(out, 0, 64);
    memcpy(out, "DRID", 4);
    out[4] = 2U;
    memcpy(out + 8, ecid, 8);
    memcpy(out + 16, mac, 6);
    memcpy(out + 28, serial, 10);
    memcpy(out + 38, mlb, 17);
    put_le32(out + 60, crc32_ieee(out, 60));
}

static void test_identity_v2(void)
{
    const UINT8 ecid[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    const UINT8 mac[6] = {0x02, 0x00, 0xFF, 0x10, 0x00, 0x42};
    const char *serial = "C02ABCDEF1";
    const char *mlb = "C021234567890ABCD";

    UINT8 v2[64];
    pack_v2(v2, ecid, mac, serial, mlb);
    DEVICE_IDENTITY id;
    assert(darwin_identity_parse(v2, sizeof(v2), &id) == NULL);
    assert(id.Present);
    assert(memcmp(id.Ecid, ecid, 8) == 0);
    assert(memcmp(id.WifiMac, mac, 6) == 0);
    assert(strcmp(id.Serial, serial) == 0);
    assert(strcmp(id.Mlb, mlb) == 0);

    // Every single byte flip must be rejected.
    for (UINTN i = 0; i < sizeof(v2); ++i) {
        UINT8 bad[64];
        memcpy(bad, v2, sizeof(v2));
        bad[i] ^= 0x01U;
        assert(darwin_identity_parse(bad, sizeof(bad), &id) != NULL);
        assert(!id.Present);
    }

    // Loader rejects 32-byte v1 records (host installer upgrades v1 -> v2 beforehand).
    UINT8 v1[32] = {0};
    memcpy(v1, "DRID", 4);
    v1[4] = 1U;
    memcpy(v1 + 8, ecid, 8);
    memcpy(v1 + 16, mac, 6);
    put_le32(v1 + 28, crc32_ieee(v1, 28));
    assert(strcmp(darwin_identity_parse(v1, sizeof(v1), &id), "size") == 0);
    assert(!id.Present);

    // Reject wrong version, non-zero padding, zero ECID, multicast/zero MAC, non-upper-alnum serial/MLB.
    UINT8 bad[64];
    memcpy(bad, v2, 64); bad[4] = 1U; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "format") == 0);

    memcpy(bad, v2, 64); bad[22] = 1U; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "format") == 0);

    memcpy(bad, v2, 64); bad[55] = 1U; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "format") == 0);

    memcpy(bad, v2, 64); memset(bad + 8, 0, 8); put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "ECID") == 0);

    memcpy(bad, v2, 64); bad[16] |= 1U; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "MAC") == 0);

    memcpy(bad, v2, 64); memset(bad + 16, 0, 6); put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "MAC") == 0);

    memcpy(bad, v2, 64); bad[28] = 'a'; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "serial") == 0);

    memcpy(bad, v2, 64); bad[38] = '-'; put_le32(bad + 60, crc32_ieee(bad, 60));
    assert(strcmp(darwin_identity_parse(bad, 64, &id), "MLB") == 0);
}

static void test_chrp_nvram(void)
{
    static const char kMlbKey[] = "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB";
    static const char kRomKey[] = "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ROM";
    static const char kBootArgs[] = "-v keepsyms=1 debug=0x144";
    const char *mlb1 = "C021234567890ABCD";
    const char *mlb2 = "C029999999999ZZZZ";
    const UINT8 rom[6] = {0x02, 0x00, 0xFF, 0x10, 0x00, 0x42};

    // Exercise both 0x70 (empty_nvram_proxy) and 0x7F (standard CHRP free) trailing partition signatures.
    for (UINTN pass = 0; pass < 2; ++pass) {
        UINT8 nv[8192];
        build_chrp_nvram(nv, sizeof(nv), pass == 0 ? 0x70U : 0x7FU);

        // Pre-populate boot-args and verify it remains byte-for-byte untouched across inserts and replacements.
        assert(darwin_nvram_set_var(nv, sizeof(nv), "boot-args", (const UINT8 *)kBootArgs, strlen(kBootArgs)));
        assert(get_le32(nv + 16U) == adler32_check(nv + 20U, sizeof(nv) - 20U));
        UINTN ba_len = 0;
        const UINT8 *ba_before = find_nvram_raw(nv, "boot-args", &ba_len);
        assert(ba_before && ba_len == strlen(kBootArgs));
        UINT8 ba_saved[64];
        memcpy(ba_saved, ba_before, ba_len);

        // Insert MLB and ROM (ROM exercises 0x00 and 0xFF escaping).
        assert(darwin_nvram_set_var(nv, sizeof(nv), kMlbKey, (const UINT8 *)mlb1, 17U));
        assert(darwin_nvram_set_var(nv, sizeof(nv), kRomKey, rom, sizeof(rom)));
        assert(get_le32(nv + 16U) == adler32_check(nv + 20U, sizeof(nv) - 20U));

        UINTN len = 0;
        const UINT8 *raw = find_nvram_raw(nv, kMlbKey, &len);
        assert(raw && len == 17U && memcmp(raw, mlb1, 17U) == 0);

        raw = find_nvram_raw(nv, kRomKey, &len);
        assert(raw && len == 9U); // 3 normal bytes + 3 escaped pairs (0x00, 0xFF, 0x00)
        UINT8 decoded[16];
        assert(xnu_unescape_chrp(raw, len, decoded, sizeof(decoded)) == 6U);
        assert(memcmp(decoded, rom, 6U) == 0);

        // boot-args is byte-for-byte unchanged.
        const UINT8 *ba_after = find_nvram_raw(nv, "boot-args", &len);
        assert(ba_after && len == ba_len && memcmp(ba_after, ba_saved, ba_len) == 0);

        // Replace MLB (same length, then grow, then shrink); boot-args and ROM stay exact.
        assert(darwin_nvram_set_var(nv, sizeof(nv), kMlbKey, (const UINT8 *)mlb2, 17U));
        raw = find_nvram_raw(nv, kMlbKey, &len);
        assert(raw && len == 17U && memcmp(raw, mlb2, 17U) == 0);

        const char *long_mlb = "LONGERMLBVALUE0123456789EXTRA";
        assert(darwin_nvram_set_var(nv, sizeof(nv), kMlbKey, (const UINT8 *)long_mlb, strlen(long_mlb)));
        raw = find_nvram_raw(nv, kMlbKey, &len);
        assert(raw && len == strlen(long_mlb) && memcmp(raw, long_mlb, len) == 0);

        assert(darwin_nvram_set_var(nv, sizeof(nv), kMlbKey, (const UINT8 *)mlb1, 17U));
        raw = find_nvram_raw(nv, kMlbKey, &len);
        assert(raw && len == 17U && memcmp(raw, mlb1, 17U) == 0);

        raw = find_nvram_raw(nv, kRomKey, &len);
        assert(raw && xnu_unescape_chrp(raw, len, decoded, sizeof(decoded)) == 6U && memcmp(decoded, rom, 6U) == 0);
        ba_after = find_nvram_raw(nv, "boot-args", &len);
        assert(ba_after && len == ba_len && memcmp(ba_after, ba_saved, ba_len) == 0);
        assert(get_le32(nv + 16U) == adler32_check(nv + 20U, sizeof(nv) - 20U));

        // Idempotent rewrite produces an identical image.
        UINT8 snap[8192];
        memcpy(snap, nv, sizeof(nv));
        assert(darwin_nvram_set_var(nv, sizeof(nv), kMlbKey, (const UINT8 *)mlb1, 17U));
        assert(memcmp(snap, nv, sizeof(nv)) == 0);

        // Overlong value rejected and leaves image byte-for-byte untouched.
        UINT8 huge[2048];
        memset(huge, 'A', sizeof(huge));
        assert(!darwin_nvram_set_var(nv, sizeof(nv), "overflow", huge, sizeof(huge)));
        assert(memcmp(snap, nv, sizeof(nv)) == 0);

        // Exact boundary: bank_cap = 2048 requires at least one trailing 0x00 sentinel byte.
        UINT8 full[8192];
        build_chrp_nvram(full, sizeof(full), 0x70U);
        UINT8 exact_ok[2043]; // "k=" (2) + 2043 + '\0' (1) = 2046 < 2048 (leaves 2 trailing NULs)
        memset(exact_ok, 'x', sizeof(exact_ok));
        assert(darwin_nvram_set_var(full, sizeof(full), "k", exact_ok, sizeof(exact_ok)));
        memcpy(snap, full, sizeof(full));
        // Inserting even a 1-byte variable now exceeds bank_cap - 1 and must leave full untouched.
        assert(!darwin_nvram_set_var(full, sizeof(full), "m", (const UINT8 *)"1", 1U));
        assert(memcmp(snap, full, sizeof(full)) == 0);
        // Replacing "k" with 2045 bytes ("k=" + 2045 + '\0' == 2048, no trailing NUL) is rejected cleanly.
        UINT8 too_big[2045];
        memset(too_big, 'y', sizeof(too_big));
        assert(!darwin_nvram_set_var(full, sizeof(full), "k", too_big, sizeof(too_big)));
        assert(memcmp(snap, full, sizeof(full)) == 0);

        // Reject parse failures and leave buffer byte-for-byte untouched.
        UINT8 bad[8192];
        // Bad Adler-32.
        memcpy(bad, nv, sizeof(nv));
        bad[16] ^= 1U;
        memcpy(snap, bad, sizeof(bad));
        assert(!darwin_nvram_set_var(bad, sizeof(bad), "x", (const UINT8 *)"1", 1U));
        assert(memcmp(snap, bad, sizeof(bad)) == 0);

        // Bad header checksum.
        memcpy(bad, nv, sizeof(nv));
        bad[1] ^= 1U;
        memcpy(snap, bad, sizeof(bad));
        assert(!darwin_nvram_set_var(bad, sizeof(bad), "x", (const UINT8 *)"1", 1U));
        assert(memcmp(snap, bad, sizeof(bad)) == 0);

        // Malformed entry (missing '=') with valid Adler-32.
        build_chrp_nvram(bad, sizeof(bad), 0x70U);
        memcpy(bad + 48U, "noequals", 8U);
        put_le32(bad + 16U, adler32_check(bad + 20U, sizeof(bad) - 20U));
        memcpy(snap, bad, sizeof(bad));
        assert(!darwin_nvram_set_var(bad, sizeof(bad), "x", (const UINT8 *)"1", 1U));
        assert(memcmp(snap, bad, sizeof(bad)) == 0);

        // Non-zero trailing garbage after terminator with valid Adler-32.
        build_chrp_nvram(bad, sizeof(bad), 0x70U);
        bad[48U + 100U] = 0x55U;
        put_le32(bad + 16U, adler32_check(bad + 20U, sizeof(bad) - 20U));
        memcpy(snap, bad, sizeof(bad));
        assert(!darwin_nvram_set_var(bad, sizeof(bad), "x", (const UINT8 *)"1", 1U));
        assert(memcmp(snap, bad, sizeof(bad)) == 0);

        // Short buffer and invalid keys.
        memcpy(snap, nv, sizeof(nv));
        assert(!darwin_nvram_set_var(nv, 32U, "x", (const UINT8 *)"1", 1U));
        assert(!darwin_nvram_set_var(nv, sizeof(nv), "", (const UINT8 *)"1", 1U));
        assert(!darwin_nvram_set_var(nv, sizeof(nv), "bad=key", (const UINT8 *)"1", 1U));
        assert(memcmp(snap, nv, sizeof(nv)) == 0);
    }
}

static UINTN append_prop(UINT8 *buf, UINTN off, const char *key, const void *val, UINTN vlen)
{
    UINTN pad = (vlen + 3U) & ~(UINTN)3U;
    memset(buf + off, 0, 36U + pad);
    memcpy(buf + off, key, strlen(key));
    put_le32(buf + off + 32U, (UINT32)vlen);
    if (vlen) memcpy(buf + off + 36U, val, vlen);
    return off + 36U + pad;
}

static const UINT8 *find_adt_root_prop(const UINT8 *t, UINTN n, const char *key, UINTN *vlen)
{
    UINTN props = get_le32(t), pos = 8U;
    for (UINTN i = 0; i < props; ++i) {
        UINTN l = get_le32(t + pos + 32U), pad = (l + 3U) & ~(UINTN)3U;
        assert(pos + 36U + pad <= n);
        if (strcmp((const char *)(t + pos), key) == 0) {
            *vlen = l;
            return t + pos + 36U;
        }
        pos += 36U + pad;
    }
    return NULL;
}

static BOOLEAN walk_adt(const UINT8 *t, UINTN n, UINTN *pos, UINTN depth)
{
    if (depth > 8U || *pos + 8U > n) return FALSE;
    UINTN props = get_le32(t + *pos), kids = get_le32(t + *pos + 4U);
    *pos += 8U;
    for (UINTN i = 0; i < props; ++i) {
        if (*pos + 36U > n) return FALSE;
        UINTN l = get_le32(t + *pos + 32U), pad = (l + 3U) & ~(UINTN)3U;
        if (pad > n - *pos - 36U) return FALSE;
        *pos += 36U + pad;
    }
    for (UINTN i = 0; i < kids; ++i)
        if (!walk_adt(t, n, pos, depth + 1U)) return FALSE;
    return TRUE;
}

static void test_adt_upsert(void)
{
    UINT8 tree[1024];
    memset(tree, 0, sizeof(tree));
    UINTN off = 0;
    put_le32(tree + off, 2); put_le32(tree + off + 4, 2); off += 8;
    off = append_prop(tree, off, "name", "device-tree", 12);
    off = append_prop(tree, off, "model", "Mac17,11", 9);
    // Child 0: chosen (2 props, 1 child)
    put_le32(tree + off, 2); put_le32(tree + off + 4, 1); off += 8;
    off = append_prop(tree, off, "name", "chosen", 7);
    const UINT8 ecid[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    off = append_prop(tree, off, "unique-chip-id", ecid, 8);
    put_le32(tree + off, 1); put_le32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "memory-map", 11);
    // Child 1: tail
    put_le32(tree + off, 1); put_le32(tree + off + 4, 0); off += 8;
    off = append_prop(tree, off, "name", "tail", 5);

    UINTN tlen = off, cap = off + DARWIN_ADT_EXTRA_BYTES;
    assert(cap <= sizeof(tree));

    assert(darwin_adt_set_root_property(tree, &tlen, cap, "serial-number", (const UINT8 *)"ABCDEFGH12", 11U));
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number", (const UINT8 *)"1234567890ABCDEFG", 18U));
    assert(tlen == off + 48U + 56U);
    assert(get_le32(tree) == 4U);

    UINTN len = 0;
    const UINT8 *v = find_adt_root_prop(tree, tlen, "serial-number", &len);
    assert(v && len == 11U && strcmp((const char *)v, "ABCDEFGH12") == 0);
    v = find_adt_root_prop(tree, tlen, "mlb-serial-number", &len);
    assert(v && len == 18U && strcmp((const char *)v, "1234567890ABCDEFG") == 0);
    UINTN walk = 0;
    assert(walk_adt(tree, tlen, &walk, 0) && walk == tlen);

    // Replace existing properties (same size, growing, shrinking).
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "serial-number", (const UINT8 *)"ZZZZZZZZ99", 11U));
    v = find_adt_root_prop(tree, tlen, "serial-number", &len);
    assert(v && len == 11U && strcmp((const char *)v, "ZZZZZZZZ99") == 0);
    UINTN before_grow = tlen;
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number",
                                        (const UINT8 *)"LONGERMLBVALUE0123456789", 25U));
    assert(tlen == before_grow + 8U);
    assert(darwin_adt_set_root_property(tree, &tlen, cap, "mlb-serial-number",
                                        (const UINT8 *)"1234567890ABCDEFG", 18U));
    assert(tlen == before_grow);
    walk = 0;
    assert(walk_adt(tree, tlen, &walk, 0) && walk == tlen);

    // Reject capacity overflow (tree untouched), invalid keys, and truncated ADT.
    UINT8 snap[1024];
    memcpy(snap, tree, sizeof(tree));
    UINTN saved_len = tlen;
    assert(!darwin_adt_set_root_property(tree, &tlen, tlen + 16U, "extra-key", (const UINT8 *)"x", 2U));
    assert(tlen == saved_len && memcmp(snap, tree, sizeof(tree)) == 0);
    assert(!darwin_adt_set_root_property(tree, &tlen, cap, "", (const UINT8 *)"x", 2U));
    assert(!darwin_adt_set_root_property(tree, &tlen, cap, "01234567890123456789012345678901", (const UINT8 *)"x", 2U));
    UINTN trunc = 4U;
    assert(!darwin_adt_set_root_property(tree, &trunc, cap, "k", (const UINT8 *)"v", 2U));
}

int main(void)
{
    test_identity_v2();
    test_chrp_nvram();
    test_adt_upsert();
    return 0;
}
