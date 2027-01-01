/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "cdsprpc.h"

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* FastRPC calculator / HVX synthetic handle & scalar encodings for N1-6 smoke. */
#define NPU_SMOKE_HANDLE_CALC  0x1001u
#define NPU_SMOKE_HANDLE_HVX   0x1002u
#define NPU_SMOKE_SC_CALC_SUM  0x01010100u /* 1 inbuf, 1 outbuf */
#define NPU_SMOKE_SC_HVX_VADD  0x02020100u /* 2 inbufs, 1 outbuf */

static uint64_t encode_dsp_addr64(uint32_t compute_cb, uint32_t iova32)
{
    return (((uint64_t)compute_cb) << 32) | (uint64_t)iova32;
}

static uint64_t now_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

/* --- In-process mock CDSP v79 transport for --mock host self-check --- */

#define MOCK_MAX_MAPS 64u

typedef struct {
    int used;
    uint32_t map_id;
    uint64_t user_va;
    uint64_t length;
    uint64_t aligned_bytes;
    uint32_t iova32;
    uint64_t dsp_addr64;
} mock_map_t;

typedef struct {
    uint32_t compute_cb;
    uint32_t next_map_id;
    uint32_t next_iova;
    uint32_t active_maps;
    uint64_t mapped_bytes;
    uint32_t attached;
    uint32_t client_id;
    uint64_t total_maps;
    uint64_t total_unmaps;
    uint64_t total_invokes;
    mock_map_t maps[MOCK_MAX_MAPS];
} mock_cdsp_t;

static mock_map_t *mock_find_map(mock_cdsp_t *m, uint32_t map_id)
{
    for (uint32_t i = 0; i < MOCK_MAX_MAPS; ++i) {
        if (m->maps[i].used && m->maps[i].map_id == map_id) return &m->maps[i];
    }
    return NULL;
}

