/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room SM8750 Hexagon v79 + HVX 128B ML/vision operator skeleton
 * (zero closed-source SDK).
 *
 * Build for SM8750 Hexagon v79 CDSP with upstream LLVM/Clang 21 + LLD 21:
 *   clang --target=hexagon-unknown-none-elf -mv79 -mhvx -mhvx-length=128b \
 *         -fPIC -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin \
 *         -c userland/fastrpc/erhai_ml_skel.c -o /tmp/erhai_ml_skel.o
 *   ld.lld -shared -soname liberhai_ml_skel.so --hash-style=sysv \
 *          -z max-page-size=0x1000 -Bsymbolic -T userland/fastrpc/hexagon_skel.ld \
 *          /tmp/erhai_ml_skel.o -o /tmp/liberhai_ml_skel.so
 *
 * Also compiles cleanly as standard host C11 (scalar fallback) for ASan/UBSan
 * host unit testing of ABI dispatch, bounds checking, and bit-exact math.
 */

#include "erhai_ml_abi.h"
#include "hexagon_hmx_isa.h"

#ifdef __hexagon__
/* Weak QuRT / POSIX / HAP / Compute-Resource symbols exported by fastrpc_shell_unsigned_3 on SM8750. */
extern int qurt_hvx_lock(int mode) __attribute__((weak));
extern int qurt_hvx_unlock(void) __attribute__((weak));
extern int qurt_hmx_lock(int mode) __attribute__((weak));
extern int qurt_hmx_unlock(void) __attribute__((weak));
extern erhai_u64_t qurt_sysclock_get_hw_ticks(void) __attribute__((weak));

typedef erhai_u32_t ml_pthread_t;
typedef struct { erhai_u32_t opaque[16]; } ml_pthread_mutex_t;
typedef struct { erhai_u32_t opaque[16]; } ml_pthread_cond_t;

extern int pthread_create(ml_pthread_t *tid, const void *attr,
                          void *(*start_routine)(void *), void *arg) __attribute__((weak));
extern int pthread_join(ml_pthread_t tid, void **retval) __attribute__((weak));
extern int pthread_mutex_init(ml_pthread_mutex_t *m, const void *attr) __attribute__((weak));
extern int pthread_mutex_destroy(ml_pthread_mutex_t *m) __attribute__((weak));
extern int pthread_mutex_lock(ml_pthread_mutex_t *m) __attribute__((weak));
extern int pthread_mutex_unlock(ml_pthread_mutex_t *m) __attribute__((weak));
extern int pthread_cond_init(ml_pthread_cond_t *c, const void *attr) __attribute__((weak));
extern int pthread_cond_destroy(ml_pthread_cond_t *c) __attribute__((weak));
extern int pthread_cond_wait(ml_pthread_cond_t *c, ml_pthread_mutex_t *m) __attribute__((weak));
extern int pthread_cond_broadcast(ml_pthread_cond_t *c) __attribute__((weak));

extern void *HAP_request_VTCM(unsigned int size, unsigned int single_page_flag) __attribute__((weak));
extern int HAP_release_VTCM(void *pVA) __attribute__((weak));
extern int HAP_power_set(void *context, void *request) __attribute__((weak));
extern void sysmon_set_dcvs_v3_protected_bus_corners(void *req, erhai_u32_t enable) __attribute__((weak));
extern void sysmon_set_dcvs_v3_core_perf_mode(void *req, erhai_u32_t mode) __attribute__((weak));
extern void sysmon_set_dcvs_v3_bus_perf_mode(void *req, erhai_u32_t mode) __attribute__((weak));
extern void sysmon_set_ddr_perf_mode(void *req, erhai_u32_t mode) __attribute__((weak));
extern int compute_resource_attr_init(void *attr) __attribute__((weak));
extern int compute_resource_attr_set_hmx_param(void *attr, erhai_u8_t enable) __attribute__((weak));
extern int compute_resource_attr_set_vtcm_param(void *attr, erhai_u32_t size, erhai_u8_t single_page) __attribute__((weak));
extern void *compute_resource_attr_get_vtcm_ptr(void *attr) __attribute__((weak));
extern erhai_u32_t compute_resource_acquire(void *attr, erhai_u32_t timeout_us) __attribute__((weak));
extern int compute_resource_release(erhai_u32_t context_id) __attribute__((weak));
extern int compute_resource_hmx_lock(erhai_u32_t context_id) __attribute__((weak));
extern int compute_resource_hmx_unlock(void) __attribute__((weak));

typedef struct {
    erhai_u32_t type;
    erhai_u32_t _pad0;
    union {
        erhai_i32_t apptype;
        struct { erhai_u8_t power_up; } hvx;
        struct { erhai_u8_t power_up; } hmx;
        struct {
            erhai_u8_t  set_mips;
            erhai_u8_t  _pad_m[3];
            erhai_u32_t mipsPerThread;
            erhai_u32_t mipsTotal;
            erhai_u8_t  set_bus_bw;
            erhai_u8_t  _pad_b[7];
            erhai_u64_t bwBytePerSec;
            erhai_u16_t busbwUsagePercentage;
            erhai_u16_t _pad1;
            erhai_u8_t  set_latency;
            erhai_u8_t  _pad_l[3];
            erhai_i32_t latency;
        } mips_bw;
        struct {
            erhai_u8_t  set_dcvs_enable;
            erhai_u8_t  dcvs_enable;
            erhai_u8_t  dcvs_option;
            erhai_u8_t  set_latency;
            erhai_i32_t latency;
            erhai_u8_t  set_core_params;
            erhai_u8_t  _pad_c;
            erhai_u16_t core_min_corner;
            erhai_u16_t core_max_corner;
            erhai_u16_t core_target_corner;
            erhai_u32_t core_param1;
            erhai_u32_t core_perf_mode;
            erhai_u32_t core_param3;
            erhai_u8_t  set_bus_params;
            erhai_u8_t  _pad_b;
            erhai_u16_t bus_min_corner;
            erhai_u16_t bus_max_corner;
            erhai_u16_t bus_target_corner;
            erhai_u32_t bus_param1;
            erhai_u32_t bus_perf_mode;
            erhai_u32_t bus_protected_corners;
            erhai_u8_t  set_duty_cycle;
            erhai_u8_t  _pad_dc[3];
            erhai_u32_t active_time;
            erhai_u32_t period;
            erhai_u32_t ddr_perf_mode;
            erhai_u32_t _res[3];
            erhai_u8_t  set_sleep_disable;
            erhai_u8_t  sleep_disable;
        } dcvs_v3;
        erhai_u8_t raw[112];
    } u;
} ml_hap_power_req_t;

_Static_assert(sizeof(ml_hap_power_req_t) == 120u, "ml_hap_power_req_t must be 120B");

/* Clean-room hidden unsigned 32-bit division so liberhai_ml_skel.so has 0 GLOBAL UND */
__attribute__((visibility("hidden")))
unsigned int __hexagon_udivsi3(unsigned int n, unsigned int d)
{
    if (d == 0u || n < d) return 0u;
    unsigned int shift = (unsigned int)(__builtin_clz(d) - __builtin_clz(n));
    unsigned int q = 0u;
    d <<= shift;
    for (unsigned int i = 0u; i <= shift; ++i) {
        q <<= 1;
        if (n >= d) {
            n -= d;
            q |= 1u;
        }
        d >>= 1;
    }
    return q;
}

static inline erhai_u64_t skel_read_cycles(void)
{
    erhai_u64_t c;
    __asm__ volatile("%0 = upcycle" : "=r"(c));
    return c;
}

static inline erhai_u64_t skel_read_hw_ticks(void)
{
    return qurt_sysclock_get_hw_ticks ? qurt_sysclock_get_hw_ticks() : 0ull;
}

static inline int skel_hvx_lock(erhai_u32_t flags)
{
    if (flags & ERHAI_ML_FLAG_DISABLE_HVX) return 0;
    if (qurt_hvx_lock && qurt_hvx_unlock && qurt_hvx_lock(1) == 0) return 1;
    return 0;
}

static inline void skel_hvx_unlock(int locked)
{
    if (locked && qurt_hvx_unlock) (void)qurt_hvx_unlock();
}

static int skel_threads_available(void)
{
    return (pthread_create && pthread_join);
}
#else
static inline erhai_u64_t skel_read_cycles(void) { return 0ull; }
static inline erhai_u64_t skel_read_hw_ticks(void) { return 0ull; }
static inline int skel_hvx_lock(erhai_u32_t flags) { (void)flags; return 0; }
static inline void skel_hvx_unlock(int locked) { (void)locked; }
#endif

static inline void skel_zero(void *dst, erhai_u32_t bytes)
{
    erhai_u8_t *p = (erhai_u8_t *)dst;
    erhai_u32_t i = 0u;
    if ((((erhai_uptr_t)p) & 7u) == 0u) {
        erhai_u64_t *p64 = (erhai_u64_t *)p;
        erhai_u32_t n64 = bytes >> 3;
        for (erhai_u32_t k = 0u; k < n64; ++k) p64[k] = 0ull;
        i = n64 << 3;
    }
    for (; i < bytes; ++i) p[i] = 0u;
}

static inline void skel_copy(void *dst, const void *src, erhai_u32_t bytes)
{
    erhai_u8_t *d = (erhai_u8_t *)dst;
    const erhai_u8_t *s = (const erhai_u8_t *)src;
    erhai_u32_t i = 0u;
    if (((((erhai_uptr_t)d) | ((erhai_uptr_t)s)) & 7u) == 0u) {
        erhai_u64_t *d64 = (erhai_u64_t *)d;
        const erhai_u64_t *s64 = (const erhai_u64_t *)s;
        erhai_u32_t n64 = bytes >> 3;
        for (erhai_u32_t k = 0u; k < n64; ++k) d64[k] = s64[k];
        i = n64 << 3;
    } else if (((((erhai_uptr_t)d) | ((erhai_uptr_t)s)) & 1u) == 0u) {
        erhai_u16_t *d16 = (erhai_u16_t *)d;
        const erhai_u16_t *s16 = (const erhai_u16_t *)s;
        erhai_u32_t n16 = bytes >> 1;
        for (erhai_u32_t k = 0u; k < n16; ++k) d16[k] = s16[k];
        i = n16 << 1;
    }
    for (; i < bytes; ++i) d[i] = s[i];
}

/* ============================================================================
 * Persistent ML Context: 8 MiB VTCM + HMX Hardware Lock + 6-Thread HVX Pool
 * ============================================================================ */

typedef void (*ml_pool_fn_t)(void *arg, erhai_u32_t tid, erhai_u32_t nth);

typedef struct {
    erhai_u32_t        initialized;
    erhai_u32_t        hmx_ready;
    erhai_u32_t        hmx_powered;
    erhai_u32_t        hmx_use_qurt;
    erhai_u32_t        cr_ctx_id;
    erhai_u32_t        vtcm_via_cr;
    erhai_u32_t        vtcm_via_hap;
    void              *vtcm_ptr;
    erhai_u32_t        vtcm_bytes;
    erhai_u32_t        power_ctx_tag;
    erhai_u32_t        mlp_cache_valid;
    erhai_u32_t        mlp_cache_tag;
    erhai_u32_t        mlp_cache_num_layers;
    erhai_u32_t        mlp_cache_act_bytes;
    erhai_u32_t        mlp_cache_w_off[ERHAI_ML_MLP_MAX_LAYERS];
    erhai_u32_t        mlp_cache_b_off[ERHAI_ML_MLP_MAX_LAYERS];
#ifdef __hexagon__
    erhai_u32_t        pool_ready;
    erhai_u32_t        pool_threads;
    ml_pthread_t       workers[ERHAI_ML_MAX_THREADS];
    ml_pthread_mutex_t mu;
    ml_pthread_cond_t  cv_go;
    ml_pthread_cond_t  cv_done;
    ml_pool_fn_t       job_fn;
    void              *job_arg;
    erhai_u32_t        job_nth;
    erhai_u32_t        job_gen;
    erhai_u32_t        job_done_cnt;
    erhai_u32_t        pool_stop;
    volatile erhai_u32_t busy_mode;
    volatile erhai_u32_t spin_gen;
    volatile erhai_u32_t spin_entered;
    volatile erhai_u32_t spin_done;
#endif
} ml_ctx_t;

static ml_ctx_t g_ml_ctx;

#ifdef __hexagon__
typedef struct {
    ml_ctx_t   *ctx;
    erhai_u32_t tid;
} ml_pool_worker_arg_t;

static ml_pool_worker_arg_t g_ml_worker_args[ERHAI_ML_MAX_THREADS];

static void *ml_pool_worker_main(void *varg)
{
    ml_pool_worker_arg_t *wa = (ml_pool_worker_arg_t *)varg;
    ml_ctx_t *c = wa->ctx;
    const erhai_u32_t tid = wa->tid;
    erhai_u32_t last_gen = 0u;
    int hvx = skel_hvx_lock(0u);
    for (;;) {
        pthread_mutex_lock(&c->mu);
        while (!c->pool_stop && !c->busy_mode && c->job_gen == last_gen) {
            pthread_cond_wait(&c->cv_go, &c->mu);
        }
        if (c->pool_stop) {
            pthread_mutex_unlock(&c->mu);
            break;
        }
        if (c->busy_mode) {
            pthread_mutex_unlock(&c->mu);
            erhai_u32_t sgen = __atomic_load_n(&c->spin_gen, __ATOMIC_ACQUIRE);
            __atomic_fetch_add(&c->spin_entered, 1u, __ATOMIC_RELEASE);
            for (;;) {
                erhai_u32_t cur_gen;
                do {
                    cur_gen = __atomic_load_n(&c->spin_gen, __ATOMIC_ACQUIRE);
                } while (cur_gen == sgen);
                sgen = cur_gen;
                if (!__atomic_load_n(&c->busy_mode, __ATOMIC_ACQUIRE)) {
                    break;
                }
                ml_pool_fn_t fn = c->job_fn;
                void *arg = c->job_arg;
                erhai_u32_t nth = c->job_nth;
                if (fn && tid < nth) {
                    fn(arg, tid, nth);
                }
                __atomic_fetch_add(&c->spin_done, 1u, __ATOMIC_RELEASE);
            }
            __atomic_fetch_add(&c->spin_done, 1u, __ATOMIC_RELEASE);
            continue;
        }
        last_gen = c->job_gen;
        ml_pool_fn_t fn = c->job_fn;
        void *arg = c->job_arg;
        erhai_u32_t nth = c->job_nth;
        pthread_mutex_unlock(&c->mu);

        if (fn && tid < nth) {
            fn(arg, tid, nth);
        }

        pthread_mutex_lock(&c->mu);
        c->job_done_cnt++;
        if (c->job_done_cnt >= c->pool_threads - 1u) {
            pthread_cond_broadcast(&c->cv_done);
        }
        pthread_mutex_unlock(&c->mu);
    }
    skel_hvx_unlock(hvx);
    return (void *)0;
}

static int ml_set_hmx_power(ml_ctx_t *c, erhai_u8_t power_up)
{
    if (!HAP_power_set) return -1;
    void *pctx = (void *)&c->power_ctx_tag;
    ml_hap_power_req_t req;
    if (power_up) {
        skel_zero(&req, (erhai_u32_t)sizeof(req));
        req.type = 6u; /* HAP_POWER_SET_APPTYPE */
        req.u.apptype = 4; /* HAP_POWER_COMPUTE_CLIENT_CLASS */
        (void)HAP_power_set(pctx, &req);
    }
    skel_zero(&req, (erhai_u32_t)sizeof(req));
    req.type = 5u; /* HAP_POWER_SET_HVX */
    req.u.hvx.power_up = power_up;
    (void)HAP_power_set(pctx, &req);

    skel_zero(&req, (erhai_u32_t)sizeof(req));
    req.type = 1u; /* HAP_POWER_SET_MIPS_BW */
    req.u.mips_bw.set_mips = 1u;
    req.u.mips_bw.mipsPerThread = power_up ? 2500u : 0u;
    req.u.mips_bw.mipsTotal = power_up ? 6000u : 0u;
    req.u.mips_bw.set_bus_bw = 1u;
    req.u.mips_bw.bwBytePerSec = power_up ? (76ull * 1024ull * 1024ull * 1024ull) : 0ull;
    req.u.mips_bw.busbwUsagePercentage = power_up ? 100u : 0u;
    req.u.mips_bw.set_latency = 1u;
    req.u.mips_bw.latency = power_up ? 40 : 65535;
    (void)HAP_power_set(pctx, &req);

    skel_zero(&req, (erhai_u32_t)sizeof(req));
    req.type = 12u; /* HAP_POWER_SET_DCVS_V3 */
    req.u.dcvs_v3.set_dcvs_enable = 1u;
    req.u.dcvs_v3.dcvs_enable = power_up ? 0u : 1u;
    req.u.dcvs_v3.dcvs_option = 0x10u; /* HAP_DCVS_V2_PERFORMANCE_MODE */
    req.u.dcvs_v3.set_latency = 1u;
    req.u.dcvs_v3.latency = power_up ? 40 : 65535;
    req.u.dcvs_v3.set_core_params = 1u;
    req.u.dcvs_v3.core_min_corner    = power_up ? 0xA0u : 0x10u;
    req.u.dcvs_v3.core_max_corner    = power_up ? 0xA0u : 0x10u;
    req.u.dcvs_v3.core_target_corner = power_up ? 0xA0u : 0x10u;
    req.u.dcvs_v3.set_bus_params = 1u;
    req.u.dcvs_v3.bus_min_corner     = power_up ? 0xA0u : 0x10u;
    req.u.dcvs_v3.bus_max_corner     = power_up ? 0xA0u : 0x10u;
    req.u.dcvs_v3.bus_target_corner  = power_up ? 0xA0u : 0x10u;
    req.u.dcvs_v3.set_sleep_disable = 1u;
    req.u.dcvs_v3.sleep_disable = power_up ? 1u : 0u;
    if (sysmon_set_dcvs_v3_protected_bus_corners) {
        sysmon_set_dcvs_v3_protected_bus_corners(&req, power_up ? 1u : 0u);
    }
    if (power_up) {
        if (sysmon_set_dcvs_v3_core_perf_mode) sysmon_set_dcvs_v3_core_perf_mode(&req, 0u);
        if (sysmon_set_dcvs_v3_bus_perf_mode)  sysmon_set_dcvs_v3_bus_perf_mode(&req, 0u);
        if (sysmon_set_ddr_perf_mode)          sysmon_set_ddr_perf_mode(&req, 0u);
    }
    (void)HAP_power_set(pctx, &req);

    skel_zero(&req, (erhai_u32_t)sizeof(req));
    req.type = 13u; /* HAP_POWER_SET_HMX */
    req.u.hmx.power_up = power_up;
    return HAP_power_set(pctx, &req);
}

static void ml_ctx_ensure_open(ml_ctx_t *c)
{
    if (c->initialized) return;
    skel_zero(c, (erhai_u32_t)sizeof(*c));
    c->initialized = 1u;
    c->power_ctx_tag = 0x45524D4Cu; /* "ERML" */

    /* 1. Power up HMX rail/clock */
    if (ml_set_hmx_power(c, 1u) == 0) {
        c->hmx_powered = 1u;
    }

    /* 2. Acquire 8 MiB VTCM + HMX via compute_resource_acquire */
    if (compute_resource_attr_init && compute_resource_attr_set_hmx_param &&
        compute_resource_attr_set_vtcm_param && compute_resource_attr_get_vtcm_ptr &&
        compute_resource_acquire) {
        static const erhai_u32_t sizes[3] = {
            8u * 1024u * 1024u,
            4u * 1024u * 1024u,
            2u * 1024u * 1024u,
        };
        for (erhai_u32_t i = 0u; i < 3u && !c->vtcm_ptr; ++i) {
            for (erhai_u32_t sp = 1u; sp <= 2u && !c->vtcm_ptr; ++sp) {
                erhai_u8_t single_page = (sp == 1u) ? 1u : 0u;
                erhai_u8_t attr[128];
                skel_zero(attr, (erhai_u32_t)sizeof(attr));
                if (compute_resource_attr_init(attr) != 0) continue;
                (void)compute_resource_attr_set_hmx_param(attr, c->hmx_powered ? 1u : 0u);
                if (compute_resource_attr_set_vtcm_param(attr, sizes[i], single_page) != 0) continue;
                erhai_u32_t cid = compute_resource_acquire(attr, 0u);
                if (cid != 0u) {
                    void *vp = compute_resource_attr_get_vtcm_ptr(attr);
                    if (vp) {
                        c->vtcm_ptr = vp;
                        c->vtcm_bytes = sizes[i];
                        c->cr_ctx_id = cid;
                        c->vtcm_via_cr = 1u;
                        if (c->hmx_powered && compute_resource_hmx_lock && compute_resource_hmx_unlock) {
                            c->hmx_ready = 1u;
                        }
                    } else if (compute_resource_release) {
                        (void)compute_resource_release(cid);
                    }
                }
            }
        }
        /* Fallback when another skel in same UserPD holds VTCM: acquire HMX-only context + HAP_request_VTCM */
        if (!c->cr_ctx_id && c->hmx_powered) {
            erhai_u8_t attr[128];
            skel_zero(attr, (erhai_u32_t)sizeof(attr));
            if (compute_resource_attr_init(attr) == 0 &&
                compute_resource_attr_set_hmx_param(attr, 1u) == 0) {
                erhai_u32_t cid = compute_resource_acquire(attr, 0u);
                if (cid != 0u) {
                    c->cr_ctx_id = cid;
                    if (compute_resource_hmx_lock && compute_resource_hmx_unlock) {
                        c->hmx_ready = 1u;
                    }
                }
            }
        }
    }
    if (!c->vtcm_ptr && HAP_request_VTCM && HAP_release_VTCM) {
        static const erhai_u32_t sizes[3] = {
            8u * 1024u * 1024u,
            4u * 1024u * 1024u,
            2u * 1024u * 1024u,
        };
        for (erhai_u32_t i = 0u; i < 3u; ++i) {
            void *p = HAP_request_VTCM(sizes[i], 0u);
            if (p) {
                c->vtcm_ptr = p;
                c->vtcm_bytes = sizes[i];
                c->vtcm_via_hap = 1u;
                break;
            }
        }
    }
    if (!c->hmx_ready && c->hmx_powered && qurt_hmx_lock && qurt_hmx_unlock) {
        c->hmx_use_qurt = 1u;
        c->hmx_ready = 1u;
    }

    /* 3. Create persistent 6-thread HVX worker pool */
    c->pool_threads = 1u;
    if (pthread_create && pthread_join && pthread_mutex_init && pthread_mutex_destroy &&
        pthread_mutex_lock && pthread_mutex_unlock && pthread_cond_init &&
        pthread_cond_destroy && pthread_cond_wait && pthread_cond_broadcast) {
        if (pthread_mutex_init(&c->mu, (const void *)0) == 0 &&
            pthread_cond_init(&c->cv_go, (const void *)0) == 0 &&
            pthread_cond_init(&c->cv_done, (const void *)0) == 0) {
            erhai_u32_t created = 0u;
            for (erhai_u32_t t = 1u; t < ERHAI_ML_MAX_THREADS; ++t) {
                g_ml_worker_args[t].ctx = c;
                g_ml_worker_args[t].tid = t;
                if (pthread_create(&c->workers[t], (const void *)0,
                                   ml_pool_worker_main, &g_ml_worker_args[t]) == 0) {
                    created++;
                } else {
                    break;
                }
            }
            if (created > 0u) {
                c->pool_threads = 1u + created;
                c->pool_ready = 1u;
            } else {
                (void)pthread_cond_destroy(&c->cv_done);
                (void)pthread_cond_destroy(&c->cv_go);
                (void)pthread_mutex_destroy(&c->mu);
            }
        }
    }
}

static void ml_ctx_close(ml_ctx_t *c)
{
    if (!c->initialized) return;
    if (c->pool_ready) {
        pthread_mutex_lock(&c->mu);
        c->pool_stop = 1u;
        pthread_cond_broadcast(&c->cv_go);
        pthread_mutex_unlock(&c->mu);
        for (erhai_u32_t t = 1u; t < c->pool_threads; ++t) {
            void *rv = (void *)0;
            (void)pthread_join(c->workers[t], &rv);
        }
        (void)pthread_cond_destroy(&c->cv_done);
        (void)pthread_cond_destroy(&c->cv_go);
        (void)pthread_mutex_destroy(&c->mu);
        c->pool_ready = 0u;
    }
    if (c->vtcm_via_hap && c->vtcm_ptr && HAP_release_VTCM) {
        (void)HAP_release_VTCM(c->vtcm_ptr);
    }
    if (c->cr_ctx_id && compute_resource_release) {
        (void)compute_resource_release(c->cr_ctx_id);
    }
    if (c->hmx_powered) {
        (void)ml_set_hmx_power(c, 0u);
    }
    skel_zero(c, (erhai_u32_t)sizeof(*c));
}

static void ml_pool_enter_busy(ml_ctx_t *c, erhai_u32_t req_nth)
{
    if (c->pool_ready && req_nth > 1u && !c->busy_mode) {
        erhai_u32_t nworkers = c->pool_threads - 1u;
        pthread_mutex_lock(&c->mu);
        __atomic_store_n(&c->spin_entered, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&c->spin_done, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&c->busy_mode, 1u, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&c->cv_go);
        pthread_mutex_unlock(&c->mu);
        while (__atomic_load_n(&c->spin_entered, __ATOMIC_ACQUIRE) < nworkers) {
            /* spin until all workers enter lock-free loop */
        }
    }
}

static void ml_pool_leave_busy(ml_ctx_t *c)
{
    if (c->pool_ready && c->busy_mode) {
        erhai_u32_t nworkers = c->pool_threads - 1u;
        __atomic_store_n(&c->spin_done, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&c->busy_mode, 0u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&c->spin_gen, 1u, __ATOMIC_RELEASE);
        while (__atomic_load_n(&c->spin_done, __ATOMIC_ACQUIRE) < nworkers) {
            /* spin until all workers return to cond_wait */
        }
    }
}

static void ml_pool_dispatch(ml_ctx_t *c, ml_pool_fn_t fn, void *arg, erhai_u32_t req_nth)
{
    erhai_u32_t nth = req_nth;
    if (nth < 1u) nth = 1u;
    if (nth > c->pool_threads) nth = c->pool_threads;
    if (!c->pool_ready || nth <= 1u) {
        int hvx = c->busy_mode ? 0 : skel_hvx_lock(0u);
        fn(arg, 0u, 1u);
        if (hvx) skel_hvx_unlock(hvx);
        return;
    }
    if (c->busy_mode) {
        erhai_u32_t nworkers = c->pool_threads - 1u;
        c->job_fn = fn;
        c->job_arg = arg;
        c->job_nth = nth;
        __atomic_store_n(&c->spin_done, 0u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&c->spin_gen, 1u, __ATOMIC_RELEASE);
        fn(arg, 0u, nth);
        while (__atomic_load_n(&c->spin_done, __ATOMIC_ACQUIRE) < nworkers) {
            /* lock-free spin barrier */
        }
        return;
    }
    pthread_mutex_lock(&c->mu);
    c->job_fn = fn;
    c->job_arg = arg;
    c->job_nth = nth;
    c->job_done_cnt = 0u;
    c->job_gen++;
    pthread_cond_broadcast(&c->cv_go);
    pthread_mutex_unlock(&c->mu);

    /* Calling thread executes slice 0 (with HVX locked) */
    int hvx = skel_hvx_lock(0u);
    fn(arg, 0u, nth);
    skel_hvx_unlock(hvx);

    pthread_mutex_lock(&c->mu);
    while (c->job_done_cnt < c->pool_threads - 1u) {
        pthread_cond_wait(&c->cv_done, &c->mu);
    }
    pthread_mutex_unlock(&c->mu);
}

static int ml_hmx_lock(ml_ctx_t *c)
{
    if (!c->hmx_ready) return -1;
    if (c->hmx_use_qurt && qurt_hmx_lock) return qurt_hmx_lock(0);
    if (c->cr_ctx_id && compute_resource_hmx_lock) return compute_resource_hmx_lock(c->cr_ctx_id);
    return -1;
}

static void ml_hmx_unlock(ml_ctx_t *c)
{
    if (c->hmx_use_qurt && qurt_hmx_unlock) {
        (void)qurt_hmx_unlock();
    } else if (compute_resource_hmx_unlock) {
        (void)compute_resource_hmx_unlock();
    }
}
#else
static erhai_u8_t g_host_hmx_vtcm[2u * 1024u * 1024u] __attribute__((aligned(2048)));

static void ml_ctx_ensure_open(ml_ctx_t *c)
{
    if (c->initialized) return;
    skel_zero(c, (erhai_u32_t)sizeof(*c));
    c->initialized = 1u;
    c->hmx_ready = 1u;
    c->vtcm_ptr = g_host_hmx_vtcm;
    c->vtcm_bytes = (erhai_u32_t)sizeof(g_host_hmx_vtcm);
}

static void ml_ctx_close(ml_ctx_t *c)
{
    skel_zero(c, (erhai_u32_t)sizeof(*c));
}

static void ml_pool_enter_busy(ml_ctx_t *c, erhai_u32_t req_nth) { (void)c; (void)req_nth; }
static void ml_pool_leave_busy(ml_ctx_t *c) { (void)c; }

static void ml_pool_dispatch(ml_ctx_t *c, ml_pool_fn_t fn, void *arg, erhai_u32_t req_nth)
{
    (void)c;
    (void)req_nth;
    fn(arg, 0u, 1u);
}

static int ml_hmx_lock(ml_ctx_t *c) { (void)c; return 0; }
static void ml_hmx_unlock(ml_ctx_t *c) { (void)c; }
#endif

/* ============================================================================
 * Hexagon v79 HVX 128B Native Compute Kernels
 * ============================================================================ */
#ifdef __hexagon__

static erhai_i32_t hvx_dot_i8_128b(const erhai_i8_t *a, const erhai_i8_t *b, erhai_u32_t K)
{
    erhai_i32_t acc = 0;
    erhai_u32_t blocks = K >> 7;
    if (blocks > 0u) {
        erhai_i32_t tmp[32];
        __asm__ volatile(
            "v2 = vxor(v2, v2)\n"
            "1:\n"
            "v0 = vmemu(%0 + #0)\n"
            "v1 = vmemu(%1 + #0)\n"
            "v2.w += vrmpy(v0.b, v1.b)\n"
            "%0 = add(%0, #128)\n"
            "%1 = add(%1, #128)\n"
            "%2 = add(%2, #-1)\n"
            "p0 = cmp.gtu(%2, #0)\n"
            "if (p0) jump 1b\n"
            "r6 = #64\n"
            "v3 = vror(v2, r6)\n"
            "v2.w = vadd(v2.w, v3.w)\n"
            "r6 = #32\n"
            "v3 = vror(v2, r6)\n"
            "v2.w = vadd(v2.w, v3.w)\n"
            "r6 = #16\n"
            "v3 = vror(v2, r6)\n"
            "v2.w = vadd(v2.w, v3.w)\n"
            "r6 = #8\n"
            "v3 = vror(v2, r6)\n"
            "v2.w = vadd(v2.w, v3.w)\n"
            "r6 = #4\n"
            "v3 = vror(v2, r6)\n"
            "v2.w = vadd(v2.w, v3.w)\n"
            "vmemu(%3 + #0) = v2\n"
            : "+r"(a), "+r"(b), "+r"(blocks)
            : "r"(tmp)
            : "r6", "p0", "v0", "v1", "v2", "v3", "memory"
        );
        acc = tmp[0];
    }
    const erhai_u32_t tail = K & 127u;
    for (erhai_u32_t k = 0; k < tail; ++k) {
        acc += (erhai_i32_t)a[k] * (erhai_i32_t)b[k];
    }
    return acc;
}

/* 1x4 unrolled HVX 128B dot product: loads A once, computes 4 rows of B^T (512 MACs/iter). */
static void hvx_dot4_i8_128b(const erhai_i8_t *a,
                             const erhai_i8_t *b0, const erhai_i8_t *b1,
                             const erhai_i8_t *b2, const erhai_i8_t *b3,
                             erhai_u32_t K, erhai_i32_t out4[4])
{
    erhai_i32_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    erhai_u32_t blocks = K >> 7;
    if (blocks > 0u) {
        erhai_i32_t tmp[4][32];
        __asm__ volatile(
            "v5 = vxor(v5, v5)\n"
            "v6 = vxor(v6, v6)\n"
            "v7 = vxor(v7, v7)\n"
            "v8 = vxor(v8, v8)\n"
            "1:\n"
            "v0 = vmemu(%0 + #0)\n"
            "v1 = vmemu(%1 + #0)\n"
            "v2 = vmemu(%2 + #0)\n"
            "v3 = vmemu(%3 + #0)\n"
            "v4 = vmemu(%4 + #0)\n"
            "v5.w += vrmpy(v0.b, v1.b)\n"
            "v6.w += vrmpy(v0.b, v2.b)\n"
            "v7.w += vrmpy(v0.b, v3.b)\n"
            "v8.w += vrmpy(v0.b, v4.b)\n"
            "%0 = add(%0, #128)\n"
            "%1 = add(%1, #128)\n"
            "%2 = add(%2, #128)\n"
            "%3 = add(%3, #128)\n"
            "%4 = add(%4, #128)\n"
            "%5 = add(%5, #-1)\n"
            "p0 = cmp.gtu(%5, #0)\n"
            "if (p0) jump 1b\n"
            "vmemu(%6 + #0) = v5\n"
            "vmemu(%6 + #1) = v6\n"
            "vmemu(%6 + #2) = v7\n"
            "vmemu(%6 + #3) = v8\n"
            : "+r"(a), "+r"(b0), "+r"(b1), "+r"(b2), "+r"(b3), "+r"(blocks)
            : "r"(tmp)
            : "p0", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "memory"
        );
        for (erhai_u32_t i = 0; i < 32u; ++i) {
            s0 += tmp[0][i];
            s1 += tmp[1][i];
            s2 += tmp[2][i];
            s3 += tmp[3][i];
        }
    }
    const erhai_u32_t tail = K & 127u;
    for (erhai_u32_t k = 0; k < tail; ++k) {
        const erhai_i32_t av = (erhai_i32_t)a[k];
        s0 += av * (erhai_i32_t)b0[k];
        s1 += av * (erhai_i32_t)b1[k];
        s2 += av * (erhai_i32_t)b2[k];
        s3 += av * (erhai_i32_t)b3[k];
    }
    out4[0] = s0;
    out4[1] = s1;
    out4[2] = s2;
    out4[3] = s3;
}

