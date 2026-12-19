/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Standalone FIPS 180-4 SHA-256 helper usable from freestanding UEFI C11 and host/kext C++. */
#ifndef SM8750_SHA256_H
#define SM8750_SHA256_H

#ifdef __UINT32_TYPE__
typedef __UINT8_TYPE__  sm8750_sha_u8;
typedef __UINT32_TYPE__ sm8750_sha_u32;
typedef __UINT64_TYPE__ sm8750_sha_u64;
typedef __SIZE_TYPE__   sm8750_sha_size;
#else
#include <stddef.h>
#include <stdint.h>
typedef uint8_t  sm8750_sha_u8;
typedef uint32_t sm8750_sha_u32;
typedef uint64_t sm8750_sha_u64;
typedef size_t   sm8750_sha_size;
#endif

static inline sm8750_sha_u32 sm8750_sha256_rotr32(sm8750_sha_u32 x, unsigned n)
{
    return (x >> n) | (x << (32U - n));
}

/* FIPS 180-4 section 4.2.2 round constants and section 6.2.2 compression. */
static inline void sm8750_sha256_compress(sm8750_sha_u32 state[8], const sm8750_sha_u8 block[64])
{
    static const sm8750_sha_u32 k[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
    };
    sm8750_sha_u32 w[64];
    for (unsigned i = 0U; i < 16U; ++i) {
        w[i] = ((sm8750_sha_u32)block[4U * i] << 24) |
               ((sm8750_sha_u32)block[4U * i + 1U] << 16) |
               ((sm8750_sha_u32)block[4U * i + 2U] << 8) |
               (sm8750_sha_u32)block[4U * i + 3U];
    }
    for (unsigned i = 16U; i < 64U; ++i) {
        sm8750_sha_u32 s0 = sm8750_sha256_rotr32(w[i - 15U], 7U) ^
                            sm8750_sha256_rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3);
        sm8750_sha_u32 s1 = sm8750_sha256_rotr32(w[i - 2U], 17U) ^
                            sm8750_sha256_rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10);
        w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
    }
    sm8750_sha_u32 a = state[0], b = state[1], c = state[2], d = state[3];
    sm8750_sha_u32 e = state[4], f = state[5], g = state[6], h = state[7];
    for (unsigned i = 0U; i < 64U; ++i) {
        sm8750_sha_u32 S1 = sm8750_sha256_rotr32(e, 6U) ^
                            sm8750_sha256_rotr32(e, 11U) ^
                            sm8750_sha256_rotr32(e, 25U);
        sm8750_sha_u32 ch = (e & f) ^ ((~e) & g);
        sm8750_sha_u32 t1 = h + S1 + ch + k[i] + w[i];
        sm8750_sha_u32 S0 = sm8750_sha256_rotr32(a, 2U) ^
                            sm8750_sha256_rotr32(a, 13U) ^
                            sm8750_sha256_rotr32(a, 22U);
        sm8750_sha_u32 maj = (a & b) ^ (a & c) ^ (b & c);
        sm8750_sha_u32 t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

/* FIPS 180-4 section 5.3.3 initial hash values and section 5.1.1 padding. */
static inline void sm8750_sha256(const sm8750_sha_u8 *data, sm8750_sha_size len, sm8750_sha_u8 out[32])
{
    sm8750_sha_u32 state[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };
    sm8750_sha_size off = 0U;
    while (len - off >= 64U) {
        sm8750_sha256_compress(state, data + off);
        off += 64U;
    }
    sm8750_sha_u8 pad[128];
    for (unsigned i = 0U; i < 128U; ++i) {
        pad[i] = 0U;
    }
    sm8750_sha_size rem = len - off;
    for (sm8750_sha_size i = 0U; i < rem; ++i) {
        pad[i] = data[off + i];
    }
    pad[rem] = 0x80U;
    sm8750_sha_size pad_len = (rem < 56U) ? 64U : 128U;
    sm8750_sha_u64 bits = (sm8750_sha_u64)len * 8ULL;
    for (unsigned i = 0U; i < 8U; ++i) {
        pad[pad_len - 1U - i] = (sm8750_sha_u8)((bits >> (8U * i)) & 0xffU);
    }
    sm8750_sha256_compress(state, pad);
    if (pad_len == 128U) {
        sm8750_sha256_compress(state, pad + 64U);
    }
    for (unsigned i = 0U; i < 8U; ++i) {
        out[4U * i]      = (sm8750_sha_u8)(state[i] >> 24);
        out[4U * i + 1U] = (sm8750_sha_u8)(state[i] >> 16);
        out[4U * i + 2U] = (sm8750_sha_u8)(state[i] >> 8);
        out[4U * i + 3U] = (sm8750_sha_u8)(state[i] & 0xffU);
    }
}

static inline int sm8750_sha256_equal(const sm8750_sha_u8 a[32], const sm8750_sha_u8 b[32])
{
    sm8750_sha_u8 diff = 0U;
    for (unsigned i = 0U; i < 32U; ++i) {
        diff |= (sm8750_sha_u8)(a[i] ^ b[i]);
    }
    return diff == 0U;
}

#endif /* SM8750_SHA256_H */