static int mock_transport_call(void *ctx, uint32_t selector,
                               const void *in_buf, size_t in_len,
                               void *out_buf, size_t *out_len)
{
    mock_cdsp_t *m = (mock_cdsp_t *)ctx;
    if (!m) return EINVAL;

    switch (selector) {
    case Sm8750FastRpcMethodGetDspInfo: {
        if (!out_buf || !out_len || *out_len < sizeof(struct Sm8750FastRpcDspInfo)) return EINVAL;
        struct Sm8750FastRpcDspInfo info;
        memset(&info, 0, sizeof(info));
        info.abiVersion = SM8750_FASTRPC_ABI_VERSION;
        info.cdspOnline = 1u;
        info.computeCb = m->compute_cb;
        info.dspArch = SM8750_FASTRPC_DSP_ARCH_V79;
        info.hvxUnits = 6u;
        info.hmxAvailable = 1u;
        info.vtcmBytes = 8u * 1024u * 1024u;
        info.maxMappings = MOCK_MAX_MAPS;
        info.maxPending = 16u;
        info.activeMappings = m->active_maps;
        info.mappedBytes = m->mapped_bytes;
        memcpy(out_buf, &info, sizeof(info));
        *out_len = sizeof(info);
        return 0;
    }
    case Sm8750FastRpcMethodInitAttach: {
        if (!in_buf || in_len != sizeof(struct Sm8750FastRpcInitAttachIn) ||
            !out_buf || !out_len || *out_len < sizeof(struct Sm8750FastRpcInitAttachOut)) {
            return EINVAL;
        }
        m->attached = 1u;
        m->client_id = 0x7901u;
        struct Sm8750FastRpcInitAttachOut out;
        memset(&out, 0, sizeof(out));
        out.clientId = m->client_id;
        out.computeCb = m->compute_cb;
        out.dspRet = 0;
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    case Sm8750FastRpcMethodInitCreateUnsigned: {
        if (!in_buf || in_len != sizeof(struct Sm8750FastRpcInitCreateUnsignedIn) ||
            !out_buf || !out_len || *out_len < sizeof(struct Sm8750FastRpcInitCreateUnsignedOut)) {
            return EINVAL;
        }
        const struct Sm8750FastRpcInitCreateUnsignedIn *in =
            (const struct Sm8750FastRpcInitCreateUnsignedIn *)in_buf;
        if (!in->shellMapId || !in->shellBytes || !mock_find_map(m, in->shellMapId)) return ENOENT;
        if ((in->attrs & SM8750_FASTRPC_ATTR_UNSIGNED_MODULE) == 0u) return EINVAL;
        m->attached = 1u;
        m->client_id = 0x7901u;
        struct Sm8750FastRpcInitCreateUnsignedOut out;
        memset(&out, 0, sizeof(out));
        out.clientId = m->client_id;
        out.computeCb = m->compute_cb;
        out.dspRet = 0;
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    case Sm8750FastRpcMethodMemMap: {
        if (!in_buf || in_len != sizeof(struct Sm8750FastRpcMemMapIn) ||
            !out_buf || !out_len || *out_len < sizeof(struct Sm8750FastRpcMemMapOut)) {
            return EINVAL;
        }
        const struct Sm8750FastRpcMemMapIn *in = (const struct Sm8750FastRpcMemMapIn *)in_buf;
        if (!in->userVa || !in->length || in->length > (128ull << 20)) return EINVAL;
        mock_map_t *slot = NULL;
        for (uint32_t i = 0; i < MOCK_MAX_MAPS; ++i) {
            if (!m->maps[i].used) {
                slot = &m->maps[i];
                break;
            }
        }
        if (!slot) return ENOMEM;
        uint32_t aligned = (uint32_t)((in->length + 4095ull) & ~4095ull);
        if (m->next_iova + aligned < m->next_iova || m->next_iova + aligned > 0x70000000u) {
            m->next_iova = 0x20000000u;
        }
        slot->used = 1;
        slot->map_id = ++m->next_map_id;
        slot->user_va = in->userVa;
        slot->length = in->length;
        slot->aligned_bytes = aligned;
        slot->iova32 = m->next_iova;
        slot->dsp_addr64 = encode_dsp_addr64(m->compute_cb, slot->iova32);
        m->next_iova += aligned;
        ++m->active_maps;
        m->mapped_bytes += aligned;
        ++m->total_maps;

        struct Sm8750FastRpcMemMapOut out;
        memset(&out, 0, sizeof(out));
        out.mapId = slot->map_id;
        out.iova32 = slot->iova32;
        out.dspAddr64 = slot->dsp_addr64;
        out.alignedBytes = slot->aligned_bytes;
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    case Sm8750FastRpcMethodMemUnmap: {
        if (!in_buf || in_len != sizeof(struct Sm8750FastRpcMemUnmapIn)) return EINVAL;
        const struct Sm8750FastRpcMemUnmapIn *in = (const struct Sm8750FastRpcMemUnmapIn *)in_buf;
        mock_map_t *slot = mock_find_map(m, in->mapId);
        if (!slot) return ENOENT;
        m->mapped_bytes -= slot->aligned_bytes;
        memset(slot, 0, sizeof(*slot));
        --m->active_maps;
        ++m->total_unmaps;
        return 0;
    }
    case Sm8750FastRpcMethodInvoke: {
        if (!in_buf || in_len != sizeof(struct Sm8750FastRpcInvokeIn) ||
            !out_buf || !out_len || *out_len < sizeof(struct Sm8750FastRpcInvokeOut)) {
            return EINVAL;
        }
        if (!m->attached) return ENOTCONN;
        const struct Sm8750FastRpcInvokeIn *in = (const struct Sm8750FastRpcInvokeIn *)in_buf;
        struct Sm8750FastRpcInvokeOut out;
        memset(&out, 0, sizeof(out));

        if (in->handle == NPU_SMOKE_HANDLE_CALC && in->sc == NPU_SMOKE_SC_CALC_SUM) {
            if (in->argCount != 2u) return EINVAL;
            mock_map_t *in_m = mock_find_map(m, in->args[0].mapId);
            mock_map_t *out_m = mock_find_map(m, in->args[1].mapId);
            if (!in_m || !out_m) return ENOENT;
            if ((uint64_t)in->args[0].offset + in->args[0].length > in_m->length ||
                (uint64_t)in->args[1].offset + in->args[1].length > out_m->length ||
                in->args[1].length < sizeof(int64_t)) {
                return EOVERFLOW;
            }
            const int32_t *vec = (const int32_t *)(uintptr_t)(in_m->user_va + in->args[0].offset);
            size_t count = (size_t)(in->args[0].length / sizeof(int32_t));
            int64_t sum = 0;
            for (size_t i = 0; i < count; ++i) sum += (int64_t)vec[i];
            int64_t *res = (int64_t *)(uintptr_t)(out_m->user_va + in->args[1].offset);
            *res = sum;
            out.dspRet = 0;
        } else if (in->handle == NPU_SMOKE_HANDLE_HVX && in->sc == NPU_SMOKE_SC_HVX_VADD) {
            if (in->argCount != 3u) return EINVAL;
            mock_map_t *a_m = mock_find_map(m, in->args[0].mapId);
            mock_map_t *b_m = mock_find_map(m, in->args[1].mapId);
            mock_map_t *c_m = mock_find_map(m, in->args[2].mapId);
            if (!a_m || !b_m || !c_m) return ENOENT;
            uint32_t len = in->args[0].length;
            if (len != in->args[1].length || len != in->args[2].length ||
                (uint64_t)in->args[0].offset + len > a_m->length ||
                (uint64_t)in->args[1].offset + len > b_m->length ||
                (uint64_t)in->args[2].offset + len > c_m->length) {
                return EOVERFLOW;
            }
            const uint8_t *a = (const uint8_t *)(uintptr_t)(a_m->user_va + in->args[0].offset);
            const uint8_t *b = (const uint8_t *)(uintptr_t)(b_m->user_va + in->args[1].offset);
            uint8_t *c = (uint8_t *)(uintptr_t)(c_m->user_va + in->args[2].offset);
            for (uint32_t i = 0; i < len; ++i) {
                unsigned sum = (unsigned)a[i] + (unsigned)b[i];
                c[i] = (uint8_t)(sum > 255u ? 255u : sum);
            }
            out.dspRet = 0;
        } else {
            return ENOSYS;
        }
        ++m->total_invokes;
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    default:
        return ENOTSUP;
    }
}

/* --- Test runners --- */

static int run_info(cdsprpc_session_t *sess)
{
    struct Sm8750FastRpcDspInfo info;
    int rc = cdsprpc_get_dsp_info(sess, &info);
    if (rc != 0) {
        fprintf(stderr, "FAIL: GET_DSP_INFO rc=%d\n", rc);
        return 1;
    }
    printf("PASS: GET_DSP_INFO abi=%u online=%u arch=v%u cb=%u hvx=%u hmx=%u max_maps=%u max_pending=%u\n",
           info.abiVersion, info.cdspOnline, info.dspArch, info.computeCb,
           info.hvxUnits, info.hmxAvailable, info.maxMappings, info.maxPending);
    return 0;
}

static int run_init_attach(cdsprpc_session_t *sess)
{
    struct Sm8750FastRpcInitAttachOut aout;
    memset(&aout, 0, sizeof(aout));
    uint64_t t0 = now_us();
    int rc = cdsprpc_init_attach(sess, Sm8750FastRpcDomainCompute, sess->compute_cb, &aout);
    uint64_t dt = now_us() - t0;
    if (rc != 0 || !aout.clientId || aout.dspRet != 0) {
        fprintf(stderr, "FAIL: INIT_ATTACH rc=%d client_id=0x%x dsp_ret=%d (elapsed=%" PRIu64 " us)\n",
                rc, aout.clientId, aout.dspRet, dt);
        return 1;
    }
    printf("PASS: INIT_ATTACH client_id=0x%x cb=%u dsp_ret=%d (elapsed=%" PRIu64 " us)\n",
           aout.clientId, aout.computeCb, aout.dspRet, dt);
    return 0;
}

static int run_unsigned_attach(cdsprpc_session_t *sess, const char *shell_path,
                               uint32_t *out_shell_map_id, uint8_t **out_shell_alloc)
{
    static uint8_t default_shell[4096];
    uint8_t *shell_ptr = default_shell;
    size_t shell_len = sizeof(default_shell);
    uint32_t init_mem_bytes = 65536u;
    *out_shell_alloc = NULL;

    if (shell_path) {
        FILE *fp = fopen(shell_path, "rb");
        if (!fp) {
            fprintf(stderr, "FAIL: cannot open shell %s\n", shell_path);
            return 1;
        }
        if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 1; }
        long sz = ftell(fp);
        if (sz <= 0 || sz > 8L * 1024L * 1024L || fseek(fp, 0, SEEK_SET) != 0) {
            fprintf(stderr, "FAIL: invalid shell size %ld for %s\n", sz, shell_path);
            fclose(fp);
            return 1;
        }
        size_t alloc_sz = ((size_t)sz + 4095u) & ~(size_t)4095u;
        uint8_t *buf = (uint8_t *)calloc(1u, alloc_sz);
        if (!buf) { fclose(fp); return 1; }
        if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
            free(buf);
            fclose(fp);
            fprintf(stderr, "FAIL: short read on %s\n", shell_path);
            return 1;
        }
        fclose(fp);
        shell_ptr = buf;
        shell_len = (size_t)sz;
        init_mem_bytes = 2u * 1024u * 1024u;
        *out_shell_alloc = buf;
    } else {
        memset(default_shell, 0xA5, sizeof(default_shell));
    }

    struct Sm8750FastRpcMemMapOut shell_map;
    int rc = cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)shell_ptr, (uint32_t)shell_len,
                             SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_EXEC_SHELL, &shell_map);
    if (rc != 0 || !shell_map.mapId) {
        fprintf(stderr, "FAIL: shell MEM_MAP rc=%d len=%zu\n", rc, shell_len);
        return 1;
    }
    struct Sm8750FastRpcInitCreateUnsignedOut uout;
    memset(&uout, 0, sizeof(uout));
    uint64_t t0 = now_us();
    rc = cdsprpc_init_create_unsigned(sess, Sm8750FastRpcDomainCompute, sess->compute_cb,
                                      shell_map.mapId, (uint32_t)shell_len, init_mem_bytes, &uout);
    uint64_t dt = now_us() - t0;
    if (rc != 0 || !uout.clientId || uout.dspRet != 0) {
        fprintf(stderr, "FAIL: INIT_CREATE_UNSIGNED rc=%d client_id=0x%x dsp_ret=%d (elapsed=%" PRIu64 " us)\n",
                rc, uout.clientId, uout.dspRet, dt);
        (void)cdsprpc_mem_unmap(sess, shell_map.mapId);
        return 1;
    }
    printf("PASS: INIT_CREATE_UNSIGNED client_id=0x%x cb=%u dsp_ret=%d shell_iova=0x%08x shell_bytes=%zu (elapsed=%" PRIu64 " us)\n",
           uout.clientId, uout.computeCb, uout.dspRet, shell_map.iova32, shell_len, dt);
    *out_shell_map_id = shell_map.mapId;
    return 0;
}