/* 2x4 tiled HVX 128B GEMM microkernel: 6 loads -> 8 vrmpy (1,024 MACs/iter). */
static void hvx_gemm_2x4_i8_128b(const erhai_i8_t *a0, const erhai_i8_t *a1,
                                 const erhai_i8_t *b0, const erhai_i8_t *b1,
                                 const erhai_i8_t *b2, const erhai_i8_t *b3,
                                 erhai_u32_t K, erhai_i32_t out8[8])
{
    erhai_i32_t s[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    erhai_u32_t blocks = K >> 7;
    if (blocks > 0u) {
        erhai_i32_t tmp[8][32];
        __asm__ volatile(
            "v8  = vxor(v8, v8)\n"
            "v9  = vxor(v9, v9)\n"
            "v10 = vxor(v10, v10)\n"
            "v11 = vxor(v11, v11)\n"
            "v12 = vxor(v12, v12)\n"
            "v13 = vxor(v13, v13)\n"
            "v14 = vxor(v14, v14)\n"
            "v15 = vxor(v15, v15)\n"
            "1:\n"
            "v0 = vmemu(%0 + #0)\n"
            "v1 = vmemu(%1 + #0)\n"
            "v2 = vmemu(%2 + #0)\n"
            "v3 = vmemu(%3 + #0)\n"
            "v4 = vmemu(%4 + #0)\n"
            "v5 = vmemu(%5 + #0)\n"
            "v8.w  += vrmpy(v0.b, v2.b)\n"
            "v9.w  += vrmpy(v0.b, v3.b)\n"
            "v10.w += vrmpy(v0.b, v4.b)\n"
            "v11.w += vrmpy(v0.b, v5.b)\n"
            "v12.w += vrmpy(v1.b, v2.b)\n"
            "v13.w += vrmpy(v1.b, v3.b)\n"
            "v14.w += vrmpy(v1.b, v4.b)\n"
            "v15.w += vrmpy(v1.b, v5.b)\n"
            "%0 = add(%0, #128)\n"
            "%1 = add(%1, #128)\n"
            "%2 = add(%2, #128)\n"
            "%3 = add(%3, #128)\n"
            "%4 = add(%4, #128)\n"
            "%5 = add(%5, #128)\n"
            "%6 = add(%6, #-1)\n"
            "p0 = cmp.gtu(%6, #0)\n"
            "if (p0) jump 1b\n"
            "vmemu(%7 + #0) = v8\n"
            "vmemu(%7 + #1) = v9\n"
            "vmemu(%7 + #2) = v10\n"
            "vmemu(%7 + #3) = v11\n"
            "vmemu(%7 + #4) = v12\n"
            "vmemu(%7 + #5) = v13\n"
            "vmemu(%7 + #6) = v14\n"
            "vmemu(%7 + #7) = v15\n"
            : "+r"(a0), "+r"(a1), "+r"(b0), "+r"(b1), "+r"(b2), "+r"(b3), "+r"(blocks)
            : "r"(tmp)
            : "p0", "v0", "v1", "v2", "v3", "v4", "v5",
              "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15", "memory"
        );
        for (erhai_u32_t j = 0; j < 8u; ++j) {
            erhai_i32_t acc = 0;
            for (erhai_u32_t i = 0; i < 32u; ++i) acc += tmp[j][i];
            s[j] = acc;
        }
    }
    const erhai_u32_t tail = K & 127u;
    for (erhai_u32_t k = 0; k < tail; ++k) {
        const erhai_i32_t va0 = (erhai_i32_t)a0[k];
        const erhai_i32_t va1 = (erhai_i32_t)a1[k];
        const erhai_i32_t vb0 = (erhai_i32_t)b0[k];
        const erhai_i32_t vb1 = (erhai_i32_t)b1[k];
        const erhai_i32_t vb2 = (erhai_i32_t)b2[k];
        const erhai_i32_t vb3 = (erhai_i32_t)b3[k];
        s[0] += va0 * vb0; s[1] += va0 * vb1; s[2] += va0 * vb2; s[3] += va0 * vb3;
        s[4] += va1 * vb0; s[5] += va1 * vb1; s[6] += va1 * vb2; s[7] += va1 * vb3;
    }
    for (erhai_u32_t j = 0; j < 8u; ++j) out8[j] = s[j];
}

/* Single 128B vrmpy returning 32 int32 partial sums (for Cin=64 2px or Cin=32 4px). */
static void hvx_vrmpy_128b_raw(const erhai_i8_t *a128, const erhai_i8_t *b128, erhai_i32_t out32[32])
{
    __asm__ volatile(
        "v0 = vmemu(%0 + #0)\n"
        "v1 = vmemu(%1 + #0)\n"
        "v2 = vxor(v2, v2)\n"
        "v2.w += vrmpy(v0.b, v1.b)\n"
        "vmemu(%2 + #0) = v2\n"
        :
        : "r"(a128), "r"(b128), "r"(out32)
        : "v0", "v1", "v2", "memory"
    );
}

/*
 * Accumulate 9 depthwise 3x3 taps over 128 contiguous bytes (e.g., 128 channels,
 * or 2 pixels x 64 channels, or 4 pixels x 32 channels) into 4 interleaved int32
 * vectors:
 *   acc[0][i] = lane 4*i + 0
 *   acc[1][i] = lane 4*i + 2
 *   acc[2][i] = lane 4*i + 1
 *   acc[3][i] = lane 4*i + 3
 */
static void hvx_dw3x3_9tap_128b(const erhai_i8_t *const in_ptrs[9],
                                const erhai_i8_t w128[9][128],
                                erhai_i32_t acc[4][32])
{
    __asm__ volatile(
        "v16 = vxor(v16, v16)\n"
        "v17 = vxor(v17, v17)\n"
        "v18 = vxor(v18, v18)\n"
        "v19 = vxor(v19, v19)\n"
        :
        :
        : "v16", "v17", "v18", "v19"
    );
    for (erhai_u32_t t = 0; t < 9u; ++t) {
        const erhai_i8_t *ip = in_ptrs[t];
        if (!ip) continue;
        const erhai_i8_t *wp = w128[t];
        __asm__ volatile(
            "v0 = vmemu(%0 + #0)\n"
            "v1 = vmemu(%1 + #0)\n"
            "v3:2.h = vmpy(v0.b, v1.b)\n"
            "v5:4.w = vunpack(v2.h)\n"
            "v7:6.w = vunpack(v3.h)\n"
            "v16.w = vadd(v16.w, v4.w)\n"
            "v17.w = vadd(v17.w, v5.w)\n"
            "v18.w = vadd(v18.w, v6.w)\n"
            "v19.w = vadd(v19.w, v7.w)\n"
            :
            : "r"(ip), "r"(wp)
            : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7",
              "v16", "v17", "v18", "v19"
        );
    }
    __asm__ volatile(
        "vmemu(%0 + #0) = v16\n"
        "vmemu(%0 + #1) = v17\n"
        "vmemu(%0 + #2) = v18\n"
        "vmemu(%0 + #3) = v19\n"
        :
        : "r"(acc)
        : "v16", "v17", "v18", "v19", "memory"
    );
}
#endif

/* ============================================================================
 * Worker Dispatch (1..4 HVX Threads via Weak QuRT Thread API)
 * ============================================================================ */

typedef struct {
    erhai_u32_t begin;
    erhai_u32_t end;
    erhai_u32_t flags;
    erhai_u32_t used_hvx;
    const void *params;
    const void *in0;
    const void *in1;
    const void *in2;
    void *out0;
    void (*fn)(void *);
} worker_slice_t;

#ifdef __hexagon__
static void *worker_trampoline(void *arg)
{
    worker_slice_t *s = (worker_slice_t *)arg;
    if (s && s->fn) s->fn(s);
    return (void *)0;
}
#endif

static void run_slices(erhai_u32_t req_threads, erhai_u32_t total_work,
                       erhai_u32_t flags, const void *params,
                       const void *in0, const void *in1, const void *in2, void *out0,
                       void (*fn)(void *),
                       erhai_u32_t *out_used_hvx, erhai_u32_t *out_threads_used)
{
    erhai_u32_t nthreads = req_threads;
    if (nthreads < 1u) nthreads = 1u;
    if (nthreads > ERHAI_ML_MAX_THREADS) nthreads = ERHAI_ML_MAX_THREADS;
    if (total_work < nthreads) nthreads = total_work ? total_work : 1u;

#ifdef __hexagon__
    if (nthreads > 1u && !skel_threads_available()) nthreads = 1u;
#else
    nthreads = 1u;
#endif

    worker_slice_t slices[ERHAI_ML_MAX_THREADS];
    skel_zero(slices, (erhai_u32_t)sizeof(slices));

    erhai_u32_t base = total_work;
    erhai_u32_t rem = 0u;
    if (nthreads == 2u) {
        base = total_work >> 1;
        rem = total_work & 1u;
    } else if (nthreads == 3u) {
        base = (erhai_u32_t)(((erhai_u64_t)total_work * 0xAAAAAAABull) >> 33);
        rem = total_work - base * 3u;
    } else if (nthreads == 4u) {
        base = total_work >> 2;
        rem = total_work & 3u;
    } else if (nthreads == 5u) {
        base = (erhai_u32_t)(((erhai_u64_t)total_work * 0xCCCCCCCDull) >> 34);
        rem = total_work - base * 5u;
    } else if (nthreads == 6u) {
        base = (erhai_u32_t)(((erhai_u64_t)total_work * 0xAAAAAAABull) >> 34);
        rem = total_work - base * 6u;
    }
    erhai_u32_t cur = 0u;
    for (erhai_u32_t t = 0; t < nthreads; ++t) {
        const erhai_u32_t len = base + (t < rem ? 1u : 0u);
        slices[t].begin = cur;
        slices[t].end = cur + len;
        slices[t].flags = flags;
        slices[t].params = params;
        slices[t].in0 = in0;
        slices[t].in1 = in1;
        slices[t].in2 = in2;
        slices[t].out0 = out0;
        slices[t].fn = fn;
        cur += len;
    }

    erhai_u32_t spawned = 0u;
#ifdef __hexagon__
    erhai_u32_t tids[ERHAI_ML_MAX_THREADS];
    int spawned_ok[ERHAI_ML_MAX_THREADS];
    for (erhai_u32_t t = 0; t < ERHAI_ML_MAX_THREADS; ++t) {
        tids[t] = 0u;
        spawned_ok[t] = 0;
    }
    for (erhai_u32_t t = 1u; t < nthreads; ++t) {
        if (pthread_create(&tids[t], (const void *)0, worker_trampoline, &slices[t]) == 0) {
            spawned_ok[t] = 1;
            ++spawned;
        }
    }
#endif

    /* Run slice 0 on calling thread. */
    fn(&slices[0]);

#ifdef __hexagon__
    for (erhai_u32_t t = 1u; t < nthreads; ++t) {
        if (spawned_ok[t]) {
            void *rv = (void *)0;
            (void)pthread_join(tids[t], &rv);
        } else {
            fn(&slices[t]);
        }
    }
#endif

    erhai_u32_t all_hvx = 1u;
    for (erhai_u32_t t = 0; t < nthreads; ++t) {
        if (slices[t].end > slices[t].begin && !slices[t].used_hvx) all_hvx = 0u;
    }
    *out_used_hvx = all_hvx;
    *out_threads_used = 1u + spawned;
}

/* ============================================================================
 * Operator 1: GEMM_I8_I32  C[M,N] = A[M,K] x B^T[N,K]
 * ============================================================================ */

static void gemm_worker(void *arg)
{
    worker_slice_t *s = (worker_slice_t *)arg;
    const erhai_ml_gemm_params_t *p = (const erhai_ml_gemm_params_t *)s->params;
    const erhai_i8_t *A = (const erhai_i8_t *)s->in0;
    const erhai_i8_t *B_T = (const erhai_i8_t *)s->in1;
    erhai_i32_t *C = (erhai_i32_t *)s->out0;
    const erhai_u32_t N = p->N, K = p->K;

    const int hvx = skel_hvx_lock(s->flags);
    s->used_hvx = (erhai_u32_t)hvx;

#ifdef __hexagon__
    if (hvx && K >= 128u) {
        erhai_u32_t m = s->begin;
        for (; m + 2u <= s->end; m += 2u) {
            const erhai_i8_t *a0 = A + (erhai_uptr_t)m * K;
            const erhai_i8_t *a1 = A + (erhai_uptr_t)(m + 1u) * K;
            erhai_i32_t *c0 = C + (erhai_uptr_t)m * N;
            erhai_i32_t *c1 = C + (erhai_uptr_t)(m + 1u) * N;
            erhai_u32_t n = 0u;
            for (; n + 4u <= N; n += 4u) {
                erhai_i32_t out8[8];
                hvx_gemm_2x4_i8_128b(a0, a1,
                                     B_T + (erhai_uptr_t)(n + 0u) * K,
                                     B_T + (erhai_uptr_t)(n + 1u) * K,
                                     B_T + (erhai_uptr_t)(n + 2u) * K,
                                     B_T + (erhai_uptr_t)(n + 3u) * K,
                                     K, out8);
                c0[n + 0u] = out8[0]; c0[n + 1u] = out8[1]; c0[n + 2u] = out8[2]; c0[n + 3u] = out8[3];
                c1[n + 0u] = out8[4]; c1[n + 1u] = out8[5]; c1[n + 2u] = out8[6]; c1[n + 3u] = out8[7];
            }
            for (; n < N; ++n) {
                const erhai_i8_t *bn = B_T + (erhai_uptr_t)n * K;
                c0[n] = hvx_dot_i8_128b(a0, bn, K);
                c1[n] = hvx_dot_i8_128b(a1, bn, K);
            }
        }
        for (; m < s->end; ++m) {
            const erhai_i8_t *am = A + (erhai_uptr_t)m * K;
            erhai_i32_t *cm = C + (erhai_uptr_t)m * N;
            erhai_u32_t n = 0u;
            for (; n + 4u <= N; n += 4u) {
                erhai_i32_t out4[4];
                hvx_dot4_i8_128b(am,
                                 B_T + (erhai_uptr_t)(n + 0u) * K,
                                 B_T + (erhai_uptr_t)(n + 1u) * K,
                                 B_T + (erhai_uptr_t)(n + 2u) * K,
                                 B_T + (erhai_uptr_t)(n + 3u) * K,
                                 K, out4);
                cm[n + 0u] = out4[0]; cm[n + 1u] = out4[1]; cm[n + 2u] = out4[2]; cm[n + 3u] = out4[3];
            }
            for (; n < N; ++n) {
                cm[n] = hvx_dot_i8_128b(am, B_T + (erhai_uptr_t)n * K, K);
            }
        }
        skel_hvx_unlock(hvx);
        return;
    }
#endif

    for (erhai_u32_t m = s->begin; m < s->end; ++m) {
        const erhai_i8_t *am = A + (erhai_uptr_t)m * K;
        erhai_i32_t *cm = C + (erhai_uptr_t)m * N;
        for (erhai_u32_t n = 0; n < N; ++n) {
            const erhai_i8_t *bn = B_T + (erhai_uptr_t)n * K;
            erhai_i32_t acc = 0;
            for (erhai_u32_t k = 0; k < K; ++k) acc += (erhai_i32_t)am[k] * (erhai_i32_t)bn[k];
            cm[n] = acc;
        }
    }
    skel_hvx_unlock(hvx);
}

/* ============================================================================
 * Operator 2: GEMV_I8_I32  y[N] = x[1,K] x W[N,K]^T
 * ============================================================================ */

static void gemv_worker(void *arg)
{
    worker_slice_t *s = (worker_slice_t *)arg;
    const erhai_ml_gemm_params_t *p = (const erhai_ml_gemm_params_t *)s->params;
    const erhai_i8_t *x = (const erhai_i8_t *)s->in0;
    const erhai_i8_t *W = (const erhai_i8_t *)s->in1;
    erhai_i32_t *y = (erhai_i32_t *)s->out0;
    const erhai_u32_t K = p->K;

    const int hvx = skel_hvx_lock(s->flags);
    s->used_hvx = (erhai_u32_t)hvx;

#ifdef __hexagon__
    if (hvx && K >= 128u) {
        erhai_u32_t n = s->begin;
        for (; n + 4u <= s->end; n += 4u) {
            erhai_i32_t out4[4];
            hvx_dot4_i8_128b(x,
                             W + (erhai_uptr_t)(n + 0u) * K,
                             W + (erhai_uptr_t)(n + 1u) * K,
                             W + (erhai_uptr_t)(n + 2u) * K,
                             W + (erhai_uptr_t)(n + 3u) * K,
                             K, out4);
            y[n + 0u] = out4[0]; y[n + 1u] = out4[1]; y[n + 2u] = out4[2]; y[n + 3u] = out4[3];
        }
        for (; n < s->end; ++n) {
            y[n] = hvx_dot_i8_128b(x, W + (erhai_uptr_t)n * K, K);
        }
        skel_hvx_unlock(hvx);
        return;
    }
#endif

    for (erhai_u32_t n = s->begin; n < s->end; ++n) {
        const erhai_i8_t *wn = W + (erhai_uptr_t)n * K;
        erhai_i32_t acc = 0;
        for (erhai_u32_t k = 0; k < K; ++k) acc += (erhai_i32_t)x[k] * (erhai_i32_t)wn[k];
        y[n] = acc;
    }
    skel_hvx_unlock(hvx);
}

/* ============================================================================
 * Operator 3: CONV2D_DW3X3_I8  NHWC [H,W,C] stride 1 pad 1 + requant/ReLU6
 * ============================================================================ */

static void dw3x3_scalar_pixel(const erhai_i8_t *in, const erhai_i8_t *w,
                               const erhai_i32_t *bias, erhai_i8_t *out,
                               const erhai_ml_conv_dw3x3_params_t *p,
                               erhai_u32_t y, erhai_u32_t x)
{
    const erhai_u32_t H = p->H, W = p->W, C = p->C;
    erhai_i8_t *dst = out + ((erhai_uptr_t)y * W + x) * C;
    for (erhai_u32_t c = 0; c < C; ++c) {
        erhai_i32_t acc = bias ? bias[c] : 0;
        for (int ky = -1; ky <= 1; ++ky) {
            int iy = (int)y + ky;
            if (iy < 0 || iy >= (int)H) continue;
            for (int kx = -1; kx <= 1; ++kx) {
                int ix = (int)x + kx;
                if (ix < 0 || ix >= (int)W) continue;
                const erhai_uptr_t in_idx = ((erhai_uptr_t)iy * W + (erhai_uptr_t)ix) * C + c;
                const erhai_uptr_t w_idx = (erhai_uptr_t)((ky + 1) * 3 + (kx + 1)) * C + c;
                acc += (erhai_i32_t)in[in_idx] * (erhai_i32_t)w[w_idx];
            }
        }
        dst[c] = erhai_ml_requant_i32_to_i8(acc, p->mult, p->shift, p->out_min, p->out_max);
    }
}

static void dw3x3_worker(void *arg)
{
    worker_slice_t *s = (worker_slice_t *)arg;
    const erhai_ml_conv_dw3x3_params_t *p = (const erhai_ml_conv_dw3x3_params_t *)s->params;
    const erhai_i8_t *in = (const erhai_i8_t *)s->in0;
    const erhai_i8_t *w = (const erhai_i8_t *)s->in1;
    const erhai_i32_t *bias = (const erhai_i32_t *)s->in2;
    erhai_i8_t *out = (erhai_i8_t *)s->out0;
    const erhai_u32_t W = p->W;
#ifdef __hexagon__
    const erhai_u32_t H = p->H, C = p->C;
#endif

    const int hvx = skel_hvx_lock(s->flags);
    s->used_hvx = (erhai_u32_t)hvx;

#ifdef __hexagon__
    /* Fast HVX 128B packed-pixel path for C=32 (4 px/vec), C=64 (2 px/vec), or C multiple of 128. */
    if (hvx && W >= 3u && (C == 32u || C == 64u || (C >= 128u && (C & 127u) == 0u))) {
        const erhai_u32_t px_per_vec = (C == 32u) ? 4u : (C == 64u) ? 2u : 1u;
        erhai_i8_t w128[9][128];
        if (C == 32u || C == 64u) {
            for (erhai_u32_t t = 0; t < 9u; ++t) {
                for (erhai_u32_t rep = 0; rep < px_per_vec; ++rep) {
                    skel_copy(&w128[t][rep * C], w + t * C, C);
                }
            }
        }
        erhai_i32_t acc[4][32];

        for (erhai_u32_t y = s->begin; y < s->end; ++y) {
            /* Left border pixel x = 0 */
            dw3x3_scalar_pixel(in, w, bias, out, p, y, 0u);
            erhai_u32_t x = 1u;
            for (; x + px_per_vec <= W - 1u; x += px_per_vec) {
                if (C == 32u || C == 64u) {
                    const erhai_i8_t *ptrs[9];
                    for (int ky = -1; ky <= 1; ++ky) {
                        int iy = (int)y + ky;
                        for (int kx = -1; kx <= 1; ++kx) {
                            erhai_u32_t t = (erhai_u32_t)((ky + 1) * 3 + (kx + 1));
                            ptrs[t] = (iy < 0 || iy >= (int)H)
                                ? (const erhai_i8_t *)0
                                : in + ((erhai_uptr_t)iy * W + (erhai_uptr_t)((int)x + kx)) * C;
                        }
                    }
                    hvx_dw3x3_9tap_128b(ptrs, w128, acc);
                    erhai_i8_t *dst = out + ((erhai_uptr_t)y * W + x) * C;
                    for (erhai_u32_t i = 0; i < 32u; ++i) {
                        const erhai_u32_t idx0 = 2u * i;
                        const erhai_u32_t idx1 = 2u * i + 1u;
                        const erhai_u32_t idx2 = 64u + 2u * i;
                        const erhai_u32_t idx3 = 64u + 2u * i + 1u;
                        const erhai_i32_t b0 = bias ? bias[idx0 & (C - 1u)] : 0;
                        const erhai_i32_t b1 = bias ? bias[idx1 & (C - 1u)] : 0;
                        const erhai_i32_t b2 = bias ? bias[idx2 & (C - 1u)] : 0;
                        const erhai_i32_t b3 = bias ? bias[idx3 & (C - 1u)] : 0;
                        dst[idx0] = erhai_ml_requant_i32_to_i8(acc[0][i] + b0, p->mult, p->shift, p->out_min, p->out_max);
                        dst[idx1] = erhai_ml_requant_i32_to_i8(acc[2][i] + b1, p->mult, p->shift, p->out_min, p->out_max);
                        dst[idx2] = erhai_ml_requant_i32_to_i8(acc[1][i] + b2, p->mult, p->shift, p->out_min, p->out_max);
                        dst[idx3] = erhai_ml_requant_i32_to_i8(acc[3][i] + b3, p->mult, p->shift, p->out_min, p->out_max);
                    }
                } else {
                    for (erhai_u32_t cb = 0; cb < C; cb += 128u) {
                        const erhai_i8_t *ptrs[9];
                        for (int ky = -1; ky <= 1; ++ky) {
                            int iy = (int)y + ky;
                            for (int kx = -1; kx <= 1; ++kx) {
                                erhai_u32_t t = (erhai_u32_t)((ky + 1) * 3 + (kx + 1));
                                skel_copy(w128[t], w + t * C + cb, 128u);
                                ptrs[t] = (iy < 0 || iy >= (int)H)
                                    ? (const erhai_i8_t *)0
                                    : in + ((erhai_uptr_t)iy * W + (erhai_uptr_t)((int)x + kx)) * C + cb;
                            }
                        }
                        hvx_dw3x3_9tap_128b(ptrs, w128, acc);
                        erhai_i8_t *dst = out + ((erhai_uptr_t)y * W + x) * C + cb;
                        for (erhai_u32_t i = 0; i < 32u; ++i) {
                            const erhai_u32_t idx0 = 2u * i;
                            const erhai_u32_t idx1 = 2u * i + 1u;
                            const erhai_u32_t idx2 = 64u + 2u * i;
                            const erhai_u32_t idx3 = 64u + 2u * i + 1u;
                            const erhai_i32_t b0 = bias ? bias[cb + idx0] : 0;
                            const erhai_i32_t b1 = bias ? bias[cb + idx1] : 0;
                            const erhai_i32_t b2 = bias ? bias[cb + idx2] : 0;
                            const erhai_i32_t b3 = bias ? bias[cb + idx3] : 0;
                            dst[idx0] = erhai_ml_requant_i32_to_i8(acc[0][i] + b0, p->mult, p->shift, p->out_min, p->out_max);
                            dst[idx1] = erhai_ml_requant_i32_to_i8(acc[2][i] + b1, p->mult, p->shift, p->out_min, p->out_max);
                            dst[idx2] = erhai_ml_requant_i32_to_i8(acc[1][i] + b2, p->mult, p->shift, p->out_min, p->out_max);
                            dst[idx3] = erhai_ml_requant_i32_to_i8(acc[3][i] + b3, p->mult, p->shift, p->out_min, p->out_max);
                        }
                    }
                }
            }
            /* Remaining right border pixels */
            for (; x < W; ++x) dw3x3_scalar_pixel(in, w, bias, out, p, y, x);
        }
        skel_hvx_unlock(hvx);
        return;
    }
#endif

    for (erhai_u32_t y = s->begin; y < s->end; ++y) {
        for (erhai_u32_t x = 0; x < W; ++x) {
            dw3x3_scalar_pixel(in, w, bias, out, p, y, x);
        }
    }
    skel_hvx_unlock(hvx);
}

/* ============================================================================
 * Operator 4: CONV2D_PW1X1_I8_RELU6  NHWC [H,W,Cin] -> [H,W,Cout]
 * ============================================================================ */

static void pw1x1_worker(void *arg)
{
    worker_slice_t *s = (worker_slice_t *)arg;
    const erhai_ml_conv_pw1x1_params_t *p = (const erhai_ml_conv_pw1x1_params_t *)s->params;
    const erhai_i8_t *in = (const erhai_i8_t *)s->in0;
    const erhai_i8_t *w = (const erhai_i8_t *)s->in1;
    const erhai_i32_t *bias = (const erhai_i32_t *)s->in2;
    erhai_i8_t *out = (erhai_i8_t *)s->out0;
    const erhai_u32_t Cin = p->Cin, Cout = p->Cout;

    const int hvx = skel_hvx_lock(s->flags);
    s->used_hvx = (erhai_u32_t)hvx;

#ifdef __hexagon__
    if (hvx && Cin >= 128u) {
        erhai_u32_t px = s->begin;
        for (; px + 2u <= s->end; px += 2u) {
            const erhai_i8_t *a0 = in + (erhai_uptr_t)px * Cin;
            const erhai_i8_t *a1 = in + (erhai_uptr_t)(px + 1u) * Cin;
            erhai_i8_t *d0 = out + (erhai_uptr_t)px * Cout;
            erhai_i8_t *d1 = out + (erhai_uptr_t)(px + 1u) * Cout;
            erhai_u32_t co = 0u;
            for (; co + 4u <= Cout; co += 4u) {
                erhai_i32_t out8[8];
                hvx_gemm_2x4_i8_128b(a0, a1,
                                     w + (erhai_uptr_t)(co + 0u) * Cin,
                                     w + (erhai_uptr_t)(co + 1u) * Cin,
                                     w + (erhai_uptr_t)(co + 2u) * Cin,
                                     w + (erhai_uptr_t)(co + 3u) * Cin,
                                     Cin, out8);
                for (erhai_u32_t j = 0; j < 4u; ++j) {
                    const erhai_i32_t b = bias ? bias[co + j] : 0;
                    d0[co + j] = erhai_ml_requant_i32_to_i8(out8[j] + b, p->mult, p->shift, p->out_min, p->out_max);
                    d1[co + j] = erhai_ml_requant_i32_to_i8(out8[4u + j] + b, p->mult, p->shift, p->out_min, p->out_max);
                }
            }
            for (; co < Cout; ++co) {
                const erhai_i8_t *wc = w + (erhai_uptr_t)co * Cin;
                const erhai_i32_t b = bias ? bias[co] : 0;
                d0[co] = erhai_ml_requant_i32_to_i8(hvx_dot_i8_128b(a0, wc, Cin) + b, p->mult, p->shift, p->out_min, p->out_max);
                d1[co] = erhai_ml_requant_i32_to_i8(hvx_dot_i8_128b(a1, wc, Cin) + b, p->mult, p->shift, p->out_min, p->out_max);
            }
        }
        for (; px < s->end; ++px) {
            const erhai_i8_t *a0 = in + (erhai_uptr_t)px * Cin;
            erhai_i8_t *d0 = out + (erhai_uptr_t)px * Cout;
            for (erhai_u32_t co = 0; co < Cout; ++co) {
                const erhai_i32_t b = bias ? bias[co] : 0;
                d0[co] = erhai_ml_requant_i32_to_i8(hvx_dot_i8_128b(a0, w + (erhai_uptr_t)co * Cin, Cin) + b,
                                                   p->mult, p->shift, p->out_min, p->out_max);
            }
        }
        skel_hvx_unlock(hvx);
        return;
    } else if (hvx && (Cin == 64u || Cin == 32u)) {
        const erhai_u32_t px_per_vec = (Cin == 64u) ? 2u : 4u;
        const erhai_u32_t lanes_per_px = (Cin == 64u) ? 16u : 8u;
        erhai_i8_t w128[128];
        erhai_i32_t tmp[32];
        for (erhai_u32_t co = 0; co < Cout; ++co) {
            for (erhai_u32_t rep = 0; rep < px_per_vec; ++rep) {
                skel_copy(&w128[rep * Cin], w + (erhai_uptr_t)co * Cin, Cin);
            }
            const erhai_i32_t b = bias ? bias[co] : 0;
            erhai_u32_t px = s->begin;
            for (; px + px_per_vec <= s->end; px += px_per_vec) {
                hvx_vrmpy_128b_raw(in + (erhai_uptr_t)px * Cin, w128, tmp);
                for (erhai_u32_t k = 0; k < px_per_vec; ++k) {
                    erhai_i32_t acc = b;
                    const erhai_u32_t off = k * lanes_per_px;
                    for (erhai_u32_t l = 0; l < lanes_per_px; ++l) acc += tmp[off + l];
                    out[(erhai_uptr_t)(px + k) * Cout + co] =
                        erhai_ml_requant_i32_to_i8(acc, p->mult, p->shift, p->out_min, p->out_max);
                }
            }
            for (; px < s->end; ++px) {
                const erhai_i8_t *src = in + (erhai_uptr_t)px * Cin;
                const erhai_i8_t *wc = w + (erhai_uptr_t)co * Cin;
                erhai_i32_t acc = b;
                for (erhai_u32_t ci = 0; ci < Cin; ++ci) acc += (erhai_i32_t)src[ci] * (erhai_i32_t)wc[ci];
                out[(erhai_uptr_t)px * Cout + co] =
                    erhai_ml_requant_i32_to_i8(acc, p->mult, p->shift, p->out_min, p->out_max);
            }
        }
        skel_hvx_unlock(hvx);
        return;
    }
#endif

    for (erhai_u32_t px = s->begin; px < s->end; ++px) {
        const erhai_i8_t *src = in + (erhai_uptr_t)px * Cin;
        erhai_i8_t *dst = out + (erhai_uptr_t)px * Cout;
        for (erhai_u32_t co = 0; co < Cout; ++co) {
            const erhai_i8_t *wc = w + (erhai_uptr_t)co * Cin;
            erhai_i32_t acc = bias ? bias[co] : 0;
            for (erhai_u32_t ci = 0; ci < Cin; ++ci) acc += (erhai_i32_t)src[ci] * (erhai_i32_t)wc[ci];
            dst[co] = erhai_ml_requant_i32_to_i8(acc, p->mult, p->shift, p->out_min, p->out_max);
        }
    }
    skel_hvx_unlock(hvx);
}

/* ============================================================================
 * Freestanding IEEE-754 FP16 <-> FP32 & Softmax Helpers (CNN FP16 Pipeline)
 * ============================================================================ */

static inline float skel_fp16_to_f32(erhai_u16_t h)
{
    erhai_u32_t sign = (erhai_u32_t)(h & 0x8000u) << 16;
    erhai_u32_t exp  = (erhai_u32_t)(h >> 10) & 0x1fu;
    erhai_u32_t mant = (erhai_u32_t)(h & 0x03ffu);
    erhai_u32_t bits;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            exp = 1u;
            while ((mant & 0x0400u) == 0u) { mant <<= 1; exp--; }
            mant &= 0x03ffu;
            bits = sign | ((exp + 112u) << 23) | (mant << 13);
        }
    } else if (exp == 31u) {
        bits = sign | 0x7f800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    union { erhai_u32_t u; float f; } cvt;
    cvt.u = bits;
    return cvt.f;
}

static inline erhai_u16_t skel_f32_to_fp16(float f)
{
    union { float f; erhai_u32_t u; } cvt;
    cvt.f = f;
    erhai_u32_t u = cvt.u;
    erhai_u32_t sign = (u >> 16) & 0x8000u;
    erhai_i32_t exp  = (erhai_i32_t)((u >> 23) & 0xffu) - 127 + 15;
    erhai_u32_t mant = u & 0x007fffffu;
    if (exp <= 0) {
        if (exp < -10) return (erhai_u16_t)sign;
        mant = (mant | 0x00800000u) >> (erhai_u32_t)(1 - exp);
        return (erhai_u16_t)(sign | ((mant + 0x00001000u) >> 13));
    }
    if (exp >= 31) return (erhai_u16_t)(sign | 0x7c00u);
    erhai_u32_t rounded = ((erhai_u32_t)exp << 10) + ((mant + 0x00001000u) >> 13);
    if (rounded >= 0x7c00u) return (erhai_u16_t)(sign | 0x7c00u);
    return (erhai_u16_t)(sign | rounded);
}

static float skel_expf(float x)
{
    if (x < -80.0f) return 0.0f;
    if (x > 80.0f) x = 80.0f;
    /* Range reduction: e^x = 2^k * e^r, r in [-ln2/2, ln2/2] */
    const float inv_ln2 = 1.4426950408889634f;
    const float ln2     = 0.6931471805599453f;
    erhai_i32_t k = (erhai_i32_t)(x * inv_ln2 + (x >= 0.0f ? 0.5f : -0.5f));
    float r = x - (float)k * ln2;
    /* Degree-5 Taylor polynomial for e^r */
    float p = 1.0f + r * (1.0f + r * (0.5f + r * (0.16666667f + r * (0.04166667f + r * 0.00833333f))));
    erhai_i32_t ebits = (k + 127);
    if (ebits <= 0) return 0.0f;
    if (ebits >= 255) ebits = 254;
    union { erhai_u32_t u; float f; } scale;
    scale.u = (erhai_u32_t)ebits << 23;
    return p * scale.f;
}

#ifdef __hexagon__
typedef int erhai_hvx_v __attribute__((__vector_size__(128))) __attribute__((aligned(128)));
typedef int erhai_hvx_vu __attribute__((__vector_size__(128))) __attribute__((aligned(1)));

static inline erhai_hvx_v hvx_splat_u16(erhai_u16_t val)
{
    erhai_u32_t w = (erhai_u32_t)val;
    return __builtin_HEXAGON_V6_lvsplatw_128B((int)(w | (w << 16)));
}

/*
 * HVX 128B (64 x FP16 lanes) 3x3 Conv2D core for 4 output channels (co0..co3)
 * simultaneously at 128B-aligned spatial chunk (y, x..x+63).
 * Uses aligned vmem + valignbi(#2/#4) and LLVM 21 VLIW packetization.
 */
static inline void hvx_conv3x3_chunk_4ch(const erhai_u16_t *in_base,
                                         erhai_u32_t ch_elems,
                                         erhai_u32_t W_pad,
                                         const erhai_u16_t *w0,
                                         const erhai_u16_t *w1,
                                         const erhai_u16_t *w2,
                                         const erhai_u16_t *w3,
                                         erhai_u32_t Cin,
                                         erhai_u32_t fused_relu,
                                         erhai_hvx_v *out0,
                                         erhai_hvx_v *out1,
                                         erhai_hvx_v *out2,
                                         erhai_hvx_v *out3)
{
    erhai_hvx_v acc0 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v acc1 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v acc2 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v acc3 = __builtin_HEXAGON_V6_vd0_128B();

    const erhai_u16_t *pin = in_base;
    for (erhai_u32_t ci = 0u; ci < Cin; ++ci) {
        const erhai_u16_t *r0 = pin;
        const erhai_u16_t *r1 = pin + W_pad;
        const erhai_u16_t *r2 = pin + 2u * W_pad;

        /* ky = 0 */
        {
            erhai_hvx_v va = *(const erhai_hvx_v *)r0;
            erhai_hvx_v vb = *(const erhai_hvx_v *)(r0 + 64u);
            erhai_hvx_v vx1 = __builtin_HEXAGON_V6_valignbi_128B(vb, va, 2);
            erhai_hvx_v vx2 = __builtin_HEXAGON_V6_valignbi_128B(vb, va, 4);

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w0[0])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w1[0])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w2[0])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w3[0])));

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w0[1])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w1[1])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w2[1])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w3[1])));

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w0[2])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w1[2])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w2[2])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w3[2])));
        }

        /* ky = 1 */
        {
            erhai_hvx_v va = *(const erhai_hvx_v *)r1;
            erhai_hvx_v vb = *(const erhai_hvx_v *)(r1 + 64u);
            erhai_hvx_v vx1 = __builtin_HEXAGON_V6_valignbi_128B(vb, va, 2);
            erhai_hvx_v vx2 = __builtin_HEXAGON_V6_valignbi_128B(vb, va, 4);

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w0[3])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w1[3])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w2[3])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w3[3])));

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w0[4])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w1[4])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w2[4])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w3[4])));

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w0[5])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w1[5])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w2[5])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w3[5])));
        }

        /* ky = 2 */
        {
            erhai_hvx_v va = *(const erhai_hvx_v *)r2;
            erhai_hvx_v vb = *(const erhai_hvx_v *)(r2 + 64u);
            erhai_hvx_v vx1 = __builtin_HEXAGON_V6_valignbi_128B(vb, va, 2);
            erhai_hvx_v vx2 = __builtin_HEXAGON_V6_valignbi_128B(vb, va, 4);

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w0[6])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w1[6])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w2[6])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va,  hvx_splat_u16(w3[6])));

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w0[7])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w1[7])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w2[7])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx1, hvx_splat_u16(w3[7])));

            acc0 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w0[8])));
            acc1 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w1[8])));
            acc2 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w2[8])));
            acc3 = __builtin_HEXAGON_V6_vadd_qf16_128B(acc3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx2, hvx_splat_u16(w3[8])));
        }

        pin += ch_elems;
        w0 += 9u;
        w1 += 9u;
        w2 += 9u;
        w3 += 9u;
    }

    erhai_hvx_v hf0 = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(acc0);
    erhai_hvx_v hf1 = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(acc1);
    erhai_hvx_v hf2 = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(acc2);
    erhai_hvx_v hf3 = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(acc3);
    if (fused_relu) {
        erhai_hvx_v vz = __builtin_HEXAGON_V6_vd0_128B();
        hf0 = __builtin_HEXAGON_V6_vmax_hf_128B(hf0, vz);
        hf1 = __builtin_HEXAGON_V6_vmax_hf_128B(hf1, vz);
        hf2 = __builtin_HEXAGON_V6_vmax_hf_128B(hf2, vz);
        hf3 = __builtin_HEXAGON_V6_vmax_hf_128B(hf3, vz);
    }
    *out0 = hf0;
    *out1 = hf1;
    *out2 = hf2;
    *out3 = hf3;
}
/*
 * 2-row tiled HVX 128B (64 x FP16 lanes) 3x3 Conv2D core for 4 output channels
 * simultaneously at rows (y, y+1). Shares r1/r2 loads and all 36 weight splats
 * across both rows while interleaving 8 independent qf16 accumulators (16/32
 * HVX registers, zero stack spills).
 */
