/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room Hexagon v79 HMX hardware lock & 32x32 FP16 matrix engine probe
 * skeleton (liberhai_hmx_probe_skel.so). Linked with hexagon_skel.ld (3-PHDR).
 * Also compiles on host for ASan/UBSan unit testing.
 */
#include <stddef.h>
#include <stdint.h>
#include "hexagon_hmx_isa.h"

#ifdef __hexagon__
static inline void *hmx_memset(void *dst, int c, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; ++i) p[i] = (uint8_t)c;
    return dst;
}
static inline void *hmx_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}
#define memset hmx_memset
#define memcpy hmx_memcpy
#else
#include <string.h>
#endif

#define REMOTE_SCALARS_METHOD(sc)  (((sc) >> 24) & 0xFFu)
#define REMOTE_SCALARS_INBUFS(sc)  (((sc) >> 16) & 0xFFu)
#define REMOTE_SCALARS_OUTBUFS(sc) (((sc) >> 8) & 0xFFu)

typedef struct {
    void    *pv;
    uint32_t nLen;
} hmx_remote_buf_t;

typedef union {
    hmx_remote_buf_t buf;
    uint32_t         h;
} hmx_remote_arg_t;

#ifdef __hexagon__
/* Weak symbols resolved dynamically from fastrpc_shell_unsigned_3 */
extern int      HAP_power_set(void *context, void *request) __attribute__((weak));
extern int      compute_resource_attr_init(void *attr) __attribute__((weak));
extern int      compute_resource_attr_set_hmx_param(void *attr, uint8_t enable) __attribute__((weak));
extern int      compute_resource_attr_set_vtcm_param(void *attr, uint32_t size, uint8_t single_page) __attribute__((weak));
extern void    *compute_resource_attr_get_vtcm_ptr(void *attr) __attribute__((weak));
extern uint32_t compute_resource_acquire(void *attr, uint32_t timeout_us) __attribute__((weak));
extern int      compute_resource_release(uint32_t context_id) __attribute__((weak));
extern int      compute_resource_hmx_lock(uint32_t context_id) __attribute__((weak));
extern int      compute_resource_hmx_unlock(void) __attribute__((weak));
extern int      compute_resource_hmx_lock2(uint32_t context_id, uint32_t lock_type) __attribute__((weak));
extern int      compute_resource_hmx_unlock2(uint32_t context_id, uint32_t lock_type) __attribute__((weak));
extern int      qurt_hmx_lock(void) __attribute__((weak));
extern int      qurt_hmx_unlock(void) __attribute__((weak));
extern int      qurt_hmx_lock2(uint32_t lock_type) __attribute__((weak));
extern int      qurt_hmx_unlock2(uint32_t lock_type) __attribute__((weak));
extern int      __HAP_hmx_clock_limit_query(uint32_t *limit) __attribute__((weak));
extern uint64_t qurt_sysclock_get_hw_ticks(void) __attribute__((weak));

typedef struct {
    uint32_t type;
    uint32_t _pad0;
    union {
        int32_t apptype;
        struct {
            uint8_t power_up;
        } hmx;
        uint8_t raw[112];
    } u;
} hmx_hap_power_req_t;

_Static_assert(sizeof(hmx_hap_power_req_t) == 120u, "HAP_power_request_t must be 120B");

static uint32_t g_hmx_power_tag = 0x484D5831u;

static int hmx_set_power(uint8_t power_up) {
    if (!HAP_power_set) return -1;
    hmx_hap_power_req_t req;
    if (power_up) {
        memset(&req, 0, sizeof(req));
        req.type = 6u; /* HAP_power_set_apptype */
        req.u.apptype = 4; /* HAP_POWER_COMPUTE_CLIENT_CLASS */
        (void)HAP_power_set((void *)&g_hmx_power_tag, &req);
    }
    memset(&req, 0, sizeof(req));
    req.type = 13u; /* HAP_power_set_HMX */
    req.u.hmx.power_up = power_up;
    return HAP_power_set((void *)&g_hmx_power_tag, &req);
}
#endif

static inline uint64_t hmx_read_ticks(void) {
#ifdef __hexagon__
    return qurt_sysclock_get_hw_ticks ? qurt_sysclock_get_hw_ticks() : 0ull;
#else
    return 0ull;
#endif
}