static int run_map_stress(cdsprpc_session_t *sess, uint32_t iters)
{
    uint8_t *buf = (uint8_t *)malloc(8192u);
    if (!buf) return 1;
    memset(buf, 0x5A, 8192u);

    uint32_t prev_iova = 0u, min_iova = 0xffffffffu, max_iova = 0u;
    uint32_t rotated = 0u, wraps = 0u;
    uint64_t t0 = now_us();
    for (uint32_t i = 0; i < iters; ++i) {
        struct Sm8750FastRpcMemMapOut m;
        int rc = cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)buf, 8192u,
                                 SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &m);
        if (rc != 0 || !m.mapId || (m.iova32 & 4095u) != 0u ||
            m.dspAddr64 != encode_dsp_addr64(sess->compute_cb, m.iova32)) {
            fprintf(stderr, "FAIL: MEM_MAP iter=%u rc=%d map_id=%u iova=0x%x\n",
                    i, rc, m.mapId, m.iova32);
            free(buf);
            return 1;
        }
        if (m.iova32 < min_iova) min_iova = m.iova32;
        if (m.iova32 > max_iova) max_iova = m.iova32;
        if (i > 0u) {
            if (m.iova32 != prev_iova) ++rotated;
            if (m.iova32 < prev_iova) ++wraps;
        }
        prev_iova = m.iova32;
        rc = cdsprpc_mem_unmap(sess, m.mapId);
        if (rc != 0) {
            fprintf(stderr, "FAIL: MEM_UNMAP iter=%u rc=%d\n", i, rc);
            free(buf);
            return 1;
        }
    }
    uint64_t dt = now_us() - t0;
    free(buf);
    printf("PASS: MEM_MAP/UNMAP %u iterations in %" PRIu64 " us (0 leaks, rotated=%u wraps=%u range=0x%08x..0x%08x)\n",
           iters, dt, rotated, wraps, min_iova, max_iova);
    return 0;
}