static inline void hvx_conv3x3_chunk_4ch_2row(const erhai_u16_t *in_base,
                                              erhai_u32_t ch_elems,
                                              erhai_u32_t W_pad,
                                              const erhai_u16_t *w0,
                                              const erhai_u16_t *w1,
                                              const erhai_u16_t *w2,
                                              const erhai_u16_t *w3,
                                              erhai_u32_t Cin,
                                              erhai_u32_t fused_relu,
                                              erhai_hvx_v *out0a, erhai_hvx_v *out1a,
                                              erhai_hvx_v *out2a, erhai_hvx_v *out3a,
                                              erhai_hvx_v *out0b, erhai_hvx_v *out1b,
                                              erhai_hvx_v *out2b, erhai_hvx_v *out3b)
{
    erhai_hvx_v a0 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v a1 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v a2 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v a3 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v b0 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v b1 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v b2 = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v b3 = __builtin_HEXAGON_V6_vd0_128B();

    const erhai_u16_t *pin = in_base;
    for (erhai_u32_t ci = 0u; ci < Cin; ++ci) {
        const erhai_u16_t *r0 = pin;
        const erhai_u16_t *r1 = pin + W_pad;
        const erhai_u16_t *r2 = pin + 2u * W_pad;
        const erhai_u16_t *r3 = pin + 3u * W_pad;

        erhai_hvx_v va0 = *(const erhai_hvx_v *)r0;
        erhai_hvx_v vb0 = *(const erhai_hvx_v *)(r0 + 64u);
        erhai_hvx_v x10 = __builtin_HEXAGON_V6_valignbi_128B(vb0, va0, 2);
        erhai_hvx_v x20 = __builtin_HEXAGON_V6_valignbi_128B(vb0, va0, 4);

        erhai_hvx_v va1 = *(const erhai_hvx_v *)r1;
        erhai_hvx_v vb1 = *(const erhai_hvx_v *)(r1 + 64u);
        erhai_hvx_v x11 = __builtin_HEXAGON_V6_valignbi_128B(vb1, va1, 2);
        erhai_hvx_v x21 = __builtin_HEXAGON_V6_valignbi_128B(vb1, va1, 4);

        /* ky = 0 (a uses r0, b uses r1) */
        {
            erhai_hvx_v vw;
            vw = hvx_splat_u16(w0[0]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va0, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va1, vw));
            vw = hvx_splat_u16(w1[0]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va0, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va1, vw));
            vw = hvx_splat_u16(w2[0]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va0, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va1, vw));
            vw = hvx_splat_u16(w3[0]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va0, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va1, vw));

            vw = hvx_splat_u16(w0[1]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x10, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x11, vw));
            vw = hvx_splat_u16(w1[1]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x10, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x11, vw));
            vw = hvx_splat_u16(w2[1]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x10, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x11, vw));
            vw = hvx_splat_u16(w3[1]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x10, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x11, vw));

            vw = hvx_splat_u16(w0[2]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x20, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x21, vw));
            vw = hvx_splat_u16(w1[2]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x20, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x21, vw));
            vw = hvx_splat_u16(w2[2]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x20, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x21, vw));
            vw = hvx_splat_u16(w3[2]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x20, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x21, vw));
        }

        erhai_hvx_v va2 = *(const erhai_hvx_v *)r2;
        erhai_hvx_v vb2 = *(const erhai_hvx_v *)(r2 + 64u);
        erhai_hvx_v x12 = __builtin_HEXAGON_V6_valignbi_128B(vb2, va2, 2);
        erhai_hvx_v x22 = __builtin_HEXAGON_V6_valignbi_128B(vb2, va2, 4);

        /* ky = 1 (a uses r1, b uses r2) */
        {
            erhai_hvx_v vw;
            vw = hvx_splat_u16(w0[3]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va1, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va2, vw));
            vw = hvx_splat_u16(w1[3]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va1, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va2, vw));
            vw = hvx_splat_u16(w2[3]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va1, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va2, vw));
            vw = hvx_splat_u16(w3[3]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va1, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va2, vw));

            vw = hvx_splat_u16(w0[4]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x11, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x12, vw));
            vw = hvx_splat_u16(w1[4]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x11, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x12, vw));
            vw = hvx_splat_u16(w2[4]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x11, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x12, vw));
            vw = hvx_splat_u16(w3[4]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x11, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x12, vw));

            vw = hvx_splat_u16(w0[5]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x21, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x22, vw));
            vw = hvx_splat_u16(w1[5]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x21, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x22, vw));
            vw = hvx_splat_u16(w2[5]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x21, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x22, vw));
            vw = hvx_splat_u16(w3[5]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x21, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x22, vw));
        }

        erhai_hvx_v va3 = *(const erhai_hvx_v *)r3;
        erhai_hvx_v vb3 = *(const erhai_hvx_v *)(r3 + 64u);
        erhai_hvx_v x13 = __builtin_HEXAGON_V6_valignbi_128B(vb3, va3, 2);
        erhai_hvx_v x23 = __builtin_HEXAGON_V6_valignbi_128B(vb3, va3, 4);

        /* ky = 2 (a uses r2, b uses r3) */
        {
            erhai_hvx_v vw;
            vw = hvx_splat_u16(w0[6]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va2, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va3, vw));
            vw = hvx_splat_u16(w1[6]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va2, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va3, vw));
            vw = hvx_splat_u16(w2[6]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va2, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va3, vw));
            vw = hvx_splat_u16(w3[6]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va2, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(va3, vw));

            vw = hvx_splat_u16(w0[7]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x12, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x13, vw));
            vw = hvx_splat_u16(w1[7]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x12, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x13, vw));
            vw = hvx_splat_u16(w2[7]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x12, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x13, vw));
            vw = hvx_splat_u16(w3[7]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x12, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x13, vw));

            vw = hvx_splat_u16(w0[8]); a0 = __builtin_HEXAGON_V6_vadd_qf16_128B(a0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x22, vw)); b0 = __builtin_HEXAGON_V6_vadd_qf16_128B(b0, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x23, vw));
            vw = hvx_splat_u16(w1[8]); a1 = __builtin_HEXAGON_V6_vadd_qf16_128B(a1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x22, vw)); b1 = __builtin_HEXAGON_V6_vadd_qf16_128B(b1, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x23, vw));
            vw = hvx_splat_u16(w2[8]); a2 = __builtin_HEXAGON_V6_vadd_qf16_128B(a2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x22, vw)); b2 = __builtin_HEXAGON_V6_vadd_qf16_128B(b2, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x23, vw));
            vw = hvx_splat_u16(w3[8]); a3 = __builtin_HEXAGON_V6_vadd_qf16_128B(a3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x22, vw)); b3 = __builtin_HEXAGON_V6_vadd_qf16_128B(b3, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(x23, vw));
        }

        pin += ch_elems;
        w0 += 9u; w1 += 9u; w2 += 9u; w3 += 9u;
    }

    erhai_hvx_v hf0a = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(a0);
    erhai_hvx_v hf1a = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(a1);
    erhai_hvx_v hf2a = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(a2);
    erhai_hvx_v hf3a = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(a3);
    erhai_hvx_v hf0b = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(b0);
    erhai_hvx_v hf1b = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(b1);
    erhai_hvx_v hf2b = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(b2);
    erhai_hvx_v hf3b = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(b3);
    if (fused_relu) {
        erhai_hvx_v vz = __builtin_HEXAGON_V6_vd0_128B();
        hf0a = __builtin_HEXAGON_V6_vmax_hf_128B(hf0a, vz);
        hf1a = __builtin_HEXAGON_V6_vmax_hf_128B(hf1a, vz);
        hf2a = __builtin_HEXAGON_V6_vmax_hf_128B(hf2a, vz);
        hf3a = __builtin_HEXAGON_V6_vmax_hf_128B(hf3a, vz);
        hf0b = __builtin_HEXAGON_V6_vmax_hf_128B(hf0b, vz);
        hf1b = __builtin_HEXAGON_V6_vmax_hf_128B(hf1b, vz);
        hf2b = __builtin_HEXAGON_V6_vmax_hf_128B(hf2b, vz);
        hf3b = __builtin_HEXAGON_V6_vmax_hf_128B(hf3b, vz);
    }
    *out0a = hf0a; *out1a = hf1a; *out2a = hf2a; *out3a = hf3a;
    *out0b = hf0b; *out1b = hf1b; *out2b = hf2b; *out3b = hf3b;
}
#endif

typedef struct {
    erhai_u32_t H;
    erhai_u32_t W;
    erhai_u32_t W_pad;
    erhai_u32_t Cin;
    erhai_u32_t Cout;
    erhai_u32_t fused_relu;
    erhai_u32_t fused_gap;
} cnn_conv_ctx_t;

static void cnn_conv3x3_f16_worker(void *arg)
{
    worker_slice_t *w = (worker_slice_t *)arg;
    const cnn_conv_ctx_t *ctx = (const cnn_conv_ctx_t *)w->params;
    const erhai_u16_t *src = (const erhai_u16_t *)w->in0;
    const erhai_u16_t *wts = (const erhai_u16_t *)w->in1;
    erhai_u16_t *dst = (erhai_u16_t *)w->out0;
    float *gap_out = (float *)w->out0;

    const erhai_u32_t H = ctx->H;
    const erhai_u32_t W = ctx->W;
    const erhai_u32_t W_pad = ctx->W_pad;
    const erhai_u32_t H_pad = H + 2u;
    const erhai_u32_t ch_elems = H_pad * W_pad;
    const erhai_u32_t Cin = ctx->Cin;

#ifdef __hexagon__
    int hvx = skel_hvx_lock(w->flags);
    if (hvx) {
        w->used_hvx = 1u;
        const erhai_u32_t n_chunks = (W + 63u) >> 6;
        const float inv_hw = 1.0f / (float)(H * W);
        erhai_u32_t co = w->begin;
        while (co < w->end) {
            erhai_u32_t rem = w->end - co;
            erhai_u32_t co1 = (rem > 1u) ? (co + 1u) : co;
            erhai_u32_t co2 = (rem > 2u) ? (co + 2u) : co;
            erhai_u32_t co3 = (rem > 3u) ? (co + 3u) : co;
            const erhai_u16_t *w0 = wts + co  * Cin * 9u;
            const erhai_u16_t *w1 = wts + co1 * Cin * 9u;
            const erhai_u16_t *w2 = wts + co2 * Cin * 9u;
            const erhai_u16_t *w3 = wts + co3 * Cin * 9u;

            if (ctx->fused_gap && n_chunks <= 8u) {
                erhai_u16_t tmp[4][64] __attribute__((aligned(128)));
                float acc_f[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                for (erhai_u32_t ci_x = 0u; ci_x < n_chunks; ++ci_x) {
                    erhai_hvx_v s0 = __builtin_HEXAGON_V6_vd0_128B();
                    erhai_hvx_v s1 = __builtin_HEXAGON_V6_vd0_128B();
                    erhai_hvx_v s2 = __builtin_HEXAGON_V6_vd0_128B();
                    erhai_hvx_v s3 = __builtin_HEXAGON_V6_vd0_128B();
                    erhai_u32_t y = 0u;
                    for (; y + 1u < H; y += 2u) {
                        erhai_hvx_v o0a, o1a, o2a, o3a, o0b, o1b, o2b, o3b;
                        hvx_conv3x3_chunk_4ch_2row(src + y * W_pad + (ci_x << 6),
                                                   ch_elems, W_pad, w0, w1, w2, w3,
                                                   Cin, ctx->fused_relu,
                                                   &o0a, &o1a, &o2a, &o3a,
                                                   &o0b, &o1b, &o2b, &o3b);
                        s0 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s0, o0a);
                        s1 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s1, o1a);
                        s2 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s2, o2a);
                        s3 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s3, o3a);
                        s0 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s0, o0b);
                        s1 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s1, o1b);
                        s2 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s2, o2b);
                        s3 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s3, o3b);
                    }
                    if (y < H) {
                        erhai_hvx_v o0, o1, o2, o3;
                        hvx_conv3x3_chunk_4ch(src + y * W_pad + (ci_x << 6),
                                              ch_elems, W_pad, w0, w1, w2, w3,
                                              Cin, ctx->fused_relu,
                                              &o0, &o1, &o2, &o3);
                        s0 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s0, o0);
                        s1 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s1, o1);
                        s2 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s2, o2);
                        s3 = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(s3, o3);
                    }
                    *(erhai_hvx_v *)tmp[0] = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(s0);
                    *(erhai_hvx_v *)tmp[1] = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(s1);
                    *(erhai_hvx_v *)tmp[2] = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(s2);
                    *(erhai_hvx_v *)tmp[3] = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(s3);
                    erhai_u32_t x0 = ci_x << 6;
                    erhai_u32_t valid = (W - x0 < 64u) ? (W - x0) : 64u;
                    for (erhai_u32_t k = 0u; k < valid; ++k) {
                        acc_f[0] += skel_fp16_to_f32(tmp[0][k]);
                        acc_f[1] += skel_fp16_to_f32(tmp[1][k]);
                        acc_f[2] += skel_fp16_to_f32(tmp[2][k]);
                        acc_f[3] += skel_fp16_to_f32(tmp[3][k]);
                    }
                }
                gap_out[co] = acc_f[0] * inv_hw;
                if (rem > 1u) gap_out[co + 1u] = acc_f[1] * inv_hw;
                if (rem > 2u) gap_out[co + 2u] = acc_f[2] * inv_hw;
                if (rem > 3u) gap_out[co + 3u] = acc_f[3] * inv_hw;
            } else {
                erhai_u16_t *d0 = dst + co  * ch_elems;
                erhai_u16_t *d1 = dst + co1 * ch_elems;
                erhai_u16_t *d2 = dst + co2 * ch_elems;
                erhai_u16_t *d3 = dst + co3 * ch_elems;

                skel_zero(d0, W_pad * 2u);
                skel_zero(d0 + (H + 1u) * W_pad, W_pad * 2u);
                if (rem > 1u) { skel_zero(d1, W_pad * 2u); skel_zero(d1 + (H + 1u) * W_pad, W_pad * 2u); }
                if (rem > 2u) { skel_zero(d2, W_pad * 2u); skel_zero(d2 + (H + 1u) * W_pad, W_pad * 2u); }
                if (rem > 3u) { skel_zero(d3, W_pad * 2u); skel_zero(d3 + (H + 1u) * W_pad, W_pad * 2u); }

                erhai_u32_t y = 0u;
                for (; y + 1u < H; y += 2u) {
                    erhai_u16_t *r0a = d0 + (y + 1u) * W_pad;
                    erhai_u16_t *r1a = d1 + (y + 1u) * W_pad;
                    erhai_u16_t *r2a = d2 + (y + 1u) * W_pad;
                    erhai_u16_t *r3a = d3 + (y + 1u) * W_pad;
                    erhai_u16_t *r0b = r0a + W_pad;
                    erhai_u16_t *r1b = r1a + W_pad;
                    erhai_u16_t *r2b = r2a + W_pad;
                    erhai_u16_t *r3b = r3a + W_pad;
                    r0a[0] = 0u; r0b[0] = 0u;
                    if (rem > 1u) { r1a[0] = 0u; r1b[0] = 0u; }
                    if (rem > 2u) { r2a[0] = 0u; r2b[0] = 0u; }
                    if (rem > 3u) { r3a[0] = 0u; r3b[0] = 0u; }
                    for (erhai_u32_t x = 0u; x < W; x += 64u) {
                        erhai_hvx_v o0a, o1a, o2a, o3a, o0b, o1b, o2b, o3b;
                        hvx_conv3x3_chunk_4ch_2row(src + y * W_pad + x,
                                                   ch_elems, W_pad, w0, w1, w2, w3,
                                                   Cin, ctx->fused_relu,
                                                   &o0a, &o1a, &o2a, &o3a,
                                                   &o0b, &o1b, &o2b, &o3b);
                        *(erhai_hvx_vu *)(r0a + x + 1u) = o0a;
                        *(erhai_hvx_vu *)(r0b + x + 1u) = o0b;
                        if (rem > 1u) { *(erhai_hvx_vu *)(r1a + x + 1u) = o1a; *(erhai_hvx_vu *)(r1b + x + 1u) = o1b; }
                        if (rem > 2u) { *(erhai_hvx_vu *)(r2a + x + 1u) = o2a; *(erhai_hvx_vu *)(r2b + x + 1u) = o2b; }
                        if (rem > 3u) { *(erhai_hvx_vu *)(r3a + x + 1u) = o3a; *(erhai_hvx_vu *)(r3b + x + 1u) = o3b; }
                    }
                    for (erhai_u32_t x = W + 1u; x < W_pad; ++x) {
                        r0a[x] = 0u; r0b[x] = 0u;
                        if (rem > 1u) { r1a[x] = 0u; r1b[x] = 0u; }
                        if (rem > 2u) { r2a[x] = 0u; r2b[x] = 0u; }
                        if (rem > 3u) { r3a[x] = 0u; r3b[x] = 0u; }
                    }
                }
                if (y < H) {
                    erhai_u16_t *row0 = d0 + (y + 1u) * W_pad;
                    erhai_u16_t *row1 = d1 + (y + 1u) * W_pad;
                    erhai_u16_t *row2 = d2 + (y + 1u) * W_pad;
                    erhai_u16_t *row3 = d3 + (y + 1u) * W_pad;
                    row0[0] = 0u;
                    if (rem > 1u) row1[0] = 0u;
                    if (rem > 2u) row2[0] = 0u;
                    if (rem > 3u) row3[0] = 0u;
                    for (erhai_u32_t x = 0u; x < W; x += 64u) {
                        erhai_hvx_v o0, o1, o2, o3;
                        hvx_conv3x3_chunk_4ch(src + y * W_pad + x,
                                              ch_elems, W_pad, w0, w1, w2, w3,
                                              Cin, ctx->fused_relu,
                                              &o0, &o1, &o2, &o3);
                        *(erhai_hvx_vu *)(row0 + x + 1u) = o0;
                        if (rem > 1u) *(erhai_hvx_vu *)(row1 + x + 1u) = o1;
                        if (rem > 2u) *(erhai_hvx_vu *)(row2 + x + 1u) = o2;
                        if (rem > 3u) *(erhai_hvx_vu *)(row3 + x + 1u) = o3;
                    }
                    for (erhai_u32_t x = W + 1u; x < W_pad; ++x) {
                        row0[x] = 0u;
                        if (rem > 1u) row1[x] = 0u;
                        if (rem > 2u) row2[x] = 0u;
                        if (rem > 3u) row3[x] = 0u;
                    }
                }
            }
            co += (rem >= 4u) ? 4u : rem;
        }
        skel_hvx_unlock(hvx);
        return;
    }
#endif

    /* Scalar FP32 reference fallback (for host tests or --no-hvx) */
    const erhai_u16_t *bias = (const erhai_u16_t *)w->in2;
    const float inv_hw = 1.0f / (float)(H * W);
    for (erhai_u32_t co = w->begin; co < w->end; ++co) {
        const erhai_u16_t *w0 = wts + co * Cin * 9u;
        const float bval = bias ? skel_fp16_to_f32(bias[co]) : 0.0f;
        if (ctx->fused_gap) {
            float sum = 0.0f;
            for (erhai_u32_t y = 0u; y < H; ++y) {
                for (erhai_u32_t x = 0u; x < W; ++x) {
                    float acc = bval;
                    for (erhai_u32_t ci = 0u; ci < Cin; ++ci) {
                        const erhai_u16_t *in_c = src + ci * ch_elems;
                        const erhai_u16_t *wc = w0 + ci * 9u;
                        for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                            const erhai_u16_t *r = in_c + (y + ky) * W_pad + x;
                            acc += skel_fp16_to_f32(r[0]) * skel_fp16_to_f32(wc[ky * 3u + 0u]);
                            acc += skel_fp16_to_f32(r[1]) * skel_fp16_to_f32(wc[ky * 3u + 1u]);
                            acc += skel_fp16_to_f32(r[2]) * skel_fp16_to_f32(wc[ky * 3u + 2u]);
                        }
                    }
                    if (ctx->fused_relu && acc < 0.0f) acc = 0.0f;
                    sum += acc;
                }
            }
            gap_out[co] = sum * inv_hw;
        } else {
            erhai_u16_t *d0 = dst + co * ch_elems;
            skel_zero(d0, ch_elems * 2u);
            for (erhai_u32_t y = 0u; y < H; ++y) {
                for (erhai_u32_t x = 0u; x < W; ++x) {
                    float acc = bval;
                    for (erhai_u32_t ci = 0u; ci < Cin; ++ci) {
                        const erhai_u16_t *in_c = src + ci * ch_elems;
                        const erhai_u16_t *wc = w0 + ci * 9u;
                        for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                            const erhai_u16_t *r = in_c + (y + ky) * W_pad + x;
                            acc += skel_fp16_to_f32(r[0]) * skel_fp16_to_f32(wc[ky * 3u + 0u]);
                            acc += skel_fp16_to_f32(r[1]) * skel_fp16_to_f32(wc[ky * 3u + 1u]);
                            acc += skel_fp16_to_f32(r[2]) * skel_fp16_to_f32(wc[ky * 3u + 2u]);
                        }
                    }
                    if (ctx->fused_relu && acc < 0.0f) acc = 0.0f;
                    d0[(y + 1u) * W_pad + (x + 1u)] = skel_f32_to_fp16(acc);
                }
            }
        }
    }
}

static void cnn_gap_f16_worker(void *arg)
{
    worker_slice_t *w = (worker_slice_t *)arg;
    const cnn_conv_ctx_t *ctx = (const cnn_conv_ctx_t *)w->params;
    const erhai_u16_t *src = (const erhai_u16_t *)w->in0;
    float *out_vec = (float *)w->out0;

    const erhai_u32_t H = ctx->H;
    const erhai_u32_t W = ctx->W;
    const erhai_u32_t W_pad = ctx->W_pad;
    const erhai_u32_t ch_elems = (H + 2u) * W_pad;
    const float inv_hw = 1.0f / (float)(H * W);

    for (erhai_u32_t c = w->begin; c < w->end; ++c) {
        const erhai_u16_t *ch = src + c * ch_elems;
        float sum = 0.0f;
        for (erhai_u32_t y = 0u; y < H; ++y) {
            const erhai_u16_t *row = ch + (y + 1u) * W_pad + 1u;
            for (erhai_u32_t x = 0u; x < W; ++x) {
                sum += skel_fp16_to_f32(row[x]);
            }
        }
        out_vec[c] = sum * inv_hw;
    }
}

/* ============================================================================
 * Hexagon v79 HMX 32x32 FP16 + 6xHVX Accelerated Conv3x3 CNN Pipeline
 * ============================================================================ */

static inline erhai_uptr_t ml_align2048(erhai_uptr_t p)
{
    return (p + 2047u) & ~(erhai_uptr_t)2047u;
}

#ifdef __hexagon__
static __attribute__((noinline)) void ml_hmx_matmul_1k_hf(
    const void *a_tile, const void *w_tile, void *c_tile, erhai_u32_t cvt_ctrl)
{
    register erhai_u32_t r0 __asm__("r0") = (erhai_u32_t)(erhai_uptr_t)a_tile;
    register erhai_u32_t r2 __asm__("r2") = (erhai_u32_t)(erhai_uptr_t)w_tile;
    register erhai_u32_t r4 __asm__("r4") = (erhai_u32_t)(erhai_uptr_t)c_tile;
    register erhai_u32_t r5 __asm__("r5") = cvt_ctrl;
    register erhai_u32_t r1 __asm__("r1") = ERHAI_HMX_TILE_RANGE;
    register erhai_u32_t r3 __asm__("r3") = ERHAI_HMX_TILE_RANGE;
    __asm__ volatile(
        ".word 0xA6E0C013\n"          /* mxclracc.hf */
        ".word 0x920041E2\n"          /* { activation.hf = mxmem(r0, r1):deep */
        ".word 0x9202E3EF\n"          /*   weight.hf     = mxmem(r2, r3) }    */
        "r0 = r5\n"                   /* cvt_ctrl (0=ReLU+clear, 2=linear+clear) */
        ".word 0xA6E0DA10\n"          /* cvt.hf = acc(r0) */
        "r0 = r4\n"
        ".word 0xA6E0C118\n"          /* mxmem(r0, r1) = cvt */
        : "+r"(r0)
        : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5)
        : "memory");
}

static __attribute__((noinline)) void ml_hmx_conv_ptrs_hf(
    const void *const *a_ptrs, const void *w_tiles, void *c_tile,
    erhai_u32_t k_tiles, erhai_u32_t cvt_ctrl)
{
    register erhai_u32_t r6 __asm__("r6") = (erhai_u32_t)(erhai_uptr_t)a_ptrs;
    register erhai_u32_t r2 __asm__("r2") = (erhai_u32_t)(erhai_uptr_t)w_tiles;
    register erhai_u32_t r4 __asm__("r4") = (erhai_u32_t)(erhai_uptr_t)c_tile;
    register erhai_u32_t r5 __asm__("r5") = k_tiles;
    register erhai_u32_t r7 __asm__("r7") = cvt_ctrl;
    register erhai_u32_t r1 __asm__("r1") = ERHAI_HMX_TILE_RANGE;
    register erhai_u32_t r3 __asm__("r3") = ERHAI_HMX_TILE_RANGE;
    register erhai_u32_t r0 __asm__("r0") = 0u;
    __asm__ volatile(
        ".word 0xA6E0C013\n"          /* mxclracc.hf */
        "1:\n"
        "r0 = memw(r6++#4)\n"         /* r0 = *a_ptrs++ */
        ".word 0x920041E2\n"          /* { activation.hf = mxmem(r0, r1):deep */
        ".word 0x9202E3EF\n"          /*   weight.hf     = mxmem(r2, r3) }    */
        "r2 = add(r2, #2048)\n"
        "r5 = add(r5, #-1)\n"
        "p0 = cmp.gtu(r5, #0)\n"
        "if (p0) jump 1b\n"
        "r0 = r7\n"                   /* cvt_ctrl */
        ".word 0xA6E0DA10\n"          /* cvt.hf = acc(r0) */
        "r0 = r4\n"
        ".word 0xA6E0C118\n"          /* mxmem(r0, r1) = cvt */
        : "+r"(r0), "+r"(r2), "+r"(r5), "+r"(r6)
        : "r"(r1), "r"(r3), "r"(r4), "r"(r7)
        : "p0", "memory");
}
#else
static erhai_u32_t g_host_hmx_bias256[64];

static void ml_hmx_conv_ptrs_hf(const void *const *a_ptrs, const void *w_tiles,
                                void *c_tile, erhai_u32_t k_tiles, erhai_u32_t cvt_ctrl)
{
    float acc[32][32];
    for (erhai_u32_t i = 0u; i < 32u; ++i) {
        for (erhai_u32_t j = 0u; j < 32u; ++j) acc[i][j] = 0.0f;
    }
    const erhai_u8_t *wp = (const erhai_u8_t *)w_tiles;
    erhai_u16_t a_rm[1024];
    erhai_u16_t b_rm[1024];
    for (erhai_u32_t kt = 0u; kt < k_tiles; ++kt) {
        erhai_hmx_unpack_croton_hf(a_rm, (const erhai_u16_t *)a_ptrs[kt]);
        erhai_hmx_unpack_croton_hf(b_rm, (const erhai_u16_t *)(wp + (erhai_uptr_t)kt * 2048u));
        for (erhai_u32_t i = 0u; i < 32u; ++i) {
            for (erhai_u32_t j = 0u; j < 32u; ++j) {
                float s = acc[i][j];
                for (erhai_u32_t k = 0u; k < 32u; ++k) {
                    s += skel_fp16_to_f32(a_rm[i * 32u + k]) * skel_fp16_to_f32(b_rm[k * 32u + j]);
                }
                acc[i][j] = s;
            }
        }
    }
    erhai_u16_t c_rm[1024];
    int apply_relu = ((cvt_ctrl & ERHAI_HMX_CVT_NO_RELU) == 0u);
    for (erhai_u32_t i = 0u; i < 32u; ++i) {
        for (erhai_u32_t j = 0u; j < 32u; ++j) {
            float v = acc[i][j] + skel_fp16_to_f32((erhai_u16_t)(g_host_hmx_bias256[j] >> 16));
            if (apply_relu && v < 0.0f) v = 0.0f;
            c_rm[i * 32u + j] = skel_f32_to_fp16(v);
        }
    }
    erhai_hmx_pack_croton_hf((erhai_u16_t *)c_tile, c_rm);
}

static void ml_hmx_matmul_1k_hf(const void *a_tile, const void *w_tile,
                                void *c_tile, erhai_u32_t cvt_ctrl)
{
    const void *ptrs[1] = { a_tile };
    ml_hmx_conv_ptrs_hf(ptrs, w_tile, c_tile, 1u, cvt_ctrl);
}
#endif

static inline void ml_hmx_build_bias256(erhai_u32_t *bias256, const erhai_u16_t *bias_f16,
                                        erhai_u32_t Cout, erhai_u32_t nt)
{
    if (!bias_f16) {
        erhai_hmx_init_bias_block(bias256, ERHAI_HMX_FP16_ONE, ERHAI_HMX_FP16_ZERO);
    } else {
        const erhai_u32_t c_base = nt * 32u;
        for (erhai_u32_t c = 0u; c < 32u; ++c) {
            erhai_u16_t b = (c_base + c < Cout) ? bias_f16[c_base + c] : 0u;
            bias256[c] = ((erhai_u32_t)b << 16) | (erhai_u32_t)ERHAI_HMX_FP16_ONE;
        }
        for (erhai_u32_t c = 32u; c < 64u; ++c) bias256[c] = 0u;
    }
}

static inline void ml_hmx_apply_bias256(const erhai_u32_t *bias256)
{
#ifdef __hexagon__
    erhai_hmx_hw_load_bias2(bias256);
#else
    skel_copy(g_host_hmx_bias256, bias256, 256u);
#endif
}

typedef struct {
    const erhai_u16_t *in_f16;
    erhai_u16_t       *in_pad;
    erhai_u32_t        H;
    erhai_u32_t        W;
    erhai_u32_t        H_pad;
    erhai_u32_t        W_pad_c1;
    erhai_u32_t        Cin;
} hmx_conv1_inpad_job_t;

static void hmx_conv1_inpad_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const hmx_conv1_inpad_job_t *j = (const hmx_conv1_inpad_job_t *)varg;
    const erhai_u32_t H = j->H;
    const erhai_u32_t W = j->W;
    const erhai_u32_t Wp = j->W_pad_c1;
    const erhai_u32_t H_pad = j->H_pad;
    const erhai_u32_t Cin = j->Cin;

    for (erhai_u32_t y = tid; y < H; y += nth) {
        for (erhai_u32_t c = 0u; c < Cin; ++c) {
            erhai_u16_t *row = j->in_pad + (erhai_uptr_t)(c * H_pad + y + 1u) * Wp;
            const erhai_u16_t *src = j->in_f16 + (erhai_uptr_t)(c * H + y) * W;
            row[0] = 0u;
#ifdef __hexagon__
            erhai_u32_t x = 0u;
            for (; x + 64u <= W; x += 64u) {
                *(erhai_hvx_vu *)(row + 1u + x) = *(const erhai_hvx_vu *)(src + x);
            }
            if (x < W) {
                skel_copy(row + 1u + x, src + x, (W - x) * 2u);
            }
#else
            skel_copy(row + 1u, src, W * 2u);
#endif
            row[W + 1u] = 0u;
        }
    }
}

typedef struct {
    const erhai_u16_t *in_pad; /* [Cin][H+2][W+2] planar in VTCM */
    erhai_u16_t       *act_tiles; /* [batch_rows][n_tx][1024] Croton */
    erhai_u32_t        H_pad;
    erhai_u32_t        W;
    erhai_u32_t        W_pad_c1;
    erhai_u32_t        Cin;
    erhai_u32_t        y0;
    erhai_u32_t        batch_rows;
    erhai_u32_t        n_tx;
    erhai_u32_t        hvx_safe;
} hmx_conv1_pack_job_t;

static void hmx_conv1_pack_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const hmx_conv1_pack_job_t *j = (const hmx_conv1_pack_job_t *)varg;
    const erhai_u32_t W = j->W;
    const erhai_u32_t Wp = j->W_pad_c1;
    const erhai_u32_t ch_stride = j->H_pad * Wp;
    const erhai_u32_t Cin = j->Cin;
    const erhai_u32_t K_eff = Cin * 9u;
    const erhai_u32_t n_tx = j->n_tx;

    for (erhai_u32_t by = tid; by < j->batch_rows; by += nth) {
        const erhai_u32_t y = j->y0 + by;
        for (erhai_u32_t tx = 0u; tx < n_tx; ++tx) {
            const erhai_u32_t x0 = tx * 32u;
            erhai_u32_t *tile32 = (erhai_u32_t *)(j->act_tiles + (erhai_uptr_t)(by * n_tx + tx) * 1024u);
            const erhai_u32_t valid = (x0 + 32u <= W) ? 32u : (W - x0);
            const erhai_u16_t *taps[27];
            erhai_u32_t kk = 0u;
            for (erhai_u32_t ci = 0u; ci < Cin; ++ci) {
                const erhai_u16_t *ch = j->in_pad + (erhai_uptr_t)ci * ch_stride;
                for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                    const erhai_u16_t *row = ch + (erhai_uptr_t)(y + ky) * Wp + x0;
                    taps[kk++] = row + 0u;
                    taps[kk++] = row + 1u;
                    taps[kk++] = row + 2u;
                }
            }
#ifdef __hexagon__
            if (valid == 32u && j->hvx_safe) {
                /*
                 * 16x32 uint32 transpose in HVX 128B registers:
                 * Each tap[k] holds 32 contiguous FP16 pixels = 16 uint32 pixel-pairs (64B).
                 * Pair adjacent taps (2j, 2j+1) into 128B vectors, interleave words (vshuffw),
                 * then run 4 butterfly stages (-8, -16, -32, -64) to emit 16 Croton vectors.
                 */
                const erhai_hvx_v vzero = __builtin_HEXAGON_V6_vd0_128B();
                erhai_hvx_v t0[16];
                for (erhai_u32_t jj = 0u; jj < 14u; ++jj) {
                    const erhai_u32_t k0 = jj * 2u;
                    const erhai_u32_t k1 = k0 + 1u;
                    erhai_hvx_v va = (k0 < K_eff) ? *(const erhai_hvx_vu *)taps[k0] : vzero;
                    erhai_hvx_v vb = (k1 < K_eff) ? *(const erhai_hvx_vu *)taps[k1] : vzero;
                    t0[jj] = __builtin_HEXAGON_V6_lo_128B(
                        __builtin_HEXAGON_V6_vshuffvdd_128B(vb, va, -4));
                }
                t0[14] = vzero;
                t0[15] = vzero;

                erhai_hvx_v t1[16];
                for (erhai_u32_t m = 0u; m < 8u; ++m) {
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(t0[0], t0[0], -8)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(t0[2u * m + 1u], t0[2u * m], -8);
                    t1[m]      = __builtin_HEXAGON_V6_lo_128B(pr);
                    t1[8u + m] = __builtin_HEXAGON_V6_hi_128B(pr);
                }

                erhai_hvx_v t2[16];
                for (erhai_u32_t h = 0u; h < 2u; ++h) {
                    const erhai_u32_t b = h * 8u;
                    for (erhai_u32_t m = 0u; m < 4u; ++m) {
                        __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(t1[0], t1[0], -16)) pr =
                            __builtin_HEXAGON_V6_vshuffvdd_128B(t1[b + 2u * m + 1u], t1[b + 2u * m], -16);
                        t2[b + m]      = __builtin_HEXAGON_V6_lo_128B(pr);
                        t2[b + 4u + m] = __builtin_HEXAGON_V6_hi_128B(pr);
                    }
                }

                erhai_hvx_v t3[16];
                for (erhai_u32_t q = 0u; q < 4u; ++q) {
                    const erhai_u32_t b = q * 4u;
                    for (erhai_u32_t m = 0u; m < 2u; ++m) {
                        __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(t2[0], t2[0], -32)) pr =
                            __builtin_HEXAGON_V6_vshuffvdd_128B(t2[b + 2u * m + 1u], t2[b + 2u * m], -32);
                        t3[b + m]      = __builtin_HEXAGON_V6_lo_128B(pr);
                        t3[b + 2u + m] = __builtin_HEXAGON_V6_hi_128B(pr);
                    }
                }

                erhai_hvx_v *dv = (erhai_hvx_v *)tile32;
                for (erhai_u32_t r = 0u; r < 8u; ++r) {
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(t3[0], t3[0], -64)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(t3[2u * r + 1u], t3[2u * r], -64);
                    dv[2u * r]      = __builtin_HEXAGON_V6_lo_128B(pr);
                    dv[2u * r + 1u] = __builtin_HEXAGON_V6_hi_128B(pr);
                }
                continue;
            }
#endif
            if (valid == 32u) {
                for (erhai_u32_t p = 0u; p < 16u; ++p) {
                    const erhai_u32_t r0 = p * 2u;
                    erhai_u32_t *dst_p = tile32 + p * 32u;
                    for (erhai_u32_t k = 0u; k < K_eff; ++k) {
                        const erhai_u16_t *tp = taps[k] + r0;
                        dst_p[k] = (erhai_u32_t)tp[0] | ((erhai_u32_t)tp[1] << 16);
                    }
                    for (erhai_u32_t k = K_eff; k < 32u; ++k) dst_p[k] = 0u;
                }
            } else {
                for (erhai_u32_t p = 0u; p < 16u; ++p) {
                    const erhai_u32_t r0 = p * 2u;
                    const erhai_u32_t r1 = r0 + 1u;
                    erhai_u32_t *dst_p = tile32 + p * 32u;
                    for (erhai_u32_t k = 0u; k < K_eff; ++k) {
                        erhai_u32_t v0 = (r0 < valid) ? (erhai_u32_t)taps[k][r0] : 0u;
                        erhai_u32_t v1 = (r1 < valid) ? (erhai_u32_t)taps[k][r1] : 0u;
                        dst_p[k] = v0 | (v1 << 16);
                    }
                    for (erhai_u32_t k = K_eff; k < 32u; ++k) dst_p[k] = 0u;
                }
            }
        }
    }
}

typedef struct {
    const erhai_u16_t *in_hwc;   /* [ct_cnt][H_pad][W_pad_hwc][32] */
    erhai_u16_t       *ring_act; /* [num_in_rows][3][n_tx][ct_cnt][1024] */
    erhai_u32_t        H_pad;
    erhai_u32_t        W;
    erhai_u32_t        W_pad_hwc;
    erhai_u32_t        ct_cnt;
    erhai_u32_t        n_tx;
    erhai_u32_t        y0;
    erhai_u32_t        num_in_rows;
} hmx_hwc32_pack_job_t;

static void hmx_hwc32_pack_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const hmx_hwc32_pack_job_t *j = (const hmx_hwc32_pack_job_t *)varg;
    const erhai_u32_t W = j->W;
    const erhai_u32_t Wp = j->W_pad_hwc;
    const erhai_u32_t ct_cnt = j->ct_cnt;
    const erhai_u32_t n_tx = j->n_tx;

    for (erhai_u32_t ir = tid; ir < j->num_in_rows; ir += nth) {
        const erhai_u32_t iy = j->y0 + ir;
        for (erhai_u32_t ct = 0u; ct < ct_cnt; ++ct) {
            const erhai_u16_t *row_base = j->in_hwc +
                ((erhai_uptr_t)(ct * j->H_pad + iy) * Wp) * 32u;
            for (erhai_u32_t kx = 0u; kx < 3u; ++kx) {
                const erhai_u16_t *src_kx = row_base + kx * 32u;
                for (erhai_u32_t tx = 0u; tx < n_tx; ++tx) {
                    const erhai_u32_t x0 = tx * 32u;
                    const erhai_u32_t valid = (x0 + 32u <= W) ? 32u : (W - x0);
                    erhai_u16_t *dst_tile = j->ring_act +
                        (erhai_uptr_t)(((ir * 3u + kx) * n_tx + tx) * ct_cnt + ct) * 1024u;
                    const erhai_u16_t *src_p = src_kx + (erhai_uptr_t)x0 * 32u;
#ifdef __hexagon__
                    if (valid == 32u) {
                        erhai_hvx_v *dv = (erhai_hvx_v *)dst_tile;
                        for (erhai_u32_t v = 0u; v < 16u; ++v) {
                            erhai_hvx_v raw = *(const erhai_hvx_vu *)(src_p + v * 64u);
                            dv[v] = __builtin_HEXAGON_V6_vshuffh_128B(raw);
                        }
                        continue;
                    }
#endif
                    erhai_u32_t *dst32 = (erhai_u32_t *)dst_tile;
                    for (erhai_u32_t p = 0u; p < 16u; ++p) {
                        const erhai_u32_t r0 = p * 2u;
                        const erhai_u32_t r1 = r0 + 1u;
                        erhai_u32_t *dp = dst32 + p * 32u;
                        if (r1 < valid) {
                            const erhai_u16_t *p0 = src_p + r0 * 32u;
                            const erhai_u16_t *p1 = src_p + r1 * 32u;
                            for (erhai_u32_t c = 0u; c < 32u; ++c) {
                                dp[c] = (erhai_u32_t)p0[c] | ((erhai_u32_t)p1[c] << 16);
                            }
                        } else if (r0 < valid) {
                            const erhai_u16_t *p0 = src_p + r0 * 32u;
                            for (erhai_u32_t c = 0u; c < 32u; ++c) dp[c] = (erhai_u32_t)p0[c];
                        } else {
                            for (erhai_u32_t c = 0u; c < 32u; ++c) dp[c] = 0u;
                        }
                    }
                }
            }
        }
    }
}

typedef struct {
    const erhai_u16_t *out_tiles; /* [nt_cnt][batch_rows][n_tx][1024] */
    erhai_u16_t       *out_hwc;   /* [nt_cnt][H_pad][W_pad_hwc][32] */
    erhai_u32_t        H_pad;
    erhai_u32_t        W;
    erhai_u32_t        W_pad_hwc;
    erhai_u32_t        nt_cnt;
    erhai_u32_t        n_tx;
    erhai_u32_t        y0;
    erhai_u32_t        batch_rows;
} hmx_hwc32_unpack_job_t;

static void hmx_hwc32_unpack_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const hmx_hwc32_unpack_job_t *j = (const hmx_hwc32_unpack_job_t *)varg;
    const erhai_u32_t W = j->W;
    const erhai_u32_t Wp = j->W_pad_hwc;
    const erhai_u32_t nt_cnt = j->nt_cnt;
    const erhai_u32_t n_tx = j->n_tx;

    for (erhai_u32_t by = tid; by < j->batch_rows; by += nth) {
        const erhai_u32_t y = j->y0 + by;
        for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
            erhai_u16_t *dst_row = j->out_hwc +
                ((erhai_uptr_t)(nt * j->H_pad + (y + 1u)) * Wp) * 32u;
            /* Zero 1-px left border and right border */
            skel_zero(dst_row, 32u * 2u);
            skel_zero(dst_row + (erhai_uptr_t)(W + 1u) * 32u, (Wp - W - 1u) * 32u * 2u);
            for (erhai_u32_t tx = 0u; tx < n_tx; ++tx) {
                const erhai_u32_t x0 = tx * 32u;
                const erhai_u32_t valid = (x0 + 32u <= W) ? 32u : (W - x0);
                const erhai_u16_t *src_tile = j->out_tiles +
                    (erhai_uptr_t)((nt * j->batch_rows + by) * n_tx + tx) * 1024u;
                erhai_u16_t *dst_p = dst_row + (erhai_uptr_t)(x0 + 1u) * 32u;
#ifdef __hexagon__
                if (valid == 32u) {
                    const erhai_hvx_v *sv = (const erhai_hvx_v *)src_tile;
                    for (erhai_u32_t v = 0u; v < 16u; ++v) {
                        *(erhai_hvx_vu *)(dst_p + v * 64u) = __builtin_HEXAGON_V6_vdealh_128B(sv[v]);
                    }
                    continue;
                }
#endif
                for (erhai_u32_t r = 0u; r < valid; ++r) {
                    erhai_u16_t *dp = dst_p + r * 32u;
                    for (erhai_u32_t c = 0u; c < 32u; ++c) {
                        dp[c] = src_tile[erhai_ml_croton_idx_hf(r, c)];
                    }
                }
            }
        }
    }
}