static void hmx_run_hw_probe(erhai_hmx_probe_out_t *out) {
    memset(out, 0, sizeof(*out));
    out->abi_version = ERHAI_HMX_PROBE_ABI_VERSION;
    out->vtcm_bytes_req = 256u * 1024u;
    out->rc_power_up = -999;
    out->rc_power_down = -999;
    out->rc_attr_init = -999;
    out->rc_set_hmx = -999;
    out->rc_set_vtcm = -999;
    out->rc_cr_hmx_lock = -999;
    out->rc_cr_hmx_unlock = -999;
    out->rc_cr_hmx_lock2 = -999;
    out->rc_cr_hmx_unlock2 = -999;
    out->rc_cr_release = -999;
    out->rc_qurt_hmx_lock = -999;
    out->rc_qurt_hmx_unlock = -999;
    out->rc_clk_query = -999;

#ifdef __hexagon__
    uint32_t m = 0u;
    if (HAP_power_set)                        m |= ERHAI_HMX_SYM_HAP_POWER_SET;
    if (compute_resource_attr_init)           m |= ERHAI_HMX_SYM_CR_ATTR_INIT;
    if (compute_resource_attr_set_hmx_param)  m |= ERHAI_HMX_SYM_CR_SET_HMX;
    if (compute_resource_attr_set_vtcm_param) m |= ERHAI_HMX_SYM_CR_SET_VTCM;
    if (compute_resource_attr_get_vtcm_ptr)   m |= ERHAI_HMX_SYM_CR_GET_VTCM_PTR;
    if (compute_resource_acquire)             m |= ERHAI_HMX_SYM_CR_ACQUIRE;
    if (compute_resource_release)             m |= ERHAI_HMX_SYM_CR_RELEASE;
    if (compute_resource_hmx_lock)            m |= ERHAI_HMX_SYM_CR_HMX_LOCK;
    if (compute_resource_hmx_unlock)          m |= ERHAI_HMX_SYM_CR_HMX_UNLOCK;
    if (compute_resource_hmx_lock2)           m |= ERHAI_HMX_SYM_CR_HMX_LOCK2;
    if (compute_resource_hmx_unlock2)         m |= ERHAI_HMX_SYM_CR_HMX_UNLOCK2;
    if (qurt_hmx_lock)                        m |= ERHAI_HMX_SYM_QURT_HMX_LOCK;
    if (qurt_hmx_unlock)                      m |= ERHAI_HMX_SYM_QURT_HMX_UNLOCK;
    if (qurt_hmx_lock2)                       m |= ERHAI_HMX_SYM_QURT_HMX_LOCK2;
    if (qurt_hmx_unlock2)                     m |= ERHAI_HMX_SYM_QURT_HMX_UNLOCK2;
    if (__HAP_hmx_clock_limit_query)          m |= ERHAI_HMX_SYM_HMX_CLK_QUERY;
    out->sym_mask = m;

    /* 1. Power up HMX clock/rail */
    out->rc_power_up = hmx_set_power(1u);

    /* 2. Query HMX clock limit if exported */
    if (__HAP_hmx_clock_limit_query) {
        uint32_t lim = 0u;
        out->rc_clk_query = __HAP_hmx_clock_limit_query(&lim);
        out->hmx_clk_limit = lim;
    }

    /* 3. Acquire compute resource with HMX + 256 KiB VTCM and lock/unlock HMX */
    if (compute_resource_attr_init && compute_resource_attr_set_hmx_param &&
        compute_resource_attr_set_vtcm_param && compute_resource_acquire) {
        uint8_t attr[128];
        memset(attr, 0, sizeof(attr));
        out->rc_attr_init = compute_resource_attr_init(attr);
        out->rc_set_hmx   = compute_resource_attr_set_hmx_param(attr, 1u);
        out->rc_set_vtcm  = compute_resource_attr_set_vtcm_param(attr, out->vtcm_bytes_req, 1u);
        uint32_t cid = compute_resource_acquire(attr, 0u);
        out->cr_ctx_id = cid;
        if (cid != 0u) {
            if (compute_resource_attr_get_vtcm_ptr) {
                void *vp = compute_resource_attr_get_vtcm_ptr(attr);
                out->vtcm_ptr_lo = (uint32_t)(uintptr_t)vp;
            }
            if (compute_resource_hmx_lock && compute_resource_hmx_unlock) {
                out->rc_cr_hmx_lock = compute_resource_hmx_lock(cid);
                if (out->rc_cr_hmx_lock == 0) {
                    out->rc_cr_hmx_unlock = compute_resource_hmx_unlock();
                }
            }
            if (compute_resource_hmx_lock2 && compute_resource_hmx_unlock2) {
                out->rc_cr_hmx_lock2 = compute_resource_hmx_lock2(cid, 0u /* NON_SHARED */);
                if (out->rc_cr_hmx_lock2 == 0) {
                    out->rc_cr_hmx_unlock2 = compute_resource_hmx_unlock2(cid, 0u);
                }
            }
            if (compute_resource_release) {
                out->rc_cr_release = compute_resource_release(cid);
            }
        }
    }

    /* 4. Direct qurt_hmx_lock / unlock probe */
    if (qurt_hmx_lock && qurt_hmx_unlock) {
        out->rc_qurt_hmx_lock = qurt_hmx_lock();
        if (out->rc_qurt_hmx_lock == 0) {
            out->rc_qurt_hmx_unlock = qurt_hmx_unlock();
        }
    }

    /* 5. Symmetric HMX power down */
    out->rc_power_down = hmx_set_power(0u);
#else
    out->sym_mask = 0xFFFFu;
    out->rc_power_up = 0;
    out->rc_power_down = 0;
    out->rc_attr_init = 0;
    out->rc_set_hmx = 0;
    out->rc_set_vtcm = 0;
    out->cr_ctx_id = 1u;
    out->vtcm_ptr_lo = 0xD8000000u;
    out->rc_cr_hmx_lock = 0;
    out->rc_cr_hmx_unlock = 0;
    out->rc_cr_hmx_lock2 = 0;
    out->rc_cr_hmx_unlock2 = 0;
    out->rc_cr_release = 0;
    out->rc_qurt_hmx_lock = 0;
    out->rc_qurt_hmx_unlock = 0;
    out->rc_clk_query = 0;
#endif
}

