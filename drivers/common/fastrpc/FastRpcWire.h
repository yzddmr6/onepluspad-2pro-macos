/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

/* SensorsRpc.h and Linux fastrpc.c:963-971,1220-1230. Normal memory for
 * messages. Metadata uses caller-provided accessors for device mappings. */
enum { FrpcInvokeBytes = 40, FrpcPage = 4096, FrpcLists = 16*8 + 64*4 };
typedef struct {
    uint32_t pid, tid;
    uint64_t ctx;
    uint32_t handle, sc;
    uint64_t addr, size;
} FrpcInvoke;
typedef struct { uint32_t offset, length; } FrpcArg;
typedef struct {
    void (*zero)(uint8_t *, uint32_t);
    void (*put32)(uint8_t *, uint32_t);
    void (*put64)(uint8_t *, uint64_t);
} FrpcWriter;

static inline uint64_t frpc_get(const uint8_t *p, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i) v |= (uint64_t)p[i] << (8 * i);
    return v;
}
static inline void frpc_put(uint8_t *p, uint64_t v, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
static inline int frpc_encode(uint8_t *p, uint32_t len, const FrpcInvoke *v)
{
    if (!p || !v || len != FrpcInvokeBytes) return 0;
    frpc_put(p, v->pid, 4);
    frpc_put(p + 4, v->tid, 4);
    frpc_put(p + 8, v->ctx, 8);
    frpc_put(p + 16, v->handle, 4);
    frpc_put(p + 20, v->sc, 4);
    frpc_put(p + 24, v->addr, 8);
    frpc_put(p + 32, v->size, 8);
    return 1;
}
static inline int frpc_decode(const uint8_t *p, uint32_t len, FrpcInvoke *v)
{
    if (!p || !v || len != FrpcInvokeBytes) return 0;
    v->pid = (uint32_t)frpc_get(p, 4);
    v->tid = (uint32_t)frpc_get(p + 4, 4);
    v->ctx = frpc_get(p + 8, 8);
    v->handle = (uint32_t)frpc_get(p + 16, 4);
    v->sc = (uint32_t)frpc_get(p + 20, 4);
    v->addr = frpc_get(p + 24, 8);
    v->size = frpc_get(p + 32, 8);
    return 1;
}
static inline int frpc_response(const uint8_t *p, uint32_t len, uint64_t *ctx, int32_t *result)
{
    if (!p || len < 12 || !ctx || !result) return 0;
    *ctx = frpc_get(p, 8);
    *result = (int32_t)frpc_get(p + 8, 4);
    return 1;
}

/* Buffer-only invokes. No bytes change on failure. Capacity excludes any
 * inline arguments following the headers, e.g. SensorsRpc's kPrimIn. */
static inline int frpc_metadata(uint8_t *a, uint32_t capacity, const FrpcWriter *w,
                                uint32_t cb, uint64_t base, uint32_t bytes,
                                const FrpcArg *args, uint32_t n)
{
    if (!a || !w || !w->zero || !w->put32 || !w->put64 || (n && !args) ||
        cb > 255 || base > UINT32_MAX || (base | bytes) & (FrpcPage - 1) ||
        base + bytes > (1ull << 32) || bytes < FrpcPage || capacity > FrpcPage ||
        n > (FrpcPage - FrpcLists) / 40 || n * 40 + FrpcLists > capacity) return 0;
    const uint32_t list = n * 16, pages = list + n * 8, used = n * 40 + FrpcLists;
    for (uint32_t i = 0; i < n; ++i) {
        if (!args[i].length) continue;
        if (args[i].offset < used || args[i].offset > bytes || args[i].length > bytes - args[i].offset) return 0;
    }
    w->zero(a, used);
    for (uint32_t i = 0; i < n; ++i) {
        w->put32(a + list + i * 8 + 4, i);
        if (!args[i].length) continue;
        const uint64_t at = base + args[i].offset;
        const uint64_t first = at & ~(uint64_t)(FrpcPage - 1);
        const uint64_t end = (at + args[i].length + FrpcPage - 1) & ~(uint64_t)(FrpcPage - 1);
        w->put64(a + i * 16, at);
        w->put64(a + i * 16 + 8, args[i].length);
        w->put32(a + list + i * 8, 1);
        w->put64(a + pages + i * 16, (uint64_t)cb << 32 | first);
        w->put64(a + pages + i * 16 + 8, end - first);
    }
    return 1;
}

/* Linux drivers/misc/fastrpc.c init handle, RMIDs, scalars, and PD notify sentinel. */
enum {
    FrpcInitHandle            = 1u,
    FrpcRmidInitAttach        = 0u,
    FrpcRmidInitRelease       = 1u,
    FrpcRmidInitCreate        = 6u,
    FrpcRmidInitCreateAttr    = 7u,
    FrpcPdRoot                = 0u,
    FrpcPdUser                = 1u,
    FrpcPdSensors             = 2u,
};
#define FRPC_SCALARS(method, in, out) \
    (((uint32_t)(method) << 24) | ((uint32_t)(in) << 16) | ((uint32_t)(out) << 8))
#define FRPC_DSP_PD_NOTIFY_CTX 0x00000000ffffffffULL

typedef struct { uint32_t iova, length; } FrpcScatteredArg;

/* Scattered buffer-only invoke metadata: each arg carries its own 32-bit IOVA in cb. */
static inline int frpc_metadata_scattered(uint8_t *a, uint32_t capacity, const FrpcWriter *w,
                                          uint32_t cb, const FrpcScatteredArg *args, uint32_t n)
{
    if (!a || !w || !w->zero || !w->put32 || !w->put64 || (n && !args) ||
        cb > 255 || capacity > FrpcPage ||
        n > (FrpcPage - FrpcLists) / 40 || n * 40 + FrpcLists > capacity) return 0;
    const uint32_t list = n * 16, pages = list + n * 8, used = n * 40 + FrpcLists;
    for (uint32_t i = 0; i < n; ++i) {
        if (!args[i].length) continue;
        if (!args[i].iova || (uint64_t)args[i].iova + args[i].length > (1ull << 32)) return 0;
    }
    w->zero(a, used);
    for (uint32_t i = 0; i < n; ++i) {
        w->put32(a + list + i * 8 + 4, i);
        if (!args[i].length) continue;
        const uint64_t at = args[i].iova;
        const uint64_t first = at & ~(uint64_t)(FrpcPage - 1);
        const uint64_t end = (at + args[i].length + FrpcPage - 1) & ~(uint64_t)(FrpcPage - 1);
        w->put64(a + i * 16, at);
        w->put64(a + i * 16 + 8, args[i].length);
        w->put32(a + list + i * 8, 1);
        w->put64(a + pages + i * 16, (uint64_t)cb << 32 | first);
        w->put64(a + pages + i * 16 + 8, end - first);
    }
    return 1;
}