typedef struct {
    const erhai_u16_t *out_tiles; /* [nt_cnt][batch_rows][n_tx][1024] */
    float             *partial;   /* [ERHAI_ML_MAX_THREADS][Cout] */
    erhai_u32_t        W;
    erhai_u32_t        Cout;
    erhai_u32_t        nt_cnt;
    erhai_u32_t        n_tx;
    erhai_u32_t        batch_rows;
} hmx_fused_gap_job_t;

static void hmx_fused_gap_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const hmx_fused_gap_job_t *j = (const hmx_fused_gap_job_t *)varg;
    const erhai_u32_t W = j->W;
    const erhai_u32_t Cout = j->Cout;
    const erhai_u32_t nt_cnt = j->nt_cnt;
    const erhai_u32_t n_tx = j->n_tx;
    float *acc_t = j->partial + (erhai_uptr_t)tid * Cout;

    for (erhai_u32_t by = tid; by < j->batch_rows; by += nth) {
        for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
            const erhai_u32_t c_base = nt * 32u;
            const erhai_u32_t c_lim = (Cout - c_base < 32u) ? (Cout - c_base) : 32u;
#ifdef __hexagon__
            if ((W & 31u) == 0u) {
                erhai_hvx_v rsum = __builtin_HEXAGON_V6_vd0_128B();
                for (erhai_u32_t tx = 0u; tx < n_tx; ++tx) {
                    const erhai_hvx_v *tv = (const erhai_hvx_v *)(j->out_tiles +
                        (erhai_uptr_t)((nt * j->batch_rows + by) * n_tx + tx) * 1024u);
                    for (erhai_u32_t v = 0u; v < 16u; ++v) {
                        rsum = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(rsum, tv[v]);
                    }
                }
                erhai_u16_t tmp[64] __attribute__((aligned(128)));
                *(erhai_hvx_v *)tmp = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(rsum);
                for (erhai_u32_t c = 0u; c < c_lim; ++c) {
                    acc_t[c_base + c] += skel_fp16_to_f32(tmp[2u * c]) +
                                         skel_fp16_to_f32(tmp[2u * c + 1u]);
                }
                continue;
            }
#endif
            for (erhai_u32_t tx = 0u; tx < n_tx; ++tx) {
                const erhai_u32_t x0 = tx * 32u;
                const erhai_u32_t valid = (x0 + 32u <= W) ? 32u : (W - x0);
                const erhai_u16_t *src_tile = j->out_tiles +
                    (erhai_uptr_t)((nt * j->batch_rows + by) * n_tx + tx) * 1024u;
                for (erhai_u32_t r = 0u; r < valid; ++r) {
                    for (erhai_u32_t c = 0u; c < c_lim; ++c) {
                        acc_t[c_base + c] += skel_fp16_to_f32(src_tile[erhai_ml_croton_idx_hf(r, c)]);
                    }
                }
            }
        }
    }
}

/*
 * Attempt full HMX 32x32 FP16 + 6xHVX CNN pipeline inside 8 MiB VTCM.
 * Returns:
 *   0  -> executed cleanly on HMX (outputs + stats populated)
 *   1  -> not eligible (caller falls back to HVX/scalar path)
 *  <0  -> validation/bounds error
 */
static float g_ml_partial_gap[ERHAI_ML_MAX_THREADS * 1024u];

static int cnn_try_exec_hmx(const erhai_ml_cnn_plan_t *plan,
                            const erhai_u16_t *in_f16, erhai_u32_t in_bytes,
                            const erhai_u8_t *wts_blob, erhai_u32_t wts_bytes,
                            erhai_u16_t *scratch, erhai_u32_t scratch_bytes,
                            erhai_u16_t *out_f16, erhai_ml_stats_t *st,
                            erhai_u64_t c0, erhai_u64_t t0)
{
    if (plan->flags & ERHAI_ML_FLAG_DISABLE_HMX) return 1;
    const int do_prof = ((plan->flags & ERHAI_ML_FLAG_PROFILE) != 0u && scratch && scratch_bytes >= 128u);
    erhai_u64_t prof[16];
    if (do_prof) skel_zero(prof, (erhai_u32_t)sizeof(prof));

    const erhai_u32_t H = plan->H;
    const erhai_u32_t W = plan->W;
    const erhai_u32_t H_pad = H + 2u;
    const erhai_u32_t W_pad_hwc = (W + 2u + 1u) & ~1u;
    const erhai_u32_t n_tx = (W + 31u) >> 5;

    /* Check that at least one Conv3x3 has pre-packed HMX weights and all Conv3x3 layers qualify */
    erhai_u32_t conv_cnt = 0u;
    erhai_u32_t max_inter_ct = 1u;
    erhai_u32_t max_w_bytes = 0u;
    for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
        const erhai_ml_cnn_layer_t *L = &plan->layers[li];
        if (L->op == ERHAI_ML_CNN_OP_CONV3X3_F16) {
            if (L->w_hmx_off == 0u) return 1;
            erhai_u32_t wb = erhai_ml_conv3x3_hmx_weight_bytes(L->Cin, L->Cout);
            if ((erhai_u64_t)L->w_hmx_off + wb > wts_bytes) return -2;
            if (wb > max_w_bytes) max_w_bytes = wb;
            int will_fuse_gap = (li + 1u < plan->num_layers &&
                                 plan->layers[li + 1u].op == ERHAI_ML_CNN_OP_GAP_F16 &&
                                 L->Cout <= 1024u);
            erhai_u32_t ct_in = (L->Cin + 31u) >> 5;
            erhai_u32_t ct_out = (L->Cout + 31u) >> 5;
            if (li > 0u && ct_in > max_inter_ct) max_inter_ct = ct_in;
            if (!will_fuse_gap && ct_out > max_inter_ct) max_inter_ct = ct_out;
            if (L->Cin > 3u && 9u * ct_in > 64u) return 1; /* a_ptrs stack cap */
            conv_cnt++;
        }
    }
    if (conv_cnt == 0u) return 1;

    erhai_u32_t cin0 = plan->layers[0].Cin;
    if ((erhai_u64_t)cin0 * H * W * 2ull > in_bytes) return -2;

    ml_ctx_ensure_open(&g_ml_ctx);
    g_ml_ctx.mlp_cache_valid = 0u;
    if (!g_ml_ctx.hmx_ready || !g_ml_ctx.vtcm_ptr) return 1;

    const erhai_uptr_t vtcm_base = ml_align2048((erhai_uptr_t)g_ml_ctx.vtcm_ptr);
    const erhai_uptr_t vtcm_end  = (erhai_uptr_t)g_ml_ctx.vtcm_ptr + g_ml_ctx.vtcm_bytes;
    if (vtcm_base >= vtcm_end) return 1;
    const erhai_u32_t vtcm_avail = (erhai_u32_t)(vtcm_end - vtcm_base);

    const erhai_u32_t fmap_bytes = (erhai_u32_t)ml_align2048(
        (erhai_uptr_t)max_inter_ct * H_pad * W_pad_hwc * 64u);
    const erhai_u32_t w_vtcm_bytes = (erhai_u32_t)ml_align2048(max_w_bytes);
    const erhai_u32_t fixed_need = 2u * fmap_bytes + 2048u + w_vtcm_bytes;
    /* Need enough workspace for at least 1 batch row (3 input rows + 1 output row) */
    const erhai_u32_t min_ws = (3u * 3u * n_tx * max_inter_ct + 2u * n_tx) * 2048u;
    if (fixed_need + min_ws > vtcm_avail) return 1;

    if (ml_hmx_lock(&g_ml_ctx) != 0) return 1;

    erhai_u16_t *fmap[2];
    fmap[0] = (erhai_u16_t *)vtcm_base;
    fmap[1] = (erhai_u16_t *)(vtcm_base + fmap_bytes);
    erhai_u32_t *bias256 = (erhai_u32_t *)(vtcm_base + 2u * fmap_bytes);
    erhai_u8_t  *w_vtcm  = (erhai_u8_t  *)(vtcm_base + 2u * fmap_bytes + 2048u);
    erhai_u8_t  *ws_base = w_vtcm + w_vtcm_bytes;
    const erhai_u32_t ws_bytes = (erhai_u32_t)(vtcm_end - (erhai_uptr_t)ws_base);

    erhai_hmx_init_bias_block(bias256, ERHAI_HMX_FP16_ONE, ERHAI_HMX_FP16_ZERO);
#ifdef __hexagon__
    erhai_hmx_hw_load_bias2(bias256);
#endif

    erhai_u32_t req_nth = plan->num_threads ? plan->num_threads : ERHAI_ML_MAX_THREADS;
    if (req_nth > ERHAI_ML_MAX_THREADS) req_nth = ERHAI_ML_MAX_THREADS;
    int main_hvx = skel_hvx_lock(0u);
    ml_pool_enter_busy(&g_ml_ctx, req_nth);
    erhai_u32_t cur = 0u;
    erhai_u32_t total_hmx_tiles = 0u;
    erhai_u32_t conv_idx = 0u;

    static float g_ml_vec_a[1024];
    static float g_ml_vec_b[1024];
    float *cur_vec = g_ml_vec_a;
    float *nxt_vec = g_ml_vec_b;
    erhai_u32_t vec_len = 0u;
    int rc_ret = 0;

    for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
        const erhai_ml_cnn_layer_t *L = &plan->layers[li];
        if (L->op == ERHAI_ML_CNN_OP_CONV3X3_F16) {
            const erhai_u32_t Cin = L->Cin;
            const erhai_u32_t Cout = L->Cout;
            const erhai_u32_t nt_cnt = (Cout + 31u) >> 5;
            const erhai_u32_t cvt_ctrl = L->fused_relu ? 0u : ERHAI_HMX_CVT_LINEAR_CLEAR;
            const erhai_u32_t wb = erhai_ml_conv3x3_hmx_weight_bytes(Cin, Cout);
            erhai_u64_t tp0 = do_prof ? skel_read_hw_ticks() : 0ull;
            skel_copy(w_vtcm, wts_blob + L->w_hmx_off, wb);
            if (do_prof) prof[12] += skel_read_hw_ticks() - tp0;
            const erhai_u16_t *layer_bias = (const erhai_u16_t *)0;
            if (L->has_bias) {
                if ((erhai_u64_t)L->b_off + (erhai_u64_t)Cout * 2ull > wts_bytes) {
                    rc_ret = -2;
                    goto hmx_done;
                }
                layer_bias = (const erhai_u16_t *)(wts_blob + L->b_off);
            }
            const erhai_u32_t bias_cache_n = (nt_cnt <= 8u) ? nt_cnt : 0u;
            for (erhai_u32_t nt = 0u; nt < bias_cache_n; ++nt) {
                ml_hmx_build_bias256(bias256 + nt * 64u, layer_bias, Cout, nt);
            }

            int fuse_gap = (li + 1u < plan->num_layers &&
                            plan->layers[li + 1u].op == ERHAI_ML_CNN_OP_GAP_F16 &&
                            Cout <= 1024u);

            if (li == 0u && Cin <= 3u) {
                /* Layer 0 (Cin <= 3): parallel 6xHVX copy planar input into padded VTCM (reuse fmap[1]) */
                const erhai_u32_t W_pad_c1 = W + 2u;
                erhai_u16_t *in_pad = fmap[1];
                for (erhai_u32_t c = 0u; c < Cin; ++c) {
                    erhai_u16_t *dst_c = in_pad + (erhai_uptr_t)c * H_pad * W_pad_c1;
                    skel_zero(dst_c, W_pad_c1 * 2u);
                    skel_zero(dst_c + (erhai_uptr_t)(H + 1u) * W_pad_c1, W_pad_c1 * 2u);
                }
                hmx_conv1_inpad_job_t ijob;
                ijob.in_f16 = in_f16;
                ijob.in_pad = in_pad;
                ijob.H = H;
                ijob.W = W;
                ijob.H_pad = H_pad;
                ijob.W_pad_c1 = W_pad_c1;
                ijob.Cin = Cin;
                ml_pool_dispatch(&g_ml_ctx, hmx_conv1_inpad_worker, &ijob, req_nth);
                const erhai_u32_t c1_hvx_safe =
                    ((erhai_uptr_t)Cin * H_pad * W_pad_c1 * 2u + 128u <= fmap_bytes) ? 1u : 0u;
                if (!fuse_gap) {
                    for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
                        erhai_u16_t *dst_nt = fmap[0] + (erhai_uptr_t)nt * H_pad * W_pad_hwc * 32u;
                        skel_zero(dst_nt, W_pad_hwc * 32u * 2u);
                        skel_zero(dst_nt + (erhai_uptr_t)(H + 1u) * W_pad_hwc * 32u, W_pad_hwc * 32u * 2u);
                    }
                }
                erhai_u32_t per_row = (n_tx + nt_cnt * n_tx) * 2048u;
                erhai_u32_t max_b = 1u;
                while (max_b < 32u && (max_b + 1u) * per_row <= ws_bytes) max_b++;

                float *partial_gap = g_ml_partial_gap;
                if (fuse_gap) skel_zero(partial_gap, ERHAI_ML_MAX_THREADS * Cout * 4u);

                if (do_prof) prof[0] += skel_read_hw_ticks() - tp0;
                for (erhai_u32_t y0 = 0u; y0 < H; y0 += max_b) {
                    erhai_u32_t brows = (H - y0 < max_b) ? (H - y0) : max_b;
                    erhai_u16_t *act_tiles = (erhai_u16_t *)ws_base;
                    erhai_u16_t *out_tiles = act_tiles + (erhai_uptr_t)brows * n_tx * 1024u;

                    erhai_u64_t ts0 = do_prof ? skel_read_hw_ticks() : 0ull;
                    hmx_conv1_pack_job_t pjob;
                    pjob.in_pad = in_pad;
                    pjob.act_tiles = act_tiles;
                    pjob.H_pad = H_pad;
                    pjob.W = W;
                    pjob.W_pad_c1 = W_pad_c1;
                    pjob.Cin = Cin;
                    pjob.y0 = y0;
                    pjob.batch_rows = brows;
                    pjob.n_tx = n_tx;
                    pjob.hvx_safe = c1_hvx_safe;
                    ml_pool_dispatch(&g_ml_ctx, hmx_conv1_pack_worker, &pjob, req_nth);
                    erhai_u64_t ts1 = do_prof ? skel_read_hw_ticks() : 0ull;

                    if (nt_cnt == 1u) ml_hmx_apply_bias256(bias256);
                    for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
                        if (nt_cnt > 1u) {
                            if (bias_cache_n) {
                                ml_hmx_apply_bias256(bias256 + nt * 64u);
                            } else {
                                ml_hmx_build_bias256(bias256, layer_bias, Cout, nt);
                                ml_hmx_apply_bias256(bias256);
                            }
                        }
                        const void *wt = w_vtcm + (erhai_uptr_t)nt * 2048u;
                        for (erhai_u32_t by = 0u; by < brows; ++by) {
                            for (erhai_u32_t tx = 0u; tx < n_tx; ++tx) {
                                const void *at = act_tiles + (erhai_uptr_t)(by * n_tx + tx) * 1024u;
                                void *ct = out_tiles + (erhai_uptr_t)((nt * brows + by) * n_tx + tx) * 1024u;
                                ml_hmx_matmul_1k_hf(at, wt, ct, cvt_ctrl);
                            }
                        }
                    }
                    total_hmx_tiles += nt_cnt * brows * n_tx;
                    erhai_u64_t ts2 = do_prof ? skel_read_hw_ticks() : 0ull;

                    if (fuse_gap) {
                        hmx_fused_gap_job_t gjob;
                        gjob.out_tiles = out_tiles;
                        gjob.partial = partial_gap;
                        gjob.W = W;
                        gjob.Cout = Cout;
                        gjob.nt_cnt = nt_cnt;
                        gjob.n_tx = n_tx;
                        gjob.batch_rows = brows;
                        ml_pool_dispatch(&g_ml_ctx, hmx_fused_gap_worker, &gjob, req_nth);
                    } else {
                        hmx_hwc32_unpack_job_t ujob;
                        ujob.out_tiles = out_tiles;
                        ujob.out_hwc = fmap[0];
                        ujob.H_pad = H_pad;
                        ujob.W = W;
                        ujob.W_pad_hwc = W_pad_hwc;
                        ujob.nt_cnt = nt_cnt;
                        ujob.n_tx = n_tx;
                        ujob.y0 = y0;
                        ujob.batch_rows = brows;
                        ml_pool_dispatch(&g_ml_ctx, hmx_hwc32_unpack_worker, &ujob, req_nth);
                    }
                    if (do_prof) {
                        erhai_u64_t ts3 = skel_read_hw_ticks();
                        prof[1] += ts1 - ts0;
                        prof[2] += ts2 - ts1;
                        prof[3] += ts3 - ts2;
                        prof[13] += 2ull;
                    }
                }
                conv_idx++;
                if (fuse_gap) {
                    const float inv_hw = 1.0f / (float)(H * W);
                    for (erhai_u32_t c = 0u; c < Cout; ++c) {
                        float s = 0.0f;
                        for (erhai_u32_t t = 0u; t < ERHAI_ML_MAX_THREADS; ++t) {
                            s += partial_gap[t * Cout + c];
                        }
                        cur_vec[c] = s * inv_hw;
                    }
                    vec_len = Cout;
                    li++;
                } else {
                    cur = 0u;
                }
            } else {
                /* General HWC32 Conv3x3 (Cin > 3, or subsequent layers) */
                const erhai_u32_t ct_cnt = (Cin + 31u) >> 5;
                const erhai_u32_t k_tiles = 9u * ct_cnt;
                if (li == 0u) {
                    /* Convert initial planar CHW input into padded HWC32 in fmap[0] */
                    skel_zero(fmap[0], (erhai_u32_t)ct_cnt * H_pad * W_pad_hwc * 64u);
                    for (erhai_u32_t c = 0u; c < Cin; ++c) {
                        erhai_u32_t ct = c >> 5;
                        erhai_u32_t cl = c & 31u;
                        const erhai_u16_t *src_c = in_f16 + (erhai_uptr_t)c * H * W;
                        erhai_u16_t *dst_ct = fmap[0] + (erhai_uptr_t)ct * H_pad * W_pad_hwc * 32u;
                        for (erhai_u32_t y = 0u; y < H; ++y) {
                            erhai_u16_t *drow = dst_ct + (erhai_uptr_t)(y + 1u) * W_pad_hwc * 32u;
                            const erhai_u16_t *srow = src_c + (erhai_uptr_t)y * W;
                            for (erhai_u32_t x = 0u; x < W; ++x) {
                                drow[(x + 1u) * 32u + cl] = srow[x];
                            }
                        }
                    }
                    cur = 0u;
                }

                erhai_u16_t *in_hwc = fmap[cur];
                erhai_u16_t *out_hwc = fmap[1u - cur];
                if (!fuse_gap) {
                    for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
                        erhai_u16_t *dst_nt = out_hwc + (erhai_uptr_t)nt * H_pad * W_pad_hwc * 32u;
                        skel_zero(dst_nt, W_pad_hwc * 32u * 2u);
                        skel_zero(dst_nt + (erhai_uptr_t)(H + 1u) * W_pad_hwc * 32u, W_pad_hwc * 32u * 2u);
                    }
                }

                /* Workspace sizing: (brows + 2) * 3 * n_tx * ct_cnt * 2048 + brows * nt_cnt * n_tx * 2048 */
                const erhai_u32_t row_ring_b = 3u * n_tx * ct_cnt * 2048u;
                const erhai_u32_t row_out_b  = nt_cnt * n_tx * 2048u;
                const erhai_u32_t halo_b     = 2u * row_ring_b;
                const erhai_u32_t row_step_b = row_ring_b + row_out_b;
                erhai_u32_t max_b = 1u;
                if (ws_bytes > halo_b) {
                    erhai_u32_t avail_b = ws_bytes - halo_b;
                    while (max_b < 32u && (max_b + 1u) * row_step_b <= avail_b) max_b++;
                }

                float *partial_gap = g_ml_partial_gap;
                if (fuse_gap) skel_zero(partial_gap, ERHAI_ML_MAX_THREADS * Cout * 4u);

                for (erhai_u32_t y0 = 0u; y0 < H; y0 += max_b) {
                    erhai_u32_t brows = (H - y0 < max_b) ? (H - y0) : max_b;
                    erhai_u32_t num_in_rows = brows + 2u;
                    erhai_u16_t *ring_act  = (erhai_u16_t *)ws_base;
                    erhai_u16_t *out_tiles = ring_act + (erhai_uptr_t)num_in_rows * 3u * n_tx * ct_cnt * 1024u;

                    erhai_u64_t ts0 = do_prof ? skel_read_hw_ticks() : 0ull;
                    hmx_hwc32_pack_job_t pjob;
                    pjob.in_hwc = in_hwc;
                    pjob.ring_act = ring_act;
                    pjob.H_pad = H_pad;
                    pjob.W = W;
                    pjob.W_pad_hwc = W_pad_hwc;
                    pjob.ct_cnt = ct_cnt;
                    pjob.n_tx = n_tx;
                    pjob.y0 = y0;
                    pjob.num_in_rows = num_in_rows;
                    ml_pool_dispatch(&g_ml_ctx, hmx_hwc32_pack_worker, &pjob, req_nth);
                    erhai_u64_t ts1 = do_prof ? skel_read_hw_ticks() : 0ull;

                    const void *a_ptrs[64];
                    if (nt_cnt == 1u) ml_hmx_apply_bias256(bias256);
                    for (erhai_u32_t by = 0u; by < brows; ++by) {
                        for (erhai_u32_t tx = 0u; tx < n_tx; ++tx) {
                            erhai_u32_t kp = 0u;
                            for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                                const erhai_u32_t ir = by + ky;
                                for (erhai_u32_t kx = 0u; kx < 3u; ++kx) {
                                    for (erhai_u32_t ct = 0u; ct < ct_cnt; ++ct) {
                                        a_ptrs[kp++] = ring_act +
                                            (erhai_uptr_t)(((ir * 3u + kx) * n_tx + tx) * ct_cnt + ct) * 1024u;
                                    }
                                }
                            }
                            for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
                                if (nt_cnt > 1u) {
                                    if (bias_cache_n) {
                                        ml_hmx_apply_bias256(bias256 + nt * 64u);
                                    } else {
                                        ml_hmx_build_bias256(bias256, layer_bias, Cout, nt);
                                        ml_hmx_apply_bias256(bias256);
                                    }
                                }
                                const void *wt = w_vtcm + (erhai_uptr_t)nt * k_tiles * 2048u;
                                void *ct_out = out_tiles + (erhai_uptr_t)((nt * brows + by) * n_tx + tx) * 1024u;
                                ml_hmx_conv_ptrs_hf(a_ptrs, wt, ct_out, k_tiles, cvt_ctrl);
                            }
                        }
                    }
                    total_hmx_tiles += nt_cnt * brows * n_tx * k_tiles;
                    erhai_u64_t ts2 = do_prof ? skel_read_hw_ticks() : 0ull;

                    if (fuse_gap) {
                        hmx_fused_gap_job_t gjob;
                        gjob.out_tiles = out_tiles;
                        gjob.partial = partial_gap;
                        gjob.W = W;
                        gjob.Cout = Cout;
                        gjob.nt_cnt = nt_cnt;
                        gjob.n_tx = n_tx;
                        gjob.batch_rows = brows;
                        ml_pool_dispatch(&g_ml_ctx, hmx_fused_gap_worker, &gjob, req_nth);
                    } else {
                        hmx_hwc32_unpack_job_t ujob;
                        ujob.out_tiles = out_tiles;
                        ujob.out_hwc = out_hwc;
                        ujob.H_pad = H_pad;
                        ujob.W = W;
                        ujob.W_pad_hwc = W_pad_hwc;
                        ujob.nt_cnt = nt_cnt;
                        ujob.n_tx = n_tx;
                        ujob.y0 = y0;
                        ujob.batch_rows = brows;
                        ml_pool_dispatch(&g_ml_ctx, hmx_hwc32_unpack_worker, &ujob, req_nth);
                    }
                    if (do_prof) {
                        erhai_u64_t ts3 = skel_read_hw_ticks();
                        erhai_u32_t base = (conv_idx == 1u) ? 4u : 7u;
                        if (conv_idx <= 2u) {
                            prof[base + 0u] += ts1 - ts0;
                            prof[base + 1u] += ts2 - ts1;
                            prof[base + 2u] += ts3 - ts2;
                        }
                        prof[13] += 2ull;
                    }
                }
                conv_idx++;
                if (fuse_gap) {
                    const float inv_hw = 1.0f / (float)(H * W);
                    for (erhai_u32_t c = 0u; c < Cout; ++c) {
                        float s = 0.0f;
                        for (erhai_u32_t t = 0u; t < ERHAI_ML_MAX_THREADS; ++t) {
                            s += partial_gap[t * Cout + c];
                        }
                        cur_vec[c] = s * inv_hw;
                    }
                    vec_len = Cout;
                    li++;
                } else {
                    cur = 1u - cur;
                }
            }
        } else if (L->op == ERHAI_ML_CNN_OP_GAP_F16) {
            if (L->Cin > 1024u) { rc_ret = -2; goto hmx_done; }
            const float inv_hw = 1.0f / (float)(H * W);
            const erhai_u16_t *in_hwc = fmap[cur];
            for (erhai_u32_t c = 0u; c < L->Cin; ++c) {
                erhai_u32_t ct = c >> 5;
                erhai_u32_t cl = c & 31u;
                const erhai_u16_t *ch_ct = in_hwc + (erhai_uptr_t)ct * H_pad * W_pad_hwc * 32u;
                float sum = 0.0f;
                for (erhai_u32_t y = 0u; y < H; ++y) {
                    const erhai_u16_t *row = ch_ct + (erhai_uptr_t)(y + 1u) * W_pad_hwc * 32u;
                    for (erhai_u32_t x = 0u; x < W; ++x) {
                        sum += skel_fp16_to_f32(row[(x + 1u) * 32u + cl]);
                    }
                }
                cur_vec[c] = sum * inv_hw;
            }
            vec_len = L->Cin;
        } else if (L->op == ERHAI_ML_CNN_OP_FC_F32) {
            if (L->Cin > 1024u || L->Cout > 1024u) { rc_ret = -2; goto hmx_done; }
            erhai_u64_t w_need = (erhai_u64_t)L->Cout * L->Cin * 4ull;
            if ((erhai_u64_t)L->w_off + w_need > wts_bytes) { rc_ret = -2; goto hmx_done; }
            const float *fw = (const float *)(wts_blob + L->w_off);
            const float *fb = (const float *)0;
            if (L->has_bias) {
                if ((erhai_u64_t)L->b_off + (erhai_u64_t)L->Cout * 4ull > wts_bytes) { rc_ret = -2; goto hmx_done; }
                fb = (const float *)(wts_blob + L->b_off);
            }
            for (erhai_u32_t o = 0u; o < L->Cout; ++o) {
                float acc = fb ? fb[o] : 0.0f;
                const float *wrow = fw + o * L->Cin;
                for (erhai_u32_t i = 0u; i < L->Cin; ++i) acc += wrow[i] * cur_vec[i];
                if (L->fused_relu && acc < 0.0f) acc = 0.0f;
                nxt_vec[o] = acc;
            }
            float *tmp = cur_vec; cur_vec = nxt_vec; nxt_vec = tmp;
            vec_len = L->Cout;
        } else if (L->op == ERHAI_ML_CNN_OP_SOFTMAX_F32) {
            if (vec_len == 0u || vec_len > 1024u) { rc_ret = -2; goto hmx_done; }
            float maxv = cur_vec[0];
            for (erhai_u32_t i = 1u; i < vec_len; ++i) {
                if (cur_vec[i] > maxv) maxv = cur_vec[i];
            }
            float sum = 0.0f;
            for (erhai_u32_t i = 0u; i < vec_len; ++i) {
                nxt_vec[i] = skel_expf(cur_vec[i] - maxv);
                sum += nxt_vec[i];
            }
            float inv = (sum > 0.0f) ? (1.0f / sum) : 0.0f;
            for (erhai_u32_t i = 0u; i < vec_len; ++i) nxt_vec[i] *= inv;
            float *tmp = cur_vec; cur_vec = nxt_vec; nxt_vec = tmp;
        } else {
            rc_ret = -3;
            goto hmx_done;
        }
    }

    {
        erhai_u32_t n_out = (vec_len < plan->out_elems) ? vec_len : plan->out_elems;
        for (erhai_u32_t i = 0u; i < n_out; ++i) {
            out_f16[i] = skel_f32_to_fp16(cur_vec[i]);
        }
    }
    st->used_hvx = 1u;
    st->used_hmx = 1u;
    st->hmx_tiles = total_hmx_tiles;
#ifdef __hexagon__
    st->threads_used = g_ml_ctx.pool_threads ? g_ml_ctx.pool_threads : 1u;
#else
    st->threads_used = 1u;
#endif
    st->dsp_cycles = skel_read_cycles() - c0;
    st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
    if (do_prof) {
        prof[11] = st->dsp_hw_ticks;
        skel_copy(scratch, prof, (erhai_u32_t)sizeof(prof));
    }

hmx_done:
    ml_pool_leave_busy(&g_ml_ctx);
    skel_hvx_unlock(main_hvx);
    ml_hmx_unlock(&g_ml_ctx);
    return rc_ret;
}

static int handle_cnn_f16_exec(const erhai_ml_cnn_plan_t *plan,
                               const erhai_u16_t *in_f16, erhai_u32_t in_bytes,
                               const erhai_u8_t *wts_blob, erhai_u32_t wts_bytes,
                               erhai_u16_t *scratch, erhai_u32_t scratch_bytes,
                               erhai_u16_t *out_f16, erhai_u32_t out_bytes,
                               erhai_ml_stats_t *st)
{
    if (!plan || !in_f16 || !wts_blob || !scratch || !out_f16 || !st) return -2;
    if (plan->num_layers == 0u || plan->num_layers > ERHAI_ML_CNN_MAX_LAYERS) return -2;
    if (plan->H == 0u || plan->W == 0u || plan->W_pad < plan->W + 2u || (plan->W_pad & 63u) != 0u) return -2;
    if (plan->max_C == 0u || plan->out_elems == 0u) return -2;

    const erhai_u32_t H = plan->H;
    const erhai_u32_t W = plan->W;
    const erhai_u32_t W_pad = plan->W_pad;
    const erhai_u32_t ch_elems = (H + 2u) * W_pad;
    const erhai_u64_t half_scratch_elems = (erhai_u64_t)plan->max_C * ch_elems;
    if ((erhai_u64_t)plan->out_elems * 2ull > out_bytes) return -2;

    skel_zero(st, (erhai_u32_t)sizeof(*st));
    erhai_u64_t c0 = skel_read_cycles();
    erhai_u64_t t0 = skel_read_hw_ticks();

    int hmx_rc = cnn_try_exec_hmx(plan, in_f16, in_bytes, wts_blob, wts_bytes,
                                  scratch, scratch_bytes, out_f16, st, c0, t0);
    if (hmx_rc <= 0) return hmx_rc;

    if (half_scratch_elems * 4ull > scratch_bytes) return -2;

    erhai_u16_t *buf[2];
    buf[0] = scratch;
    buf[1] = scratch + half_scratch_elems;

    /* Prefer 8 MiB VTCM ping-pong (4 MiB per half) when all intermediate maps fit */
    int rc_ret = 0;
    void *vtcm_ptr = (void *)0;
#ifdef __hexagon__
    erhai_u32_t max_nonfused_c = plan->layers[0].Cin;
    for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
        const erhai_ml_cnn_layer_t *L = &plan->layers[li];
        if (L->op == ERHAI_ML_CNN_OP_CONV3X3_F16) {
            int will_fuse = (li + 1u < plan->num_layers &&
                             plan->layers[li + 1u].op == ERHAI_ML_CNN_OP_GAP_F16 &&
                             ((W + 63u) >> 6) <= 8u);
            if (L->Cin > max_nonfused_c) max_nonfused_c = L->Cin;
            if (!will_fuse && L->Cout > max_nonfused_c) max_nonfused_c = L->Cout;
        }
    }
    const erhai_u64_t vtcm_half_bytes = (erhai_u64_t)max_nonfused_c * ch_elems * 2ull;
    if (vtcm_half_bytes <= 4ull * 1024ull * 1024ull && HAP_request_VTCM && HAP_release_VTCM) {
        vtcm_ptr = HAP_request_VTCM(8u * 1024u * 1024u, 0u);
        if (vtcm_ptr) {
            buf[0] = (erhai_u16_t *)vtcm_ptr;
            buf[1] = (erhai_u16_t *)((erhai_u8_t *)vtcm_ptr + 4u * 1024u * 1024u);
        }
    }
#endif

    erhai_u32_t cur = 0u;

    /* Copy initial planar CHW FP16 input into padded buf[0] */
    erhai_u32_t cin0 = plan->layers[0].Cin;
    if ((erhai_u64_t)cin0 * H * W * 2ull > in_bytes) {
#ifdef __hexagon__
        if (vtcm_ptr) (void)HAP_release_VTCM(vtcm_ptr);
#endif
        return -2;
    }
    for (erhai_u32_t c = 0u; c < cin0; ++c) {
        erhai_u16_t *dst_c = buf[0] + c * ch_elems;
        const erhai_u16_t *src_c = in_f16 + c * H * W;
        skel_zero(dst_c, W_pad * 2u);
        skel_zero(dst_c + (H + 1u) * W_pad, W_pad * 2u);
        for (erhai_u32_t y = 0u; y < H; ++y) {
            erhai_u16_t *row = dst_c + (y + 1u) * W_pad;
            row[0] = 0u;
            skel_copy(row + 1u, src_c + y * W, W * 2u);
            for (erhai_u32_t x = W + 1u; x < W_pad; ++x) row[x] = 0u;
        }
    }

    static float g_ml_fb_vec_a[1024];
    static float g_ml_fb_vec_b[1024];
    float *cur_vec = g_ml_fb_vec_a;
    float *nxt_vec = g_ml_fb_vec_b;
    erhai_u32_t vec_len = 0u;

    for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
        const erhai_ml_cnn_layer_t *L = &plan->layers[li];
        if (L->op == ERHAI_ML_CNN_OP_CONV3X3_F16) {
            if (L->Cout > plan->max_C || L->Cin > plan->max_C) {
#ifdef __hexagon__
                if (vtcm_ptr) (void)HAP_release_VTCM(vtcm_ptr);
#endif
                return -2;
            }
            erhai_u64_t w_need = (erhai_u64_t)L->Cout * L->Cin * 9ull * 2ull;
            if ((erhai_u64_t)L->w_off + w_need > wts_bytes) {
#ifdef __hexagon__
                if (vtcm_ptr) (void)HAP_release_VTCM(vtcm_ptr);
#endif
                return -2;
            }
            int fuse_gap = (li + 1u < plan->num_layers &&
                            plan->layers[li + 1u].op == ERHAI_ML_CNN_OP_GAP_F16 &&
                            L->Cout <= 1024u && ((W + 63u) >> 6) <= 8u);
            cnn_conv_ctx_t ctx;
            ctx.H = H;
            ctx.W = W;
            ctx.W_pad = W_pad;
            ctx.Cin = L->Cin;
            ctx.Cout = L->Cout;
            ctx.fused_relu = L->fused_relu;
            ctx.fused_gap = fuse_gap ? 1u : 0u;
            const void *b_ptr = (const void *)0;
            if (L->has_bias) {
                if ((erhai_u64_t)L->b_off + (erhai_u64_t)L->Cout * 2ull > wts_bytes) {
#ifdef __hexagon__
                    if (vtcm_ptr) (void)HAP_release_VTCM(vtcm_ptr);
#endif
                    return -2;
                }
                b_ptr = wts_blob + L->b_off;
            }
            erhai_u32_t used_hvx = 0u, thr_used = 0u;
            run_slices(plan->num_threads, L->Cout, plan->flags, &ctx,
                       buf[cur], wts_blob + L->w_off, b_ptr,
                       fuse_gap ? (void *)cur_vec : (void *)buf[1u - cur],
                       cnn_conv3x3_f16_worker, &used_hvx, &thr_used);
            if (used_hvx) st->used_hvx = 1u;
            if (thr_used > st->threads_used) st->threads_used = thr_used;
            if (fuse_gap) {
                vec_len = L->Cout;
                li++; /* Skip fused GAP layer */
            } else {
                cur = 1u - cur;
            }
        } else if (L->op == ERHAI_ML_CNN_OP_GAP_F16) {
            if (L->Cin > 1024u) {
#ifdef __hexagon__
                if (vtcm_ptr) (void)HAP_release_VTCM(vtcm_ptr);
#endif
                return -2;
            }
            cnn_conv_ctx_t ctx;
            ctx.H = H;
            ctx.W = W;
            ctx.W_pad = W_pad;
            ctx.Cin = L->Cin;
            ctx.Cout = L->Cin;
            ctx.fused_relu = 0u;
            ctx.fused_gap = 0u;
            erhai_u32_t used_hvx = 0u, thr_used = 0u;
            run_slices(plan->num_threads, L->Cin, plan->flags, &ctx,
                       buf[cur], (const void *)0, (const void *)0, cur_vec,
                       cnn_gap_f16_worker, &used_hvx, &thr_used);
            vec_len = L->Cin;
        } else if (L->op == ERHAI_ML_CNN_OP_FC_F32) {
            if (L->Cin > 1024u || L->Cout > 1024u) { rc_ret = -2; goto done; }
            erhai_u64_t w_need = (erhai_u64_t)L->Cout * L->Cin * 4ull;
            if ((erhai_u64_t)L->w_off + w_need > wts_bytes) { rc_ret = -2; goto done; }
            const float *fw = (const float *)(wts_blob + L->w_off);
            const float *fb = (const float *)0;
            if (L->has_bias) {
                if ((erhai_u64_t)L->b_off + (erhai_u64_t)L->Cout * 4ull > wts_bytes) { rc_ret = -2; goto done; }
                fb = (const float *)(wts_blob + L->b_off);
            }
            for (erhai_u32_t o = 0u; o < L->Cout; ++o) {
                float acc = fb ? fb[o] : 0.0f;
                const float *wrow = fw + o * L->Cin;
                for (erhai_u32_t i = 0u; i < L->Cin; ++i) acc += wrow[i] * cur_vec[i];
                if (L->fused_relu && acc < 0.0f) acc = 0.0f;
                nxt_vec[o] = acc;
            }
            float *tmp = cur_vec; cur_vec = nxt_vec; nxt_vec = tmp;
            vec_len = L->Cout;
        } else if (L->op == ERHAI_ML_CNN_OP_SOFTMAX_F32) {
            if (vec_len == 0u || vec_len > 1024u) { rc_ret = -2; goto done; }
            float maxv = cur_vec[0];
            for (erhai_u32_t i = 1u; i < vec_len; ++i) {
                if (cur_vec[i] > maxv) maxv = cur_vec[i];
            }
            float sum = 0.0f;
            for (erhai_u32_t i = 0u; i < vec_len; ++i) {
                nxt_vec[i] = skel_expf(cur_vec[i] - maxv);
                sum += nxt_vec[i];
            }
            float inv = (sum > 0.0f) ? (1.0f / sum) : 0.0f;
            for (erhai_u32_t i = 0u; i < vec_len; ++i) nxt_vec[i] *= inv;
            float *tmp = cur_vec; cur_vec = nxt_vec; nxt_vec = tmp;
        } else {
            rc_ret = -3;
            goto done;
        }
    }

    erhai_u32_t n_out = (vec_len < plan->out_elems) ? vec_len : plan->out_elems;
    for (erhai_u32_t i = 0u; i < n_out; ++i) {
        out_f16[i] = skel_f32_to_fp16(cur_vec[i]);
    }
    st->dsp_cycles = skel_read_cycles() - c0;
    st->dsp_hw_ticks = skel_read_hw_ticks() - t0;