static void hmx_run_vtcm_exec(const erhai_hmx_exec_in_t *in,
                              const uint16_t *tile_a,
                              const uint16_t *tile_b,
                              uint16_t *tile_out,
                              erhai_hmx_exec_out_t *out) {
    memset(out, 0, sizeof(*out));
    uint64_t t0 = hmx_read_ticks();
    uint32_t iters = in->iters ? in->iters : 1u;
#ifdef __hexagon__
    uint32_t req_vtcm = in->vtcm_bytes ? in->vtcm_bytes : (256u * 1024u);
    out->rc_power_up = hmx_set_power(1u);
    if (!compute_resource_attr_init || !compute_resource_attr_set_hmx_param ||
        !compute_resource_attr_set_vtcm_param || !compute_resource_acquire ||
        !compute_resource_attr_get_vtcm_ptr || !compute_resource_release ||
        !compute_resource_hmx_lock || !compute_resource_hmx_unlock) {
        out->status = -10;
        hmx_set_power(0u);
        return;
    }
    uint8_t attr[128];
    memset(attr, 0, sizeof(attr));
    compute_resource_attr_init(attr);
    compute_resource_attr_set_hmx_param(attr, 1u);
    compute_resource_attr_set_vtcm_param(attr, req_vtcm, 1u);
    uint32_t cid = compute_resource_acquire(attr, 0u);
    if (cid == 0u) {
        out->status = -11;
        hmx_set_power(0u);
        return;
    }
    uint8_t *vtcm = (uint8_t *)compute_resource_attr_get_vtcm_ptr(attr);
    if (!vtcm) {
        compute_resource_release(cid);
        hmx_set_power(0u);
        out->status = -12;
        return;
    }
    uintptr_t base = ((uintptr_t)vtcm + (ERHAI_HMX_TILE_ALIGN - 1u)) &
                     ~(uintptr_t)(ERHAI_HMX_TILE_ALIGN - 1u);
    uint16_t *va    = (uint16_t *)(base + 0u);
    uint16_t *vb    = (uint16_t *)(base + 2048u);
    uint16_t *vout  = (uint16_t *)(base + 4096u);
    uint32_t *vbias = (uint32_t *)(base + 6144u);

    out->vtcm_a_aligned    = (((uintptr_t)va & (ERHAI_HMX_TILE_ALIGN - 1u)) == 0u) ? 1u : 0u;
    out->vtcm_b_aligned    = (((uintptr_t)vb & (ERHAI_HMX_TILE_ALIGN - 1u)) == 0u) ? 1u : 0u;
    out->vtcm_out_aligned  = (((uintptr_t)vout & (ERHAI_HMX_TILE_ALIGN - 1u)) == 0u) ? 1u : 0u;
    out->vtcm_bias_aligned = (((uintptr_t)vbias & (ERHAI_HMX_BIAS_ALIGN - 1u)) == 0u) ? 1u : 0u;

    uint32_t raw_croton = (in->flags & 1u) != 0u;
    if (in->exec_mode == ERHAI_HMX_EXEC_PLUMBING || raw_croton) {
        memcpy(va, tile_a, ERHAI_HMX_TILE_BYTES);
        memcpy(vb, tile_b, ERHAI_HMX_TILE_BYTES);
    } else {
        erhai_hmx_pack_croton_hf(va, tile_a);
        erhai_hmx_pack_croton_hf(vb, tile_b);
    }
    memset(vout, 0, ERHAI_HMX_TILE_BYTES);
    erhai_hmx_init_bias_block(vbias, ERHAI_HMX_FP16_ONE, ERHAI_HMX_FP16_ZERO);
    out->bias_word0 = vbias[0];

    /* Verify VTCM tile integrity */
    uint32_t mism = 0u;
    if (in->exec_mode == ERHAI_HMX_EXEC_PLUMBING || raw_croton) {
        for (uint32_t i = 0; i < ERHAI_HMX_TILE_ELEMS; ++i) {
            if (va[i] != tile_a[i] || vb[i] != tile_b[i]) mism++;
        }
    }
    out->vtcm_roundtrip_mismatches = mism;

    /* Lock HMX context around VTCM tile compute window */
    out->rc_hmx_lock = compute_resource_hmx_lock(cid);
    if (out->rc_hmx_lock == 0) {
        uint64_t ht0 = hmx_read_ticks();
        if (in->exec_mode == ERHAI_HMX_EXEC_PLUMBING) {
            erhai_hmx_ref_matmul_fp16_32x32(va, vb, vout);
        } else if (in->exec_mode == ERHAI_HMX_EXEC_CLRACC_ONLY) {
            for (uint32_t it = 0; it < iters; ++it) {
                erhai_hmx_hw_clracc_hf();
            }
        } else if (in->exec_mode == ERHAI_HMX_EXEC_FP16_DEEP) {
            erhai_hmx_hw_load_bias2(vbias);
            for (uint32_t it = 0; it < iters; ++it) {
                erhai_hmx_hw_clracc_hf();
                erhai_hmx_hw_mac_hf_deep(va, ERHAI_HMX_TILE_RANGE, vb, ERHAI_HMX_TILE_RANGE);
                erhai_hmx_hw_cvt_hf(ERHAI_HMX_CVT_LINEAR_CLEAR);
                erhai_hmx_hw_store_cvt(vout, ERHAI_HMX_TILE_RANGE);
            }
        } else if (in->exec_mode == ERHAI_HMX_EXEC_FP16_MACLOOP) {
            erhai_hmx_hw_clracc_hf();
            erhai_hmx_hw_load_bias2(vbias);
            for (uint32_t it = 0; it < iters; ++it) {
                erhai_hmx_hw_mac_hf_deep(va, ERHAI_HMX_TILE_RANGE, vb, ERHAI_HMX_TILE_RANGE);
            }
            erhai_hmx_hw_cvt_hf(ERHAI_HMX_CVT_LINEAR_CLEAR);
            erhai_hmx_hw_store_cvt(vout, ERHAI_HMX_TILE_RANGE);
        } else if (in->exec_mode == ERHAI_HMX_EXEC_FP16_BLK) {
            erhai_hmx_hw_load_bias2(vbias);
            for (uint32_t it = 0; it < iters; ++it) {
                erhai_hmx_hw_clracc_hf();
                erhai_hmx_hw_mac_hf_blk(va, ERHAI_HMX_TILE_RANGE, vb, ERHAI_HMX_TILE_RANGE);
                erhai_hmx_hw_cvt_hf(ERHAI_HMX_CVT_LINEAR_CLEAR);
                erhai_hmx_hw_store_cvt(vout, ERHAI_HMX_TILE_RANGE);
            }
        }
        out->hmx_ticks = hmx_read_ticks() - ht0;
        out->rc_hmx_unlock = compute_resource_hmx_unlock();
    }

    if (in->exec_mode == ERHAI_HMX_EXEC_PLUMBING || raw_croton) {
        memcpy(tile_out, vout, ERHAI_HMX_TILE_BYTES);
    } else if (in->exec_mode == ERHAI_HMX_EXEC_CLRACC_ONLY) {
        memset(tile_out, 0, ERHAI_HMX_TILE_BYTES);
    } else {
        erhai_hmx_unpack_croton_hf(tile_out, vout);
    }

    compute_resource_release(cid);
    hmx_set_power(0u);
    out->status = (out->rc_hmx_lock == 0 && mism == 0u) ? 0 : -13;
#else
    (void)iters;
    uint32_t bias[64];
    erhai_hmx_init_bias_block(bias, ERHAI_HMX_FP16_ONE, ERHAI_HMX_FP16_ZERO);
    out->vtcm_a_aligned = 1u;
    out->vtcm_b_aligned = 1u;
    out->vtcm_out_aligned = 1u;
    out->vtcm_bias_aligned = 1u;
    out->bias_word0 = bias[0];
    if (in->exec_mode == ERHAI_HMX_EXEC_CLRACC_ONLY) {
        memset(tile_out, 0, ERHAI_HMX_TILE_BYTES);
    } else if (in->exec_mode == ERHAI_HMX_EXEC_FP16_DEEP ||
               in->exec_mode == ERHAI_HMX_EXEC_FP16_BLK ||
               in->exec_mode == ERHAI_HMX_EXEC_PLUMBING) {
        uint16_t pa[ERHAI_HMX_TILE_ELEMS], pb[ERHAI_HMX_TILE_ELEMS];
        uint16_t ua[ERHAI_HMX_TILE_ELEMS], ub[ERHAI_HMX_TILE_ELEMS];
        uint16_t rc_out[ERHAI_HMX_TILE_ELEMS];
        erhai_hmx_pack_croton_hf(pa, tile_a);
        erhai_hmx_pack_croton_hf(pb, tile_b);
        erhai_hmx_unpack_croton_hf(ua, pa);
        erhai_hmx_unpack_croton_hf(ub, pb);
        erhai_hmx_ref_matmul_fp16_32x32(ua, ub, rc_out);
        memcpy(tile_out, rc_out, ERHAI_HMX_TILE_BYTES);
    } else {
        erhai_hmx_ref_matmul_fp16_32x32(tile_a, tile_b, tile_out);
    }
    out->hmx_ticks = 192ull;
    out->status = 0;
#endif
    out->dsp_ticks = hmx_read_ticks() - t0;
}