static int run_large_map_test(cdsprpc_session_t *sess, uint32_t size_mb)
{
    size_t bytes = (size_t)size_mb * 1024u * 1024u;
    void *raw = NULL;
    if (posix_memalign(&raw, 4096u, bytes) != 0 || !raw) {
        fprintf(stderr, "FAIL: large-map alloc %u MiB failed\n", size_mb);
        return 1;
    }
    /* Touch every 4 KiB page so XNU faults in physical backing pages before MEM_MAP. */
    uint8_t *p = (uint8_t *)raw;
    for (size_t off = 0; off < bytes; off += 4096u) p[off] = (uint8_t)((off >> 12) & 0xffu);

    struct Sm8750FastRpcMemMapOut m1, m2;
    uint64_t t0 = now_us();
    int rc = cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)raw, bytes,
                             SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &m1);
    uint64_t dt1 = now_us() - t0;
    if (rc != 0 || !m1.mapId || m1.alignedBytes < bytes) {
        fprintf(stderr, "FAIL: large MEM_MAP #1 (%u MiB) rc=%d map_id=%u\n", size_mb, rc, m1.mapId);
        free(raw);
        return 1;
    }
    rc = cdsprpc_mem_unmap(sess, m1.mapId);
    if (rc != 0) {
        fprintf(stderr, "FAIL: large MEM_UNMAP #1 (%u MiB) rc=%d\n", size_mb, rc);
        free(raw);
        return 1;
    }
    t0 = now_us();
    rc = cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)raw, bytes,
                         SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &m2);
    uint64_t dt2 = now_us() - t0;
    if (rc != 0 || !m2.mapId || m2.alignedBytes < bytes) {
        fprintf(stderr, "FAIL: large MEM_MAP #2 (%u MiB) rc=%d map_id=%u\n", size_mb, rc, m2.mapId);
        free(raw);
        return 1;
    }
    rc = cdsprpc_mem_unmap(sess, m2.mapId);
    free(raw);
    if (rc != 0) {
        fprintf(stderr, "FAIL: large MEM_UNMAP #2 (%u MiB) rc=%d\n", size_mb, rc);
        return 1;
    }
    if (m2.iova32 == m1.iova32) {
        fprintf(stderr, "FAIL: large-map rotating IOVA reused immediately: 0x%08x == 0x%08x\n",
                m1.iova32, m2.iova32);
        return 1;
    }
    printf("PASS: LARGE_MEM_MAP %u MiB x2 (0 leaks, iova1=0x%08x [%" PRIu64 " us] -> iova2=0x%08x [%" PRIu64 " us])\n",
           size_mb, m1.iova32, dt1, m2.iova32, dt2);
    return 0;
}