done:
#ifdef __hexagon__
    if (vtcm_ptr) (void)HAP_release_VTCM(vtcm_ptr);
#else
    (void)vtcm_ptr;
#endif
    return rc_ret;
}

/* ============================================================================
 * Capability Probe (HVX lock, QuRT multi-threading, VTCM, upcycle/sysclock)
 * ============================================================================ */

#ifdef __hexagon__
static void *probe_thread_entry(void *arg)
{
    volatile erhai_u32_t *flag = (volatile erhai_u32_t *)arg;
    int hvx = skel_hvx_lock(0u);
    if (flag) *flag = hvx ? 2u : 1u;
    skel_hvx_unlock(hvx);
    return (void *)0;
}
#endif

/* ============================================================================
 * Batched FP16 MLP Execution (Linear + optional Bias + optional ReLU)
 * Uses Hexagon v79 HMX 32x32 FP16 in VTCM with zero inter-layer repack,
 * plus 6-thread FP32-accumulated fallback for arbitrary shapes.
 * ============================================================================ */

typedef struct {
    const erhai_u16_t *x;
    const erhai_u16_t *w;
    const erhai_u16_t *b;
    erhai_u16_t       *y;
    erhai_u32_t        M;
    erhai_u32_t        K;
    erhai_u32_t        N;
    erhai_u32_t        fused_relu;
} mlp_f16_fallback_job_t;

static void mlp_f16_fallback_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const mlp_f16_fallback_job_t *j = (const mlp_f16_fallback_job_t *)varg;
    erhai_u32_t m0 = (j->M * tid) / nth;
    erhai_u32_t m1 = (j->M * (tid + 1u)) / nth;
    for (erhai_u32_t m = m0; m < m1; ++m) {
        const erhai_u16_t *xr = j->x + (erhai_uptr_t)m * j->K;
        erhai_u16_t *yr = j->y + (erhai_uptr_t)m * j->N;
        for (erhai_u32_t n = 0u; n < j->N; ++n) {
            const erhai_u16_t *wr = j->w + (erhai_uptr_t)n * j->K;
            float acc = j->b ? skel_fp16_to_f32(j->b[n]) : 0.0f;
            for (erhai_u32_t k = 0u; k < j->K; ++k) {
                acc += skel_fp16_to_f32(xr[k]) * skel_fp16_to_f32(wr[k]);
            }
            if (j->fused_relu && acc < 0.0f) acc = 0.0f;
            yr[n] = skel_f32_to_fp16(acc);
        }
    }
}

static void mlp_pack_croton_f16(erhai_u8_t *act_a, const erhai_u16_t *in_f16,
                                erhai_u32_t M, erhai_u32_t K0,
                                erhai_u32_t mt_cnt, erhai_u32_t kt0)
{
#ifdef __hexagon__
    if ((M & 31u) == 0u && (K0 & 63u) == 0u) {
        for (erhai_u32_t mt = 0u; mt < mt_cnt; ++mt) {
            const erhai_u16_t *mt_base = in_f16 + (erhai_uptr_t)(mt * 32u) * K0;
            for (erhai_u32_t p = 0u; p < 16u; ++p) {
                const erhai_u16_t *r0 = mt_base + (erhai_uptr_t)(2u * p) * K0;
                const erhai_u16_t *r1 = r0 + K0;
                for (erhai_u32_t kt = 0u; kt < kt0; kt += 2u) {
                    erhai_hvx_v v0 = *(const erhai_hvx_vu *)(r0 + kt * 32u);
                    erhai_hvx_v v1 = *(const erhai_hvx_vu *)(r1 + kt * 32u);
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(v1, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(v1, v0, -2);
                    erhai_hvx_v *dst0 = (erhai_hvx_v *)(act_a + (erhai_uptr_t)(mt * kt0 + kt) * 2048u + p * 128u);
                    erhai_hvx_v *dst1 = (erhai_hvx_v *)(act_a + (erhai_uptr_t)(mt * kt0 + kt + 1u) * 2048u + p * 128u);
                    *dst0 = __builtin_HEXAGON_V6_lo_128B(pr);
                    *dst1 = __builtin_HEXAGON_V6_hi_128B(pr);
                }
            }
        }
        return;
    }
#endif
    if ((M & 31u) == 0u && (K0 & 31u) == 0u) {
        for (erhai_u32_t mt = 0u; mt < mt_cnt; ++mt) {
            const erhai_u16_t *mt_base = in_f16 + (erhai_uptr_t)(mt * 32u) * K0;
            for (erhai_u32_t kt = 0u; kt < kt0; ++kt) {
                erhai_u32_t *tile32 = (erhai_u32_t *)(act_a + (erhai_uptr_t)(mt * kt0 + kt) * 2048u);
                const erhai_u16_t *col_base = mt_base + (erhai_uptr_t)(kt * 32u);
                for (erhai_u32_t p = 0u; p < 16u; ++p) {
                    const erhai_u16_t *r0 = col_base + (erhai_uptr_t)(2u * p) * K0;
                    const erhai_u16_t *r1 = r0 + K0;
                    erhai_u32_t *dst = tile32 + p * 32u;
                    for (erhai_u32_t c = 0u; c < 32u; c += 4u) {
                        dst[c + 0u] = (erhai_u32_t)r0[c + 0u] | ((erhai_u32_t)r1[c + 0u] << 16);
                        dst[c + 1u] = (erhai_u32_t)r0[c + 1u] | ((erhai_u32_t)r1[c + 1u] << 16);
                        dst[c + 2u] = (erhai_u32_t)r0[c + 2u] | ((erhai_u32_t)r1[c + 2u] << 16);
                        dst[c + 3u] = (erhai_u32_t)r0[c + 3u] | ((erhai_u32_t)r1[c + 3u] << 16);
                    }
                }
            }
        }
        return;
    }
    for (erhai_u32_t mt = 0u; mt < mt_cnt; ++mt) {
        for (erhai_u32_t kt = 0u; kt < kt0; ++kt) {
            erhai_u16_t *tile = (erhai_u16_t *)(act_a + (erhai_uptr_t)(mt * kt0 + kt) * 2048u);
            skel_zero(tile, 2048u);
            for (erhai_u32_t r = 0u; r < 32u; ++r) {
                erhai_u32_t mi = mt * 32u + r;
                if (mi >= M) break;
                const erhai_u16_t *row = in_f16 + (erhai_uptr_t)mi * K0;
                for (erhai_u32_t c = 0u; c < 32u; ++c) {
                    erhai_u32_t ki = kt * 32u + c;
                    if (ki >= K0) break;
                    tile[erhai_ml_croton_idx_hf(r, c)] = row[ki];
                }
            }
        }
    }
}

static void mlp_unpack_croton_f16(erhai_u16_t *out_f16, const erhai_u8_t *src_act,
                                  erhai_u32_t M, erhai_u32_t Nlast,
                                  erhai_u32_t mt_cnt, erhai_u32_t nt_last)
{
#ifdef __hexagon__
    if ((M & 31u) == 0u && (Nlast & 63u) == 0u) {
        for (erhai_u32_t mt = 0u; mt < mt_cnt; ++mt) {
            erhai_u16_t *mt_base = out_f16 + (erhai_uptr_t)(mt * 32u) * Nlast;
            for (erhai_u32_t p = 0u; p < 16u; ++p) {
                erhai_u16_t *r0 = mt_base + (erhai_uptr_t)(2u * p) * Nlast;
                erhai_u16_t *r1 = r0 + Nlast;
                for (erhai_u32_t nt = 0u; nt < nt_last; nt += 2u) {
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(src_act + (erhai_uptr_t)(mt * nt_last + nt) * 2048u + p * 128u);
                    erhai_hvx_v v1 = *(const erhai_hvx_v *)(src_act + (erhai_uptr_t)(mt * nt_last + nt + 1u) * 2048u + p * 128u);
                    __typeof__(__builtin_HEXAGON_V6_vdealvdd_128B(v1, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vdealvdd_128B(v1, v0, -2);
                    *(erhai_hvx_vu *)(r0 + nt * 32u) = __builtin_HEXAGON_V6_lo_128B(pr);
                    *(erhai_hvx_vu *)(r1 + nt * 32u) = __builtin_HEXAGON_V6_hi_128B(pr);
                }
            }
        }
        return;
    }
#endif
    if ((M & 31u) == 0u && (Nlast & 31u) == 0u) {
        for (erhai_u32_t mt = 0u; mt < mt_cnt; ++mt) {
            erhai_u16_t *mt_base = out_f16 + (erhai_uptr_t)(mt * 32u) * Nlast;
            for (erhai_u32_t nt = 0u; nt < nt_last; ++nt) {
                const erhai_u32_t *tile32 = (const erhai_u32_t *)(src_act + (erhai_uptr_t)(mt * nt_last + nt) * 2048u);
                erhai_u16_t *col_base = mt_base + (erhai_uptr_t)(nt * 32u);
                for (erhai_u32_t p = 0u; p < 16u; ++p) {
                    erhai_u16_t *r0 = col_base + (erhai_uptr_t)(2u * p) * Nlast;
                    erhai_u16_t *r1 = r0 + Nlast;
                    const erhai_u32_t *src = tile32 + p * 32u;
                    for (erhai_u32_t c = 0u; c < 32u; c += 4u) {
                        erhai_u32_t v0 = src[c + 0u];
                        erhai_u32_t v1 = src[c + 1u];
                        erhai_u32_t v2 = src[c + 2u];
                        erhai_u32_t v3 = src[c + 3u];
                        r0[c + 0u] = (erhai_u16_t)(v0 & 0xFFFFu); r1[c + 0u] = (erhai_u16_t)(v0 >> 16);
                        r0[c + 1u] = (erhai_u16_t)(v1 & 0xFFFFu); r1[c + 1u] = (erhai_u16_t)(v1 >> 16);
                        r0[c + 2u] = (erhai_u16_t)(v2 & 0xFFFFu); r1[c + 2u] = (erhai_u16_t)(v2 >> 16);
                        r0[c + 3u] = (erhai_u16_t)(v3 & 0xFFFFu); r1[c + 3u] = (erhai_u16_t)(v3 >> 16);
                    }
                }
            }
        }
        return;
    }
    for (erhai_u32_t mt = 0u; mt < mt_cnt; ++mt) {
        for (erhai_u32_t nt = 0u; nt < nt_last; ++nt) {
            const erhai_u16_t *tile = (const erhai_u16_t *)(src_act + (erhai_uptr_t)(mt * nt_last + nt) * 2048u);
            for (erhai_u32_t r = 0u; r < 32u; ++r) {
                erhai_u32_t mi = mt * 32u + r;
                if (mi >= M) break;
                erhai_u16_t *row = out_f16 + (erhai_uptr_t)mi * Nlast;
                for (erhai_u32_t c = 0u; c < 32u; ++c) {
                    erhai_u32_t ni = nt * 32u + c;
                    if (ni >= Nlast) break;
                    row[ni] = tile[erhai_ml_croton_idx_hf(r, c)];
                }
            }
        }
    }
}

static int handle_mlp_f16_hmx(const erhai_ml_mlp_plan_t *plan,
                              const erhai_u16_t *in_f16,
                              const erhai_u8_t *wts_blob, erhai_u32_t wts_bytes,
                              erhai_u16_t *out_f16,
                              erhai_u32_t *out_tiles)
{
    ml_ctx_ensure_open(&g_ml_ctx);
    if (!g_ml_ctx.hmx_ready || !g_ml_ctx.vtcm_ptr) {
        return wts_blob ? 1 : ERHAI_ML_ERR_CACHE_MISS;
    }
    const erhai_u32_t M = plan->M;
    const erhai_u32_t mt_cnt = (M + 31u) >> 5;
    erhai_u32_t max_kt = 0u;
    erhai_u32_t max_w_bytes = 0u;
    erhai_u32_t total_cache_bytes = 0u;
    erhai_u32_t w_offs[ERHAI_ML_MLP_MAX_LAYERS];
    erhai_u32_t b_offs[ERHAI_ML_MLP_MAX_LAYERS];

    for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
        const erhai_ml_mlp_layer_t *L = &plan->layers[li];
        if (L->w_hmx_off == 0u) return wts_blob ? 1 : ERHAI_ML_ERR_CACHE_MISS;
        erhai_u32_t kt = (L->K + 31u) >> 5;
        erhai_u32_t nt = (L->N + 31u) >> 5;
        if (kt == 0u || kt > 64u || nt == 0u) return wts_blob ? 1 : ERHAI_ML_ERR_CACHE_MISS;
        if (kt > max_kt) max_kt = kt;
        if (nt > max_kt) max_kt = nt;
        erhai_u32_t wb = erhai_ml_linear_hmx_weight_bytes(L->K, L->N);
        if (wts_blob && (erhai_u64_t)L->w_hmx_off + wb > wts_bytes) return -2;
        if (wb > max_w_bytes) max_w_bytes = wb;
        w_offs[li] = total_cache_bytes;
        total_cache_bytes += (wb + 2047u) & ~2047u;
        b_offs[li] = total_cache_bytes;
        total_cache_bytes += ((nt * 256u) + 2047u) & ~2047u;
    }

    const erhai_uptr_t vtcm_base = ml_align2048((erhai_uptr_t)g_ml_ctx.vtcm_ptr);
    const erhai_uptr_t vtcm_end  = (erhai_uptr_t)g_ml_ctx.vtcm_ptr + g_ml_ctx.vtcm_bytes;
    if (vtcm_base >= vtcm_end) return wts_blob ? 1 : ERHAI_ML_ERR_CACHE_MISS;
    const erhai_u32_t vtcm_avail = (erhai_u32_t)(vtcm_end - vtcm_base);

    const erhai_u32_t act_bytes = (mt_cnt * max_kt * 2048u + 2047u) & ~2047u;
    const erhai_u32_t cache_tag = plan->reserved;
    const int can_cache_all = (cache_tag != 0u) && (2u * act_bytes + total_cache_bytes <= vtcm_avail);
    const int cache_hit = can_cache_all &&
                          g_ml_ctx.mlp_cache_valid &&
                          (g_ml_ctx.mlp_cache_tag == cache_tag) &&
                          (g_ml_ctx.mlp_cache_num_layers == plan->num_layers) &&
                          (g_ml_ctx.mlp_cache_act_bytes == act_bytes);

    if (!wts_blob && !cache_hit) {
        return ERHAI_ML_ERR_CACHE_MISS;
    }
    if (!can_cache_all) {
        const erhai_u32_t need_vtcm = 2u * act_bytes + ((max_w_bytes + 2047u) & ~2047u) + 4096u;
        if (need_vtcm > vtcm_avail) return 1;
    }

    if (ml_hmx_lock(&g_ml_ctx) != 0) return wts_blob ? 1 : ERHAI_ML_ERR_CACHE_MISS;

    erhai_u8_t *vtcm = (erhai_u8_t *)vtcm_base;
    erhai_u8_t *act_a = vtcm;
    erhai_u8_t *act_b = act_a + act_bytes;
    erhai_u8_t *w_region = act_b + act_bytes;

    if (can_cache_all && !cache_hit) {
        g_ml_ctx.mlp_cache_valid = 0u;
        for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
            const erhai_ml_mlp_layer_t *L = &plan->layers[li];
            const erhai_u32_t nt_cnt = (L->N + 31u) >> 5;
            const erhai_u32_t wb = erhai_ml_linear_hmx_weight_bytes(L->K, L->N);
            const erhai_u16_t *layer_bias = (const erhai_u16_t *)0;
            if (L->has_bias) {
                if ((erhai_u64_t)L->b_off + (erhai_u64_t)L->N * 2ull > wts_bytes) {
                    ml_hmx_unlock(&g_ml_ctx);
                    return -2;
                }
                layer_bias = (const erhai_u16_t *)(wts_blob + L->b_off);
            }
            skel_copy(w_region + w_offs[li], wts_blob + L->w_hmx_off, wb);
            erhai_u32_t *b_base = (erhai_u32_t *)(w_region + b_offs[li]);
            for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
                ml_hmx_build_bias256(b_base + nt * 64u, layer_bias, L->N, nt);
            }
            g_ml_ctx.mlp_cache_w_off[li] = w_offs[li];
            g_ml_ctx.mlp_cache_b_off[li] = b_offs[li];
        }
        g_ml_ctx.mlp_cache_tag = cache_tag;
        g_ml_ctx.mlp_cache_num_layers = plan->num_layers;
        g_ml_ctx.mlp_cache_act_bytes = act_bytes;
        g_ml_ctx.mlp_cache_valid = 1u;
    } else if (!can_cache_all) {
        g_ml_ctx.mlp_cache_valid = 0u;
    }

    /* Pack input X[M, K0] into Croton tiles [mt][kt] */
    const erhai_u32_t K0 = plan->layers[0].K;
    const erhai_u32_t kt0 = (K0 + 31u) >> 5;
    mlp_pack_croton_f16(act_a, in_f16, M, K0, mt_cnt, kt0);

    erhai_u8_t *src_act = act_a;
    erhai_u8_t *dst_act = act_b;
    erhai_u32_t total_tiles = 0u;
    const void *a_ptrs[64];

    if (can_cache_all) {
        for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
            const erhai_ml_mlp_layer_t *L = &plan->layers[li];
            const erhai_u32_t kt_cnt = (L->K + 31u) >> 5;
            const erhai_u32_t nt_cnt = (L->N + 31u) >> 5;
            const erhai_u32_t cvt_ctrl = L->fused_relu ? 0u : ERHAI_HMX_CVT_LINEAR_CLEAR;
            const erhai_u8_t *w_vtcm = w_region + g_ml_ctx.mlp_cache_w_off[li];
            const erhai_u32_t *b_base = (const erhai_u32_t *)(w_region + g_ml_ctx.mlp_cache_b_off[li]);
            for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
                ml_hmx_apply_bias256(b_base + nt * 64u);
                const erhai_u8_t *wt = w_vtcm + (erhai_uptr_t)(nt * kt_cnt) * 2048u;
                for (erhai_u32_t mt = 0u; mt < mt_cnt; ++mt) {
                    for (erhai_u32_t kt = 0u; kt < kt_cnt; ++kt) {
                        a_ptrs[kt] = src_act + (erhai_uptr_t)(mt * kt_cnt + kt) * 2048u;
                    }
                    erhai_u8_t *ct = dst_act + (erhai_uptr_t)(mt * nt_cnt + nt) * 2048u;
                    ml_hmx_conv_ptrs_hf(a_ptrs, wt, ct, kt_cnt, cvt_ctrl);
                }
            }
            total_tiles += mt_cnt * nt_cnt * kt_cnt;
            erhai_u8_t *tmp = src_act;
            src_act = dst_act;
            dst_act = tmp;
        }
    } else {
        erhai_u8_t *w_vtcm = w_region;
        erhai_u32_t *bias256 = (erhai_u32_t *)(w_vtcm + ((max_w_bytes + 2047u) & ~2047u));
        for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
            const erhai_ml_mlp_layer_t *L = &plan->layers[li];
            const erhai_u32_t kt_cnt = (L->K + 31u) >> 5;
            const erhai_u32_t nt_cnt = (L->N + 31u) >> 5;
            const erhai_u32_t cvt_ctrl = L->fused_relu ? 0u : ERHAI_HMX_CVT_LINEAR_CLEAR;
            const erhai_u32_t wb = erhai_ml_linear_hmx_weight_bytes(L->K, L->N);
            skel_copy(w_vtcm, wts_blob + L->w_hmx_off, wb);

            const erhai_u16_t *layer_bias = (const erhai_u16_t *)0;
            if (L->has_bias) {
                if ((erhai_u64_t)L->b_off + (erhai_u64_t)L->N * 2ull > wts_bytes) {
                    ml_hmx_unlock(&g_ml_ctx);
                    return -2;
                }
                layer_bias = (const erhai_u16_t *)(wts_blob + L->b_off);
            }

            for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
                ml_hmx_build_bias256(bias256, layer_bias, L->N, nt);
                ml_hmx_apply_bias256(bias256);
                const erhai_u8_t *wt = w_vtcm + (erhai_uptr_t)(nt * kt_cnt) * 2048u;
                for (erhai_u32_t mt = 0u; mt < mt_cnt; ++mt) {
                    for (erhai_u32_t kt = 0u; kt < kt_cnt; ++kt) {
                        a_ptrs[kt] = src_act + (erhai_uptr_t)(mt * kt_cnt + kt) * 2048u;
                    }
                    erhai_u8_t *ct = dst_act + (erhai_uptr_t)(mt * nt_cnt + nt) * 2048u;
                    ml_hmx_conv_ptrs_hf(a_ptrs, wt, ct, kt_cnt, cvt_ctrl);
                }
            }
            total_tiles += mt_cnt * nt_cnt * kt_cnt;
            erhai_u8_t *tmp = src_act;
            src_act = dst_act;
            dst_act = tmp;
        }
    }

    /* Unpack final Croton tiles [mt][nt] to row-major out_f16[M, N_last] */
    const erhai_u32_t Nlast = plan->layers[plan->num_layers - 1u].N;
    const erhai_u32_t nt_last = (Nlast + 31u) >> 5;
    mlp_unpack_croton_f16(out_f16, src_act, M, Nlast, mt_cnt, nt_last);

    ml_hmx_unlock(&g_ml_ctx);
    *out_tiles = total_tiles;
    return 0;
}

static int handle_mlp_f16_cached_exec(const erhai_ml_mlp_plan_t *plan,
                                      const erhai_u16_t *in_f16, erhai_u32_t in_bytes,
                                      erhai_u16_t *out_f16, erhai_u32_t out_bytes,
                                      erhai_ml_stats_t *st)
{
    if (!plan || plan->num_layers == 0u || plan->num_layers > ERHAI_ML_MLP_MAX_LAYERS || plan->M == 0u) {
        return -2;
    }
    const erhai_u32_t M = plan->M;
    const erhai_u32_t K0 = plan->layers[0].K;
    const erhai_u32_t Nlast = plan->layers[plan->num_layers - 1u].N;
    if (K0 == 0u || Nlast == 0u) return -2;
    if ((erhai_u64_t)M * K0 * 2ull > in_bytes || (erhai_u64_t)M * Nlast * 2ull > out_bytes) {
        return -2;
    }
    if ((plan->flags & ERHAI_ML_FLAG_DISABLE_HMX) != 0u || plan->reserved == 0u) {
        return ERHAI_ML_ERR_CACHE_MISS;
    }
    skel_zero(st, (erhai_u32_t)sizeof(*st));
    erhai_u64_t c0 = skel_read_cycles();
    erhai_u64_t t0 = skel_read_hw_ticks();
    erhai_u32_t hmx_tiles = 0u;
    int hrc = handle_mlp_f16_hmx(plan, in_f16, (const erhai_u8_t *)0, 0u, out_f16, &hmx_tiles);
    if (hrc != 0) return hrc;
    st->used_hmx = 1u;
    st->hmx_tiles = hmx_tiles;
    st->threads_used = 1u;
    st->dsp_cycles = skel_read_cycles() - c0;
    st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
    return 0;
}

static int handle_mlp_f16_exec(const erhai_ml_mlp_plan_t *plan,
                               const erhai_u16_t *in_f16, erhai_u32_t in_bytes,
                               const erhai_u8_t *wts_blob, erhai_u32_t wts_bytes,
                               erhai_u16_t *scratch, erhai_u32_t scratch_bytes,
                               erhai_u16_t *out_f16, erhai_u32_t out_bytes,
                               erhai_ml_stats_t *st)
{
    if (!plan || plan->num_layers == 0u || plan->num_layers > ERHAI_ML_MLP_MAX_LAYERS || plan->M == 0u) {
        return -2;
    }
    const erhai_u32_t M = plan->M;
    const erhai_u32_t K0 = plan->layers[0].K;
    const erhai_u32_t Nlast = plan->layers[plan->num_layers - 1u].N;
    if (K0 == 0u || Nlast == 0u) return -2;
    if ((erhai_u64_t)M * K0 * 2ull > in_bytes || (erhai_u64_t)M * Nlast * 2ull > out_bytes) {
        return -2;
    }
    for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
        const erhai_ml_mlp_layer_t *L = &plan->layers[li];
        if (L->K == 0u || L->N == 0u) return -2;
        if (li > 0u && L->K != plan->layers[li - 1u].N) return -2;
        if ((erhai_u64_t)L->w_off + (erhai_u64_t)L->N * L->K * 2ull > wts_bytes) return -2;
        if (L->has_bias && (erhai_u64_t)L->b_off + (erhai_u64_t)L->N * 2ull > wts_bytes) return -2;
    }

    skel_zero(st, (erhai_u32_t)sizeof(*st));
    erhai_u64_t c0 = skel_read_cycles();
    erhai_u64_t t0 = skel_read_hw_ticks();

    if ((plan->flags & ERHAI_ML_FLAG_DISABLE_HMX) == 0u) {
        erhai_u32_t hmx_tiles = 0u;
        int hrc = handle_mlp_f16_hmx(plan, in_f16, wts_blob, wts_bytes, out_f16, &hmx_tiles);
        if (hrc == 0) {
            st->used_hmx = 1u;
            st->hmx_tiles = hmx_tiles;
            st->threads_used = 1u;
            st->dsp_cycles = skel_read_cycles() - c0;
            st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
            return 0;
        }
        if (hrc < 0) return hrc;
    }

    /* Multi-threaded FP32-accumulated fallback */
    ml_ctx_ensure_open(&g_ml_ctx);
    const erhai_u32_t plane_elems = M * plan->max_dim;
    if (plan->num_layers > 1u && (!scratch || (erhai_u64_t)plane_elems * 4ull > scratch_bytes)) {
        return -2;
    }
    erhai_u32_t req_nth = plan->num_threads ? plan->num_threads : ERHAI_ML_MAX_THREADS;
    if (req_nth > ERHAI_ML_MAX_THREADS) req_nth = ERHAI_ML_MAX_THREADS;
    if (req_nth > M) req_nth = M;
    if (req_nth < 1u) req_nth = 1u;

    const erhai_u16_t *cur_in = in_f16;
    erhai_u16_t *buf_a = scratch;
    erhai_u16_t *buf_b = scratch + plane_elems;
    for (erhai_u32_t li = 0u; li < plan->num_layers; ++li) {
        const erhai_ml_mlp_layer_t *L = &plan->layers[li];
        erhai_u16_t *cur_out = (li + 1u == plan->num_layers)
            ? out_f16
            : ((li & 1u) == 0u ? buf_a : buf_b);
        mlp_f16_fallback_job_t job;
        job.x = cur_in;
        job.w = (const erhai_u16_t *)(wts_blob + L->w_off);
        job.b = L->has_bias ? (const erhai_u16_t *)(wts_blob + L->b_off) : (const erhai_u16_t *)0;
        job.y = cur_out;
        job.M = M;
        job.K = L->K;
        job.N = L->N;
        job.fused_relu = L->fused_relu;
        ml_pool_dispatch(&g_ml_ctx, mlp_f16_fallback_worker, &job, req_nth);
        cur_in = cur_out;
    }
    st->threads_used = req_nth;
    st->dsp_cycles = skel_read_cycles() - c0;
    st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
    return 0;
}

/* ============================================================================
 * General FP16 Vision DAG Executor (ERHAI_ML_METHOD_VISION_F16_EXEC)
 * NHWC32 ([H, W, C_pad32]) internal layout in 8 MiB VTCM (spilling to DDR
 * scratch only if needed) with HMX 32x32 FP16 PW1x1/Conv3x3/Linear and
 * 6xHVX 128B DW3x3 + elementwise + pooling + upsample + concat + softmax.
 * ============================================================================ */

static inline erhai_u32_t vis_cpad32(erhai_u32_t c)
{
    return (c + 31u) & ~31u;
}

static inline float vis_fast_expf(float x)
{
    if (x < -80.0f) return 0.0f;
    if (x > 80.0f) return 5.54062238e34f;
    const float ln2_inv = 1.4426950408889634f;
    const float ln2     = 0.6931471805599453f;
    float kf = x * ln2_inv;
    erhai_i32_t k = (kf >= 0.0f) ? (erhai_i32_t)(kf + 0.5f) : (erhai_i32_t)(kf - 0.5f);
    float r = x - (float)k * ln2;
    float p = 1.0f + r * (1.0f + r * (0.5f + r * (0.16666667f + r * 0.041666668f)));
    union { float f; erhai_u32_t u; } s;
    s.u = (erhai_u32_t)(k + 127) << 23;
    return p * s.f;
}

static inline float vis_apply_act_f32(float v, erhai_u32_t act, float cmin, float cmax)
{
    switch (act) {
    case ERHAI_ML_VIS_ACT_RELU:
        return (v > 0.0f) ? v : 0.0f;
    case ERHAI_ML_VIS_ACT_RELU6:
        if (v < 0.0f) return 0.0f;
        if (v > 6.0f) return 6.0f;
        return v;
    case ERHAI_ML_VIS_ACT_SIGMOID: {
        float x = v;
        if (x > 16.0f) return 1.0f;
        if (x < -16.0f) return 0.0f;
        return 1.0f / (1.0f + vis_fast_expf(-x));
    }
    case ERHAI_ML_VIS_ACT_SILU: {
        float x = v;
        if (x > 16.0f) return x;
        if (x < -16.0f) return 0.0f;
        return x / (1.0f + vis_fast_expf(-x));
    }
    case ERHAI_ML_VIS_ACT_HARDSWISH: {
        float t = v + 3.0f;
        if (t < 0.0f) t = 0.0f;
        if (t > 6.0f) t = 6.0f;
        return v * t * (1.0f / 6.0f);
    }
    case ERHAI_ML_VIS_ACT_CLIP:
        if (v < cmin) return cmin;
        if (v > cmax) return cmax;
        return v;
    default:
        return v;
    }
}

typedef struct {
    const erhai_u16_t *src_nchw;
    erhai_u16_t       *dst_nhwc32;
    erhai_u32_t        H;
    erhai_u32_t        W;
    erhai_u32_t        C;
    erhai_u32_t        C_pad;
    erhai_u32_t        row_stride;
    erhai_u32_t        plane_stride;
} vis_nchw_to_nhwc_job_t;

typedef struct {
    erhai_u8_t       *dst;
    const erhai_u8_t *src;
    erhai_u32_t       bytes;
} vis_copy_job_t;

static void vis_copy_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_copy_job_t *j = (const vis_copy_job_t *)varg;
    const erhai_u32_t total_vec = j->bytes >> 7;
    const erhai_u32_t v0 = (total_vec * tid) / nth;
    const erhai_u32_t v1 = (total_vec * (tid + 1u)) / nth;
    erhai_u8_t *d = j->dst + (erhai_uptr_t)v0 * 128u;
    const erhai_u8_t *s = j->src + (erhai_uptr_t)v0 * 128u;
    const erhai_u32_t nvec = v1 - v0;
#ifdef __hexagon__
    for (erhai_u32_t i = 0u; i < nvec; ++i) {
        *(erhai_hvx_vu *)(d + (erhai_uptr_t)i * 128u) = *(const erhai_hvx_vu *)(s + (erhai_uptr_t)i * 128u);
    }
#else
    if (nvec > 0u) skel_copy(d, s, nvec * 128u);
#endif
    if (tid == 0u) {
        erhai_u32_t done = total_vec << 7;
        if (done < j->bytes) skel_copy(j->dst + done, j->src + done, j->bytes - done);
    }
}

static inline void vis_zero_fast(void *dst, erhai_u32_t bytes)
{
#ifdef __hexagon__
    erhai_u8_t *p = (erhai_u8_t *)dst;
    erhai_hvx_v vz = __builtin_HEXAGON_V6_vd0_128B();
    erhai_u32_t i = 0u;
    for (; i + 128u <= bytes; i += 128u) {
        *(erhai_hvx_vu *)(p + i) = vz;
    }
    if (i < bytes) skel_zero(p + i, bytes - i);
#else
    skel_zero(dst, bytes);
#endif
}

static inline void vis_copy_fast(void *dst, const void *src, erhai_u32_t bytes)
{
#ifdef __hexagon__
    erhai_u8_t *d = (erhai_u8_t *)dst;
    const erhai_u8_t *s = (const erhai_u8_t *)src;
    erhai_u32_t i = 0u;
    for (; i + 128u <= bytes; i += 128u) {
        *(erhai_hvx_vu *)(d + i) = *(const erhai_hvx_vu *)(s + i);
    }
    for (; i + 8u <= bytes; i += 8u) {
        *(erhai_u64_t *)(d + i) = *(const erhai_u64_t *)(s + i);
    }
    if (i < bytes) skel_copy(d + i, s + i, bytes - i);
#else
    skel_copy(dst, src, bytes);
#endif
}

static void vis_nchw_to_nhwc_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_nchw_to_nhwc_job_t *j = (const vis_nchw_to_nhwc_job_t *)varg;
    for (erhai_u32_t y = tid; y < j->H; y += nth) {
        erhai_u16_t *drow = j->dst_nhwc32 + (erhai_uptr_t)y * j->W * j->C_pad;
        vis_zero_fast(drow, j->W * j->C_pad * 2u);
        if (j->C == 3u) {
            const erhai_u16_t *s0 = j->src_nchw + (erhai_uptr_t)y * j->row_stride;
            const erhai_u16_t *s1 = s0 + j->plane_stride;
            const erhai_u16_t *s2 = s1 + j->plane_stride;
            const erhai_u32_t cp = j->C_pad;
            for (erhai_u32_t x = 0u; x < j->W; ++x) {
                erhai_u16_t *dp = drow + (erhai_uptr_t)x * cp;
                dp[0] = s0[x]; dp[1] = s1[x]; dp[2] = s2[x];
            }
        } else {
            for (erhai_u32_t c = 0u; c < j->C; ++c) {
                const erhai_u16_t *srow = j->src_nchw + (erhai_uptr_t)c * j->plane_stride + (erhai_uptr_t)y * j->row_stride;
                for (erhai_u32_t x = 0u; x < j->W; ++x) {
                    drow[(erhai_uptr_t)x * j->C_pad + c] = srow[x];
                }
            }
        }
    }
}

typedef struct {
    const erhai_u16_t *src_nhwc32;
    erhai_u16_t       *dst_nchw;
    erhai_u32_t        H;
    erhai_u32_t        W;
    erhai_u32_t        C;
    erhai_u32_t        C_pad;
    erhai_u32_t        row_stride;
    erhai_u32_t        plane_stride;
} vis_nhwc_to_nchw_job_t;

static void vis_nhwc_to_nchw_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_nhwc_to_nchw_job_t *j = (const vis_nhwc_to_nchw_job_t *)varg;
    const erhai_u32_t y0 = (j->H * tid) / nth;
    const erhai_u32_t y1 = (j->H * (tid + 1u)) / nth;
    for (erhai_u32_t y = y0; y < y1; ++y) {
        const erhai_u16_t *srow = j->src_nhwc32 + (erhai_uptr_t)y * j->W * j->C_pad;
        for (erhai_u32_t c = 0u; c < j->C; ++c) {
            erhai_u16_t *drow = j->dst_nchw + (erhai_uptr_t)c * j->plane_stride + (erhai_uptr_t)y * j->row_stride;
            erhai_u32_t x = 0u;
            for (; x + 64u <= j->W; x += 64u) {
                erhai_u16_t buf[64] __attribute__((aligned(128)));
                for (erhai_u32_t k = 0u; k < 64u; ++k) {
                    buf[k] = srow[(erhai_uptr_t)(x + k) * j->C_pad + c];
                }
#ifdef __hexagon__
                *(erhai_hvx_vu *)(drow + x) = *(const erhai_hvx_v *)buf;
#else
                skel_copy(drow + x, buf, 128u);
#endif
            }
            for (; x < j->W; ++x) {
                drow[x] = srow[(erhai_uptr_t)x * j->C_pad + c];
            }
        }
    }
}

/* Pack strip of [m_cnt, K_pad] NHWC32 FP16 into HMX Croton tiles [mt][kt] */
typedef struct {
    const erhai_u16_t *src;
    erhai_u8_t        *dst_tiles;
    erhai_u32_t        m_cnt;
    erhai_u32_t        K_pad;
    erhai_u32_t        mt_cnt;
    erhai_u32_t        kt_cnt;
} vis_pw_pack_job_t;

#ifdef __hexagon__
static inline void hvx_store_lo64(void *aligned128_ptr, erhai_hvx_v v)
{
    erhai_u32_t n64 = 64u;
    erhai_hvx_v *p = (erhai_hvx_v *)aligned128_ptr;
    __asm__ volatile(
        "q0 = vsetq(%1)\n"
        "if (q0) vmem(%2+#0) = %3\n"
        : "+m"(*p) : "r"(n64), "r"(p), "v"(v) : "q0");
}

static inline void hvx_store_hi64(void *aligned128_ptr, erhai_hvx_v v)
{
    erhai_u32_t n64 = 64u;
    erhai_hvx_v *p = (erhai_hvx_v *)aligned128_ptr;
    __asm__ volatile(
        "q0 = vsetq(%1)\n"
        "if (!q0) vmem(%2+#0) = %3\n"
        : "+m"(*p) : "r"(n64), "r"(p), "v"(v) : "q0");
}
#endif

