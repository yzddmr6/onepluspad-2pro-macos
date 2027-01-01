/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room SM8750 Hexagon v79 FastRPC compute skeleton (zero closed-source SDK).
 * Built with upstream LLVM/Clang Hexagon backend:
 *   clang --target=hexagon-unknown-none-elf -mv79 -mhvx -mhvx-length=128B \
 *         -O2 -ffreestanding -fPIC -fno-builtin -c erhai_calc_skel.c -o erhai_calc_skel.o
 *   ld.lld -shared --hash-style=sysv -z max-page-size=0x1000 -Bsymbolic \
 *          -soname liberhai_calc_skel.so -T hexagon_skel.ld erhai_calc_skel.o -o liberhai_calc_skel.so
 */

typedef __UINT32_TYPE__ uint32_t;
typedef __INT32_TYPE__  int32_t;
typedef __INT64_TYPE__  int64_t;
typedef __UINTPTR_TYPE__ uintptr_t;

typedef struct {
    void *pv;
    uint32_t nLen;
} erhai_remote_buf_t;

typedef union {
    erhai_remote_buf_t buf;
    uint32_t h;
} erhai_remote_arg_t;

/* Optional weak QuRT HVX context lock symbols exported by fastrpc_shell_unsigned_3. */
extern int qurt_hvx_lock(int mode) __attribute__((weak));
extern int qurt_hvx_unlock(void) __attribute__((weak));

enum {
    ERHAI_CALC_METHOD_OPEN    = 0u, /* FastRPC remote_handle64 open (writes uint64 handle if outbuf) */
    ERHAI_CALC_METHOD_CLOSE   = 1u, /* FastRPC remote_handle64 close */
    ERHAI_CALC_METHOD_SUM     = 2u, /* in[0]=int32[], out[0]=int64 sum */
    ERHAI_CALC_METHOD_VEC_ADD = 3u, /* in[0]=int32[], in[1]=int32[], out[0]=int32[] */
    ERHAI_CALC_METHOD_DOT_I32 = 4u, /* in[0]=int32[], in[1]=int32[], out[0]=int64 dot */
    ERHAI_CALC_METHOD_HVX_ADD = 5u, /* in[0]=int32[], in[1]=int32[], out[0]=int32[], out[1]=uint32 used_hvx */
};

static void hvx_add_128b_block(const int32_t *a, const int32_t *b, int32_t *c)
{
    /* Native Hexagon v79 HVX 128-byte (32 x int32) vector add. */
    __asm__ volatile(
        "v0 = vmem(%0 + #0)\n"
        "v1 = vmem(%1 + #0)\n"
        "v2.w = vadd(v0.w, v1.w)\n"
        "vmem(%2 + #0) = v2\n"
        :
        : "r"(a), "r"(b), "r"(c)
        : "v0", "v1", "v2", "memory"
    );
}

typedef __UINT64_TYPE__ uint64_t;

int erhai_calc_skel_handle_invoke(uint64_t h, uint32_t sc, erhai_remote_arg_t *pra)
{
    (void)h;
    const uint32_t method  = (sc >> 24) & 0xffu;
    const uint32_t inbufs  = (sc >> 16) & 0xffu;
    const uint32_t outbufs = (sc >> 8) & 0xffu;

    if (method == ERHAI_CALC_METHOD_OPEN) {
        if (pra && outbufs >= 1u && pra[inbufs].buf.pv && pra[inbufs].buf.nLen >= 8u) {
            *(uint64_t *)pra[inbufs].buf.pv = 1u;
        }
        return 0;
    }
    if (method == ERHAI_CALC_METHOD_CLOSE) {
        return 0;
    }
    if (!pra) return -1;

    switch (method) {
    case ERHAI_CALC_METHOD_SUM: {
        if (inbufs < 1u || outbufs < 1u || !pra[0].buf.pv || !pra[1].buf.pv ||
            (pra[0].buf.nLen & 3u) != 0u || pra[1].buf.nLen < 8u) {
            return -2;
        }
        const int32_t *v = (const int32_t *)pra[0].buf.pv;
        const uint32_t n = pra[0].buf.nLen / 4u;
        int64_t sum = 0;
        for (uint32_t i = 0; i < n; ++i) sum += (int64_t)v[i];
        *(int64_t *)pra[1].buf.pv = sum;
        return 0;
    }
    case ERHAI_CALC_METHOD_VEC_ADD: {
        if (inbufs < 2u || outbufs < 1u || !pra[0].buf.pv || !pra[1].buf.pv || !pra[2].buf.pv) {
            return -2;
        }
        const uint32_t bytes = pra[0].buf.nLen;
        if (pra[1].buf.nLen != bytes || pra[2].buf.nLen != bytes || (bytes & 3u) != 0u) {
            return -2;
        }
        const int32_t *a = (const int32_t *)pra[0].buf.pv;
        const int32_t *b = (const int32_t *)pra[1].buf.pv;
        int32_t *c = (int32_t *)pra[2].buf.pv;
        const uint32_t n = bytes / 4u;
        for (uint32_t i = 0; i < n; ++i) c[i] = a[i] + b[i];
        return 0;
    }
    case ERHAI_CALC_METHOD_DOT_I32: {
        if (inbufs < 2u || outbufs < 1u || !pra[0].buf.pv || !pra[1].buf.pv || !pra[2].buf.pv) {
            return -2;
        }
        const uint32_t bytes = pra[0].buf.nLen;
        if (pra[1].buf.nLen != bytes || (bytes & 3u) != 0u || pra[2].buf.nLen < 8u) {
            return -2;
        }
        const int32_t *a = (const int32_t *)pra[0].buf.pv;
        const int32_t *b = (const int32_t *)pra[1].buf.pv;
        const uint32_t n = bytes / 4u;
        int64_t dot = 0;
        for (uint32_t i = 0; i < n; ++i) dot += (int64_t)a[i] * (int64_t)b[i];
        *(int64_t *)pra[2].buf.pv = dot;
        return 0;
    }
    case ERHAI_CALC_METHOD_HVX_ADD: {
        if (inbufs < 2u || outbufs < 2u || !pra[0].buf.pv || !pra[1].buf.pv ||
            !pra[2].buf.pv || !pra[3].buf.pv || pra[3].buf.nLen < 4u) {
            return -2;
        }
        const uint32_t bytes = pra[0].buf.nLen;
        if (pra[1].buf.nLen != bytes || pra[2].buf.nLen != bytes || (bytes & 3u) != 0u) {
            return -2;
        }
        const int32_t *a = (const int32_t *)pra[0].buf.pv;
        const int32_t *b = (const int32_t *)pra[1].buf.pv;
        int32_t *c = (int32_t *)pra[2].buf.pv;
        const uint32_t n = bytes / 4u;
        uint32_t used_hvx = 0u;
        uint32_t i = 0u;
        const int aligned = ((((uintptr_t)a | (uintptr_t)b | (uintptr_t)c) & 127u) == 0u);
        if (aligned && n >= 32u && qurt_hvx_lock && qurt_hvx_unlock && qurt_hvx_lock(1) == 0) {
            used_hvx = 1u;
            for (; i + 32u <= n; i += 32u) {
                hvx_add_128b_block(a + i, b + i, c + i);
            }
            (void)qurt_hvx_unlock();
        }
        for (; i < n; ++i) c[i] = a[i] + b[i];
        *(uint32_t *)pra[3].buf.pv = used_hvx;
        return 0;
    }
    default:
        return -3;
    }
}