static int run_calc_and_hvx(cdsprpc_session_t *sess, uint32_t iters)
{
    enum { kCalcElems = 64, kHvxBytes = 128 };
    int32_t calc_in[kCalcElems];
    int64_t calc_out = 0;
    uint8_t hvx_a[kHvxBytes], hvx_b[kHvxBytes], hvx_out[kHvxBytes];

    struct Sm8750FastRpcMemMapOut m_cin, m_cout, m_a, m_b, m_c;
    if (cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)calc_in, sizeof(calc_in), SM8750_FASTRPC_MAP_READ, &m_cin) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)&calc_out, sizeof(calc_out), SM8750_FASTRPC_MAP_WRITE, &m_cout) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)hvx_a, sizeof(hvx_a), SM8750_FASTRPC_MAP_READ, &m_a) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)hvx_b, sizeof(hvx_b), SM8750_FASTRPC_MAP_READ, &m_b) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)hvx_out, sizeof(hvx_out), SM8750_FASTRPC_MAP_WRITE, &m_c) != 0) {
        fprintf(stderr, "FAIL: calc/hvx buffer map failed\n");
        return 1;
    }

    uint64_t cold_us = 0, total_us = 0;
    int fail = 0;
    for (uint32_t iter = 0; iter < iters; ++iter) {
        int64_t expected_sum = 0;
        for (int i = 0; i < kCalcElems; ++i) {
            calc_in[i] = (int32_t)(iter + (uint32_t)i * 3u) - 100;
            expected_sum += (int64_t)calc_in[i];
        }
        calc_out = 0;

        struct Sm8750FastRpcInvokeIn inv;
        struct Sm8750FastRpcInvokeOut out;
        memset(&inv, 0, sizeof(inv));
        inv.handle = NPU_SMOKE_HANDLE_CALC;
        inv.sc = NPU_SMOKE_SC_CALC_SUM;
        inv.argCount = 2u;
        /* 1 s per-invoke smoke bound, matching FastRpcSession.h default. */
        inv.timeoutMs = 1000u;
        inv.args[0].mapId = m_cin.mapId;
        inv.args[0].length = (uint32_t)sizeof(calc_in);
        inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = m_cout.mapId;
        inv.args[1].length = (uint32_t)sizeof(calc_out);
        inv.args[1].flags = SM8750_FASTRPC_MAP_WRITE;

        uint64_t t0 = now_us();
        int rc = cdsprpc_invoke(sess, &inv, &out);
        uint64_t t1 = now_us();
        if (iter == 0) cold_us = t1 - t0;
        total_us += (t1 - t0);
        if (rc != 0 || out.dspRet != 0 || calc_out != expected_sum) {
            fprintf(stderr, "FAIL: calculator iter=%u rc=%d dsp=%d got=%" PRId64 " exp=%" PRId64 "\n",
                    iter, rc, out.dspRet, calc_out, expected_sum);
            fail = 1;
            break;
        }

        for (int i = 0; i < kHvxBytes; ++i) {
            hvx_a[i] = (uint8_t)((iter + (uint32_t)i) & 0xffu);
            hvx_b[i] = (uint8_t)((i * 7u) & 0xffu);
            hvx_out[i] = 0u;
        }
        memset(&inv, 0, sizeof(inv));
        inv.handle = NPU_SMOKE_HANDLE_HVX;
        inv.sc = NPU_SMOKE_SC_HVX_VADD;
        inv.argCount = 3u;
        /* 1 s per-invoke smoke bound, matching FastRpcSession.h default. */
        inv.timeoutMs = 1000u;
        inv.args[0].mapId = m_a.mapId;
        inv.args[0].length = (uint32_t)sizeof(hvx_a);
        inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = m_b.mapId;
        inv.args[1].length = (uint32_t)sizeof(hvx_b);
        inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = m_c.mapId;
        inv.args[2].length = (uint32_t)sizeof(hvx_out);
        inv.args[2].flags = SM8750_FASTRPC_MAP_WRITE;

        rc = cdsprpc_invoke(sess, &inv, &out);
        if (rc != 0 || out.dspRet != 0) {
            fprintf(stderr, "FAIL: HVX vadd iter=%u rc=%d dsp=%d\n", iter, rc, out.dspRet);
            fail = 1;
            break;
        }
        for (int i = 0; i < kHvxBytes; ++i) {
            unsigned exp = (unsigned)hvx_a[i] + (unsigned)hvx_b[i];
            uint8_t exp8 = (uint8_t)(exp > 255u ? 255u : exp);
            if (hvx_out[i] != exp8) {
                fprintf(stderr, "FAIL: HVX mismatch iter=%u idx=%d got=%u exp=%u\n",
                        iter, i, (unsigned)hvx_out[i], (unsigned)exp8);
                fail = 1;
                break;
            }
        }
        if (fail) break;
    }

    (void)cdsprpc_mem_unmap(sess, m_c.mapId);
    (void)cdsprpc_mem_unmap(sess, m_b.mapId);
    (void)cdsprpc_mem_unmap(sess, m_a.mapId);
    (void)cdsprpc_mem_unmap(sess, m_cout.mapId);
    (void)cdsprpc_mem_unmap(sess, m_cin.mapId);

    if (!fail) {
        double avg_us = iters ? (double)total_us / (double)iters : 0.0;
        printf("PASS: calculator+HVX %u iterations exact match (cold=%" PRIu64 " us, avg=%.2f us)\n",
               iters, cold_us, avg_us);
    }
    return fail;
}

static int run_probe_invoke(cdsprpc_session_t *sess)
{
    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    /* Handle 0 (remotectl) with 0 args (method 0) probes live UserPD INVOKE roundtrip.
     * 2 s per-invoke probe bound, matching FastRpcSession.h / Linux fastrpc.c invoke wait. */
    inv.handle = 0u;
    inv.sc = 0x00000000u;
    inv.argCount = 0u;
    inv.timeoutMs = 2000u;
    uint64_t t0 = now_us();
    int rc = cdsprpc_invoke(sess, &inv, &out);
    uint64_t dt = now_us() - t0;
    if (rc != 0) {
        fprintf(stderr, "FAIL: PROBE_INVOKE rc=%d dsp_ret=%d (elapsed=%" PRIu64 " us)\n", rc, out.dspRet, dt);
        return 1;
    }
    printf("PASS: PROBE_INVOKE handle=0 sc=0x0 rc=0 dsp_ret=%d (elapsed=%" PRIu64 " us)\n", out.dspRet, dt);
    return 0;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t va = *(const uint64_t *)a;
    uint64_t vb = *(const uint64_t *)b;
    return (va < vb) ? -1 : (va > vb) ? 1 : 0;
}

static void print_latency_stats(const char *label, const uint64_t *samples, uint32_t count)
{
    if (!count) return;
    uint64_t cold = samples[0];
    if (count == 1u) {
        printf("PASS: %s 1 iter exact match (cold=%" PRIu64 " us)\n", label, cold);
        return;
    }
    uint32_t steady = count - 1u;
    uint64_t *sorted = (uint64_t *)malloc((size_t)steady * sizeof(uint64_t));
    if (!sorted) return;
    memcpy(sorted, samples + 1u, (size_t)steady * sizeof(uint64_t));
    qsort(sorted, steady, sizeof(uint64_t), cmp_u64);
    uint64_t min_us = sorted[0];
    uint64_t p50_us = sorted[steady / 2u];
    uint64_t p95_us = sorted[(steady * 95u) / 100u];
    uint64_t max_us = sorted[steady - 1u];
    free(sorted);
    printf("PASS: %s %u iters exact match (cold=%" PRIu64 " us, steady min=%" PRIu64 " p50=%" PRIu64 " p95=%" PRIu64 " max=%" PRIu64 " us)\n",
           label, count, cold, min_us, p50_us, p95_us, max_us);
}