static void vis_pw_pack_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_pw_pack_job_t *j = (const vis_pw_pack_job_t *)varg;
    const erhai_u32_t K = j->K_pad;
    const erhai_u32_t kt_cnt = j->kt_cnt;
    for (erhai_u32_t mt = tid; mt < j->mt_cnt; mt += nth) {
        const erhai_u32_t m0 = mt * 32u;
        const erhai_u32_t valid = (m0 + 32u <= j->m_cnt) ? 32u : (j->m_cnt - m0);
        const erhai_u16_t *mt_base = j->src + (erhai_uptr_t)m0 * K;
#ifdef __hexagon__
        if (kt_cnt > 0u) {
            erhai_hvx_v vzero = __builtin_HEXAGON_V6_vd0_128B();
            const erhai_u32_t npairs = valid >> 1;
            const erhai_u32_t has_odd = valid & 1u;
            if (kt_cnt == 1u) {
                for (erhai_u32_t p = 0u; p < npairs; ++p) {
                    erhai_hvx_v v01 = *(const erhai_hvx_v *)(mt_base + (erhai_uptr_t)p * 64u);
                    erhai_hvx_v v1  = __builtin_HEXAGON_V6_vror_128B(v01, 64);
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(v1, v01, -2)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(v1, v01, -2);
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)mt * 2048u + p * 128u) =
                        __builtin_HEXAGON_V6_lo_128B(pr);
                }
                if (has_odd) {
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(mt_base + (erhai_uptr_t)npairs * 64u);
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(vzero, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(vzero, v0, -2);
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)mt * 2048u + npairs * 128u) =
                        __builtin_HEXAGON_V6_lo_128B(pr);
                }
                for (erhai_u32_t p = npairs + has_odd; p < 16u; ++p) {
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)mt * 2048u + p * 128u) = vzero;
                }
                continue;
            }
            const erhai_u32_t kt_even = kt_cnt & ~1u;
            for (erhai_u32_t p = 0u; p < npairs; ++p) {
                const erhai_u16_t *r0 = mt_base + (erhai_uptr_t)(2u * p) * K;
                const erhai_u16_t *r1 = r0 + K;
                for (erhai_u32_t kt = 0u; kt < kt_even; kt += 2u) {
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(r0 + kt * 32u);
                    erhai_hvx_v v1 = *(const erhai_hvx_vu *)(r1 + kt * 32u);
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(v1, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(v1, v0, -2);
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)(mt * kt_cnt + kt) * 2048u + p * 128u) =
                        __builtin_HEXAGON_V6_lo_128B(pr);
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)(mt * kt_cnt + kt + 1u) * 2048u + p * 128u) =
                        __builtin_HEXAGON_V6_hi_128B(pr);
                }
                if (kt_cnt & 1u) {
                    const erhai_u32_t kt = kt_even;
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(r0 + kt * 32u);
                    erhai_hvx_v v1 = __builtin_HEXAGON_V6_vror_128B(*(const erhai_hvx_v *)(r1 + (kt - 1u) * 32u), 64);
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(v1, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(v1, v0, -2);
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)(mt * kt_cnt + kt) * 2048u + p * 128u) =
                        __builtin_HEXAGON_V6_lo_128B(pr);
                }
            }
            if (has_odd) {
                const erhai_u32_t p = npairs;
                const erhai_u16_t *r0 = mt_base + (erhai_uptr_t)(2u * p) * K;
                for (erhai_u32_t kt = 0u; kt < kt_even; kt += 2u) {
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(r0 + kt * 32u);
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(vzero, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(vzero, v0, -2);
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)(mt * kt_cnt + kt) * 2048u + p * 128u) =
                        __builtin_HEXAGON_V6_lo_128B(pr);
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)(mt * kt_cnt + kt + 1u) * 2048u + p * 128u) =
                        __builtin_HEXAGON_V6_hi_128B(pr);
                }
                if (kt_cnt & 1u) {
                    const erhai_u32_t kt = kt_even;
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(r0 + kt * 32u);
                    __typeof__(__builtin_HEXAGON_V6_vshuffvdd_128B(vzero, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vshuffvdd_128B(vzero, v0, -2);
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)(mt * kt_cnt + kt) * 2048u + p * 128u) =
                        __builtin_HEXAGON_V6_lo_128B(pr);
                }
            }
            for (erhai_u32_t p = npairs + has_odd; p < 16u; ++p) {
                for (erhai_u32_t kt = 0u; kt < kt_cnt; ++kt) {
                    *(erhai_hvx_v *)(j->dst_tiles + (erhai_uptr_t)(mt * kt_cnt + kt) * 2048u + p * 128u) = vzero;
                }
            }
            continue;
        }
#endif
        for (erhai_u32_t kt = 0u; kt < kt_cnt; ++kt) {
            erhai_u32_t *tile32 = (erhai_u32_t *)(j->dst_tiles + (erhai_uptr_t)(mt * kt_cnt + kt) * 2048u);
            const erhai_u16_t *col_base = mt_base + (erhai_uptr_t)(kt * 32u);
            for (erhai_u32_t p = 0u; p < 16u; ++p) {
                const erhai_u32_t r0i = 2u * p;
                const erhai_u32_t r1i = r0i + 1u;
                erhai_u32_t *dp = tile32 + p * 32u;
                if (r1i < valid) {
                    const erhai_u16_t *r0 = col_base + (erhai_uptr_t)r0i * K;
                    const erhai_u16_t *r1 = col_base + (erhai_uptr_t)r1i * K;
                    for (erhai_u32_t c = 0u; c < 32u; ++c) {
                        dp[c] = (erhai_u32_t)r0[c] | ((erhai_u32_t)r1[c] << 16);
                    }
                } else if (r0i < valid) {
                    const erhai_u16_t *r0 = col_base + (erhai_uptr_t)r0i * K;
                    for (erhai_u32_t c = 0u; c < 32u; ++c) dp[c] = (erhai_u32_t)r0[c];
                } else {
                    for (erhai_u32_t c = 0u; c < 32u; ++c) dp[c] = 0u;
                }
            }
        }
    }
}

/* Unpack HMX Croton tiles [mt][nt] to [m_cnt, N_pad] NHWC32 + optional post-act + zero pad channels */
typedef struct {
    const erhai_u8_t *src_tiles;
    erhai_u16_t      *dst;
    erhai_u32_t       m_cnt;
    erhai_u32_t       N;
    erhai_u32_t       N_pad;
    erhai_u32_t       mt_cnt;
    erhai_u32_t       nt_cnt;
    erhai_u32_t       post_act; /* activation not already done in HMX hardware */
    float             clip_min;
    float             clip_max;
} vis_pw_unpack_job_t;

static void vis_pw_unpack_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_pw_unpack_job_t *j = (const vis_pw_unpack_job_t *)varg;
    const erhai_u32_t N = j->N;
    const erhai_u32_t Np = j->N_pad;
    const erhai_u32_t nt_cnt = j->nt_cnt;
    const erhai_u32_t act = j->post_act;

    for (erhai_u32_t mt = tid; mt < j->mt_cnt; mt += nth) {
        const erhai_u32_t m0 = mt * 32u;
        const erhai_u32_t valid = (m0 + 32u <= j->m_cnt) ? 32u : (j->m_cnt - m0);
        erhai_u16_t *mt_base = j->dst + (erhai_uptr_t)m0 * Np;
#ifdef __hexagon__
        if (nt_cnt > 0u &&
            (act == ERHAI_ML_VIS_ACT_NONE || act == ERHAI_ML_VIS_ACT_RELU6 || act == ERHAI_ML_VIS_ACT_CLIP)) {
            erhai_hvx_v vzero = __builtin_HEXAGON_V6_vd0_128B();
            erhai_hvx_v vsix  = hvx_splat_u16(0x4600u); /* FP16 6.0 */
            erhai_hvx_v vcmin = (act == ERHAI_ML_VIS_ACT_CLIP) ? hvx_splat_u16(skel_f32_to_fp16(j->clip_min)) : vzero;
            erhai_hvx_v vcmax = (act == ERHAI_ML_VIS_ACT_CLIP) ? hvx_splat_u16(skel_f32_to_fp16(j->clip_max)) : vsix;
            const int has_tail_mask = (N < Np);
            erhai_u32_t mask_arr[32] __attribute__((aligned(128)));
            erhai_hvx_v vmask = vzero;
            if (has_tail_mask) {
                erhai_u32_t rem = N & 31u;
                for (erhai_u32_t c = 0u; c < 32u; ++c) mask_arr[c] = (c < rem) ? 0xFFFFFFFFu : 0u;
                vmask = *(const erhai_hvx_v *)mask_arr;
            }
            const erhai_u32_t npairs = valid >> 1;
            const erhai_u32_t has_odd = valid & 1u;
            if (nt_cnt == 1u) {
                for (erhai_u32_t p = 0u; p < npairs; ++p) {
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(j->src_tiles + (erhai_uptr_t)mt * 2048u + p * 128u);
                    if (act == ERHAI_ML_VIS_ACT_RELU6) {
                        v0 = __builtin_HEXAGON_V6_vmin_hf_128B(v0, vsix);
                    } else if (act == ERHAI_ML_VIS_ACT_CLIP) {
                        v0 = __builtin_HEXAGON_V6_vmin_hf_128B(__builtin_HEXAGON_V6_vmax_hf_128B(v0, vcmin), vcmax);
                    }
                    if (has_tail_mask) {
                        v0 = __builtin_HEXAGON_V6_vand_128B(v0, vmask);
                    }
                    __typeof__(__builtin_HEXAGON_V6_vdealvdd_128B(vzero, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vdealvdd_128B(vzero, v0, -2);
                    erhai_hvx_v lo = __builtin_HEXAGON_V6_lo_128B(pr);
                    erhai_hvx_v hi = __builtin_HEXAGON_V6_vror_128B(__builtin_HEXAGON_V6_hi_128B(pr), 64);
                    *(erhai_hvx_v *)(mt_base + (erhai_uptr_t)p * 64u) = __builtin_HEXAGON_V6_vor_128B(lo, hi);
                }
                if (has_odd) {
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(j->src_tiles + (erhai_uptr_t)mt * 2048u + npairs * 128u);
                    if (act == ERHAI_ML_VIS_ACT_RELU6) v0 = __builtin_HEXAGON_V6_vmin_hf_128B(v0, vsix);
                    else if (act == ERHAI_ML_VIS_ACT_CLIP) v0 = __builtin_HEXAGON_V6_vmin_hf_128B(__builtin_HEXAGON_V6_vmax_hf_128B(v0, vcmin), vcmax);
                    if (has_tail_mask) v0 = __builtin_HEXAGON_V6_vand_128B(v0, vmask);
                    __typeof__(__builtin_HEXAGON_V6_vdealvdd_128B(vzero, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vdealvdd_128B(vzero, v0, -2);
                    hvx_store_lo64(mt_base + (erhai_uptr_t)npairs * 64u, __builtin_HEXAGON_V6_lo_128B(pr));
                }
                continue;
            }
            const erhai_u32_t nt_even = nt_cnt & ~1u;
            for (erhai_u32_t p = 0u; p < npairs; ++p) {
                erhai_u16_t *r0 = mt_base + (erhai_uptr_t)(2u * p) * Np;
                erhai_u16_t *r1 = r0 + Np;
                for (erhai_u32_t nt = 0u; nt < nt_even; nt += 2u) {
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(j->src_tiles + (erhai_uptr_t)(mt * nt_cnt + nt) * 2048u + p * 128u);
                    erhai_hvx_v v1 = *(const erhai_hvx_v *)(j->src_tiles + (erhai_uptr_t)(mt * nt_cnt + nt + 1u) * 2048u + p * 128u);
                    if (act == ERHAI_ML_VIS_ACT_RELU6) {
                        v0 = __builtin_HEXAGON_V6_vmin_hf_128B(v0, vsix);
                        v1 = __builtin_HEXAGON_V6_vmin_hf_128B(v1, vsix);
                    } else if (act == ERHAI_ML_VIS_ACT_CLIP) {
                        v0 = __builtin_HEXAGON_V6_vmin_hf_128B(__builtin_HEXAGON_V6_vmax_hf_128B(v0, vcmin), vcmax);
                        v1 = __builtin_HEXAGON_V6_vmin_hf_128B(__builtin_HEXAGON_V6_vmax_hf_128B(v1, vcmin), vcmax);
                    }
                    if (has_tail_mask && nt + 2u == nt_cnt) {
                        v1 = __builtin_HEXAGON_V6_vand_128B(v1, vmask);
                    }
                    __typeof__(__builtin_HEXAGON_V6_vdealvdd_128B(v1, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vdealvdd_128B(v1, v0, -2);
                    *(erhai_hvx_v *)(r0 + nt * 32u) = __builtin_HEXAGON_V6_lo_128B(pr);
                    *(erhai_hvx_vu *)(r1 + nt * 32u) = __builtin_HEXAGON_V6_hi_128B(pr);
                }
                if (nt_cnt & 1u) {
                    const erhai_u32_t nt = nt_even;
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(j->src_tiles + (erhai_uptr_t)(mt * nt_cnt + nt) * 2048u + p * 128u);
                    if (act == ERHAI_ML_VIS_ACT_RELU6) {
                        v0 = __builtin_HEXAGON_V6_vmin_hf_128B(v0, vsix);
                    } else if (act == ERHAI_ML_VIS_ACT_CLIP) {
                        v0 = __builtin_HEXAGON_V6_vmin_hf_128B(__builtin_HEXAGON_V6_vmax_hf_128B(v0, vcmin), vcmax);
                    }
                    if (has_tail_mask) {
                        v0 = __builtin_HEXAGON_V6_vand_128B(v0, vmask);
                    }
                    __typeof__(__builtin_HEXAGON_V6_vdealvdd_128B(vzero, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vdealvdd_128B(vzero, v0, -2);
                    erhai_hvx_v lo = __builtin_HEXAGON_V6_lo_128B(pr);
                    erhai_hvx_v hi = __builtin_HEXAGON_V6_vror_128B(__builtin_HEXAGON_V6_hi_128B(pr), 64);
                    hvx_store_lo64(r0 + nt * 32u, lo);
                    hvx_store_hi64(r1 + (nt - 1u) * 32u, hi);
                }
            }
            if (has_odd) {
                const erhai_u32_t p = npairs;
                erhai_u16_t *r0 = mt_base + (erhai_uptr_t)(2u * p) * Np;
                for (erhai_u32_t nt = 0u; nt < nt_even; nt += 2u) {
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(j->src_tiles + (erhai_uptr_t)(mt * nt_cnt + nt) * 2048u + p * 128u);
                    erhai_hvx_v v1 = *(const erhai_hvx_v *)(j->src_tiles + (erhai_uptr_t)(mt * nt_cnt + nt + 1u) * 2048u + p * 128u);
                    if (act == ERHAI_ML_VIS_ACT_RELU6) {
                        v0 = __builtin_HEXAGON_V6_vmin_hf_128B(v0, vsix);
                        v1 = __builtin_HEXAGON_V6_vmin_hf_128B(v1, vsix);
                    } else if (act == ERHAI_ML_VIS_ACT_CLIP) {
                        v0 = __builtin_HEXAGON_V6_vmin_hf_128B(__builtin_HEXAGON_V6_vmax_hf_128B(v0, vcmin), vcmax);
                        v1 = __builtin_HEXAGON_V6_vmin_hf_128B(__builtin_HEXAGON_V6_vmax_hf_128B(v1, vcmin), vcmax);
                    }
                    if (has_tail_mask && nt + 2u == nt_cnt) v1 = __builtin_HEXAGON_V6_vand_128B(v1, vmask);
                    __typeof__(__builtin_HEXAGON_V6_vdealvdd_128B(v1, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vdealvdd_128B(v1, v0, -2);
                    *(erhai_hvx_v *)(r0 + nt * 32u) = __builtin_HEXAGON_V6_lo_128B(pr);
                }
                if (nt_cnt & 1u) {
                    const erhai_u32_t nt = nt_even;
                    erhai_hvx_v v0 = *(const erhai_hvx_v *)(j->src_tiles + (erhai_uptr_t)(mt * nt_cnt + nt) * 2048u + p * 128u);
                    if (act == ERHAI_ML_VIS_ACT_RELU6) v0 = __builtin_HEXAGON_V6_vmin_hf_128B(v0, vsix);
                    else if (act == ERHAI_ML_VIS_ACT_CLIP) v0 = __builtin_HEXAGON_V6_vmin_hf_128B(__builtin_HEXAGON_V6_vmax_hf_128B(v0, vcmin), vcmax);
                    if (has_tail_mask) v0 = __builtin_HEXAGON_V6_vand_128B(v0, vmask);
                    __typeof__(__builtin_HEXAGON_V6_vdealvdd_128B(vzero, v0, -2)) pr =
                        __builtin_HEXAGON_V6_vdealvdd_128B(vzero, v0, -2);
                    hvx_store_lo64(r0 + nt * 32u, __builtin_HEXAGON_V6_lo_128B(pr));
                }
            }
            continue;
        }
        if (nt_cnt == 1u && N == 1u && act == ERHAI_ML_VIS_ACT_SIGMOID) {
            const erhai_u32_t *tile32 = (const erhai_u32_t *)(j->src_tiles + (erhai_uptr_t)mt * 2048u);
            const erhai_u32_t npairs = valid >> 1;
            for (erhai_u32_t p = 0u; p < npairs; ++p) {
                erhai_u32_t packed = tile32[p * 32u];
                erhai_u16_t h0 = skel_f32_to_fp16(vis_apply_act_f32(skel_fp16_to_f32((erhai_u16_t)(packed & 0xFFFFu)), act, 0.0f, 0.0f));
                erhai_u16_t h1 = skel_f32_to_fp16(vis_apply_act_f32(skel_fp16_to_f32((erhai_u16_t)(packed >> 16)), act, 0.0f, 0.0f));
                erhai_u16_t buf[64] __attribute__((aligned(128)));
                *(erhai_hvx_v *)buf = __builtin_HEXAGON_V6_vd0_128B();
                buf[0] = h0;
                buf[32] = h1;
                *(erhai_hvx_v *)(mt_base + (erhai_uptr_t)p * 64u) = *(const erhai_hvx_v *)buf;
            }
            if (valid & 1u) {
                erhai_u32_t packed = tile32[npairs * 32u];
                erhai_u16_t h0 = skel_f32_to_fp16(vis_apply_act_f32(skel_fp16_to_f32((erhai_u16_t)(packed & 0xFFFFu)), act, 0.0f, 0.0f));
                erhai_u16_t buf[64] __attribute__((aligned(128)));
                *(erhai_hvx_v *)buf = __builtin_HEXAGON_V6_vd0_128B();
                buf[0] = h0;
                hvx_store_lo64(mt_base + (erhai_uptr_t)npairs * 64u, *(const erhai_hvx_v *)buf);
            }
            continue;
        }
#endif
        for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
            const erhai_u32_t c_base = nt * 32u;
            const erhai_u32_t c_lim = (N > c_base) ? ((N - c_base < 32u) ? (N - c_base) : 32u) : 0u;
            const erhai_u32_t *tile32 = (const erhai_u32_t *)(j->src_tiles + (erhai_uptr_t)(mt * nt_cnt + nt) * 2048u);
            erhai_u16_t *col_base = mt_base + c_base;
            for (erhai_u32_t p = 0u; p < 16u; ++p) {
                const erhai_u32_t r0i = 2u * p;
                const erhai_u32_t r1i = r0i + 1u;
                const erhai_u32_t *sp = tile32 + p * 32u;
                if (r0i < valid) {
                    erhai_u16_t *r0 = col_base + (erhai_uptr_t)r0i * Np;
                    for (erhai_u32_t c = 0u; c < c_lim; ++c) {
                        erhai_u16_t h = (erhai_u16_t)(sp[c] & 0xFFFFu);
                        if (act != ERHAI_ML_VIS_ACT_NONE) {
                            h = skel_f32_to_fp16(vis_apply_act_f32(skel_fp16_to_f32(h), act, j->clip_min, j->clip_max));
                        }
                        r0[c] = h;
                    }
                    for (erhai_u32_t c = c_lim; c < 32u; ++c) r0[c] = 0u;
                }
                if (r1i < valid) {
                    erhai_u16_t *r1 = col_base + (erhai_uptr_t)r1i * Np;
                    for (erhai_u32_t c = 0u; c < c_lim; ++c) {
                        erhai_u16_t h = (erhai_u16_t)(sp[c] >> 16);
                        if (act != ERHAI_ML_VIS_ACT_NONE) {
                            h = skel_f32_to_fp16(vis_apply_act_f32(skel_fp16_to_f32(h), act, j->clip_min, j->clip_max));
                        }
                        r1[c] = h;
                    }
                    for (erhai_u32_t c = c_lim; c < 32u; ++c) r1[c] = 0u;
                }
            }
        }
    }
}

/* Im2col pack for Conv3x3 (arbitrary stride/pad) directly into HMX Croton tiles */
typedef struct {
    const erhai_u16_t *src;
    erhai_u8_t        *dst_tiles;
    erhai_u32_t        in_H;
    erhai_u32_t        in_W;
    erhai_u32_t        in_C;
    erhai_u32_t        in_Cp;
    erhai_u32_t        out_W;
    erhai_u32_t        stride_h;
    erhai_u32_t        stride_w;
    erhai_u32_t        pad_top;
    erhai_u32_t        pad_left;
    erhai_u32_t        m_start;
    erhai_u32_t        m_cnt;
    erhai_u32_t        mt_cnt;
    erhai_u32_t        kt_eff;
    erhai_u32_t        src_is_nchw;
    erhai_u32_t        in_row_stride;
    erhai_u32_t        in_plane_stride;
} vis_conv3x3_pack_job_t;

static void vis_conv3x3_pack_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_conv3x3_pack_job_t *j = (const vis_conv3x3_pack_job_t *)varg;
    const erhai_u32_t H = j->in_H, W = j->in_W, Cin = j->in_C, Cp = j->in_Cp;
    const erhai_u32_t oW = j->out_W;
    const erhai_u32_t sh = j->stride_h, sw = j->stride_w;
    const erhai_i32_t pt = (erhai_i32_t)j->pad_top, pl = (erhai_i32_t)j->pad_left;
    const erhai_u32_t ct_in = (Cin + 31u) >> 5;

    for (erhai_u32_t mt = tid; mt < j->mt_cnt; mt += nth) {
        const erhai_u32_t m0 = mt * 32u;
        const erhai_u32_t valid = (m0 + 32u <= j->m_cnt) ? 32u : (j->m_cnt - m0);
        if (Cin <= 3u) {
            erhai_u16_t tmp_tile[1024] __attribute__((aligned(128)));
            vis_zero_fast(tmp_tile, 2048u);
            erhai_u32_t gm0 = j->m_start + m0;
            erhai_u32_t oy = gm0 / oW;
            erhai_u32_t ox = gm0 - oy * oW;
            if (j->src_is_nchw && Cin == 3u) {
                const erhai_u32_t rs = j->in_row_stride;
                const erhai_u16_t *c0p = j->src;
                const erhai_u16_t *c1p = j->src + j->in_plane_stride;
                const erhai_u16_t *c2p = j->src + 2u * j->in_plane_stride;
                for (erhai_u32_t r = 0u; r < valid; ++r) {
                    const erhai_i32_t iy0 = (erhai_i32_t)(oy * sh) - pt;
                    const erhai_i32_t ix0 = (erhai_i32_t)(ox * sw) - pl;
                    erhai_u16_t *tr = tmp_tile + ((r >> 1) * 64u) + (r & 1u);
                    if (iy0 >= 0 && iy0 + 2 < (erhai_i32_t)H && ix0 >= 0 && ix0 + 2 < (erhai_i32_t)W) {
                        const erhai_uptr_t b0 = (erhai_uptr_t)iy0 * rs + (erhai_u32_t)ix0;
                        const erhai_uptr_t b1 = b0 + rs;
                        const erhai_uptr_t b2 = b1 + rs;
                        const erhai_u16_t *cs[3] = { c0p, c1p, c2p };
                        for (erhai_u32_t ci = 0u; ci < 3u; ++ci) {
                            const erhai_u16_t *cp = cs[ci];
                            erhai_u16_t *tc = tr + ci * 18u;
                            tc[0]  = cp[b0];      tc[2]  = cp[b0 + 1u]; tc[4]  = cp[b0 + 2u];
                            tc[6]  = cp[b1];      tc[8]  = cp[b1 + 1u]; tc[10] = cp[b1 + 2u];
                            tc[12] = cp[b2];      tc[14] = cp[b2 + 1u]; tc[16] = cp[b2 + 2u];
                        }
                    } else {
                        const erhai_u16_t *cs[3] = { c0p, c1p, c2p };
                        for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                            const erhai_i32_t iy = iy0 + (erhai_i32_t)ky;
                            if (iy < 0 || iy >= (erhai_i32_t)H) continue;
                            for (erhai_u32_t kx = 0u; kx < 3u; ++kx) {
                                const erhai_i32_t ix = ix0 + (erhai_i32_t)kx;
                                if (ix < 0 || ix >= (erhai_i32_t)W) continue;
                                const erhai_uptr_t off = (erhai_uptr_t)iy * rs + (erhai_u32_t)ix;
                                const erhai_u32_t tap = ky * 3u + kx;
                                for (erhai_u32_t ci = 0u; ci < 3u; ++ci) {
                                    tr[(ci * 9u + tap) * 2u] = cs[ci][off];
                                }
                            }
                        }
                    }
                    if (++ox == oW) { ox = 0u; ++oy; }
                }
            } else {
                for (erhai_u32_t r = 0u; r < valid; ++r) {
                    const erhai_i32_t iy0 = (erhai_i32_t)(oy * sh) - pt;
                    const erhai_i32_t ix0 = (erhai_i32_t)(ox * sw) - pl;
                    erhai_u16_t *tr = tmp_tile + ((r >> 1) * 64u) + (r & 1u);
                    if (Cin == 3u && iy0 >= 0 && iy0 + 2 < (erhai_i32_t)H && ix0 >= 0 && ix0 + 2 < (erhai_i32_t)W) {
                        const erhai_u16_t *p0 = j->src + ((erhai_uptr_t)iy0 * W + (erhai_u32_t)ix0) * Cp;
                        const erhai_u16_t *p1 = p0 + (erhai_uptr_t)W * Cp;
                        const erhai_u16_t *p2 = p1 + (erhai_uptr_t)W * Cp;
                        const erhai_u16_t *ps[9] = {
                            p0, p0 + Cp, p0 + 2u * Cp,
                            p1, p1 + Cp, p1 + 2u * Cp,
                            p2, p2 + Cp, p2 + 2u * Cp
                        };
                        for (erhai_u32_t t = 0u; t < 9u; ++t) {
                            tr[(t) * 2u]       = ps[t][0];
                            tr[(9u + t) * 2u]  = ps[t][1];
                            tr[(18u + t) * 2u] = ps[t][2];
                        }
                    } else {
                        for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                            const erhai_i32_t iy = iy0 + (erhai_i32_t)ky;
                            if (iy < 0 || iy >= (erhai_i32_t)H) continue;
                            for (erhai_u32_t kx = 0u; kx < 3u; ++kx) {
                                const erhai_i32_t ix = ix0 + (erhai_i32_t)kx;
                                if (ix < 0 || ix >= (erhai_i32_t)W) continue;
                                const erhai_u16_t *px = j->src + ((erhai_uptr_t)iy * W + (erhai_u32_t)ix) * Cp;
                                const erhai_u32_t tap = ky * 3u + kx;
                                for (erhai_u32_t ci = 0u; ci < Cin; ++ci) {
                                    tr[(ci * 9u + tap) * 2u] = px[ci];
                                }
                            }
                        }
                    }
                    if (++ox == oW) { ox = 0u; ++oy; }
                }
            }
            erhai_u8_t *dst_t = j->dst_tiles + (erhai_uptr_t)mt * 2048u;
#ifdef __hexagon__
            for (erhai_u32_t v = 0u; v < 16u; ++v) {
                *(erhai_hvx_v *)(dst_t + v * 128u) = *(const erhai_hvx_v *)((const erhai_u8_t *)tmp_tile + v * 128u);
            }
#else
            skel_copy(dst_t, tmp_tile, 2048u);
#endif
        } else {
            for (erhai_u32_t tap = 0u; tap < 9u; ++tap) {
                const erhai_i32_t ky = (erhai_i32_t)(tap / 3u);
                const erhai_i32_t kx = (erhai_i32_t)(tap % 3u);
                for (erhai_u32_t ct = 0u; ct < ct_in; ++ct) {
                    erhai_u16_t *tile = (erhai_u16_t *)(j->dst_tiles +
                        (erhai_uptr_t)(mt * j->kt_eff + tap * ct_in + ct) * 2048u);
                    skel_zero(tile, 2048u);
                    for (erhai_u32_t r = 0u; r < valid; ++r) {
                        const erhai_u32_t gm = j->m_start + m0 + r;
                        const erhai_u32_t oy = gm / oW;
                        const erhai_u32_t ox = gm - oy * oW;
                        const erhai_i32_t iy = (erhai_i32_t)(oy * sh) - pt + ky;
                        const erhai_i32_t ix = (erhai_i32_t)(ox * sw) - pl + kx;
                        if (iy < 0 || iy >= (erhai_i32_t)H || ix < 0 || ix >= (erhai_i32_t)W) continue;
                        const erhai_u16_t *px = j->src + ((erhai_uptr_t)iy * W + (erhai_u32_t)ix) * Cp + ct * 32u;
                        for (erhai_u32_t c = 0u; c < 32u; ++c) {
                            tile[erhai_ml_croton_idx_hf(r, c)] = px[c];
                        }
                    }
                }
            }
        }
    }
}

/* 6xHVX 128B Depthwise 3x3 Conv on NHWC32 [H, W, C_pad32] with weights [9, C_pad32] */
typedef struct {
    const erhai_u16_t *src;
    const erhai_u16_t *w_9c;
    const erhai_u16_t *bias;
    erhai_u16_t       *dst;
    erhai_u32_t        in_H, in_W, out_H, out_W, C, C_pad;
    erhai_u32_t        stride_h, stride_w, pad_top, pad_left;
    erhai_u32_t        act;
    float              clip_min, clip_max;
} vis_dw3x3_job_t;

static void vis_dw3x3_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_dw3x3_job_t *j = (const vis_dw3x3_job_t *)varg;
    const erhai_u32_t iH = j->in_H, iW = j->in_W, oH = j->out_H, oW = j->out_W;
    const erhai_u32_t C = j->C, Cp = j->C_pad;
    const erhai_u32_t sh = j->stride_h, sw = j->stride_w;
    const erhai_i32_t pt = (erhai_i32_t)j->pad_top, pl = (erhai_i32_t)j->pad_left;
    const erhai_u32_t act = j->act;

#ifdef __hexagon__
    erhai_hvx_v vzero_dw = __builtin_HEXAGON_V6_vd0_128B();
    erhai_hvx_v vsix_dw  = hvx_splat_u16(0x4600u);
    const int dw_hvx_ok = (act == ERHAI_ML_VIS_ACT_NONE || act == ERHAI_ML_VIS_ACT_RELU || act == ERHAI_ML_VIS_ACT_RELU6);
    const int dw_has_mask = (C < Cp);
    erhai_u16_t dw_mask64[64] __attribute__((aligned(128)));
    erhai_hvx_v dw_vmask64 = vzero_dw;
    erhai_hvx_v dw_vmask32 = vzero_dw;
    if (dw_has_mask) {
        erhai_u32_t tail64 = C & 63u;
        for (erhai_u32_t k = 0u; k < 64u; ++k) dw_mask64[k] = (k < tail64) ? 0xFFFFu : 0u;
        dw_vmask64 = *(const erhai_hvx_v *)dw_mask64;
        erhai_u32_t tail32 = C & 31u;
        for (erhai_u32_t k = 0u; k < 64u; ++k) dw_mask64[k] = (k < tail32) ? 0xFFFFu : 0u;
        dw_vmask32 = *(const erhai_hvx_v *)dw_mask64;
    }
    erhai_u64_t dw_w_tap8[16] __attribute__((aligned(128)));
    erhai_u64_t dw_b_tail[16] __attribute__((aligned(128)));
    if (dw_hvx_ok && (Cp & 63u) == 32u) {
        erhai_u32_t c_tail = Cp - 32u;
        const erhai_u64_t *sw8 = (const erhai_u64_t *)(j->w_9c + (erhai_uptr_t)8u * Cp + c_tail);
        for (erhai_u32_t i = 0u; i < 8u; ++i) dw_w_tap8[i] = sw8[i];
        for (erhai_u32_t i = 8u; i < 16u; ++i) dw_w_tap8[i] = 0ull;
        if (j->bias) {
            const erhai_u64_t *sb = (const erhai_u64_t *)(j->bias + c_tail);
            for (erhai_u32_t i = 0u; i < 8u; ++i) dw_b_tail[i] = sb[i];
            for (erhai_u32_t i = 8u; i < 16u; ++i) dw_b_tail[i] = 0ull;
        }
    }
#endif
#ifdef __hexagon__
    if (dw_hvx_ok) {
        for (erhai_u32_t oy = tid; oy < oH; oy += nth) {
            const erhai_i32_t iy0 = (erhai_i32_t)(oy * sh) - pt;
            const int row_interior = (iy0 >= 0 && iy0 + 2 < (erhai_i32_t)iH);
            erhai_u16_t *drow = j->dst + (erhai_uptr_t)oy * oW * Cp;
            erhai_u32_t c = 0u;
            for (; c + 64u <= Cp; c += 64u) {
                const erhai_hvx_v w0 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)0u * Cp + c);
                const erhai_hvx_v w1 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)1u * Cp + c);
                const erhai_hvx_v w2 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)2u * Cp + c);
                const erhai_hvx_v w3 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)3u * Cp + c);
                const erhai_hvx_v w4 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)4u * Cp + c);
                const erhai_hvx_v w5 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)5u * Cp + c);
                const erhai_hvx_v w6 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)6u * Cp + c);
                const erhai_hvx_v w7 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)7u * Cp + c);
                const erhai_hvx_v w8 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)8u * Cp + c);
                const erhai_hvx_v vb = j->bias ? *(const erhai_hvx_vu *)(j->bias + c) : vzero_dw;
                const int do_mask = (dw_has_mask && c + 64u > C);
                const erhai_u16_t *sr0 = (iy0 >= 0 && iy0 < (erhai_i32_t)iH) ? (j->src + (erhai_uptr_t)iy0 * iW * Cp + c) : (const erhai_u16_t *)0;
                const erhai_u16_t *sr1 = (iy0 + 1 >= 0 && iy0 + 1 < (erhai_i32_t)iH) ? (j->src + (erhai_uptr_t)(iy0 + 1) * iW * Cp + c) : (const erhai_u16_t *)0;
                const erhai_u16_t *sr2 = (iy0 + 2 >= 0 && iy0 + 2 < (erhai_i32_t)iH) ? (j->src + (erhai_uptr_t)(iy0 + 2) * iW * Cp + c) : (const erhai_u16_t *)0;
                for (erhai_u32_t ox = 0u; ox < oW; ++ox) {
                    const erhai_i32_t ix0 = (erhai_i32_t)(ox * sw) - pl;
                    erhai_hvx_v acc = j->bias ? __builtin_HEXAGON_V6_vadd_qf16_mix_128B(vzero_dw, vb) : vzero_dw;
                    if (row_interior && ix0 >= 0 && ix0 + 2 < (erhai_i32_t)iW) {
                        const erhai_uptr_t o0 = (erhai_uptr_t)ix0 * Cp;
                        const erhai_uptr_t o1 = o0 + Cp;
                        const erhai_uptr_t o2 = o1 + Cp;
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr0 + o0), w0));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr0 + o1), w1));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr0 + o2), w2));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr1 + o0), w3));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr1 + o1), w4));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr1 + o2), w5));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr2 + o0), w6));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr2 + o1), w7));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr2 + o2), w8));
                    } else {
                        const erhai_u16_t *srows[3] = { sr0, sr1, sr2 };
                        const erhai_hvx_v wts[9] = { w0, w1, w2, w3, w4, w5, w6, w7, w8 };
                        for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                            if (!srows[ky]) continue;
                            for (erhai_u32_t kx = 0u; kx < 3u; ++kx) {
                                const erhai_i32_t ix = ix0 + (erhai_i32_t)kx;
                                if (ix < 0 || ix >= (erhai_i32_t)iW) continue;
                                erhai_hvx_v vx = *(const erhai_hvx_vu *)(srows[ky] + (erhai_uptr_t)ix * Cp);
                                acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx, wts[ky * 3u + kx]));
                            }
                        }
                    }
                    erhai_hvx_v hf = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(acc);
                    if (act == ERHAI_ML_VIS_ACT_RELU) hf = __builtin_HEXAGON_V6_vmax_hf_128B(hf, vzero_dw);
                    else if (act == ERHAI_ML_VIS_ACT_RELU6) {
                        hf = __builtin_HEXAGON_V6_vmax_hf_128B(hf, vzero_dw);
                        hf = __builtin_HEXAGON_V6_vmin_hf_128B(hf, vsix_dw);
                    }
                    if (do_mask) hf = __builtin_HEXAGON_V6_vand_128B(hf, dw_vmask64);
                    *(erhai_hvx_vu *)(drow + (erhai_uptr_t)ox * Cp + c) = hf;
                }
            }
            if (c + 32u <= Cp) {
                const erhai_hvx_v w0 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)0u * Cp + c);
                const erhai_hvx_v w1 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)1u * Cp + c);
                const erhai_hvx_v w2 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)2u * Cp + c);
                const erhai_hvx_v w3 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)3u * Cp + c);
                const erhai_hvx_v w4 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)4u * Cp + c);
                const erhai_hvx_v w5 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)5u * Cp + c);
                const erhai_hvx_v w6 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)6u * Cp + c);
                const erhai_hvx_v w7 = *(const erhai_hvx_vu *)(j->w_9c + (erhai_uptr_t)7u * Cp + c);
                const erhai_hvx_v w8 = *(const erhai_hvx_v *)dw_w_tap8;
                const erhai_hvx_v vb = j->bias ? *(const erhai_hvx_v *)dw_b_tail : vzero_dw;
                const erhai_u16_t *sr0 = (iy0 >= 0 && iy0 < (erhai_i32_t)iH) ? (j->src + (erhai_uptr_t)iy0 * iW * Cp + c) : (const erhai_u16_t *)0;
                const erhai_u16_t *sr1 = (iy0 + 1 >= 0 && iy0 + 1 < (erhai_i32_t)iH) ? (j->src + (erhai_uptr_t)(iy0 + 1) * iW * Cp + c) : (const erhai_u16_t *)0;
                const erhai_u16_t *sr2 = (iy0 + 2 >= 0 && iy0 + 2 < (erhai_i32_t)iH) ? (j->src + (erhai_uptr_t)(iy0 + 2) * iW * Cp + c) : (const erhai_u16_t *)0;

                for (erhai_u32_t ox = 0u; ox < oW; ++ox) {
                    const erhai_i32_t ix0 = (erhai_i32_t)(ox * sw) - pl;
                    erhai_hvx_v acc = j->bias ? __builtin_HEXAGON_V6_vadd_qf16_mix_128B(vzero_dw, vb) : vzero_dw;
                    if (row_interior && ix0 >= 0 && ix0 + 2 < (erhai_i32_t)iW && ((erhai_u32_t)(iy0 + 2) + 1u < iH || (erhai_u32_t)(ix0 + 2) + 1u < iW)) {
                        const erhai_uptr_t o0 = (erhai_uptr_t)ix0 * Cp;
                        const erhai_uptr_t o1 = o0 + Cp;
                        const erhai_uptr_t o2 = o1 + Cp;
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr0 + o0), w0));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr0 + o1), w1));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr0 + o2), w2));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr1 + o0), w3));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr1 + o1), w4));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr1 + o2), w5));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr2 + o0), w6));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr2 + o1), w7));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(sr2 + o2), w8));
                    } else {
                        const erhai_u16_t *srows[3] = { sr0, sr1, sr2 };
                        const erhai_hvx_v wts[9] = { w0, w1, w2, w3, w4, w5, w6, w7, w8 };
                        for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                            const erhai_i32_t iy = iy0 + (erhai_i32_t)ky;
                            if (!srows[ky]) continue;
                            for (erhai_u32_t kx = 0u; kx < 3u; ++kx) {
                                const erhai_i32_t ix = ix0 + (erhai_i32_t)kx;
                                if (ix < 0 || ix >= (erhai_i32_t)iW) continue;
                                erhai_hvx_v vx;
                                if ((erhai_u32_t)iy + 1u < iH || (erhai_u32_t)ix + 1u < iW) {
                                    vx = *(const erhai_hvx_vu *)(srows[ky] + (erhai_uptr_t)ix * Cp);
                                } else {
                                    erhai_u64_t bx[16] __attribute__((aligned(128)));
                                    const erhai_u64_t *sx = (const erhai_u64_t *)(srows[ky] + (erhai_uptr_t)ix * Cp);
                                    for (erhai_u32_t i = 0u; i < 8u; ++i) bx[i] = sx[i];
                                    for (erhai_u32_t i = 8u; i < 16u; ++i) bx[i] = 0ull;
                                    vx = *(const erhai_hvx_v *)bx;
                                }
                                acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx, wts[ky * 3u + kx]));
                            }
                        }
                    }
                    erhai_hvx_v hf = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(acc);
                    if (act == ERHAI_ML_VIS_ACT_RELU) hf = __builtin_HEXAGON_V6_vmax_hf_128B(hf, vzero_dw);
                    else if (act == ERHAI_ML_VIS_ACT_RELU6) {
                        hf = __builtin_HEXAGON_V6_vmax_hf_128B(hf, vzero_dw);
                        hf = __builtin_HEXAGON_V6_vmin_hf_128B(hf, vsix_dw);
                    }
                    if (dw_has_mask) hf = __builtin_HEXAGON_V6_vand_128B(hf, dw_vmask32);
                    erhai_u64_t bo[16] __attribute__((aligned(128)));
                    *(erhai_hvx_v *)bo = hf;
                    erhai_u64_t *do64 = (erhai_u64_t *)(drow + (erhai_uptr_t)ox * Cp + c);
                    for (erhai_u32_t i = 0u; i < 8u; ++i) do64[i] = bo[i];
                }
            }
        }
        return;
    }