int erhai_hmx_probe_skel_handle_invoke(uint64_t handle, uint32_t sc, hmx_remote_arg_t *pra) {
    uint32_t method = REMOTE_SCALARS_METHOD(sc);
    uint32_t in_n   = REMOTE_SCALARS_INBUFS(sc);
    uint32_t out_n  = REMOTE_SCALARS_OUTBUFS(sc);
    (void)handle;

    if (method == ERHAI_HMX_METHOD_OPEN) {
        if (out_n >= 1u && pra && pra[in_n].buf.pv && pra[in_n].buf.nLen >= sizeof(uint64_t)) {
            uint64_t h = 0x484D5830ull;
            memcpy(pra[in_n].buf.pv, &h, sizeof(h));
        }
        return 0;
    }
    if (method == ERHAI_HMX_METHOD_CLOSE) {
        return 0;
    }
    if (method == ERHAI_HMX_METHOD_HW_PROBE) {
        if (out_n < 1u || !pra || !pra[in_n].buf.pv ||
            pra[in_n].buf.nLen < sizeof(erhai_hmx_probe_out_t)) return -2;
        hmx_run_hw_probe((erhai_hmx_probe_out_t *)pra[in_n].buf.pv);
        return 0;
    }
    if (method == ERHAI_HMX_METHOD_VTCM_EXEC) {
        if (in_n < 3u || out_n < 2u || !pra) return -2;
        if (!pra[0].buf.pv || pra[0].buf.nLen < sizeof(erhai_hmx_exec_in_t)) return -3;
        if (!pra[1].buf.pv || pra[1].buf.nLen < ERHAI_HMX_TILE_BYTES) return -4;
        if (!pra[2].buf.pv || pra[2].buf.nLen < ERHAI_HMX_TILE_BYTES) return -5;
        if (!pra[in_n + 0u].buf.pv || pra[in_n + 0u].buf.nLen < ERHAI_HMX_TILE_BYTES) return -6;
        if (!pra[in_n + 1u].buf.pv || pra[in_n + 1u].buf.nLen < sizeof(erhai_hmx_exec_out_t)) return -7;
        hmx_run_vtcm_exec((const erhai_hmx_exec_in_t *)pra[0].buf.pv,
                          (const uint16_t *)pra[1].buf.pv,
                          (const uint16_t *)pra[2].buf.pv,
                          (uint16_t *)pra[in_n + 0u].buf.pv,
                          (erhai_hmx_exec_out_t *)pra[in_n + 1u].buf.pv);
        return 0;
    }
    return -1;
}