static int run_live_calc(cdsprpc_session_t *sess, const char *skel_dir, const char *skel_uri,
                         uint32_t iters, cdsprpc_listener_t **out_listener)
{
    cdsprpc_listener_t *listener = NULL;
    const char *dirs[1] = { skel_dir };
    uint64_t t_start = now_us();
    int rc = cdsprpc_listener_start(sess, dirs, 1u, &listener);
    if (rc != 0) {
        fprintf(stderr, "FAIL: cdsprpc_listener_start(%s) rc=%d\n", skel_dir, rc);
        return 1;
    }
    *out_listener = listener;
    printf("PASS: adsp_default_listener started dir=%s (elapsed=%" PRIu64 " us)\n",
           skel_dir, now_us() - t_start);

    uint32_t calc_handle = 0u;
    char errbuf[256];
    memset(errbuf, 0, sizeof(errbuf));
    uint64_t t_open = now_us();
    rc = cdsprpc_remotectl_open(sess, skel_uri, &calc_handle, errbuf, sizeof(errbuf));
    uint64_t dt_open = now_us() - t_open;
    uint64_t l_calls = 0, l_opens = 0, l_reads = 0, l_bytes = 0;
    cdsprpc_listener_stats(listener, &l_calls, &l_opens, &l_reads, &l_bytes);
    if (rc != 0 || calc_handle == 0u) {
        fprintf(stderr, "FAIL: remotectl_open(%s) rc=%d handle=%#x err='%s' (calls=%" PRIu64 " opens=%" PRIu64 " reads=%" PRIu64 " bytes=%" PRIu64 ")\n",
                skel_uri, rc, calc_handle, errbuf, l_calls, l_opens, l_reads, l_bytes);
        return 1;
    }
    printf("PASS: remotectl_open handle=%#x uri=%s (elapsed=%" PRIu64 " us, apps_std calls=%" PRIu64 " opens=%" PRIu64 " reads=%" PRIu64 " bytes=%" PRIu64 ")\n",
           calc_handle, skel_uri, dt_open, l_calls, l_opens, l_reads, l_bytes);

    /* 4 KiB page-aligned (128B HVX-aligned) DMA buffers for 128 x int32 (512 bytes). */
    enum { kElems = 128u, kVecBytes = kElems * 4u };
    void *raw_a = NULL, *raw_b = NULL, *raw_c = NULL, *raw_meta = NULL;
    if (posix_memalign(&raw_a, 4096u, 4096u) != 0 ||
        posix_memalign(&raw_b, 4096u, 4096u) != 0 ||
        posix_memalign(&raw_c, 4096u, 4096u) != 0 ||
        posix_memalign(&raw_meta, 4096u, 4096u) != 0) {
        free(raw_a); free(raw_b); free(raw_c); free(raw_meta);
        (void)cdsprpc_remotectl_close(sess, calc_handle);
        return 1;
    }
    int32_t *va = (int32_t *)raw_a;
    int32_t *vb = (int32_t *)raw_b;
    int32_t *vc = (int32_t *)raw_c;
    int64_t *vsum = (int64_t *)raw_meta;
    uint32_t *vhvx_flag = (uint32_t *)((uint8_t *)raw_meta + 64u);
    memset(raw_a, 0, 4096u); memset(raw_b, 0, 4096u);
    memset(raw_c, 0, 4096u); memset(raw_meta, 0, 4096u);

    struct Sm8750FastRpcMemMapOut ma, mb, mc, mm;
    if (cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)raw_a, 4096u, SM8750_FASTRPC_MAP_READ, &ma) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)raw_b, 4096u, SM8750_FASTRPC_MAP_READ, &mb) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)raw_c, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mc) != 0 ||
        cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)raw_meta, 4096u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mm) != 0) {
        fprintf(stderr, "FAIL: live-calc MEM_MAP failed\n");
        free(raw_a); free(raw_b); free(raw_c); free(raw_meta);
        (void)cdsprpc_remotectl_close(sess, calc_handle);
        return 1;
    }

    uint64_t *lat_sum = (uint64_t *)calloc(iters ? iters : 1u, sizeof(uint64_t));
    uint64_t *lat_add = (uint64_t *)calloc(iters ? iters : 1u, sizeof(uint64_t));
    uint64_t *lat_dot = (uint64_t *)calloc(iters ? iters : 1u, sizeof(uint64_t));
    uint64_t *lat_hvx = (uint64_t *)calloc(iters ? iters : 1u, sizeof(uint64_t));
    uint32_t hvx_hits = 0u;
    int fail = 0;

    for (uint32_t iter = 0; iter < iters && !fail; ++iter) {
        int64_t exp_sum = 0;
        int64_t exp_dot = 0;
        for (uint32_t i = 0; i < kElems; ++i) {
            va[i] = (int32_t)(iter * 13u + i * 7u - 500u);
            vb[i] = (int32_t)(iter * 5u - i * 3u + 111u);
            vc[i] = 0;
            exp_sum += (int64_t)va[i];
            exp_dot += (int64_t)va[i] * (int64_t)vb[i];
        }
        *vsum = 0;

        /* 1) calculator_sum (method 2: 1 in, 1 out; 0=open, 1=close) */
        struct Sm8750FastRpcInvokeIn inv;
        struct Sm8750FastRpcInvokeOut out;
        memset(&inv, 0, sizeof(inv));
        inv.handle = calc_handle;
        inv.sc = (2u << 24) | (1u << 16) | (1u << 8);
        inv.argCount = 2u;
        inv.timeoutMs = 2000u;
        inv.args[0].mapId = ma.mapId; inv.args[0].length = kVecBytes; inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = mm.mapId; inv.args[1].length = 8u;        inv.args[1].flags = SM8750_FASTRPC_MAP_WRITE;
        uint64_t t0 = now_us();
        rc = cdsprpc_invoke(sess, &inv, &out);
        lat_sum[iter] = now_us() - t0;
        if (rc != 0 || out.dspRet != 0 || *vsum != exp_sum) {
            fprintf(stderr, "FAIL: live calculator_sum iter=%u rc=%d dsp=%d got=%" PRId64 " exp=%" PRId64 "\n",
                    iter, rc, out.dspRet, *vsum, exp_sum);
            fail = 1;
            break;
        }

        /* 2) vec_add_i32 (method 3: 2 in, 1 out) */
        memset(&inv, 0, sizeof(inv));
        inv.handle = calc_handle;
        inv.sc = (3u << 24) | (2u << 16) | (1u << 8);
        inv.argCount = 3u;
        inv.timeoutMs = 2000u;
        inv.args[0].mapId = ma.mapId; inv.args[0].length = kVecBytes; inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = mb.mapId; inv.args[1].length = kVecBytes; inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = mc.mapId; inv.args[2].length = kVecBytes; inv.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
        t0 = now_us();
        rc = cdsprpc_invoke(sess, &inv, &out);
        lat_add[iter] = now_us() - t0;
        if (rc != 0 || out.dspRet != 0) {
            fprintf(stderr, "FAIL: live vec_add iter=%u rc=%d dsp=%d\n", iter, rc, out.dspRet);
            fail = 1;
            break;
        }
        for (uint32_t i = 0; i < kElems; ++i) {
            if (vc[i] != va[i] + vb[i]) {
                fprintf(stderr, "FAIL: live vec_add mismatch iter=%u idx=%u got=%d exp=%d\n",
                        iter, i, vc[i], va[i] + vb[i]);
                fail = 1;
                break;
            }
        }
        if (fail) break;

        /* 3) dot_i32 (method 4: 2 in, 1 out) */
        *vsum = 0;
        memset(&inv, 0, sizeof(inv));
        inv.handle = calc_handle;
        inv.sc = (4u << 24) | (2u << 16) | (1u << 8);
        inv.argCount = 3u;
        inv.timeoutMs = 2000u;
        inv.args[0].mapId = ma.mapId; inv.args[0].length = kVecBytes; inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = mb.mapId; inv.args[1].length = kVecBytes; inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = mm.mapId; inv.args[2].length = 8u;        inv.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
        t0 = now_us();
        rc = cdsprpc_invoke(sess, &inv, &out);
        lat_dot[iter] = now_us() - t0;
        if (rc != 0 || out.dspRet != 0 || *vsum != exp_dot) {
            fprintf(stderr, "FAIL: live dot_i32 iter=%u rc=%d dsp=%d got=%" PRId64 " exp=%" PRId64 "\n",
                    iter, rc, out.dspRet, *vsum, exp_dot);
            fail = 1;
            break;
        }

        /* 4) hvx_vec_add_i32 (method 5: 2 in, 2 out) */
        memset(vc, 0, kVecBytes);
        *vhvx_flag = 0u;
        memset(&inv, 0, sizeof(inv));
        inv.handle = calc_handle;
        inv.sc = (5u << 24) | (2u << 16) | (2u << 8);
        inv.argCount = 4u;
        inv.timeoutMs = 2000u;
        inv.args[0].mapId = ma.mapId; inv.args[0].length = kVecBytes; inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = mb.mapId; inv.args[1].length = kVecBytes; inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = mc.mapId; inv.args[2].length = kVecBytes; inv.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
        inv.args[3].mapId = mm.mapId; inv.args[3].offset = 64u; inv.args[3].length = 4u; inv.args[3].flags = SM8750_FASTRPC_MAP_WRITE;
        t0 = now_us();
        rc = cdsprpc_invoke(sess, &inv, &out);
        lat_hvx[iter] = now_us() - t0;
        if (rc != 0 || out.dspRet != 0) {
            fprintf(stderr, "FAIL: live hvx_add iter=%u rc=%d dsp=%d\n", iter, rc, out.dspRet);
            fail = 1;
            break;
        }
        for (uint32_t i = 0; i < kElems; ++i) {
            if (vc[i] != va[i] + vb[i]) {
                fprintf(stderr, "FAIL: live hvx_add mismatch iter=%u idx=%u got=%d exp=%d\n",
                        iter, i, vc[i], va[i] + vb[i]);
                fail = 1;
                break;
            }
        }
        if (*vhvx_flag) ++hvx_hits;
    }

    if (!fail) {
        print_latency_stats("v79 calculator_sum", lat_sum, iters);
        print_latency_stats("v79 vec_add_i32", lat_add, iters);
        print_latency_stats("v79 dot_i32", lat_dot, iters);
        print_latency_stats("v79 hvx_vec_add_i32", lat_hvx, iters);
        printf("INFO: HVX 128B hardware lock hits = %u / %u\n", hvx_hits, iters);
    }

    free(lat_sum); free(lat_add); free(lat_dot); free(lat_hvx);
    (void)cdsprpc_mem_unmap(sess, mm.mapId);
    (void)cdsprpc_mem_unmap(sess, mc.mapId);
    (void)cdsprpc_mem_unmap(sess, mb.mapId);
    (void)cdsprpc_mem_unmap(sess, ma.mapId);
    free(raw_meta); free(raw_c); free(raw_b); free(raw_a);
    (void)cdsprpc_remotectl_close(sess, calc_handle);
    return fail;
}