#endif
    for (erhai_u32_t oy = tid; oy < oH; oy += nth) {
        const erhai_i32_t iy0 = (erhai_i32_t)(oy * sh) - pt;
        erhai_u16_t *drow = j->dst + (erhai_uptr_t)oy * oW * Cp;
        for (erhai_u32_t ox = 0u; ox < oW; ++ox) {
            const erhai_i32_t ix0 = (erhai_i32_t)(ox * sw) - pl;
            erhai_u16_t *dp = drow + (erhai_uptr_t)ox * Cp;
            erhai_u32_t c = 0u;
            for (; c < C; ++c) {
                float acc = j->bias ? skel_fp16_to_f32(j->bias[c]) : 0.0f;
                for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                    const erhai_i32_t iy = iy0 + (erhai_i32_t)ky;
                    if (iy < 0 || iy >= (erhai_i32_t)iH) continue;
                    const erhai_u16_t *srow = j->src + (erhai_uptr_t)iy * iW * Cp;
                    for (erhai_u32_t kx = 0u; kx < 3u; ++kx) {
                        const erhai_i32_t ix = ix0 + (erhai_i32_t)kx;
                        if (ix < 0 || ix >= (erhai_i32_t)iW) continue;
                        acc += skel_fp16_to_f32(srow[(erhai_uptr_t)ix * Cp + c]) *
                               skel_fp16_to_f32(j->w_9c[(erhai_uptr_t)(ky * 3u + kx) * Cp + c]);
                    }
                }
                if (act != ERHAI_ML_VIS_ACT_NONE) {
                    acc = vis_apply_act_f32(acc, act, j->clip_min, j->clip_max);
                }
                dp[c] = skel_f32_to_fp16(acc);
            }
            for (erhai_u32_t z = C; z < Cp; ++z) dp[z] = 0u;
        }
    }
}

/* Elementwise Add / Mul / Sub / Act worker */
typedef struct {
    erhai_u32_t        op;
    const erhai_u16_t *a;
    const erhai_u16_t *b;
    erhai_u16_t       *dst;
    erhai_u32_t        pixels;
    erhai_u32_t        C;
    erhai_u32_t        Cp;
    erhai_u32_t        b_is_1x1_c;
    erhai_u32_t        act;
    float              clip_min, clip_max;
} vis_ew_job_t;

static void vis_ew_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_ew_job_t *j = (const vis_ew_job_t *)varg;
    const erhai_u32_t p0 = (j->pixels * tid) / nth;
    const erhai_u32_t p1 = (j->pixels * (tid + 1u)) / nth;
    const erhai_u32_t C = j->C, Cp = j->Cp;
    const erhai_u32_t act = j->act;

#ifdef __hexagon__
    if (j->op == ERHAI_ML_VIS_OP_ADD && !j->b_is_1x1_c &&
        (act == ERHAI_ML_VIS_ACT_NONE || act == ERHAI_ML_VIS_ACT_RELU || act == ERHAI_ML_VIS_ACT_RELU6)) {
        erhai_hvx_v vzero = __builtin_HEXAGON_V6_vd0_128B();
        erhai_hvx_v vsix  = hvx_splat_u16(0x4600u);
        const erhai_u16_t *ap = j->a + (erhai_uptr_t)p0 * Cp;
        const erhai_u16_t *bp = j->b + (erhai_uptr_t)p0 * Cp;
        erhai_u16_t *dp = j->dst + (erhai_uptr_t)p0 * Cp;
        const erhai_u32_t n_elems = (p1 - p0) * Cp;
        erhai_u32_t i = 0u;
        for (; i + 64u <= n_elems; i += 64u) {
            erhai_hvx_v va = *(const erhai_hvx_vu *)(ap + i);
            erhai_hvx_v vb = *(const erhai_hvx_vu *)(bp + i);
            erhai_hvx_v q = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(vzero, va);
            q = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(q, vb);
            erhai_hvx_v hf = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(q);
            if (act == ERHAI_ML_VIS_ACT_RELU) hf = __builtin_HEXAGON_V6_vmax_hf_128B(hf, vzero);
            else if (act == ERHAI_ML_VIS_ACT_RELU6) {
                hf = __builtin_HEXAGON_V6_vmax_hf_128B(hf, vzero);
                hf = __builtin_HEXAGON_V6_vmin_hf_128B(hf, vsix);
            }
            *(erhai_hvx_vu *)(dp + i) = hf;
        }
        for (; i < n_elems; ++i) {
            float v = skel_fp16_to_f32(ap[i]) + skel_fp16_to_f32(bp[i]);
            if (act != ERHAI_ML_VIS_ACT_NONE) v = vis_apply_act_f32(v, act, j->clip_min, j->clip_max);
            dp[i] = skel_f32_to_fp16(v);
        }
        return;
    }
#endif
    for (erhai_u32_t pi = p0; pi < p1; ++pi) {
        const erhai_u16_t *ap = j->a + (erhai_uptr_t)pi * Cp;
        const erhai_u16_t *bp = j->b ? (j->b_is_1x1_c ? j->b : (j->b + (erhai_uptr_t)pi * Cp)) : (const erhai_u16_t *)0;
        erhai_u16_t *dp = j->dst + (erhai_uptr_t)pi * Cp;
        erhai_u32_t c = 0u;
        for (; c < C; ++c) {
            float v = skel_fp16_to_f32(ap[c]);
            if (j->op == ERHAI_ML_VIS_OP_ADD) v += skel_fp16_to_f32(bp[c]);
            else if (j->op == ERHAI_ML_VIS_OP_MUL) v *= skel_fp16_to_f32(bp[c]);
            else if (j->op == ERHAI_ML_VIS_OP_SUB) v -= skel_fp16_to_f32(bp[c]);
            if (act != ERHAI_ML_VIS_ACT_NONE) v = vis_apply_act_f32(v, act, j->clip_min, j->clip_max);
            dp[c] = skel_f32_to_fp16(v);
        }
        for (erhai_u32_t z = C; z < Cp; ++z) dp[z] = 0u;
    }
}

/* GlobalAvgPool worker */
typedef struct {
    const erhai_u16_t *src;
    float             *partial; /* [ERHAI_ML_MAX_THREADS][C] */
    erhai_u32_t        pixels;
    erhai_u32_t        C;
    erhai_u32_t        Cp;
} vis_gap_job_t;

static void vis_gap_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_gap_job_t *j = (const vis_gap_job_t *)varg;
    const erhai_u32_t p0 = (j->pixels * tid) / nth;
    const erhai_u32_t p1 = (j->pixels * (tid + 1u)) / nth;
    float *acc = j->partial + (erhai_uptr_t)tid * j->C;
    for (erhai_u32_t c = 0u; c < j->C; ++c) acc[c] = 0.0f;
    if (p0 >= p1) return;
#ifdef __hexagon__
    if ((j->C & 63u) == 0u && (p1 - p0) <= 64u) {
        erhai_hvx_v vzero = __builtin_HEXAGON_V6_vd0_128B();
        erhai_u16_t tmp[64] __attribute__((aligned(128)));
        for (erhai_u32_t c = 0u; c < j->C; c += 64u) {
            erhai_hvx_v q = vzero;
            for (erhai_u32_t pi = p0; pi < p1; ++pi) {
                erhai_hvx_v vx = *(const erhai_hvx_vu *)(j->src + (erhai_uptr_t)pi * j->Cp + c);
                q = __builtin_HEXAGON_V6_vadd_qf16_mix_128B(q, vx);
            }
            *(erhai_hvx_v *)tmp = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(q);
            for (erhai_u32_t k = 0u; k < 64u; ++k) acc[c + k] = skel_fp16_to_f32(tmp[k]);
        }
        return;
    }
#endif
    for (erhai_u32_t pi = p0; pi < p1; ++pi) {
        const erhai_u16_t *sp = j->src + (erhai_uptr_t)pi * j->Cp;
        for (erhai_u32_t c = 0u; c < j->C; ++c) acc[c] += skel_fp16_to_f32(sp[c]);
    }
}

/* 2D AvgPool / MaxPool worker */
typedef struct {
    erhai_u32_t        is_max;
    const erhai_u16_t *src;
    erhai_u16_t       *dst;
    erhai_u32_t        iH, iW, oH, oW, C, Cp;
    erhai_u32_t        kH, kW, sh, sw, pt, pl;
} vis_pool2d_job_t;

static void vis_pool2d_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_pool2d_job_t *j = (const vis_pool2d_job_t *)varg;
    for (erhai_u32_t oy = tid; oy < j->oH; oy += nth) {
        erhai_u16_t *drow = j->dst + (erhai_uptr_t)oy * j->oW * j->Cp;
        for (erhai_u32_t ox = 0u; ox < j->oW; ++ox) {
            erhai_u16_t *dp = drow + (erhai_uptr_t)ox * j->Cp;
            for (erhai_u32_t c = 0u; c < j->C; ++c) {
                float acc = j->is_max ? -65504.0f : 0.0f;
                erhai_u32_t cnt = 0u;
                for (erhai_u32_t ky = 0u; ky < j->kH; ++ky) {
                    erhai_i32_t iy = (erhai_i32_t)(oy * j->sh + ky) - (erhai_i32_t)j->pt;
                    if (iy < 0 || iy >= (erhai_i32_t)j->iH) continue;
                    for (erhai_u32_t kx = 0u; kx < j->kW; ++kx) {
                        erhai_i32_t ix = (erhai_i32_t)(ox * j->sw + kx) - (erhai_i32_t)j->pl;
                        if (ix < 0 || ix >= (erhai_i32_t)j->iW) continue;
                        float v = skel_fp16_to_f32(j->src[((erhai_uptr_t)iy * j->iW + (erhai_u32_t)ix) * j->Cp + c]);
                        if (j->is_max) {
                            if (v > acc) acc = v;
                        } else {
                            acc += v;
                        }
                        cnt++;
                    }
                }
                if (!j->is_max && cnt > 0u) acc /= (float)cnt;
                dp[c] = skel_f32_to_fp16(acc);
            }
            for (erhai_u32_t z = j->C; z < j->Cp; ++z) dp[z] = 0u;
        }
    }
}

/* Linear / GEMV worker (for M=1 classifier or scalar PW1x1 fallback) */
typedef struct {
    const erhai_u16_t *x;
    const erhai_u16_t *w; /* [N, K] */
    const erhai_u16_t *b;
    erhai_u16_t       *y;
    erhai_u32_t        M, K, Kp, N, Np;
    erhai_u32_t        act;
    float              clip_min, clip_max;
} vis_linear_job_t;

static void vis_linear_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_linear_job_t *j = (const vis_linear_job_t *)varg;
    if (j->M == 1u) {
        const erhai_u32_t n0 = (j->N * tid) / nth;
        const erhai_u32_t n1 = (j->N * (tid + 1u)) / nth;
        for (erhai_u32_t n = n0; n < n1; ++n) {
            const erhai_u16_t *wr = j->w + (erhai_uptr_t)n * j->K;
            float acc = j->b ? skel_fp16_to_f32(j->b[n]) : 0.0f;
            erhai_u32_t k = 0u;
#ifdef __hexagon__
            if (j->K >= 64u) {
                erhai_hvx_v vq = __builtin_HEXAGON_V6_vd0_128B();
                for (; k + 64u <= j->K; k += 64u) {
                    erhai_hvx_v vx = *(const erhai_hvx_vu *)(j->x + k);
                    erhai_hvx_v vw = *(const erhai_hvx_vu *)(wr + k);
                    vq = __builtin_HEXAGON_V6_vadd_qf16_128B(vq, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(vx, vw));
                }
                erhai_u16_t tmp[64] __attribute__((aligned(128)));
                *(erhai_hvx_v *)tmp = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(vq);
                for (erhai_u32_t t = 0u; t < 64u; ++t) acc += skel_fp16_to_f32(tmp[t]);
            }
#endif
            for (; k < j->K; ++k) {
                acc += skel_fp16_to_f32(j->x[k]) * skel_fp16_to_f32(wr[k]);
            }
            if (j->act != ERHAI_ML_VIS_ACT_NONE) acc = vis_apply_act_f32(acc, j->act, j->clip_min, j->clip_max);
            j->y[n] = skel_f32_to_fp16(acc);
        }
        if (tid == 0u) {
            for (erhai_u32_t z = j->N; z < j->Np; ++z) j->y[z] = 0u;
        }
    } else {
        const erhai_u32_t m0 = (j->M * tid) / nth;
        const erhai_u32_t m1 = (j->M * (tid + 1u)) / nth;
        for (erhai_u32_t m = m0; m < m1; ++m) {
            const erhai_u16_t *xr = j->x + (erhai_uptr_t)m * j->Kp;
            erhai_u16_t *yr = j->y + (erhai_uptr_t)m * j->Np;
            for (erhai_u32_t n = 0u; n < j->N; ++n) {
                const erhai_u16_t *wr = j->w + (erhai_uptr_t)n * j->K;
                float acc = j->b ? skel_fp16_to_f32(j->b[n]) : 0.0f;
                for (erhai_u32_t k = 0u; k < j->K; ++k) {
                    acc += skel_fp16_to_f32(xr[k]) * skel_fp16_to_f32(wr[k]);
                }
                if (j->act != ERHAI_ML_VIS_ACT_NONE) acc = vis_apply_act_f32(acc, j->act, j->clip_min, j->clip_max);
                yr[n] = skel_f32_to_fp16(acc);
            }
            for (erhai_u32_t z = j->N; z < j->Np; ++z) yr[z] = 0u;
        }
    }
}

/* Scalar Conv3x3 fallback worker (for host tests or DISABLE_HMX) */
typedef struct {
    const erhai_u16_t *src;
    const erhai_u16_t *w_oihw;
    const erhai_u16_t *bias;
    erhai_u16_t       *dst;
    erhai_u32_t        iH, iW, iC, iCp, oH, oW, oC, oCp;
    erhai_u32_t        sh, sw, pt, pl, act;
    float              clip_min, clip_max;
} vis_conv3x3_scalar_job_t;

static void vis_conv3x3_scalar_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_conv3x3_scalar_job_t *j = (const vis_conv3x3_scalar_job_t *)varg;
    for (erhai_u32_t oy = tid; oy < j->oH; oy += nth) {
        const erhai_i32_t iy0 = (erhai_i32_t)(oy * j->sh) - (erhai_i32_t)j->pt;
        erhai_u16_t *drow = j->dst + (erhai_uptr_t)oy * j->oW * j->oCp;
        for (erhai_u32_t ox = 0u; ox < j->oW; ++ox) {
            const erhai_i32_t ix0 = (erhai_i32_t)(ox * j->sw) - (erhai_i32_t)j->pl;
            erhai_u16_t *dp = drow + (erhai_uptr_t)ox * j->oCp;
            for (erhai_u32_t co = 0u; co < j->oC; ++co) {
                float acc = j->bias ? skel_fp16_to_f32(j->bias[co]) : 0.0f;
                const erhai_u16_t *wc = j->w_oihw + (erhai_uptr_t)co * j->iC * 9u;
                for (erhai_u32_t ky = 0u; ky < 3u; ++ky) {
                    const erhai_i32_t iy = iy0 + (erhai_i32_t)ky;
                    if (iy < 0 || iy >= (erhai_i32_t)j->iH) continue;
                    for (erhai_u32_t kx = 0u; kx < 3u; ++kx) {
                        const erhai_i32_t ix = ix0 + (erhai_i32_t)kx;
                        if (ix < 0 || ix >= (erhai_i32_t)j->iW) continue;
                        const erhai_u16_t *px = j->src + ((erhai_uptr_t)iy * j->iW + (erhai_u32_t)ix) * j->iCp;
                        const erhai_u32_t tap = ky * 3u + kx;
                        for (erhai_u32_t ci = 0u; ci < j->iC; ++ci) {
                            acc += skel_fp16_to_f32(px[ci]) * skel_fp16_to_f32(wc[(erhai_uptr_t)ci * 9u + tap]);
                        }
                    }
                }
                if (j->act != ERHAI_ML_VIS_ACT_NONE) acc = vis_apply_act_f32(acc, j->act, j->clip_min, j->clip_max);
                dp[co] = skel_f32_to_fp16(acc);
            }
            for (erhai_u32_t z = j->oC; z < j->oCp; ++z) dp[z] = 0u;
        }
    }
}

/* Upsample Nearest / Resize Bilinear worker */
typedef struct {
    erhai_u32_t        is_bilinear;
    erhai_u32_t        align_corners;
    const erhai_u16_t *src;
    erhai_u16_t       *dst;
    erhai_u32_t        iH, iW, oH, oW, C, Cp;
} vis_resize_job_t;

static void vis_resize_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_resize_job_t *j = (const vis_resize_job_t *)varg;
    const erhai_u32_t px_bytes = j->Cp * 2u;
    const int scale2x = (!j->is_bilinear && j->oH == j->iH * 2u && j->oW == j->iW * 2u);
    const float x_scale = (j->align_corners && j->oW > 1u)
        ? (float)(j->iW - 1u) / (float)(j->oW - 1u)
        : (float)j->iW / (float)j->oW;
    const float y_scale = (j->align_corners && j->oH > 1u)
        ? (float)(j->iH - 1u) / (float)(j->oH - 1u)
        : (float)j->iH / (float)j->oH;
#ifdef __hexagon__
    erhai_u16_t rz_mask32[64] __attribute__((aligned(128)));
    erhai_hvx_v rz_vmask32 = __builtin_HEXAGON_V6_vd0_128B();
    const int rz_has_mask = (j->C < j->Cp);
    if (rz_has_mask && j->is_bilinear) {
        erhai_u32_t rem = j->C & 31u;
        for (erhai_u32_t k = 0u; k < 64u; ++k) rz_mask32[k] = (k < rem) ? 0xFFFFu : 0u;
        rz_vmask32 = *(const erhai_hvx_v *)rz_mask32;
    }
#endif
    for (erhai_u32_t oy = tid; oy < j->oH; oy += nth) {
        erhai_u16_t *drow = j->dst + (erhai_uptr_t)oy * j->oW * j->Cp;
        if (scale2x) {
            const erhai_u16_t *srow = j->src + (erhai_uptr_t)(oy >> 1) * j->iW * j->Cp;
#ifdef __hexagon__
            if (j->Cp == 32u) {
                erhai_u32_t lo64_arr[32] __attribute__((aligned(128)));
                for (erhai_u32_t k = 0u; k < 32u; ++k) lo64_arr[k] = (k < 16u) ? 0xFFFFFFFFu : 0u;
                const erhai_hvx_v vlo64 = *(const erhai_hvx_v *)lo64_arr;
                for (erhai_u32_t ix = 0u; ix < j->iW; ++ix) {
                    const erhai_u8_t *sp8 = (const erhai_u8_t *)(srow + (erhai_uptr_t)ix * 32u);
                    erhai_hvx_v vs = *(const erhai_hvx_v *)((erhai_uptr_t)sp8 & ~(erhai_uptr_t)127u);
                    if (((erhai_uptr_t)sp8) & 64u) vs = __builtin_HEXAGON_V6_vror_128B(vs, 64);
                    vs = __builtin_HEXAGON_V6_vand_128B(vs, vlo64);
                    *(erhai_hvx_v *)(drow + (erhai_uptr_t)(ix * 2u) * 32u) =
                        __builtin_HEXAGON_V6_vor_128B(vs, __builtin_HEXAGON_V6_vror_128B(vs, 64));
                }
                continue;
            }
#endif
            for (erhai_u32_t ix = 0u; ix < j->iW; ++ix) {
                const erhai_u16_t *sp = srow + (erhai_uptr_t)ix * j->Cp;
                erhai_u16_t *dp0 = drow + (erhai_uptr_t)(ix * 2u) * j->Cp;
                vis_copy_fast(dp0, sp, px_bytes);
                vis_copy_fast(dp0 + j->Cp, sp, px_bytes);
            }
        } else if (!j->is_bilinear) {
            erhai_u32_t iy = (oy * j->iH) / j->oH;
            if (iy >= j->iH) iy = j->iH - 1u;
            const erhai_u16_t *srow = j->src + (erhai_uptr_t)iy * j->iW * j->Cp;
            for (erhai_u32_t ox = 0u; ox < j->oW; ++ox) {
                erhai_u32_t ix = (ox * j->iW) / j->oW;
                if (ix >= j->iW) ix = j->iW - 1u;
                vis_copy_fast(drow + (erhai_uptr_t)ox * j->Cp, srow + (erhai_uptr_t)ix * j->Cp, px_bytes);
            }
        } else {
            float fy = j->align_corners && j->oH > 1u
                ? (float)oy * y_scale
                : ((float)oy + 0.5f) * y_scale - 0.5f;
            if (fy < 0.0f) fy = 0.0f;
            if (fy > (float)(j->iH - 1u)) fy = (float)(j->iH - 1u);
            erhai_u32_t y0 = (erhai_u32_t)fy;
            erhai_u32_t y1 = (y0 + 1u < j->iH) ? (y0 + 1u) : y0;
            float wy = fy - (float)y0;
            float wy0 = 1.0f - wy;
            const erhai_u16_t *sr0 = j->src + (erhai_uptr_t)y0 * j->iW * j->Cp;
            const erhai_u16_t *sr1 = j->src + (erhai_uptr_t)y1 * j->iW * j->Cp;
#ifdef __hexagon__
            if (j->Cp >= 32u) {
                for (erhai_u32_t ox = 0u; ox < j->oW; ++ox) {
                    float fx = j->align_corners && j->oW > 1u
                        ? (float)ox * x_scale
                        : ((float)ox + 0.5f) * x_scale - 0.5f;
                    if (fx < 0.0f) fx = 0.0f;
                    if (fx > (float)(j->iW - 1u)) fx = (float)(j->iW - 1u);
                    erhai_u32_t x0 = (erhai_u32_t)fx;
                    erhai_u32_t x1 = (x0 + 1u < j->iW) ? (x0 + 1u) : x0;
                    float wx = fx - (float)x0;
                    erhai_hvx_v vw00 = hvx_splat_u16(skel_f32_to_fp16(wy0 * (1.0f - wx)));
                    erhai_hvx_v vw01 = hvx_splat_u16(skel_f32_to_fp16(wy0 * wx));
                    erhai_hvx_v vw10 = hvx_splat_u16(skel_f32_to_fp16(wy * (1.0f - wx)));
                    erhai_hvx_v vw11 = hvx_splat_u16(skel_f32_to_fp16(wy * wx));
                    const erhai_u16_t *p00 = sr0 + (erhai_uptr_t)x0 * j->Cp;
                    const erhai_u16_t *p01 = sr0 + (erhai_uptr_t)x1 * j->Cp;
                    const erhai_u16_t *p10 = sr1 + (erhai_uptr_t)x0 * j->Cp;
                    const erhai_u16_t *p11 = sr1 + (erhai_uptr_t)x1 * j->Cp;
                    erhai_u16_t *dp = drow + (erhai_uptr_t)ox * j->Cp;
                    erhai_u32_t c = 0u;
                    for (; c + 64u <= j->Cp; c += 64u) {
                        erhai_hvx_v acc = __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(p00 + c), vw00);
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(p01 + c), vw01));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(p10 + c), vw10));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(*(const erhai_hvx_vu *)(p11 + c), vw11));
                        *(erhai_hvx_vu *)(dp + c) = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(acc);
                    }
                    if (c + 32u <= j->Cp) {
#define VIS_LD64_LO(ptr) ((((erhai_uptr_t)(ptr)) & 64u) ? \
    __builtin_HEXAGON_V6_vror_128B(*(const erhai_hvx_v *)((erhai_uptr_t)(ptr) & ~(erhai_uptr_t)127u), 64) : \
    *(const erhai_hvx_v *)(ptr))
                        erhai_hvx_v v00 = VIS_LD64_LO(p00 + c);
                        erhai_hvx_v v01 = VIS_LD64_LO(p01 + c);
                        erhai_hvx_v v10 = VIS_LD64_LO(p10 + c);
                        erhai_hvx_v v11 = VIS_LD64_LO(p11 + c);
#undef VIS_LD64_LO
                        erhai_hvx_v acc = __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(v00, vw00);
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(v01, vw01));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(v10, vw10));
                        acc = __builtin_HEXAGON_V6_vadd_qf16_128B(acc, __builtin_HEXAGON_V6_vmpy_qf16_hf_128B(v11, vw11));
                        erhai_hvx_v hf = __builtin_HEXAGON_V6_vconv_hf_qf16_128B(acc);
                        if (rz_has_mask) hf = __builtin_HEXAGON_V6_vand_128B(hf, rz_vmask32);
                        erhai_u8_t *dp8 = (erhai_u8_t *)(dp + c);
                        if ((((erhai_uptr_t)dp8) & 127u) == 0u) {
                            hvx_store_lo64(dp8, hf);
                        } else {
                            hvx_store_hi64(dp8 - 64u, __builtin_HEXAGON_V6_vror_128B(hf, 64));
                        }
                    }
                }
                continue;
            }
#endif
            vis_zero_fast(drow, j->oW * px_bytes);
            for (erhai_u32_t ox = 0u; ox < j->oW; ++ox) {
                float fx = j->align_corners && j->oW > 1u
                    ? (float)ox * x_scale
                    : ((float)ox + 0.5f) * x_scale - 0.5f;
                if (fx < 0.0f) fx = 0.0f;
                if (fx > (float)(j->iW - 1u)) fx = (float)(j->iW - 1u);
                erhai_u32_t x0 = (erhai_u32_t)fx;
                erhai_u32_t x1 = (x0 + 1u < j->iW) ? (x0 + 1u) : x0;
                float wx = fx - (float)x0;
                const erhai_u16_t *p00 = sr0 + (erhai_uptr_t)x0 * j->Cp;
                const erhai_u16_t *p01 = sr0 + (erhai_uptr_t)x1 * j->Cp;
                const erhai_u16_t *p10 = sr1 + (erhai_uptr_t)x0 * j->Cp;
                const erhai_u16_t *p11 = sr1 + (erhai_uptr_t)x1 * j->Cp;
                erhai_u16_t *dp = drow + (erhai_uptr_t)ox * j->Cp;
                float w00 = wy0 * (1.0f - wx);
                float w01 = wy0 * wx;
                float w10 = wy * (1.0f - wx);
                float w11 = wy * wx;
                for (erhai_u32_t c = 0u; c < j->C; ++c) {
                    float v = w00 * skel_fp16_to_f32(p00[c]) + w01 * skel_fp16_to_f32(p01[c]) +
                              w10 * skel_fp16_to_f32(p10[c]) + w11 * skel_fp16_to_f32(p11[c]);
                    dp[c] = skel_f32_to_fp16(v);
                }
            }
        }
    }
}

/* Channel-axis Concat worker */
typedef struct {
    const erhai_u16_t *a;
    const erhai_u16_t *b;
    erhai_u16_t       *dst;
    erhai_u32_t        pixels;
    erhai_u32_t        c0, cp0, c1, cp1, cp_out;
} vis_concat_job_t;

static void vis_concat_worker(void *varg, erhai_u32_t tid, erhai_u32_t nth)
{
    const vis_concat_job_t *j = (const vis_concat_job_t *)varg;
    const erhai_u32_t p0 = (j->pixels * tid) / nth;
    const erhai_u32_t p1 = (j->pixels * (tid + 1u)) / nth;
    const erhai_u32_t b0 = j->c0 * 2u, b1 = j->c1 * 2u;
    const erhai_u32_t z_start = j->c0 + j->c1;
#ifdef __hexagon__
    if (j->cp_out == 32u && (j->c0 & 3u) == 0u && (j->c1 & 3u) == 0u && j->c0 + j->c1 <= 32u) {
        const erhai_u32_t q0 = j->c0 >> 2, q1 = j->c1 >> 2;
        erhai_u32_t pi = p0;
        if ((pi & 1u) && pi < p1) {
            erhai_u64_t tmp[16] __attribute__((aligned(128)));
            *(erhai_hvx_v *)tmp = __builtin_HEXAGON_V6_vd0_128B();
            const erhai_u64_t *sa = (const erhai_u64_t *)(j->a + (erhai_uptr_t)pi * j->cp0);
            const erhai_u64_t *sb = (const erhai_u64_t *)(j->b + (erhai_uptr_t)pi * j->cp1);
            for (erhai_u32_t k = 0u; k < q0; ++k) tmp[k] = sa[k];
            for (erhai_u32_t k = 0u; k < q1; ++k) tmp[q0 + k] = sb[k];
            erhai_u8_t *dp8 = (erhai_u8_t *)(j->dst + (erhai_uptr_t)pi * 32u);
            hvx_store_hi64(dp8 - 64u, __builtin_HEXAGON_V6_vror_128B(*(const erhai_hvx_v *)tmp, 64));
            ++pi;
        }
        for (; pi + 1u < p1; pi += 2u) {
            erhai_u64_t tmp[16] __attribute__((aligned(128)));
            *(erhai_hvx_v *)tmp = __builtin_HEXAGON_V6_vd0_128B();
            const erhai_u64_t *sa0 = (const erhai_u64_t *)(j->a + (erhai_uptr_t)pi * j->cp0);
            const erhai_u64_t *sb0 = (const erhai_u64_t *)(j->b + (erhai_uptr_t)pi * j->cp1);
            const erhai_u64_t *sa1 = (const erhai_u64_t *)(j->a + (erhai_uptr_t)(pi + 1u) * j->cp0);
            const erhai_u64_t *sb1 = (const erhai_u64_t *)(j->b + (erhai_uptr_t)(pi + 1u) * j->cp1);
            for (erhai_u32_t k = 0u; k < q0; ++k) { tmp[k] = sa0[k]; tmp[8u + k] = sa1[k]; }
            for (erhai_u32_t k = 0u; k < q1; ++k) { tmp[q0 + k] = sb0[k]; tmp[8u + q0 + k] = sb1[k]; }
            *(erhai_hvx_v *)(j->dst + (erhai_uptr_t)pi * 32u) = *(const erhai_hvx_v *)tmp;
        }
        if (pi < p1) {
            erhai_u64_t tmp[16] __attribute__((aligned(128)));
            *(erhai_hvx_v *)tmp = __builtin_HEXAGON_V6_vd0_128B();
            const erhai_u64_t *sa = (const erhai_u64_t *)(j->a + (erhai_uptr_t)pi * j->cp0);
            const erhai_u64_t *sb = (const erhai_u64_t *)(j->b + (erhai_uptr_t)pi * j->cp1);
            for (erhai_u32_t k = 0u; k < q0; ++k) tmp[k] = sa[k];
            for (erhai_u32_t k = 0u; k < q1; ++k) tmp[q0 + k] = sb[k];
            hvx_store_lo64(j->dst + (erhai_uptr_t)pi * 32u, *(const erhai_hvx_v *)tmp);
        }
        return;
    }
    if (j->c0 == 32u && j->c1 == 32u && j->cp0 == 32u && j->cp1 == 32u && j->cp_out == 64u) {
        erhai_u32_t lo64_arr[32] __attribute__((aligned(128)));
        for (erhai_u32_t k = 0u; k < 32u; ++k) lo64_arr[k] = (k < 16u) ? 0xFFFFFFFFu : 0u;
        const erhai_hvx_v vlo64 = *(const erhai_hvx_v *)lo64_arr;
        for (erhai_u32_t pi = p0; pi < p1; ++pi) {
            const erhai_u8_t *ap8 = (const erhai_u8_t *)(j->a + (erhai_uptr_t)pi * 32u);
            const erhai_u8_t *bp8 = (const erhai_u8_t *)(j->b + (erhai_uptr_t)pi * 32u);
            erhai_hvx_v va = *(const erhai_hvx_v *)((erhai_uptr_t)ap8 & ~(erhai_uptr_t)127u);
            if (((erhai_uptr_t)ap8) & 64u) va = __builtin_HEXAGON_V6_vror_128B(va, 64);
            erhai_hvx_v vb = *(const erhai_hvx_v *)((erhai_uptr_t)bp8 & ~(erhai_uptr_t)127u);
            if (((erhai_uptr_t)bp8) & 64u) vb = __builtin_HEXAGON_V6_vror_128B(vb, 64);
            va = __builtin_HEXAGON_V6_vand_128B(va, vlo64);
            vb = __builtin_HEXAGON_V6_vror_128B(__builtin_HEXAGON_V6_vand_128B(vb, vlo64), 64);
            *(erhai_hvx_v *)(j->dst + (erhai_uptr_t)pi * 64u) = __builtin_HEXAGON_V6_vor_128B(va, vb);
        }
        return;
    }
#endif
    for (erhai_u32_t pi = p0; pi < p1; ++pi) {
        const erhai_u16_t *ap = j->a + (erhai_uptr_t)pi * j->cp0;
        const erhai_u16_t *bp = j->b + (erhai_uptr_t)pi * j->cp1;
        erhai_u16_t *dp = j->dst + (erhai_uptr_t)pi * j->cp_out;
        vis_copy_fast(dp, ap, b0);
        vis_copy_fast(dp + j->c0, bp, b1);
        if (z_start < j->cp_out) vis_zero_fast(dp + z_start, (j->cp_out - z_start) * 2u);
    }
}

static float g_vis_gap_partial[ERHAI_ML_MAX_THREADS * 2048u];
static float g_vis_sm_buf[2048u];