static void usage(const char *prog)
{
    printf("Usage: %s [--mock] [--all | --info | --attach | --unsigned] [--shell PATH] [--probe-invoke] [--skel-dir DIR] [--skel-uri URI] [--live-calc N] [--map-iters N] [--large-map-mb N] [--calc-iters N]\n", prog);
}

static int parse_u32(const char *s, uint32_t *out)
{
    if (!s || !s[0] || s[0] == '-') return -1;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || *end != '\0' || v > 10000000ul) return -1;
    *out = (uint32_t)v;
    return 0;
}

int main(int argc, char **argv)
{
    int use_mock = 0;
    int do_info = 0, do_attach = 0, do_unsigned = 0, do_probe_invoke = 0, do_map = 0, do_calc = 0, do_live_calc = 0;
    uint32_t large_map_mb = 0u;
    const char *shell_path = NULL;
    const char *skel_dir = "/var/tmp/npu-shell";
    const char *skel_uri = "file:///liberhai_calc_skel.so?erhai_calc_skel_handle_invoke&_modver=1.0";
    uint32_t map_iters = 10000u;
    uint32_t calc_iters = 1000u;
    uint32_t live_calc_iters = 1000u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mock") == 0) {
            use_mock = 1;
        } else if (strcmp(argv[i], "--all") == 0) {
            do_info = do_unsigned = do_map = do_calc = 1;
        } else if (strcmp(argv[i], "--info") == 0) {
            do_info = 1;
        } else if (strcmp(argv[i], "--attach") == 0) {
            do_attach = 1;
        } else if (strcmp(argv[i], "--unsigned") == 0) {
            do_unsigned = 1;
        } else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) {
            shell_path = argv[++i];
            do_unsigned = 1;
        } else if (strcmp(argv[i], "--probe-invoke") == 0) {
            do_probe_invoke = 1;
        } else if (strcmp(argv[i], "--skel-dir") == 0 && i + 1 < argc) {
            skel_dir = argv[++i];
        } else if (strcmp(argv[i], "--skel-uri") == 0 && i + 1 < argc) {
            skel_uri = argv[++i];
        } else if (strcmp(argv[i], "--live-calc") == 0 && i + 1 < argc) {
            if (parse_u32(argv[++i], &live_calc_iters) != 0) {
                fprintf(stderr, "Invalid --live-calc value\n");
                return 2;
            }
            do_live_calc = 1;
        } else if (strcmp(argv[i], "--map-iters") == 0 && i + 1 < argc) {
            if (parse_u32(argv[++i], &map_iters) != 0) {
                fprintf(stderr, "Invalid --map-iters value\n");
                return 2;
            }
            do_map = 1;
        } else if (strcmp(argv[i], "--large-map-mb") == 0 && i + 1 < argc) {
            if (parse_u32(argv[++i], &large_map_mb) != 0 || large_map_mb == 0u || large_map_mb > 128u) {
                fprintf(stderr, "Invalid --large-map-mb value (1..128)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--calc-iters") == 0 && i + 1 < argc) {
            if (parse_u32(argv[++i], &calc_iters) != 0) {
                fprintf(stderr, "Invalid --calc-iters value\n");
                return 2;
            }
            do_calc = 1;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    if (!do_info && !do_attach && !do_unsigned && !do_map && !do_calc && !do_live_calc && !large_map_mb) {
        do_info = do_unsigned = do_map = do_calc = 1;
    }

    cdsprpc_session_t sess;
    mock_cdsp_t mock;
    memset(&mock, 0, sizeof(mock));
    mock.compute_cb = 1u;
    mock.next_iova = 0x20000000u;

    int rc = 0;
    if (use_mock) {
        cdsprpc_transport_t tr = { &mock, mock_transport_call, NULL };
        rc = cdsprpc_open_with_transport(&sess, &tr);
    } else {
#ifdef __APPLE__
        rc = cdsprpc_open_iokit(&sess);
#else
        fprintf(stderr, "Live IOKit transport requires macOS; pass --mock for host self-check.\n");
        return 1;
#endif
    }
    if (rc != 0) {
        fprintf(stderr, "FAIL: open FastRPC session rc=%d\n", rc);
        return 1;
    }

    int failed = 0;
    uint32_t shell_map_id = 0u;
    uint8_t *shell_alloc = NULL;
    cdsprpc_listener_t *listener = NULL;
    if (do_info) failed |= run_info(&sess);
    if (!failed && do_attach) failed |= run_init_attach(&sess);
    if (!failed && (do_unsigned || do_calc || do_live_calc)) {
        failed |= run_unsigned_attach(&sess, shell_path, &shell_map_id, &shell_alloc);
    }
    if (!failed && do_probe_invoke) failed |= run_probe_invoke(&sess);
    if (!failed && do_live_calc) {
        failed |= run_live_calc(&sess, skel_dir, skel_uri, live_calc_iters, &listener);
    }
    if (!failed && large_map_mb) failed |= run_large_map_test(&sess, large_map_mb);
    if (!failed && do_map) failed |= run_map_stress(&sess, map_iters);
    if (!failed && do_calc) failed |= run_calc_and_hvx(&sess, calc_iters);

    if (shell_map_id) (void)cdsprpc_mem_unmap(&sess, shell_map_id);
    free(shell_alloc);
    /* Close session first so INIT_RELEASE wakes any blocked adsp_listener_next2 thread. */
    cdsprpc_close(&sess);
    if (listener) cdsprpc_listener_stop(listener);

    if (use_mock && !failed && (mock.active_maps != 0u || mock.mapped_bytes != 0u)) {
        fprintf(stderr, "FAIL: leaked %u active mock maps (%" PRIu64 " bytes)\n",
                mock.active_maps, mock.mapped_bytes);
        return 1;
    }
    return failed ? 1 : 0;
}