static int handle_vision_f16_exec(const erhai_ml_vis_plan_t *plan,
                                  const erhai_u16_t *in_f16, erhai_u32_t in_bytes,
                                  const erhai_u8_t *wts_blob, erhai_u32_t wts_bytes,
                                  erhai_u16_t *scratch, erhai_u32_t scratch_bytes,
                                  erhai_u16_t *out_f16, erhai_u32_t out_bytes,
                                  erhai_ml_stats_t *st, erhai_u32_t stats_bytes)
{
    if (!plan || plan->num_ops == 0u || plan->num_ops > ERHAI_ML_VIS_MAX_OPS ||
        plan->num_slots == 0u || plan->num_slots > ERHAI_ML_VIS_MAX_TENSORS ||
        plan->in_slot >= plan->num_slots || plan->out_slot >= plan->num_slots) {
        return -2;
    }

    const erhai_u32_t in_rs = plan->in_row_stride_elems ? plan->in_row_stride_elems : plan->in_W;
    const erhai_u32_t in_ps = plan->in_plane_stride_elems ? plan->in_plane_stride_elems : (plan->in_H * in_rs);
    const erhai_u32_t out_rs = plan->out_row_stride_elems ? plan->out_row_stride_elems : plan->out_W;
    const erhai_u32_t out_ps = plan->out_plane_stride_elems ? plan->out_plane_stride_elems : (plan->out_H * out_rs);

    const erhai_u64_t need_in_bytes = plan->in_is_nchw
        ? (erhai_u64_t)plan->in_C * in_ps * 2ull
        : (erhai_u64_t)plan->in_H * plan->in_W * plan->in_C * 2ull;
    const erhai_u64_t need_out_bytes = plan->out_is_nchw
        ? (erhai_u64_t)plan->out_C * out_ps * 2ull
        : (erhai_u64_t)plan->out_H * plan->out_W * plan->out_C * 2ull;
    if (need_in_bytes > in_bytes || need_out_bytes > out_bytes) return -2;

    /* Validate all ops up front */
    for (erhai_u32_t oi = 0u; oi < plan->num_ops; ++oi) {
        const erhai_ml_vis_op_t *op = &plan->ops[oi];
        if (op->in0 >= plan->num_slots || op->out >= plan->num_slots) return -2;
        if (op->in1 != ERHAI_ML_VIS_SLOT_NONE && op->in1 >= plan->num_slots) return -2;
        if (op->has_bias && ((erhai_u64_t)op->b_off + (erhai_u64_t)op->out_C * 2ull > wts_bytes)) return -2;
    }

    skel_zero(st, (erhai_u32_t)sizeof(*st));
    erhai_u64_t c0 = skel_read_cycles();
    erhai_u64_t t0 = skel_read_hw_ticks();

    ml_ctx_ensure_open(&g_ml_ctx);
    g_ml_ctx.mlp_cache_valid = 0u;

    const int use_hmx = ((plan->flags & ERHAI_ML_FLAG_DISABLE_HMX) == 0u) &&
                        g_ml_ctx.hmx_ready && g_ml_ctx.vtcm_ptr;
    erhai_u32_t req_nth = plan->num_threads ? plan->num_threads : ERHAI_ML_MAX_THREADS;
    if (req_nth > ERHAI_ML_MAX_THREADS) req_nth = ERHAI_ML_MAX_THREADS;

    /* Allocate tensor slots in 8 MiB VTCM (smallest-first so hot feature maps stay in VTCM, reserving 1.25 MiB for HMX workspace) */
    erhai_u16_t *slots[ERHAI_ML_VIS_MAX_TENSORS];
    skel_zero(slots, (erhai_u32_t)sizeof(slots));
    erhai_uptr_t vtcm_cur = 0u, vtcm_slot_lim = 0u, vtcm_ws_base = 0u, vtcm_end = 0u;
    if (use_hmx) {
        erhai_uptr_t vb = ml_align2048((erhai_uptr_t)g_ml_ctx.vtcm_ptr);
        vtcm_end = (erhai_uptr_t)g_ml_ctx.vtcm_ptr + g_ml_ctx.vtcm_bytes;
        if (vtcm_end > vb + 1280u * 1024u) {
            vtcm_cur = vb;
            vtcm_slot_lim = vtcm_end - 1280u * 1024u;
        }
    }
    erhai_uptr_t ddr_cur = ((erhai_uptr_t)scratch + 63u) & ~(erhai_uptr_t)63u;
    erhai_uptr_t ddr_end = (erhai_uptr_t)scratch + scratch_bytes;
    erhai_u32_t order[ERHAI_ML_VIS_MAX_TENSORS];
    for (erhai_u32_t s = 0u; s < plan->num_slots; ++s) order[s] = s;
    for (erhai_u32_t i = 0u; i < plan->num_slots; ++i) {
        for (erhai_u32_t j = i + 1u; j < plan->num_slots; ++j) {
            if (plan->slot_elems[order[j]] < plan->slot_elems[order[i]]) {
                erhai_u32_t tmp = order[i]; order[i] = order[j]; order[j] = tmp;
            }
        }
    }
    for (erhai_u32_t oi = 0u; oi < plan->num_slots; ++oi) {
        erhai_u32_t s = order[oi];
        erhai_u32_t bytes = (plan->slot_elems[s] * 2u + 2047u) & ~2047u;
        if (bytes == 0u) bytes = 2048u;
        if (vtcm_cur != 0u && vtcm_cur + bytes <= vtcm_slot_lim) {
            slots[s] = (erhai_u16_t *)vtcm_cur;
            vtcm_cur += bytes;
        } else if (ddr_cur + bytes <= ddr_end) {
            slots[s] = (erhai_u16_t *)ddr_cur;
            ddr_cur += bytes;
        } else {
            return -2;
        }
    }
    vtcm_ws_base = ml_align2048(vtcm_cur ? vtcm_cur : (use_hmx ? ml_align2048((erhai_uptr_t)g_ml_ctx.vtcm_ptr) : 0u));
    const erhai_u32_t ws_bytes = (use_hmx && vtcm_end > vtcm_ws_base) ? (erhai_u32_t)(vtcm_end - vtcm_ws_base) : 0u;

    int hmx_locked = 0;
    if (use_hmx && ws_bytes >= 64u * 1024u) {
        if (ml_hmx_lock(&g_ml_ctx) == 0) hmx_locked = 1;
    }

    int main_hvx = skel_hvx_lock(0u);
    ml_pool_enter_busy(&g_ml_ctx, req_nth);
    const int do_prof = ((plan->flags & ERHAI_ML_FLAG_PROFILE) != 0u);
    erhai_u64_t prof_cyc[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    erhai_u64_t pc0 = do_prof ? skel_read_cycles() : 0ull;

    /* Check if op[0] is Conv3x3 with in_C==3 NCHW that can read in_f16 directly (skipping NHWC32 convert) */
    int direct_nchw_op0 = 0;
    if (hmx_locked && plan->in_is_nchw && plan->in_C == 3u &&
        plan->ops[0].op == ERHAI_ML_VIS_OP_CONV3X3 && plan->ops[0].in0 == plan->in_slot &&
        plan->ops[0].in_C == 3u && plan->ops[0].w_hmx_off != 0u) {
        int other_reader = 0;
        for (erhai_u32_t oi = 1u; oi < plan->num_ops; ++oi) {
            if (plan->ops[oi].in0 == plan->in_slot || plan->ops[oi].in1 == plan->in_slot) {
                other_reader = 1; break;
            }
            if (plan->ops[oi].out == plan->in_slot) break;
        }
        if (!other_reader) direct_nchw_op0 = 1;
    }

    /* 1. Convert input -> in_slot NHWC32 */
    if (!direct_nchw_op0) {
        erhai_u32_t cp = vis_cpad32(plan->in_C);
        if (plan->in_is_nchw) {
            vis_nchw_to_nhwc_job_t j;
            j.src_nchw = in_f16;
            j.dst_nhwc32 = slots[plan->in_slot];
            j.H = plan->in_H;
            j.W = plan->in_W;
            j.C = plan->in_C;
            j.C_pad = cp;
            j.row_stride = in_rs;
            j.plane_stride = in_ps;
            ml_pool_dispatch(&g_ml_ctx, vis_nchw_to_nhwc_worker, &j, req_nth);
        } else {
            erhai_u32_t pixels = plan->in_H * plan->in_W;
            for (erhai_u32_t p = 0u; p < pixels; ++p) {
                erhai_u16_t *dp = slots[plan->in_slot] + (erhai_uptr_t)p * cp;
                skel_copy(dp, in_f16 + (erhai_uptr_t)p * plan->in_C, plan->in_C * 2u);
                for (erhai_u32_t z = plan->in_C; z < cp; ++z) dp[z] = 0u;
            }
        }
    }

    if (do_prof) prof_cyc[0] += skel_read_cycles() - pc0;
    erhai_u32_t total_hmx_tiles = 0u;
    int rc_ret = 0;
    const void *a_ptrs[128];

    /* 2. Execute Vision DAG ops */
    for (erhai_u32_t oi = 0u; oi < plan->num_ops; ++oi) {
        const erhai_ml_vis_op_t *op = &plan->ops[oi];
        const erhai_u16_t *src0 = slots[op->in0];
        const erhai_u16_t *src1 = (op->in1 != ERHAI_ML_VIS_SLOT_NONE) ? slots[op->in1] : (const erhai_u16_t *)0;
        erhai_u16_t *dst = slots[op->out];
        const erhai_u16_t *bias = op->has_bias ? (const erhai_u16_t *)(wts_blob + op->b_off) : (const erhai_u16_t *)0;

        if (op->op == ERHAI_ML_VIS_OP_PW1X1 || op->op == ERHAI_ML_VIS_OP_CONV3X3) {
            const erhai_u32_t is_3x3 = (op->op == ERHAI_ML_VIS_OP_CONV3X3);
            const erhai_u32_t M = op->out_H * op->out_W;
            const erhai_u32_t K = op->in_C;
            const erhai_u32_t Kp = vis_cpad32(K);
            const erhai_u32_t N = op->out_C;
            const erhai_u32_t Np = vis_cpad32(N);
            const erhai_u32_t kt_eff = is_3x3
                ? ((K <= 3u) ? 1u : (9u * ((K + 31u) >> 5)))
                : ((K + 31u) >> 5);
            const erhai_u32_t nt_cnt = (N + 31u) >> 5;
            const erhai_u32_t wb = is_3x3
                ? erhai_ml_conv3x3_hmx_weight_bytes(K, N)
                : erhai_ml_linear_hmx_weight_bytes(K, N);
            const erhai_u32_t nt_w_bytes = kt_eff * 2048u;

            if (hmx_locked && op->w_hmx_off != 0u && kt_eff <= 128u &&
                (erhai_u64_t)op->w_hmx_off + wb <= wts_bytes &&
                ws_bytes >= 2048u + nt_w_bytes + (kt_eff + nt_cnt) * 2048u) {
                /* HMX 32x32 FP16 tiled strip execution inside VTCM */
                erhai_u32_t *bias256 = (erhai_u32_t *)vtcm_ws_base;
                erhai_u8_t  *w_vtcm  = (erhai_u8_t *)(vtcm_ws_base + 2048u);
                const int fit_all_w = (2048u + wb + (kt_eff + nt_cnt) * 2048u <= ws_bytes);
                erhai_u32_t w_res_bytes = fit_all_w ? ((wb + 2047u) & ~2047u) : ((nt_w_bytes + 2047u) & ~2047u);
                erhai_u8_t *tile_ws = w_vtcm + w_res_bytes;
                erhai_u32_t tile_ws_bytes = ws_bytes - 2048u - w_res_bytes;
                erhai_u32_t bytes_per_mt = (kt_eff + nt_cnt) * 2048u;
                erhai_u32_t max_batch_mt = tile_ws_bytes / bytes_per_mt;
                if (max_batch_mt == 0u) max_batch_mt = 1u;
                if (max_batch_mt > 64u) max_batch_mt = 64u;

                if (fit_all_w) {
                    if (do_prof) pc0 = skel_read_cycles();
                    if (wb >= 16384u) {
                        vis_copy_job_t cj = { w_vtcm, wts_blob + op->w_hmx_off, wb };
                        ml_pool_dispatch(&g_ml_ctx, vis_copy_worker, &cj, req_nth);
                    } else {
                        skel_copy(w_vtcm, wts_blob + op->w_hmx_off, wb);
                    }
                    if (do_prof) prof_cyc[1] += skel_read_cycles() - pc0;
                }

                const int hw_relu = (op->act == ERHAI_ML_VIS_ACT_RELU || op->act == ERHAI_ML_VIS_ACT_RELU6);
                const erhai_u32_t cvt_ctrl = hw_relu ? 0u : ERHAI_HMX_CVT_LINEAR_CLEAR;
                const erhai_u32_t post_act = (op->act == ERHAI_ML_VIS_ACT_RELU) ? ERHAI_ML_VIS_ACT_NONE : op->act;

                const erhai_u32_t total_mt = (M + 31u) >> 5;
                for (erhai_u32_t mt0 = 0u; mt0 < total_mt; mt0 += max_batch_mt) {
                    erhai_u32_t batch_mt = (mt0 + max_batch_mt <= total_mt) ? max_batch_mt : (total_mt - mt0);
                    erhai_u32_t m_start = mt0 * 32u;
                    erhai_u32_t m_cnt = (m_start + batch_mt * 32u <= M) ? (batch_mt * 32u) : (M - m_start);
                    erhai_u8_t *act_tiles = tile_ws;
                    erhai_u8_t *out_tiles = act_tiles + (erhai_uptr_t)batch_mt * kt_eff * 2048u;

                    if (do_prof) pc0 = skel_read_cycles();
                    if (is_3x3) {
                        vis_conv3x3_pack_job_t pj;
                        pj.src = (oi == 0u && direct_nchw_op0) ? in_f16 : src0;
                        pj.dst_tiles = act_tiles;
                        pj.in_H = op->in_H;
                        pj.in_W = op->in_W;
                        pj.in_C = K;
                        pj.in_Cp = Kp;
                        pj.out_W = op->out_W;
                        pj.stride_h = op->stride_h ? op->stride_h : 1u;
                        pj.stride_w = op->stride_w ? op->stride_w : 1u;
                        pj.pad_top = op->pad_top;
                        pj.pad_left = op->pad_left;
                        pj.m_start = m_start;
                        pj.m_cnt = m_cnt;
                        pj.mt_cnt = batch_mt;
                        pj.kt_eff = kt_eff;
                        pj.src_is_nchw = (oi == 0u && direct_nchw_op0) ? 1u : 0u;
                        pj.in_row_stride = in_rs;
                        pj.in_plane_stride = in_ps;
                        ml_pool_dispatch(&g_ml_ctx, vis_conv3x3_pack_worker, &pj, req_nth);
                    } else {
                        vis_pw_pack_job_t pj;
                        pj.src = src0 + (erhai_uptr_t)m_start * Kp;
                        pj.dst_tiles = act_tiles;
                        pj.m_cnt = m_cnt;
                        pj.K_pad = Kp;
                        pj.mt_cnt = batch_mt;
                        pj.kt_cnt = kt_eff;
                        ml_pool_dispatch(&g_ml_ctx, vis_pw_pack_worker, &pj, req_nth);
                    }
                    if (do_prof) prof_cyc[2] += skel_read_cycles() - pc0;

                    if (do_prof) pc0 = skel_read_cycles();
                    for (erhai_u32_t nt = 0u; nt < nt_cnt; ++nt) {
                        const erhai_u8_t *wt;
                        if (fit_all_w) {
                            wt = w_vtcm + (erhai_uptr_t)nt * nt_w_bytes;
                        } else {
                            skel_copy(w_vtcm, wts_blob + op->w_hmx_off + (erhai_uptr_t)nt * nt_w_bytes, nt_w_bytes);
                            wt = w_vtcm;
                        }
                        ml_hmx_build_bias256(bias256, bias, N, nt);
                        ml_hmx_apply_bias256(bias256);
                        for (erhai_u32_t mt = 0u; mt < batch_mt; ++mt) {
                            for (erhai_u32_t kt = 0u; kt < kt_eff; ++kt) {
                                a_ptrs[kt] = act_tiles + (erhai_uptr_t)(mt * kt_eff + kt) * 2048u;
                            }
                            erhai_u8_t *ct = out_tiles + (erhai_uptr_t)(mt * nt_cnt + nt) * 2048u;
                            ml_hmx_conv_ptrs_hf(a_ptrs, wt, ct, kt_eff, cvt_ctrl);
                        }
                    }
                    if (do_prof) prof_cyc[3] += skel_read_cycles() - pc0;
                    total_hmx_tiles += batch_mt * nt_cnt * kt_eff;

                    if (do_prof) pc0 = skel_read_cycles();
                    vis_pw_unpack_job_t uj;
                    uj.src_tiles = out_tiles;
                    uj.dst = dst + (erhai_uptr_t)m_start * Np;
                    uj.m_cnt = m_cnt;
                    uj.N = N;
                    uj.N_pad = Np;
                    uj.mt_cnt = batch_mt;
                    uj.nt_cnt = nt_cnt;
                    uj.post_act = post_act;
                    uj.clip_min = op->clip_min;
                    uj.clip_max = op->clip_max;
                    ml_pool_dispatch(&g_ml_ctx, vis_pw_unpack_worker, &uj, req_nth);
                    if (do_prof) prof_cyc[4] += skel_read_cycles() - pc0;
                }
            } else {
                /* Scalar/HVX fallback (host unit tests or HMX disabled) */
                if (is_3x3) {
                    if ((erhai_u64_t)op->w_off + (erhai_u64_t)N * K * 18ull > wts_bytes) { rc_ret = -2; goto done; }
                    vis_conv3x3_scalar_job_t j;
                    j.src = src0;
                    j.w_oihw = (const erhai_u16_t *)(wts_blob + op->w_off);
                    j.bias = bias;
                    j.dst = dst;
                    j.iH = op->in_H; j.iW = op->in_W; j.iC = K; j.iCp = Kp;
                    j.oH = op->out_H; j.oW = op->out_W; j.oC = N; j.oCp = Np;
                    j.sh = op->stride_h ? op->stride_h : 1u;
                    j.sw = op->stride_w ? op->stride_w : 1u;
                    j.pt = op->pad_top; j.pl = op->pad_left;
                    j.act = op->act; j.clip_min = op->clip_min; j.clip_max = op->clip_max;
                    ml_pool_dispatch(&g_ml_ctx, vis_conv3x3_scalar_worker, &j, req_nth);
                } else {
                    if ((erhai_u64_t)op->w_off + (erhai_u64_t)N * K * 2ull > wts_bytes) { rc_ret = -2; goto done; }
                    vis_linear_job_t j;
                    j.x = src0;
                    j.w = (const erhai_u16_t *)(wts_blob + op->w_off);
                    j.b = bias;
                    j.y = dst;
                    j.M = M; j.K = K; j.Kp = Kp; j.N = N; j.Np = Np;
                    j.act = op->act; j.clip_min = op->clip_min; j.clip_max = op->clip_max;
                    ml_pool_dispatch(&g_ml_ctx, vis_linear_worker, &j, req_nth);
                }
            }
        } else if (op->op == ERHAI_ML_VIS_OP_DW3X3) {
            erhai_u32_t Cp = vis_cpad32(op->in_C);
            if ((erhai_u64_t)op->w_off + (erhai_u64_t)erhai_ml_dw3x3_packed_bytes(op->in_C) > wts_bytes) {
                rc_ret = -2;
                goto done;
            }
            vis_dw3x3_job_t j;
            j.src = src0;
            j.w_9c = (const erhai_u16_t *)(wts_blob + op->w_off);
            j.bias = bias;
            j.dst = dst;
            j.in_H = op->in_H; j.in_W = op->in_W;
            j.out_H = op->out_H; j.out_W = op->out_W;
            j.C = op->in_C; j.C_pad = Cp;
            j.stride_h = op->stride_h ? op->stride_h : 1u;
            j.stride_w = op->stride_w ? op->stride_w : 1u;
            j.pad_top = op->pad_top; j.pad_left = op->pad_left;
            j.act = op->act; j.clip_min = op->clip_min; j.clip_max = op->clip_max;
            if (do_prof) pc0 = skel_read_cycles();
            ml_pool_dispatch(&g_ml_ctx, vis_dw3x3_worker, &j, req_nth);
            if (do_prof) prof_cyc[5] += skel_read_cycles() - pc0;
        } else if (op->op == ERHAI_ML_VIS_OP_ADD || op->op == ERHAI_ML_VIS_OP_MUL ||
                   op->op == ERHAI_ML_VIS_OP_SUB || op->op == ERHAI_ML_VIS_OP_ACT) {
            if (op->op != ERHAI_ML_VIS_OP_ACT && !src1) { rc_ret = -2; goto done; }
            vis_ew_job_t j;
            j.op = op->op;
            j.a = src0;
            j.b = src1;
            j.dst = dst;
            j.pixels = op->out_H * op->out_W;
            j.C = op->out_C;
            j.Cp = vis_cpad32(op->out_C);
            j.b_is_1x1_c = op->aux;
            j.act = op->act;
            j.clip_min = op->clip_min;
            j.clip_max = op->clip_max;
            ml_pool_dispatch(&g_ml_ctx, vis_ew_worker, &j, req_nth);
        } else if (op->op == ERHAI_ML_VIS_OP_GAP) {
            if (op->in_C == 0u || op->in_C > 2048u) { rc_ret = -2; goto done; }
            erhai_u32_t pixels = op->in_H * op->in_W;
            if (pixels == 0u) { rc_ret = -2; goto done; }
            vis_gap_job_t j;
            j.src = src0;
            j.partial = g_vis_gap_partial;
            j.pixels = pixels;
            j.C = op->in_C;
            j.Cp = vis_cpad32(op->in_C);
            ml_pool_dispatch(&g_ml_ctx, vis_gap_worker, &j, req_nth);
            float inv = 1.0f / (float)pixels;
            erhai_u32_t Cp = vis_cpad32(op->in_C);
            for (erhai_u32_t c = 0u; c < op->in_C; ++c) {
                float s = 0.0f;
                for (erhai_u32_t t = 0u; t < req_nth; ++t) {
                    s += g_vis_gap_partial[(erhai_uptr_t)t * op->in_C + c];
                }
                dst[c] = skel_f32_to_fp16(s * inv);
            }
            for (erhai_u32_t z = op->in_C; z < Cp; ++z) dst[z] = 0u;
        } else if (op->op == ERHAI_ML_VIS_OP_AVGPOOL || op->op == ERHAI_ML_VIS_OP_MAXPOOL) {
            vis_pool2d_job_t j;
            j.is_max = (op->op == ERHAI_ML_VIS_OP_MAXPOOL);
            j.src = src0;
            j.dst = dst;
            j.iH = op->in_H; j.iW = op->in_W;
            j.oH = op->out_H; j.oW = op->out_W;
            j.C = op->in_C; j.Cp = vis_cpad32(op->in_C);
            j.kH = op->kH ? op->kH : 2u; j.kW = op->kW ? op->kW : 2u;
            j.sh = op->stride_h ? op->stride_h : j.kH;
            j.sw = op->stride_w ? op->stride_w : j.kW;
            j.pt = op->pad_top; j.pl = op->pad_left;
            ml_pool_dispatch(&g_ml_ctx, vis_pool2d_worker, &j, req_nth);
        } else if (op->op == ERHAI_ML_VIS_OP_LINEAR) {
            if ((erhai_u64_t)op->w_off + (erhai_u64_t)op->out_C * op->in_C * 2ull > wts_bytes) {
                rc_ret = -2;
                goto done;
            }
            vis_linear_job_t j;
            j.x = src0;
            j.w = (const erhai_u16_t *)(wts_blob + op->w_off);
            j.b = bias;
            j.y = dst;
            j.M = op->out_H * op->out_W;
            j.K = op->in_C; j.Kp = vis_cpad32(op->in_C);
            j.N = op->out_C; j.Np = vis_cpad32(op->out_C);
            j.act = op->act; j.clip_min = op->clip_min; j.clip_max = op->clip_max;
            if (do_prof) pc0 = skel_read_cycles();
            ml_pool_dispatch(&g_ml_ctx, vis_linear_worker, &j, req_nth);
            if (do_prof) prof_cyc[6] += skel_read_cycles() - pc0;
        } else if (op->op == ERHAI_ML_VIS_OP_SOFTMAX) {
            if (op->in_C == 0u || op->in_C > 2048u) { rc_ret = -2; goto done; }
            erhai_u32_t pixels = op->out_H * op->out_W;
            erhai_u32_t Cp = vis_cpad32(op->in_C);
            for (erhai_u32_t p = 0u; p < pixels; ++p) {
                const erhai_u16_t *sp = src0 + (erhai_uptr_t)p * Cp;
                erhai_u16_t *dp = dst + (erhai_uptr_t)p * Cp;
                float mx = skel_fp16_to_f32(sp[0]);
                for (erhai_u32_t c = 1u; c < op->in_C; ++c) {
                    float v = skel_fp16_to_f32(sp[c]);
                    if (v > mx) mx = v;
                }
                float sum = 0.0f;
                for (erhai_u32_t c = 0u; c < op->in_C; ++c) {
                    float e = skel_expf(skel_fp16_to_f32(sp[c]) - mx);
                    g_vis_sm_buf[c] = e;
                    sum += e;
                }
                float inv = (sum > 0.0f) ? (1.0f / sum) : 0.0f;
                for (erhai_u32_t c = 0u; c < op->in_C; ++c) dp[c] = skel_f32_to_fp16(g_vis_sm_buf[c] * inv);
                for (erhai_u32_t z = op->in_C; z < Cp; ++z) dp[z] = 0u;
            }
        } else if (op->op == ERHAI_ML_VIS_OP_UPSAMPLE_NEAREST || op->op == ERHAI_ML_VIS_OP_RESIZE_BILINEAR) {
            vis_resize_job_t j;
            j.is_bilinear = (op->op == ERHAI_ML_VIS_OP_RESIZE_BILINEAR);
            j.align_corners = op->aux;
            j.src = src0;
            j.dst = dst;
            j.iH = op->in_H; j.iW = op->in_W;
            j.oH = op->out_H; j.oW = op->out_W;
            j.C = op->in_C; j.Cp = vis_cpad32(op->in_C);
            if (do_prof) pc0 = skel_read_cycles();
            ml_pool_dispatch(&g_ml_ctx, vis_resize_worker, &j, req_nth);
            if (do_prof) prof_cyc[7] += skel_read_cycles() - pc0;
        } else if (op->op == ERHAI_ML_VIS_OP_CONCAT_C) {
            if (!src1) { rc_ret = -2; goto done; }
            vis_concat_job_t j;
            j.a = src0;
            j.b = src1;
            j.dst = dst;
            j.pixels = op->out_H * op->out_W;
            j.c0 = op->in_C;
            j.cp0 = vis_cpad32(op->in_C);
            j.c1 = op->aux;
            j.cp1 = vis_cpad32(op->aux);
            j.cp_out = vis_cpad32(op->out_C);
            if (do_prof) pc0 = skel_read_cycles();
            ml_pool_dispatch(&g_ml_ctx, vis_concat_worker, &j, req_nth);
            if (do_prof) prof_cyc[7] += skel_read_cycles() - pc0;
        } else {
            rc_ret = -3;
            goto done;
        }
    }

    /* 3. Convert out_slot NHWC32 -> output buffer */
    {
        erhai_u32_t cp = vis_cpad32(plan->out_C);
        if (plan->out_is_nchw) {
            vis_nhwc_to_nchw_job_t j;
            j.src_nhwc32 = slots[plan->out_slot];
            j.dst_nchw = out_f16;
            j.H = plan->out_H;
            j.W = plan->out_W;
            j.C = plan->out_C;
            j.C_pad = cp;
            j.row_stride = out_rs;
            j.plane_stride = out_ps;
            if (do_prof) pc0 = skel_read_cycles();
            ml_pool_dispatch(&g_ml_ctx, vis_nhwc_to_nchw_worker, &j, req_nth);
            if (do_prof) prof_cyc[7] += skel_read_cycles() - pc0;
        } else {
            erhai_u32_t pixels = plan->out_H * plan->out_W;
            for (erhai_u32_t p = 0u; p < pixels; ++p) {
                skel_copy(out_f16 + (erhai_uptr_t)p * plan->out_C,
                          slots[plan->out_slot] + (erhai_uptr_t)p * cp,
                          plan->out_C * 2u);
            }
        }
    }

done:
    ml_pool_leave_busy(&g_ml_ctx);
    skel_hvx_unlock(main_hvx);
    if (hmx_locked) ml_hmx_unlock(&g_ml_ctx);
    st->used_hvx = main_hvx ? 1u : 0u;
    st->used_hmx = (total_hmx_tiles > 0u) ? 1u : 0u;
    st->hmx_tiles = total_hmx_tiles;
    st->threads_used = req_nth;
    st->dsp_cycles = skel_read_cycles() - c0;
    st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
    if (do_prof && stats_bytes >= 128u) {
        erhai_u64_t *ps = ((erhai_u64_t *)st) + 8;
        for (erhai_u32_t k = 0u; k < 8u; ++k) ps[k] = prof_cyc[k];
    }
    return rc_ret;
}

static int handle_cap_probe(erhai_ml_cap_probe_t *out)
{
    skel_zero(out, (erhai_u32_t)sizeof(*out));
    out->abi_version = ERHAI_ML_ABI_VERSION;

#ifdef __hexagon__
    /* 1. Probe HVX 128B lock. */
    int hvx = skel_hvx_lock(0u);
    out->hvx_lock_ok = (erhai_u32_t)hvx;
    skel_hvx_unlock(hvx);

    /* 2. Probe POSIX thread creation + HVX lock inside spawned thread. */
    if (skel_threads_available()) {
        volatile erhai_u32_t flag = 0u;
        erhai_u32_t tid = 0u;
        if (pthread_create(&tid, (const void *)0, probe_thread_entry, (void *)&flag) == 0) {
            void *rv = (void *)0;
            (void)pthread_join(tid, &rv);
            out->qurt_thread_ok = (erhai_u32_t)flag; /* 2 = thread + HVX lock ok, 1 = thread ok */
        }
    }

    /* 3. Probe VTCM availability (try 8 MiB, 4 MiB, 2 MiB, 1 MiB, 256 KiB). */
    if (HAP_request_VTCM && HAP_release_VTCM) {
        static const erhai_u32_t sizes[5] = {
            8u * 1024u * 1024u,
            4u * 1024u * 1024u,
            2u * 1024u * 1024u,
            1u * 1024u * 1024u,
            256u * 1024u,
        };
        out->vtcm_probe_rc = 1u; /* symbol present */
        for (erhai_u32_t i = 0; i < 5u; ++i) {
            void *p = HAP_request_VTCM(sizes[i], 0u);
            if (p) {
                out->vtcm_avail_bytes = sizes[i];
                out->vtcm_probe_rc = 2u; /* acquired and released */
                (void)HAP_release_VTCM(p);
                break;
            }
        }
    }

    /* 4. Probe upcycle and 19.2 MHz hardware sysclock ticks. */
    out->hw_ticks_ok = qurt_sysclock_get_hw_ticks ? 1u : 0u;
    erhai_u64_t c0 = skel_read_cycles();
    erhai_u64_t t0 = skel_read_hw_ticks();
    volatile erhai_u32_t sink = 0u;
    for (erhai_u32_t i = 0; i < 4096u; ++i) sink += i;
    (void)sink;
    erhai_u64_t c1 = skel_read_cycles();
    erhai_u64_t t1 = skel_read_hw_ticks();
    out->upcycle_delta = c1 - c0;
    out->hw_ticks_delta = t1 - t0;
#endif
    return 0;
}

/* ============================================================================
 * FastRPC 64-bit remote_handle64 Entrypoint
 * ============================================================================ */

int erhai_ml_skel_handle_invoke(erhai_u64_t h, erhai_u32_t sc, erhai_ml_remote_arg_t *pra)
{
    (void)h;
    const erhai_u32_t method  = (sc >> 24) & 0xffu;
    const erhai_u32_t inbufs  = (sc >> 16) & 0xffu;
    const erhai_u32_t outbufs = (sc >> 8) & 0xffu;

    if (method == ERHAI_ML_METHOD_OPEN) {
        if (pra && outbufs >= 1u && pra[inbufs].buf.pv && pra[inbufs].buf.nLen >= 8u) {
            *(erhai_u64_t *)pra[inbufs].buf.pv = 1ull;
        }
        return 0;
    }
    if (method == ERHAI_ML_METHOD_CLOSE) {
        ml_ctx_close(&g_ml_ctx);
        return 0;
    }
    if (!pra) return -1;

    switch (method) {
    case ERHAI_ML_METHOD_CAP_PROBE: {
        if (outbufs < 1u || !pra[inbufs].buf.pv ||
            pra[inbufs].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_cap_probe_t)) {
            return -2;
        }
        return handle_cap_probe((erhai_ml_cap_probe_t *)pra[inbufs].buf.pv);
    }

    case ERHAI_ML_METHOD_GEMM_I8_I32: {
        if (inbufs < 3u || outbufs < 2u ||
            !pra[0].buf.pv || pra[0].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_gemm_params_t) ||
            !pra[1].buf.pv || !pra[2].buf.pv || !pra[3].buf.pv ||
            !pra[4].buf.pv || pra[4].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_stats_t)) {
            return -2;
        }
        const erhai_ml_gemm_params_t *p = (const erhai_ml_gemm_params_t *)pra[0].buf.pv;
        if (!p->M || !p->N || !p->K) return -2;
        if ((erhai_u64_t)p->M * p->K > pra[1].buf.nLen ||
            (erhai_u64_t)p->N * p->K > pra[2].buf.nLen ||
            (erhai_u64_t)p->M * p->N * 4ull > pra[3].buf.nLen) {
            return -2;
        }
        erhai_ml_stats_t *st = (erhai_ml_stats_t *)pra[4].buf.pv;
        skel_zero(st, (erhai_u32_t)sizeof(*st));
        erhai_u64_t c0 = skel_read_cycles();
        erhai_u64_t t0 = skel_read_hw_ticks();
        run_slices(p->num_threads, p->M, p->flags, p,
                   pra[1].buf.pv, pra[2].buf.pv, (const void *)0, pra[3].buf.pv,
                   gemm_worker, &st->used_hvx, &st->threads_used);
        st->dsp_cycles = skel_read_cycles() - c0;
        st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
        return 0;
    }

    case ERHAI_ML_METHOD_GEMV_I8_I32: {
        if (inbufs < 3u || outbufs < 2u ||
            !pra[0].buf.pv || pra[0].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_gemm_params_t) ||
            !pra[1].buf.pv || !pra[2].buf.pv || !pra[3].buf.pv ||
            !pra[4].buf.pv || pra[4].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_stats_t)) {
            return -2;
        }
        const erhai_ml_gemm_params_t *p = (const erhai_ml_gemm_params_t *)pra[0].buf.pv;
        if (!p->N || !p->K) return -2;
        if ((erhai_u64_t)p->K > pra[1].buf.nLen ||
            (erhai_u64_t)p->N * p->K > pra[2].buf.nLen ||
            (erhai_u64_t)p->N * 4ull > pra[3].buf.nLen) {
            return -2;
        }
        erhai_ml_stats_t *st = (erhai_ml_stats_t *)pra[4].buf.pv;
        skel_zero(st, (erhai_u32_t)sizeof(*st));
        erhai_u64_t c0 = skel_read_cycles();
        erhai_u64_t t0 = skel_read_hw_ticks();
        run_slices(p->num_threads, p->N, p->flags, p,
                   pra[1].buf.pv, pra[2].buf.pv, (const void *)0, pra[3].buf.pv,
                   gemv_worker, &st->used_hvx, &st->threads_used);
        st->dsp_cycles = skel_read_cycles() - c0;
        st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
        return 0;
    }

    case ERHAI_ML_METHOD_CONV2D_DW3X3_I8: {
        if (inbufs < 4u || outbufs < 2u ||
            !pra[0].buf.pv || pra[0].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_conv_dw3x3_params_t) ||
            !pra[1].buf.pv || !pra[2].buf.pv || !pra[4].buf.pv ||
            !pra[5].buf.pv || pra[5].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_stats_t)) {
            return -2;
        }
        const erhai_ml_conv_dw3x3_params_t *p = (const erhai_ml_conv_dw3x3_params_t *)pra[0].buf.pv;
        if (!p->H || !p->W || !p->C) return -2;
        const erhai_u64_t img_bytes = (erhai_u64_t)p->H * p->W * p->C;
        if (img_bytes > pra[1].buf.nLen ||
            9ull * p->C > pra[2].buf.nLen ||
            (pra[3].buf.pv && pra[3].buf.nLen < (erhai_u64_t)p->C * 4ull) ||
            img_bytes > pra[4].buf.nLen) {
            return -2;
        }
        erhai_ml_stats_t *st = (erhai_ml_stats_t *)pra[5].buf.pv;
        skel_zero(st, (erhai_u32_t)sizeof(*st));
        erhai_u64_t c0 = skel_read_cycles();
        erhai_u64_t t0 = skel_read_hw_ticks();
        run_slices(p->num_threads, p->H, p->flags, p,
                   pra[1].buf.pv, pra[2].buf.pv, pra[3].buf.pv, pra[4].buf.pv,
                   dw3x3_worker, &st->used_hvx, &st->threads_used);
        st->dsp_cycles = skel_read_cycles() - c0;
        st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
        return 0;
    }

    case ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6: {
        if (inbufs < 4u || outbufs < 2u ||
            !pra[0].buf.pv || pra[0].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_conv_pw1x1_params_t) ||
            !pra[1].buf.pv || !pra[2].buf.pv || !pra[4].buf.pv ||
            !pra[5].buf.pv || pra[5].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_stats_t)) {
            return -2;
        }
        const erhai_ml_conv_pw1x1_params_t *p = (const erhai_ml_conv_pw1x1_params_t *)pra[0].buf.pv;
        if (!p->H || !p->W || !p->Cin || !p->Cout) return -2;
        const erhai_u64_t pixels = (erhai_u64_t)p->H * p->W;
        if (pixels * p->Cin > pra[1].buf.nLen ||
            (erhai_u64_t)p->Cout * p->Cin > pra[2].buf.nLen ||
            (pra[3].buf.pv && pra[3].buf.nLen < (erhai_u64_t)p->Cout * 4ull) ||
            pixels * p->Cout > pra[4].buf.nLen) {
            return -2;
        }
        erhai_ml_stats_t *st = (erhai_ml_stats_t *)pra[5].buf.pv;
        skel_zero(st, (erhai_u32_t)sizeof(*st));
        erhai_u64_t c0 = skel_read_cycles();
        erhai_u64_t t0 = skel_read_hw_ticks();
        run_slices(p->num_threads, (erhai_u32_t)pixels, p->flags, p,
                   pra[1].buf.pv, pra[2].buf.pv, pra[3].buf.pv, pra[4].buf.pv,
                   pw1x1_worker, &st->used_hvx, &st->threads_used);
        st->dsp_cycles = skel_read_cycles() - c0;
        st->dsp_hw_ticks = skel_read_hw_ticks() - t0;
        return 0;
    }

    case ERHAI_ML_METHOD_CNN_F16_EXEC: {
        if (inbufs < 3u || outbufs < 3u ||
            !pra[0].buf.pv || pra[0].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_cnn_plan_t) ||
            !pra[1].buf.pv || !pra[2].buf.pv || !pra[3].buf.pv ||
            !pra[4].buf.pv || !pra[5].buf.pv ||
            pra[5].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_stats_t)) {
            return -2;
        }
        return handle_cnn_f16_exec(
            (const erhai_ml_cnn_plan_t *)pra[0].buf.pv,
            (const erhai_u16_t *)pra[1].buf.pv, pra[1].buf.nLen,
            (const erhai_u8_t *)pra[2].buf.pv, pra[2].buf.nLen,
            (erhai_u16_t *)pra[3].buf.pv, pra[3].buf.nLen,
            (erhai_u16_t *)pra[4].buf.pv, pra[4].buf.nLen,
            (erhai_ml_stats_t *)pra[5].buf.pv);
    }

    case ERHAI_ML_METHOD_MLP_F16_EXEC: {
        if (inbufs < 3u || outbufs < 3u ||
            !pra[0].buf.pv || pra[0].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_mlp_plan_t) ||
            !pra[1].buf.pv || !pra[2].buf.pv || !pra[3].buf.pv ||
            !pra[4].buf.pv || !pra[5].buf.pv ||
            pra[5].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_stats_t)) {
            return -2;
        }
        return handle_mlp_f16_exec(
            (const erhai_ml_mlp_plan_t *)pra[0].buf.pv,
            (const erhai_u16_t *)pra[1].buf.pv, pra[1].buf.nLen,
            (const erhai_u8_t *)pra[2].buf.pv, pra[2].buf.nLen,
            (erhai_u16_t *)pra[3].buf.pv, pra[3].buf.nLen,
            (erhai_u16_t *)pra[4].buf.pv, pra[4].buf.nLen,
            (erhai_ml_stats_t *)pra[5].buf.pv);
    }

    case ERHAI_ML_METHOD_MLP_F16_CACHED_EXEC: {
        if (inbufs < 2u || outbufs < 2u ||
            !pra[0].buf.pv || pra[0].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_mlp_plan_t) ||
            !pra[1].buf.pv || !pra[2].buf.pv || !pra[3].buf.pv ||
            pra[3].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_stats_t)) {
            return -2;
        }
        return handle_mlp_f16_cached_exec(
            (const erhai_ml_mlp_plan_t *)pra[0].buf.pv,
            (const erhai_u16_t *)pra[1].buf.pv, pra[1].buf.nLen,
            (erhai_u16_t *)pra[2].buf.pv, pra[2].buf.nLen,
            (erhai_ml_stats_t *)pra[3].buf.pv);
    }

    case ERHAI_ML_METHOD_VISION_F16_EXEC: {
        if (inbufs < 3u || outbufs < 3u ||
            !pra[0].buf.pv || pra[0].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_vis_plan_t) ||
            !pra[1].buf.pv || !pra[2].buf.pv || !pra[3].buf.pv ||
            !pra[4].buf.pv || !pra[5].buf.pv ||
            pra[5].buf.nLen < (erhai_u32_t)sizeof(erhai_ml_stats_t)) {
            return -2;
        }
        return handle_vision_f16_exec(
            (const erhai_ml_vis_plan_t *)pra[0].buf.pv,
            (const erhai_u16_t *)pra[1].buf.pv, pra[1].buf.nLen,
            (const erhai_u8_t *)pra[2].buf.pv, pra[2].buf.nLen,
            (erhai_u16_t *)pra[3].buf.pv, pra[3].buf.nLen,
            (erhai_u16_t *)pra[4].buf.pv, pra[4].buf.nLen,
            (erhai_ml_stats_t *)pra[5].buf.pv, pra[5].buf.nLen);
    }

    default:
        return -3;
    }
}
