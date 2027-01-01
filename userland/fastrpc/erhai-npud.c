/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * erhai-npud: Persistent single-UserPD SM8750 Hexagon CDSP daemon with
 * Unix domain socket IPC, macOS IOSurface zero-copy mapping, multi-client
 * isolation + disconnect cleanup, and idle power downclocking (N4-2).
 */
#ifndef __APPLE__
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFSerialize.h>
#include <IOKit/IOCFUnserialize.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurface.h>
#include <dlfcn.h>
#include <pthread/qos.h>
#endif
#include "../../drivers/common/ane/VirtualAneAbi.h"

#include "cdsprpc.h"
#include "erhai_llm_abi.h"
#include "erhai_ml_abi.h"
#include "erhai_npud_proto.h"

#ifndef ERHAI_NPUD_MOCK_BUILD
#define ERHAI_NPUD_MOCK_BUILD 0
#endif

#if ERHAI_NPUD_MOCK_BUILD
extern int erhai_llm_skel_handle_invoke(uint64_t handle, uint32_t sc, void *pra);
extern int erhai_ml_skel_handle_invoke(erhai_u64_t h, erhai_u32_t sc, erhai_ml_remote_arg_t *pra);
#endif

#define NPUD_MAX_CLIENTS       32u
#define NPUD_MAX_CLIENT_MODELS 4u
#define NPUD_MAX_CLIENT_GRAPHS 8u
#define NPUD_IDLE_POLL_MS      100u /* 100 ms tick for idle downclock checks */
#define NPUD_ACCEPT_POLL_MS    200u /* 200 ms poll so SIGTERM exits promptly */
#define NPUD_INVOKE_TIMEOUT_MS 15000u /* matches N1-6e/N2-3 multi-layer invoke cap */

static volatile sig_atomic_t g_stop = 0;

static void npud_on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t npud_now_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void *npud_alloc_page_aligned(size_t bytes) {
    size_t aligned = (bytes + 4095u) & ~(size_t)4095u;
    if (aligned == 0u) aligned = 4096u;
    void *p = NULL;
    if (posix_memalign(&p, 4096u, aligned) != 0) return NULL;
    memset(p, 0, aligned);
    return p;
}

static uint32_t npud_make_sc(uint32_t method, uint32_t in_n, uint32_t out_n) {
    return ((method & 0xffu) << 24) | ((in_n & 0xffu) << 16) | ((out_n & 0xffu) << 8);
}

typedef struct {
    void    *buf;
    size_t   len;
    uint32_t offset;
    uint32_t map_id;
    int      mapped;
    int      owned_mem;
} npud_dma_t;

typedef struct {
    int        used;
    uint32_t   model_id;
    npud_dma_t cfg;
    npud_dma_t attn;
    npud_dma_t ffn;
    npud_dma_t norms;
    npud_dma_t hidden;
    npud_dma_t kv;
    npud_dma_t stats;
    uint64_t   mapped_bytes;
} npud_model_slot_t;

typedef struct {
    int                used;
    uint32_t           graph_id;
    erhai_mil_graph_t *graph;
    npud_dma_t         weights;
    npud_dma_t         inter[ERHAI_MIL_MAX_TENSORS];
    npud_dma_t         ml_params;
    npud_dma_t         ml_stats;
    npud_dma_t         llm_cfg;
    npud_dma_t         llm_stats;
    uint32_t           mapped_buffers;
    uint64_t           mapped_bytes;
} npud_graph_slot_t;

typedef struct {
    int                 used;
    uint32_t            cnn_id;
    erhai_ml_cnn_plan_t plan;
    uint32_t            in_bytes;
    uint32_t            out_bytes;
    npud_dma_t          plan_dma;
    npud_dma_t          weights_dma;
    npud_dma_t          in_dma;
    npud_dma_t          scratch_dma;
    npud_dma_t          scratch_tiny_dma;
    npud_dma_t          out_dma;
    npud_dma_t          stats_dma;
    uint64_t            mapped_bytes;
    int                 shm_fd;
    uint32_t            shm_size;
    uint32_t            shm_in_off;
    uint32_t            shm_out_off;
    void               *shm_base;
    char                shm_name[ERHAI_NPUD_CNN_SHM_NAME_MAX];
} npud_cnn_slot_t;

typedef struct {
    int                 used;
    uint64_t            program_handle;
    uint32_t            cache_tag;
    uint32_t            cached_vtcm_epoch;
    int                 surface_local_miss;
    erhai_ml_mlp_plan_t plan;
    uint32_t            in_bytes;
    uint32_t            out_bytes;
    npud_dma_t          plan_dma;
    npud_dma_t          weights_dma;
    npud_dma_t          in_dma;
    npud_dma_t          scratch_dma;
    npud_dma_t          out_dma;
    npud_dma_t          stats_dma;
    uint64_t            mapped_bytes;
} npud_mlp_slot_t;

typedef struct {
    int                        used;
    char                       cache_id[64];
    erhai_ml_mlp_plan_t        plan;
    erhai_mil_mlprogram_info_t info;
    uint8_t                   *packed_wts;
    uint32_t                   packed_wts_len;
} npud_compiled_mlp_t;

typedef struct {
    int                  used;
    uint64_t             program_handle;
    int                  surface_local_miss;
    erhai_ml_vis_plan_t  plan;
    uint32_t             in_bytes;
    uint32_t             out_bytes;
    npud_dma_t           plan_dma;
    npud_dma_t           weights_dma;
    npud_dma_t           in_dma;
    npud_dma_t           scratch_dma;
    npud_dma_t           out_dma;
    npud_dma_t           stats_dma;
    uint64_t             mapped_bytes;
} npud_vision_slot_t;

typedef struct {
    int                     used;
    char                    cache_id[64];
    erhai_ml_vis_plan_t     plan;
    erhai_mil_vision_info_t info;
    uint8_t                *packed_wts;
    uint32_t                packed_wts_len;
} npud_compiled_vision_t;

typedef struct npud_daemon npud_daemon_t;

typedef struct {
    int               used;
    int               fd;
    pthread_t         thr;
    npud_daemon_t    *daemon;
    npud_model_slot_t models[NPUD_MAX_CLIENT_MODELS];
    npud_graph_slot_t graphs[NPUD_MAX_CLIENT_GRAPHS];
    npud_cnn_slot_t   cnns[NPUD_MAX_CLIENT_MODELS];
} npud_client_t;

struct npud_daemon {
    int               mock;
    int               verbose;
    char              sock_path[256];
    char              skel_dir[256];
    char              shell_path[512];
    uint32_t          idle_ms;

    cdsprpc_session_t sess;
    cdsprpc_listener_t *listener;
    void             *shell_buf;
    uint32_t          shell_map_id;
    uint32_t          userpd_client_id;
    uint32_t          compute_cb;
    uint32_t          llm_handle;
    uint32_t          ml_handle;
    uint64_t          mock_llm_handle;
    uint64_t          mock_ml_handle;
    int               llm_loaded;
    int               ml_loaded;
    int               vtcm_owner; /* 0=none, 1=llm, 2=ml */
    uint32_t          ml_vtcm_epoch;
    uint32_t          next_mlp_cache_tag;
    int               cdsp_online;
    uint32_t          vtcm_bytes;
    double            est_mhz;
    uint64_t          userpd_boot_us;
    uint64_t          start_us;

    pthread_mutex_t   dsp_lock;
    int               boost_active;
    uint32_t          perf_level;
    uint32_t          active_dsp_ops;
    uint64_t          last_active_us;
    uint32_t          active_mappings;
    uint32_t          active_graphs;
    uint32_t          next_model_id;
    uint32_t          next_graph_id;
    uint64_t          total_requests;
    uint64_t          failed_requests;
    uint64_t          client_disconnects;
    uint64_t          idle_downclock_count;

    pthread_mutex_t   clients_lock;
    uint32_t          active_clients;
    npud_client_t     clients[NPUD_MAX_CLIENTS];

    pthread_t         idle_thr;
    int               idle_thr_started;
    pthread_mutex_t   idle_lock;
    pthread_cond_t    idle_cond;
    int               idle_stop;

    int               ane_bridge;
    pthread_t         ane_thr;
    int               ane_thr_started;
#ifdef __APPLE__
    io_connect_t      ane_broker_conn;
#endif
    uint64_t          ane_jobs_completed;
    uint64_t          ane_jobs_failed;
    uint64_t               next_ane_program_handle;
    uint64_t               next_ane_cache_id;
    npud_graph_slot_t      ane_graphs[64];
    npud_mlp_slot_t        ane_mlps[16];
    npud_compiled_mlp_t    ane_compiled_mlps[16];
    npud_vision_slot_t     ane_visions[8];
    npud_compiled_vision_t ane_compiled_visions[8];
};

static int npud_dma_alloc_locked(npud_daemon_t *d, npud_dma_t *m, size_t len, uint32_t flags) {
    memset(m, 0, sizeof(*m));
    m->buf = npud_alloc_page_aligned(len);
    if (!m->buf) return ENOMEM;
    m->len = len;
    m->owned_mem = 1;
    if (!d->mock) {
        struct Sm8750FastRpcMemMapOut mo;
        memset(&mo, 0, sizeof(mo));
        size_t aligned = (len + 4095u) & ~(size_t)4095u;
        if (aligned == 0u) aligned = 4096u;
        int rc = cdsprpc_mem_map(&d->sess, (uint64_t)(uintptr_t)m->buf, aligned, flags, &mo);
        if (rc != 0) {
            free(m->buf);
            memset(m, 0, sizeof(*m));
            return rc;
        }
        m->map_id = mo.mapId;
    } else {
        m->map_id = 1u;
    }
    m->mapped = 1;
    d->active_mappings++;
    return 0;
}

static void npud_dma_free_locked(npud_daemon_t *d, npud_dma_t *m) {
    if (!m) return;
    if (m->mapped) {
        if (!d->mock) {
            cdsprpc_mem_unmap(&d->sess, m->map_id);
        }
        if (d->active_mappings > 0u) d->active_mappings--;
    }
    if (m->owned_mem) {
        free(m->buf);
    }
    memset(m, 0, sizeof(*m));
}

static int npud_invoke_ml_locked(npud_daemon_t *d, uint32_t method,
                                 npud_dma_t *ins, uint32_t in_n,
                                 npud_dma_t *outs, uint32_t out_n);

static int npud_invoke_llm_locked(npud_daemon_t *d, uint32_t method,
                                  npud_dma_t *ins, uint32_t in_n,
                                  npud_dma_t *outs, uint32_t out_n) {
    if (!d->mock && method != ERHAI_LLM_METHOD_CLOSE && method != ERHAI_LLM_METHOD_OPEN) {
        if (d->vtcm_owner == 2 && d->ml_loaded && d->ml_handle) {
            (void)npud_invoke_ml_locked(d, ERHAI_ML_METHOD_CLOSE, NULL, 0u, NULL, 0u);
        }
        d->vtcm_owner = 1;
    }
    uint32_t sc = npud_make_sc(method, in_n, out_n);
#if ERHAI_NPUD_MOCK_BUILD
    if (d->mock) {
        typedef struct { void *pv; uint32_t nLen; } rbuf_t;
        typedef union { rbuf_t buf; uint32_t h; } rarg_t;
        rarg_t args[SM8750_FASTRPC_MAX_ARGS];
        memset(args, 0, sizeof(args));
        for (uint32_t i = 0; i < in_n; ++i) {
            args[i].buf.pv = (uint8_t *)ins[i].buf + ins[i].offset;
            args[i].buf.nLen = (uint32_t)ins[i].len;
        }
        for (uint32_t i = 0; i < out_n; ++i) {
            args[in_n + i].buf.pv = (uint8_t *)outs[i].buf + outs[i].offset;
            args[in_n + i].buf.nLen = (uint32_t)outs[i].len;
        }
        return erhai_llm_skel_handle_invoke(d->mock_llm_handle, sc, args);
    }
#endif
    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    inv.handle = d->llm_handle;
    inv.sc = sc;
    inv.argCount = in_n + out_n;
    inv.timeoutMs = NPUD_INVOKE_TIMEOUT_MS;
    for (uint32_t i = 0; i < in_n; ++i) {
        inv.args[i].mapId = ins[i].map_id;
        inv.args[i].offset = ins[i].offset;
        inv.args[i].length = (uint32_t)ins[i].len;
        inv.args[i].flags = SM8750_FASTRPC_MAP_READ;
    }
    for (uint32_t i = 0; i < out_n; ++i) {
        inv.args[in_n + i].mapId = outs[i].map_id;
        inv.args[in_n + i].offset = outs[i].offset;
        inv.args[in_n + i].length = (uint32_t)outs[i].len;
        inv.args[in_n + i].flags = SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE;
    }
    int rc = cdsprpc_invoke(&d->sess, &inv, &out);
    if (rc != 0) return rc;
    return out.dspRet;
}

static int npud_invoke_ml_locked(npud_daemon_t *d, uint32_t method,
                                 npud_dma_t *ins, uint32_t in_n,
                                 npud_dma_t *outs, uint32_t out_n) {
    if (method != ERHAI_ML_METHOD_MLP_F16_CACHED_EXEC) {
        d->ml_vtcm_epoch++;
        if (d->ml_vtcm_epoch == 0u) d->ml_vtcm_epoch = 1u;
    }
    if (!d->mock && method != ERHAI_ML_METHOD_CLOSE && method != ERHAI_ML_METHOD_OPEN) {
        if (d->vtcm_owner == 1 && d->llm_loaded && d->llm_handle) {
            (void)npud_invoke_llm_locked(d, ERHAI_LLM_METHOD_CLOSE, NULL, 0u, NULL, 0u);
        }
        d->vtcm_owner = 2;
    }
    uint32_t sc = npud_make_sc(method, in_n, out_n);
#if ERHAI_NPUD_MOCK_BUILD
    if (d->mock) {
        erhai_ml_remote_arg_t args[SM8750_FASTRPC_MAX_ARGS];
        memset(args, 0, sizeof(args));
        for (uint32_t i = 0; i < in_n; ++i) {
            args[i].buf.pv = (uint8_t *)ins[i].buf + ins[i].offset;
            args[i].buf.nLen = (erhai_u32_t)ins[i].len;
        }
        for (uint32_t i = 0; i < out_n; ++i) {
            args[in_n + i].buf.pv = (uint8_t *)outs[i].buf + outs[i].offset;
            args[in_n + i].buf.nLen = (erhai_u32_t)outs[i].len;
        }
        return erhai_ml_skel_handle_invoke(d->mock_ml_handle, sc, args);
    }
#endif
    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    inv.handle = d->ml_handle;
    inv.sc = sc;
    inv.argCount = in_n + out_n;
    inv.timeoutMs = NPUD_INVOKE_TIMEOUT_MS;
    for (uint32_t i = 0; i < in_n; ++i) {
        inv.args[i].mapId = ins[i].map_id;
        inv.args[i].offset = ins[i].offset;
        inv.args[i].length = (uint32_t)ins[i].len;
        inv.args[i].flags = SM8750_FASTRPC_MAP_READ;
    }
    for (uint32_t i = 0; i < out_n; ++i) {
        inv.args[in_n + i].mapId = outs[i].map_id;
        inv.args[in_n + i].offset = outs[i].offset;
        inv.args[in_n + i].length = (uint32_t)outs[i].len;
        inv.args[in_n + i].flags = SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE;
    }
    int rc = cdsprpc_invoke(&d->sess, &inv, &out);
    if (rc != 0) return rc;
    return out.dspRet;
}

static void npud_set_power_locked(npud_daemon_t *d, int boost, uint32_t probe_iters) {
    uint32_t target_perf = boost ? Sm8750FastRpcPerfTurbo : Sm8750FastRpcPerfIdle;
    if (!d->mock) {
        struct Sm8750FastRpcControlIn cin;
        struct Sm8750FastRpcControlOut cout;
        memset(&cin, 0, sizeof(cin));
        memset(&cout, 0, sizeof(cout));
        cin.request = Sm8750FastRpcControlSetPerf;
        cin.perfLevel = target_perf;
        (void)cdsprpc_control(&d->sess, &cin, &cout);
    }
    if (d->llm_loaded) {
        npud_dma_t pin_b, pout_b;
        if (npud_dma_alloc_locked(d, &pin_b, sizeof(erhai_llm_power_in_t),
                                  SM8750_FASTRPC_MAP_READ) == 0) {
            if (npud_dma_alloc_locked(d, &pout_b, sizeof(erhai_llm_power_out_t),
                                      SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) == 0) {
                erhai_llm_power_in_t *pin = (erhai_llm_power_in_t *)pin_b.buf;
                pin->enable_boost = boost ? 1u : 0u;
                pin->probe_iters = probe_iters;
                if (npud_invoke_llm_locked(d, ERHAI_LLM_METHOD_POWER_CTRL, &pin_b, 1u, &pout_b, 1u) == 0) {
                    const erhai_llm_power_out_t *po = (const erhai_llm_power_out_t *)pout_b.buf;
                    if (po->vtcm_bytes > 0u) d->vtcm_bytes = po->vtcm_bytes;
                    if (po->ticks_delta > 0u && probe_iters > 0u) {
                        d->est_mhz = (double)po->upcycle_delta * 19.2 / (double)po->ticks_delta;
                    }
                }
                npud_dma_free_locked(d, &pout_b);
            }
            npud_dma_free_locked(d, &pin_b);
        }
    }
    d->boost_active = boost ? 1 : 0;
    d->perf_level = target_perf;
}

static void npud_ensure_awake_locked(npud_daemon_t *d) {
    d->last_active_us = npud_now_us();
    if (!d->boost_active) {
        npud_set_power_locked(d, 1, 0u);
        if (d->verbose) {
            fprintf(stderr, "[erhai-npud] woke CDSP to Turbo on demand\n");
        }
    }
}

static void *npud_idle_thread(void *arg) {
    npud_daemon_t *d = (npud_daemon_t *)arg;
    pthread_mutex_lock(&d->idle_lock);
    while (!d->idle_stop && !g_stop) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (long)NPUD_IDLE_POLL_MS * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        (void)pthread_cond_timedwait(&d->idle_cond, &d->idle_lock, &ts);
        if (d->idle_stop || g_stop) break;
        pthread_mutex_unlock(&d->idle_lock);

        if (d->idle_ms > 0u) {
            pthread_mutex_lock(&d->dsp_lock);
            uint64_t now = npud_now_us();
            if (d->active_dsp_ops == 0u && d->boost_active &&
                now > d->last_active_us &&
                (now - d->last_active_us) >= (uint64_t)d->idle_ms * 1000ull) {
                npud_set_power_locked(d, 0, 0u);
                d->idle_downclock_count++;
                if (d->verbose) {
                    fprintf(stderr, "[erhai-npud] idle >= %u ms: downclocked CDSP (count=%llu)\n",
                            d->idle_ms, (unsigned long long)d->idle_downclock_count);
                }
            }
            pthread_mutex_unlock(&d->dsp_lock);
        }

        pthread_mutex_lock(&d->idle_lock);
    }
    pthread_mutex_unlock(&d->idle_lock);
    return NULL;
}

static void npud_model_slot_free_locked(npud_daemon_t *d, npud_model_slot_t *s) {
    if (!s || !s->used) return;
    npud_dma_free_locked(d, &s->cfg);
    npud_dma_free_locked(d, &s->attn);
    npud_dma_free_locked(d, &s->ffn);
    npud_dma_free_locked(d, &s->norms);
    npud_dma_free_locked(d, &s->hidden);
    npud_dma_free_locked(d, &s->kv);
    npud_dma_free_locked(d, &s->stats);
    memset(s, 0, sizeof(*s));
}

static npud_model_slot_t *npud_find_model(npud_client_t *c, uint32_t model_id) {
    if (model_id == 0u) return NULL;
    for (uint32_t i = 0; i < NPUD_MAX_CLIENT_MODELS; ++i) {
        if (c->models[i].used && c->models[i].model_id == model_id) {
            return &c->models[i];
        }
    }
    return NULL;
}

static int npud_open_userpd(npud_daemon_t *d) {
    uint64_t t0 = npud_now_us();
    d->start_us = t0;
    d->last_active_us = t0;

#if ERHAI_NPUD_MOCK_BUILD
    if (d->mock) {
        typedef struct { void *pv; uint32_t nLen; } rbuf_t;
        typedef union { rbuf_t buf; uint32_t h; } rarg_t;
        rarg_t la[1] = { {.buf = {&d->mock_llm_handle, sizeof(d->mock_llm_handle)}} };
        int rc = erhai_llm_skel_handle_invoke(0, npud_make_sc(ERHAI_LLM_METHOD_OPEN, 0u, 1u), la);
        if (rc != 0) return rc;
        d->llm_loaded = 1;

        erhai_ml_remote_arg_t ma[1];
        memset(ma, 0, sizeof(ma));
        ma[0].buf.pv = &d->mock_ml_handle;
        ma[0].buf.nLen = sizeof(d->mock_ml_handle);
        rc = erhai_ml_skel_handle_invoke(0, erhai_ml_make_sc(ERHAI_ML_METHOD_OPEN, 0u, 1u), ma);
        if (rc != 0) return rc;
        d->ml_loaded = 1;
        d->cdsp_online = 1;
        d->userpd_client_id = 0x4d4f434bu;
        d->compute_cb = 2u;
        d->vtcm_bytes = 8u * 1024u * 1024u;
        d->est_mhz = 2112.0;
        d->userpd_boot_us = npud_now_us() - t0;
        npud_set_power_locked(d, 1, 0u);
        return 0;
    }
#endif

#ifdef __APPLE__
    int rc = cdsprpc_open_iokit(&d->sess);
    if (rc != 0) {
        fprintf(stderr, "[erhai-npud] cdsprpc_open_iokit failed rc=%d\n", rc);
        return rc;
    }

    struct Sm8750FastRpcDspInfo info;
    memset(&info, 0, sizeof(info));
    if (cdsprpc_get_dsp_info(&d->sess, &info) == 0) {
        d->cdsp_online = (int)info.cdspOnline;
        d->vtcm_bytes = info.vtcmBytes;
    }

    FILE *fp = fopen(d->shell_path, "rb");
    if (!fp) {
        fprintf(stderr, "[erhai-npud] cannot open shell %s: %s\n", d->shell_path, strerror(errno));
        cdsprpc_close(&d->sess);
        return errno ? errno : ENOENT;
    }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz <= 0 || fsz > 16L * 1024L * 1024L) {
        fclose(fp);
        cdsprpc_close(&d->sess);
        return EINVAL;
    }
    d->shell_buf = npud_alloc_page_aligned((size_t)fsz);
    if (!d->shell_buf || fread(d->shell_buf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fclose(fp);
        free(d->shell_buf);
        d->shell_buf = NULL;
        cdsprpc_close(&d->sess);
        return EIO;
    }
    fclose(fp);

    struct Sm8750FastRpcMemMapOut smo;
    memset(&smo, 0, sizeof(smo));
    rc = cdsprpc_mem_map(&d->sess, (uint64_t)(uintptr_t)d->shell_buf,
                         ((size_t)fsz + 4095u) & ~(size_t)4095u,
                         SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_EXEC_SHELL, &smo);
    if (rc != 0) {
        fprintf(stderr, "[erhai-npud] shell mem_map failed rc=%d\n", rc);
        free(d->shell_buf);
        d->shell_buf = NULL;
        cdsprpc_close(&d->sess);
        return rc;
    }
    d->shell_map_id = smo.mapId;

    static const uint32_t init_mem_candidates[] = {
        8u * 1024u * 1024u,
        4u * 1024u * 1024u,
        3u * 1024u * 1024u,
    };
    struct Sm8750FastRpcInitCreateUnsignedOut uo;
    uint32_t init_mem_used = init_mem_candidates[0];
    rc = ENOMEM;
    for (size_t i = 0; i < sizeof(init_mem_candidates) / sizeof(init_mem_candidates[0]); ++i) {
        memset(&uo, 0, sizeof(uo));
        init_mem_used = init_mem_candidates[i];
        rc = cdsprpc_init_create_unsigned(&d->sess, Sm8750FastRpcDomainCompute, 2u,
                                          d->shell_map_id, (uint32_t)fsz,
                                          init_mem_used, &uo);
        if (rc == 0 && uo.dspRet == 0) break;
        if (rc != ENOMEM) break;
    }
    if (rc != 0 || uo.dspRet != 0) {
        fprintf(stderr, "[erhai-npud] INIT_CREATE_UNSIGNED failed rc=%d dspRet=0x%x\n",
                rc, (unsigned)uo.dspRet);
        cdsprpc_mem_unmap(&d->sess, d->shell_map_id);
        d->shell_map_id = 0u;
        free(d->shell_buf);
        d->shell_buf = NULL;
        cdsprpc_close(&d->sess);
        return rc ? rc : EIO;
    }
    d->userpd_client_id = uo.clientId;
    d->compute_cb = uo.computeCb;
    d->cdsp_online = 1;

    const char *dirs[1] = { d->skel_dir };
    rc = cdsprpc_listener_start(&d->sess, dirs, 1u, &d->listener);
    if (rc != 0) {
        fprintf(stderr, "[erhai-npud] cdsprpc_listener_start failed rc=%d\n", rc);
        cdsprpc_mem_unmap(&d->sess, d->shell_map_id);
        d->shell_map_id = 0u;
        free(d->shell_buf);
        d->shell_buf = NULL;
        cdsprpc_close(&d->sess);
        return rc;
    }

    char errbuf[256];
    memset(errbuf, 0, sizeof(errbuf));
    rc = cdsprpc_remotectl_open(&d->sess,
                                "file:///liberhai_llm_skel.so?erhai_llm_skel_handle_invoke&_modver=1.0",
                                &d->llm_handle, errbuf, sizeof(errbuf));
    if (rc == 0) {
        d->llm_loaded = 1;
    } else {
        fprintf(stderr, "[erhai-npud] warn: liberhai_llm_skel.so load failed rc=%d err=%s\n", rc, errbuf);
    }

    memset(errbuf, 0, sizeof(errbuf));
    rc = cdsprpc_remotectl_open(&d->sess, ERHAI_ML_SKEL_URI,
                                &d->ml_handle, errbuf, sizeof(errbuf));
    if (rc == 0) {
        d->ml_loaded = 1;
    } else {
        fprintf(stderr, "[erhai-npud] warn: liberhai_ml_skel.so load failed rc=%d err=%s\n", rc, errbuf);
    }

    if (!d->llm_loaded && !d->ml_loaded) {
        fprintf(stderr, "[erhai-npud] fatal: neither llm nor ml skel loaded from %s\n", d->skel_dir);
        cdsprpc_listener_stop(d->listener);
        d->listener = NULL;
        cdsprpc_mem_unmap(&d->sess, d->shell_map_id);
        d->shell_map_id = 0u;
        free(d->shell_buf);
        d->shell_buf = NULL;
        cdsprpc_close(&d->sess);
        return ENOENT;
    }

    d->userpd_boot_us = npud_now_us() - t0;
    npud_set_power_locked(d, 1, 16384u);

    printf("[erhai-npud] persistent UserPD ready: client_id=0x%x cb=%u init_mem=%u KiB "
           "boot=%.2f ms llm=%d(0x%x) ml=%d(0x%x) vtcm=%u B est_mhz=%.1f\n",
           d->userpd_client_id, d->compute_cb, init_mem_used / 1024u,
           (double)d->userpd_boot_us / 1000.0,
           d->llm_loaded, d->llm_handle, d->ml_loaded, d->ml_handle,
           d->vtcm_bytes, d->est_mhz);
    fflush(stdout);
    return 0;
#else
    fprintf(stderr, "[erhai-npud] non-Apple host requires --mock\n");
    return ENOTSUP;
#endif
}

static void npud_close_userpd(npud_daemon_t *d) {
    pthread_mutex_lock(&d->dsp_lock);
    if (d->boost_active) {
        npud_set_power_locked(d, 0, 0u);
    }
#if ERHAI_NPUD_MOCK_BUILD
    if (d->mock) {
        if (d->llm_loaded) {
            erhai_llm_skel_handle_invoke(d->mock_llm_handle,
                                         npud_make_sc(ERHAI_LLM_METHOD_CLOSE, 0u, 0u), NULL);
            d->llm_loaded = 0;
        }
        if (d->ml_loaded) {
            erhai_ml_skel_handle_invoke(d->mock_ml_handle,
                                        erhai_ml_make_sc(ERHAI_ML_METHOD_CLOSE, 0u, 0u), NULL);
            d->ml_loaded = 0;
        }
        pthread_mutex_unlock(&d->dsp_lock);
        return;
    }
#endif
    if (d->ml_loaded && d->ml_handle) {
        cdsprpc_remotectl_close(&d->sess, d->ml_handle);
        d->ml_handle = 0u;
        d->ml_loaded = 0;
    }
    if (d->llm_loaded && d->llm_handle) {
        cdsprpc_remotectl_close(&d->sess, d->llm_handle);
        d->llm_handle = 0u;
        d->llm_loaded = 0;
    }
    if (d->listener) {
        cdsprpc_listener_stop(d->listener);
        d->listener = NULL;
    }
    if (d->shell_map_id) {
        cdsprpc_mem_unmap(&d->sess, d->shell_map_id);
        d->shell_map_id = 0u;
    }
    free(d->shell_buf);
    d->shell_buf = NULL;
    cdsprpc_close(&d->sess);
    pthread_mutex_unlock(&d->dsp_lock);
}

/* ---- Opcode Handlers ---- */

static int npud_handle_vision(npud_daemon_t *d, int fd, uint32_t req_id,
                              const uint8_t *payload, uint32_t payload_len) {
    if (payload_len < sizeof(erhai_npud_vision_req_t)) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_VISION_OP, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_vision_req_t req;
    memcpy(&req, payload, sizeof(req));
    uint64_t expected = (uint64_t)sizeof(req) + req.in0_len + req.in1_len + req.in2_len;
    if (expected != payload_len || req.out_len > ERHAI_NPUD_MAX_PAYLOAD - sizeof(erhai_npud_vision_resp_t)) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_VISION_OP, req_id, EINVAL, NULL, 0u);
    }

    const uint8_t *in0_src = payload + sizeof(req);
    const uint8_t *in1_src = in0_src + req.in0_len;
    const uint8_t *in2_src = in1_src + req.in1_len;

    pthread_mutex_lock(&d->dsp_lock);
    if (!d->ml_loaded) {
        d->failed_requests++;
        pthread_mutex_unlock(&d->dsp_lock);
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_VISION_OP, req_id, ENODEV, NULL, 0u);
    }
    d->active_dsp_ops++;
    npud_ensure_awake_locked(d);

    int rc = 0;
    uint64_t t0 = npud_now_us();
    erhai_npud_vision_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint8_t *resp_buf = NULL;
    uint32_t resp_total = 0u;

    if (req.ml_method == ERHAI_ML_METHOD_CAP_PROBE) {
        npud_dma_t cap_b;
        rc = npud_dma_alloc_locked(d, &cap_b, sizeof(erhai_ml_cap_probe_t),
                                   SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);
        if (rc == 0) {
            rc = npud_invoke_ml_locked(d, ERHAI_ML_METHOD_CAP_PROBE, NULL, 0u, &cap_b, 1u);
            if (rc == 0) {
                resp.wall_us = npud_now_us() - t0;
                resp.out_len = (uint32_t)sizeof(erhai_ml_cap_probe_t);
                resp_total = (uint32_t)(sizeof(resp) + resp.out_len);
                resp_buf = (uint8_t *)malloc(resp_total);
                if (resp_buf) {
                    memcpy(resp_buf, &resp, sizeof(resp));
                    memcpy(resp_buf + sizeof(resp), cap_b.buf, resp.out_len);
                } else {
                    rc = ENOMEM;
                }
            }
            npud_dma_free_locked(d, &cap_b);
        }
    } else if (req.ml_method == ERHAI_ML_METHOD_GEMM_I8_I32 ||
               req.ml_method == ERHAI_ML_METHOD_GEMV_I8_I32 ||
               req.ml_method == ERHAI_ML_METHOD_CONV2D_DW3X3_I8 ||
               req.ml_method == ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6) {
        if (req.in0_len == 0u || req.in1_len == 0u || req.out_len == 0u) {
            rc = EINVAL;
        } else {
            size_t psize = (req.ml_method == ERHAI_ML_METHOD_CONV2D_DW3X3_I8)
                               ? sizeof(erhai_ml_conv_dw3x3_params_t)
                               : (req.ml_method == ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6)
                                     ? sizeof(erhai_ml_conv_pw1x1_params_t)
                                     : sizeof(erhai_ml_gemm_params_t);
            int has_bias = (req.ml_method == ERHAI_ML_METHOD_CONV2D_DW3X3_I8 ||
                            req.ml_method == ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6);
            if (has_bias && req.in2_len == 0u) {
                rc = EINVAL;
            } else {
                npud_dma_t p_b, i0_b, i1_b, i2_b, o_b, st_b;
                memset(&p_b, 0, sizeof(p_b));
                memset(&i0_b, 0, sizeof(i0_b));
                memset(&i1_b, 0, sizeof(i1_b));
                memset(&i2_b, 0, sizeof(i2_b));
                memset(&o_b, 0, sizeof(o_b));
                memset(&st_b, 0, sizeof(st_b));
                if ((rc = npud_dma_alloc_locked(d, &p_b, psize, SM8750_FASTRPC_MAP_READ)) == 0 &&
                    (rc = npud_dma_alloc_locked(d, &i0_b, req.in0_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
                    (rc = npud_dma_alloc_locked(d, &i1_b, req.in1_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
                    (!has_bias || (rc = npud_dma_alloc_locked(d, &i2_b, req.in2_len, SM8750_FASTRPC_MAP_READ)) == 0) &&
                    (rc = npud_dma_alloc_locked(d, &o_b, req.out_len, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
                    (rc = npud_dma_alloc_locked(d, &st_b, sizeof(erhai_ml_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
                    memcpy(p_b.buf, &req.params, psize);
                    memcpy(i0_b.buf, in0_src, req.in0_len);
                    memcpy(i1_b.buf, in1_src, req.in1_len);
                    if (has_bias) memcpy(i2_b.buf, in2_src, req.in2_len);

                    npud_dma_t ins[4] = { p_b, i0_b, i1_b, i2_b };
                    npud_dma_t outs[2] = { o_b, st_b };
                    rc = npud_invoke_ml_locked(d, req.ml_method, ins, has_bias ? 4u : 3u, outs, 2u);
                    if (rc == 0) {
                        memcpy(&resp.stats, st_b.buf, sizeof(resp.stats));
                        resp.wall_us = npud_now_us() - t0;
                        resp.out_len = req.out_len;
                        resp_total = (uint32_t)(sizeof(resp) + req.out_len);
                        resp_buf = (uint8_t *)malloc(resp_total);
                        if (resp_buf) {
                            memcpy(resp_buf, &resp, sizeof(resp));
                            memcpy(resp_buf + sizeof(resp), o_b.buf, req.out_len);
                        } else {
                            rc = ENOMEM;
                        }
                    }
                }
                npud_dma_free_locked(d, &st_b);
                npud_dma_free_locked(d, &o_b);
                npud_dma_free_locked(d, &i2_b);
                npud_dma_free_locked(d, &i1_b);
                npud_dma_free_locked(d, &i0_b);
                npud_dma_free_locked(d, &p_b);
            }
        }
    } else {
        rc = EINVAL;
    }

    if (rc != 0) d->failed_requests++;
    d->active_dsp_ops--;
    d->last_active_us = npud_now_us();
    pthread_mutex_unlock(&d->dsp_lock);

    int wrc = erhai_npud_send_resp(fd, ERHAI_NPUD_OP_VISION_OP, req_id, rc,
                                   rc == 0 ? resp_buf : NULL, rc == 0 ? resp_total : 0u);
    free(resp_buf);
    return wrc;
}

static int npud_handle_llm_gemv(npud_daemon_t *d, int fd, uint32_t req_id,
                                const uint8_t *payload, uint32_t payload_len) {
    if (payload_len < sizeof(erhai_npud_llm_gemv_req_t)) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_LLM_GEMV, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_llm_gemv_req_t req;
    memcpy(&req, payload, sizeof(req));
    uint64_t expected = (uint64_t)sizeof(req) + req.w_len + req.x_len;
    if (expected != payload_len || req.cfg.N == 0u || req.cfg.K == 0u ||
        req.w_len == 0u || req.x_len == 0u) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_LLM_GEMV, req_id, EINVAL, NULL, 0u);
    }
    uint64_t y_bytes64 = (uint64_t)req.cfg.N * 4ull;
    if (y_bytes64 > ERHAI_NPUD_MAX_PAYLOAD - sizeof(erhai_npud_llm_gemv_resp_t)) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_LLM_GEMV, req_id, EMSGSIZE, NULL, 0u);
    }
    uint32_t y_len = (uint32_t)y_bytes64;

    pthread_mutex_lock(&d->dsp_lock);
    if (!d->llm_loaded) {
        d->failed_requests++;
        pthread_mutex_unlock(&d->dsp_lock);
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_LLM_GEMV, req_id, ENODEV, NULL, 0u);
    }
    d->active_dsp_ops++;
    npud_ensure_awake_locked(d);

    int rc = 0;
    uint64_t t0 = npud_now_us();
    uint8_t *resp_buf = NULL;
    uint32_t resp_total = 0u;
    npud_dma_t cfg_b, w_b, x_b, y_b, st_b;
    memset(&cfg_b, 0, sizeof(cfg_b));
    memset(&w_b, 0, sizeof(w_b));
    memset(&x_b, 0, sizeof(x_b));
    memset(&y_b, 0, sizeof(y_b));
    memset(&st_b, 0, sizeof(st_b));

    if ((rc = npud_dma_alloc_locked(d, &cfg_b, sizeof(erhai_llm_gemv_cfg_t), SM8750_FASTRPC_MAP_READ)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &w_b, req.w_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &x_b, req.x_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &y_b, y_len, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &st_b, sizeof(erhai_llm_gemv_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
        memcpy(cfg_b.buf, &req.cfg, sizeof(req.cfg));
        memcpy(w_b.buf, payload + sizeof(req), req.w_len);
        memcpy(x_b.buf, payload + sizeof(req) + req.w_len, req.x_len);
        npud_dma_t ins[3] = { cfg_b, w_b, x_b };
        npud_dma_t outs[2] = { y_b, st_b };
        rc = npud_invoke_llm_locked(d, ERHAI_LLM_METHOD_GEMV_BENCH, ins, 3u, outs, 2u);
        if (rc == 0) {
            erhai_npud_llm_gemv_resp_t resp;
            memset(&resp, 0, sizeof(resp));
            memcpy(&resp.stats, st_b.buf, sizeof(resp.stats));
            resp.wall_us = npud_now_us() - t0;
            resp.y_len = y_len;
            resp_total = (uint32_t)(sizeof(resp) + y_len);
            resp_buf = (uint8_t *)malloc(resp_total);
            if (resp_buf) {
                memcpy(resp_buf, &resp, sizeof(resp));
                memcpy(resp_buf + sizeof(resp), y_b.buf, y_len);
            } else {
                rc = ENOMEM;
            }
        }
    }
    npud_dma_free_locked(d, &st_b);
    npud_dma_free_locked(d, &y_b);
    npud_dma_free_locked(d, &x_b);
    npud_dma_free_locked(d, &w_b);
    npud_dma_free_locked(d, &cfg_b);

    if (rc != 0) d->failed_requests++;
    d->active_dsp_ops--;
    d->last_active_us = npud_now_us();
    pthread_mutex_unlock(&d->dsp_lock);

    int wrc = erhai_npud_send_resp(fd, ERHAI_NPUD_OP_LLM_GEMV, req_id, rc,
                                   rc == 0 ? resp_buf : NULL, rc == 0 ? resp_total : 0u);
    free(resp_buf);
    return wrc;
}

static int npud_handle_llm_load_model(npud_client_t *c, uint32_t req_id,
                                      const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (payload_len < sizeof(erhai_npud_llm_load_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_LOAD_MODEL, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_llm_load_req_t req;
    memcpy(&req, payload, sizeof(req));
    uint64_t expected = (uint64_t)sizeof(req) + req.attn_len + req.ffn_len + req.norms_len;
    if (expected != payload_len || req.attn_len == 0u || req.ffn_len == 0u ||
        req.norms_len == 0u || req.kv_bytes == 0u || req.max_hidden_bytes == 0u) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_LOAD_MODEL, req_id, EINVAL, NULL, 0u);
    }

    npud_model_slot_t *slot = NULL;
    for (uint32_t i = 0; i < NPUD_MAX_CLIENT_MODELS; ++i) {
        if (!c->models[i].used) {
            slot = &c->models[i];
            break;
        }
    }
    if (!slot) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_LOAD_MODEL, req_id, ENOSPC, NULL, 0u);
    }

    pthread_mutex_lock(&d->dsp_lock);
    if (!d->llm_loaded) {
        d->failed_requests++;
        pthread_mutex_unlock(&d->dsp_lock);
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_LOAD_MODEL, req_id, ENODEV, NULL, 0u);
    }
    int rc = 0;
    memset(slot, 0, sizeof(*slot));
    if ((rc = npud_dma_alloc_locked(d, &slot->cfg, sizeof(erhai_llm_step_cfg_t), SM8750_FASTRPC_MAP_READ)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &slot->attn, req.attn_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &slot->ffn, req.ffn_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &slot->norms, req.norms_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &slot->hidden, req.max_hidden_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &slot->kv, req.kv_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
        (rc = npud_dma_alloc_locked(d, &slot->stats, sizeof(erhai_llm_step_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
        const uint8_t *p = payload + sizeof(req);
        memcpy(slot->attn.buf, p, req.attn_len);
        p += req.attn_len;
        memcpy(slot->ffn.buf, p, req.ffn_len);
        p += req.ffn_len;
        memcpy(slot->norms.buf, p, req.norms_len);
        slot->used = 1;
        slot->model_id = ++d->next_model_id;
        slot->mapped_bytes = (uint64_t)req.attn_len + req.ffn_len + req.norms_len +
                             req.kv_bytes + req.max_hidden_bytes;
    } else {
        slot->used = 1;
        npud_model_slot_free_locked(d, slot);
        d->failed_requests++;
    }
    erhai_npud_llm_load_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    if (rc == 0) {
        resp.model_id = slot->model_id;
        resp.mapped_buffers = 7u;
        resp.mapped_bytes = slot->mapped_bytes;
    }
    pthread_mutex_unlock(&d->dsp_lock);

    return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_LOAD_MODEL, req_id, rc,
                                rc == 0 ? &resp : NULL, rc == 0 ? (uint32_t)sizeof(resp) : 0u);
}

static int npud_handle_llm_unload_model(npud_client_t *c, uint32_t req_id,
                                        const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (payload_len != sizeof(erhai_npud_llm_unload_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_UNLOAD_MODEL, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_llm_unload_req_t req;
    memcpy(&req, payload, sizeof(req));
    npud_model_slot_t *slot = npud_find_model(c, req.model_id);
    if (!slot) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_UNLOAD_MODEL, req_id, ENOENT, NULL, 0u);
    }
    pthread_mutex_lock(&d->dsp_lock);
    npud_model_slot_free_locked(d, slot);
    pthread_mutex_unlock(&d->dsp_lock);
    return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_UNLOAD_MODEL, req_id, 0, NULL, 0u);
}

static int npud_handle_llm_step(npud_client_t *c, uint32_t req_id,
                                const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (payload_len < sizeof(erhai_npud_llm_step_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_llm_step_req_t req;
    memcpy(&req, payload, sizeof(req));
    if (req.hidden_len == 0u || req.hidden_len > ERHAI_NPUD_MAX_PAYLOAD - sizeof(erhai_npud_llm_step_resp_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, req_id, EINVAL, NULL, 0u);
    }

    int rc = 0;
    uint8_t *resp_buf = NULL;
    uint32_t resp_total = 0u;

    if (req.model_id != 0u) {
        if ((uint64_t)sizeof(req) + req.hidden_len != payload_len) {
            return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, req_id, EINVAL, NULL, 0u);
        }
        npud_model_slot_t *slot = npud_find_model(c, req.model_id);
        if (!slot || req.hidden_len > slot->hidden.len) {
            return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, req_id,
                                        slot ? EINVAL : ENOENT, NULL, 0u);
        }
        pthread_mutex_lock(&d->dsp_lock);
        d->active_dsp_ops++;
        npud_ensure_awake_locked(d);
        uint64_t t0 = npud_now_us();

        memcpy(slot->cfg.buf, &req.cfg, sizeof(req.cfg));
        memcpy(slot->hidden.buf, payload + sizeof(req), req.hidden_len);
        if (req.reset_kv) {
            memset(slot->kv.buf, 0, slot->kv.len);
        }
        npud_dma_t hidden_view = slot->hidden;
        hidden_view.len = req.hidden_len;
        npud_dma_t ins[4] = { slot->cfg, slot->attn, slot->ffn, slot->norms };
        npud_dma_t outs[3] = { hidden_view, slot->kv, slot->stats };
        rc = npud_invoke_llm_locked(d, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 4u, outs, 3u);
        if (rc == 0) {
            erhai_npud_llm_step_resp_t resp;
            memset(&resp, 0, sizeof(resp));
            memcpy(&resp.stats, slot->stats.buf, sizeof(resp.stats));
            resp.wall_us = npud_now_us() - t0;
            resp.hidden_len = req.hidden_len;
            resp_total = (uint32_t)(sizeof(resp) + req.hidden_len);
            resp_buf = (uint8_t *)malloc(resp_total);
            if (resp_buf) {
                memcpy(resp_buf, &resp, sizeof(resp));
                memcpy(resp_buf + sizeof(resp), slot->hidden.buf, req.hidden_len);
            } else {
                rc = ENOMEM;
            }
        }
        if (rc != 0) d->failed_requests++;
        d->active_dsp_ops--;
        d->last_active_us = npud_now_us();
        pthread_mutex_unlock(&d->dsp_lock);
    } else {
        uint64_t expected = (uint64_t)sizeof(req) + req.attn_len + req.ffn_len +
                            req.norms_len + req.hidden_len + req.kv_len;
        if (expected != payload_len || req.attn_len == 0u || req.ffn_len == 0u ||
            req.norms_len == 0u || req.kv_len == 0u) {
            return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, req_id, EINVAL, NULL, 0u);
        }
        pthread_mutex_lock(&d->dsp_lock);
        if (!d->llm_loaded) {
            d->failed_requests++;
            pthread_mutex_unlock(&d->dsp_lock);
            return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, req_id, ENODEV, NULL, 0u);
        }
        d->active_dsp_ops++;
        npud_ensure_awake_locked(d);
        uint64_t t0 = npud_now_us();

        npud_dma_t cfg_b, attn_b, ffn_b, norms_b, hid_b, kv_b, st_b;
        memset(&cfg_b, 0, sizeof(cfg_b));
        memset(&attn_b, 0, sizeof(attn_b));
        memset(&ffn_b, 0, sizeof(ffn_b));
        memset(&norms_b, 0, sizeof(norms_b));
        memset(&hid_b, 0, sizeof(hid_b));
        memset(&kv_b, 0, sizeof(kv_b));
        memset(&st_b, 0, sizeof(st_b));
        if ((rc = npud_dma_alloc_locked(d, &cfg_b, sizeof(erhai_llm_step_cfg_t), SM8750_FASTRPC_MAP_READ)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &attn_b, req.attn_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &ffn_b, req.ffn_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &norms_b, req.norms_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &hid_b, req.hidden_len, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &kv_b, req.kv_len, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &st_b, sizeof(erhai_llm_step_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
            const uint8_t *p = payload + sizeof(req);
            memcpy(cfg_b.buf, &req.cfg, sizeof(req.cfg));
            memcpy(attn_b.buf, p, req.attn_len); p += req.attn_len;
            memcpy(ffn_b.buf, p, req.ffn_len); p += req.ffn_len;
            memcpy(norms_b.buf, p, req.norms_len); p += req.norms_len;
            memcpy(hid_b.buf, p, req.hidden_len); p += req.hidden_len;
            memcpy(kv_b.buf, p, req.kv_len);

            npud_dma_t ins[4] = { cfg_b, attn_b, ffn_b, norms_b };
            npud_dma_t outs[3] = { hid_b, kv_b, st_b };
            rc = npud_invoke_llm_locked(d, ERHAI_LLM_METHOD_TRANSFORMER_STEP, ins, 4u, outs, 3u);
            if (rc == 0) {
                erhai_npud_llm_step_resp_t resp;
                memset(&resp, 0, sizeof(resp));
                memcpy(&resp.stats, st_b.buf, sizeof(resp.stats));
                resp.wall_us = npud_now_us() - t0;
                resp.hidden_len = req.hidden_len;
                resp_total = (uint32_t)(sizeof(resp) + req.hidden_len);
                resp_buf = (uint8_t *)malloc(resp_total);
                if (resp_buf) {
                    memcpy(resp_buf, &resp, sizeof(resp));
                    memcpy(resp_buf + sizeof(resp), hid_b.buf, req.hidden_len);
                } else {
                    rc = ENOMEM;
                }
            }
        }
        npud_dma_free_locked(d, &st_b);
        npud_dma_free_locked(d, &kv_b);
        npud_dma_free_locked(d, &hid_b);
        npud_dma_free_locked(d, &norms_b);
        npud_dma_free_locked(d, &ffn_b);
        npud_dma_free_locked(d, &attn_b);
        npud_dma_free_locked(d, &cfg_b);

        if (rc != 0) d->failed_requests++;
        d->active_dsp_ops--;
        d->last_active_us = npud_now_us();
        pthread_mutex_unlock(&d->dsp_lock);
    }

    int wrc = erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_LLM_PREFILL_DECODE, req_id, rc,
                                   rc == 0 ? resp_buf : NULL, rc == 0 ? resp_total : 0u);
    free(resp_buf);
    return wrc;
}

static int npud_handle_iosurface(npud_daemon_t *d, int fd, uint32_t req_id,
                                 const uint8_t *payload, uint32_t payload_len) {
    if (payload_len < sizeof(erhai_npud_iosurface_req_t)) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_IOSURFACE_OP, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_iosurface_req_t req;
    memcpy(&req, payload, sizeof(req));
    uint64_t inline_w = (req.weight_surface_id == 0u) ? (uint64_t)req.weight_len : 0ull;
    uint64_t expected = (uint64_t)sizeof(req) + inline_w + req.bias_len;
    if (expected != payload_len || req.in_surface_id == 0u || req.out_surface_id == 0u ||
        req.in_len == 0u || req.weight_len == 0u || req.out_len == 0u) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_IOSURFACE_OP, req_id, EINVAL, NULL, 0u);
    }
    if (req.ml_method != ERHAI_ML_METHOD_GEMM_I8_I32 &&
        req.ml_method != ERHAI_ML_METHOD_GEMV_I8_I32 &&
        req.ml_method != ERHAI_ML_METHOD_CONV2D_DW3X3_I8 &&
        req.ml_method != ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_IOSURFACE_OP, req_id, EINVAL, NULL, 0u);
    }

#ifndef __APPLE__
    (void)d;
    return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_IOSURFACE_OP, req_id, ENOTSUP, NULL, 0u);
#else
    int has_bias = (req.ml_method == ERHAI_ML_METHOD_CONV2D_DW3X3_I8 ||
                    req.ml_method == ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6);
    if (has_bias && req.bias_len == 0u) {
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_IOSURFACE_OP, req_id, EINVAL, NULL, 0u);
    }

    int in_place = (req.in_surface_id == req.out_surface_id);
    IOSurfaceRef in_surf = IOSurfaceLookup(req.in_surface_id);
    IOSurfaceRef out_surf = in_place ? in_surf : IOSurfaceLookup(req.out_surface_id);
    IOSurfaceRef w_surf = (req.weight_surface_id != 0u) ? IOSurfaceLookup(req.weight_surface_id) : NULL;
    if (!in_surf || !out_surf || (req.weight_surface_id != 0u && !w_surf)) {
        if (w_surf) CFRelease(w_surf);
        if (!in_place && out_surf) CFRelease(out_surf);
        if (in_surf) CFRelease(in_surf);
        return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_IOSURFACE_OP, req_id, ENOENT, NULL, 0u);
    }

    IOSurfaceLockOptions in_lock_opts = in_place ? 0 : kIOSurfaceLockReadOnly;
    int in_locked = (IOSurfaceLock(in_surf, in_lock_opts, NULL) == kIOReturnSuccess);
    int out_locked = in_place ? in_locked : (IOSurfaceLock(out_surf, 0, NULL) == kIOReturnSuccess);
    int w_locked = (w_surf == NULL) ? 1 : (IOSurfaceLock(w_surf, kIOSurfaceLockReadOnly, NULL) == kIOReturnSuccess);

    int rc = 0;
    erhai_npud_iosurface_resp_t resp;
    memset(&resp, 0, sizeof(resp));

    if (!in_locked || !out_locked || !w_locked) {
        rc = EACCES;
    } else {
        void *in_base = IOSurfaceGetBaseAddress(in_surf);
        size_t in_alloc = IOSurfaceGetAllocSize(in_surf);
        void *out_base = IOSurfaceGetBaseAddress(out_surf);
        size_t out_alloc = IOSurfaceGetAllocSize(out_surf);
        void *w_base = w_surf ? IOSurfaceGetBaseAddress(w_surf) : NULL;
        size_t w_alloc = w_surf ? IOSurfaceGetAllocSize(w_surf) : 0u;

        if (!in_base || !out_base || in_alloc < req.in_len || out_alloc < req.out_len ||
            (((uintptr_t)in_base & 4095u) != 0u) || (((uintptr_t)out_base & 4095u) != 0u) ||
            (w_surf && (!w_base || w_alloc < req.weight_len || (((uintptr_t)w_base & 4095u) != 0u)))) {
            rc = EINVAL;
        } else {
            pthread_mutex_lock(&d->dsp_lock);
            if (!d->ml_loaded) {
                rc = ENODEV;
            } else {
                d->active_dsp_ops++;
                npud_ensure_awake_locked(d);
                uint64_t t0 = npud_now_us();

                size_t psize = (req.ml_method == ERHAI_ML_METHOD_CONV2D_DW3X3_I8)
                                   ? sizeof(erhai_ml_conv_dw3x3_params_t)
                                   : (req.ml_method == ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6)
                                         ? sizeof(erhai_ml_conv_pw1x1_params_t)
                                         : sizeof(erhai_ml_gemm_params_t);

                npud_dma_t p_b, in_b, w_b, bias_b, out_b, st_b;
                memset(&p_b, 0, sizeof(p_b));
                memset(&in_b, 0, sizeof(in_b));
                memset(&w_b, 0, sizeof(w_b));
                memset(&bias_b, 0, sizeof(bias_b));
                memset(&out_b, 0, sizeof(out_b));
                memset(&st_b, 0, sizeof(st_b));

                /* Map IOSurface backing addresses directly into CDSP SMMU (zero-copy). */
                uint32_t in_flags = in_place ? (SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)
                                             : SM8750_FASTRPC_MAP_READ;
                struct Sm8750FastRpcMemMapOut mo;
                memset(&mo, 0, sizeof(mo));
                size_t in_map_len = (in_alloc + 4095u) & ~(size_t)4095u;
                rc = d->mock ? 0 : cdsprpc_mem_map(&d->sess, (uint64_t)(uintptr_t)in_base,
                                                   in_map_len, in_flags, &mo);
                if (rc == 0) {
                    in_b.buf = in_base;
                    in_b.len = req.in_len;
                    in_b.map_id = d->mock ? 1u : mo.mapId;
                    in_b.mapped = 1;
                    d->active_mappings++;
                }

                if (rc == 0) {
                    if (in_place) {
                        out_b = in_b;
                        out_b.len = req.out_len;
                        out_b.mapped = 0; /* shared with in_b, unmap once */
                    } else {
                        memset(&mo, 0, sizeof(mo));
                        size_t out_map_len = (out_alloc + 4095u) & ~(size_t)4095u;
                        rc = d->mock ? 0 : cdsprpc_mem_map(&d->sess, (uint64_t)(uintptr_t)out_base,
                                                           out_map_len,
                                                           SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &mo);
                        if (rc == 0) {
                            out_b.buf = out_base;
                            out_b.len = req.out_len;
                            out_b.map_id = d->mock ? 1u : mo.mapId;
                            out_b.mapped = 1;
                            d->active_mappings++;
                        }
                    }
                }

                if (rc == 0) {
                    if (w_surf) {
                        memset(&mo, 0, sizeof(mo));
                        size_t w_map_len = (w_alloc + 4095u) & ~(size_t)4095u;
                        rc = d->mock ? 0 : cdsprpc_mem_map(&d->sess, (uint64_t)(uintptr_t)w_base,
                                                           w_map_len, SM8750_FASTRPC_MAP_READ, &mo);
                        if (rc == 0) {
                            w_b.buf = w_base;
                            w_b.len = req.weight_len;
                            w_b.map_id = d->mock ? 1u : mo.mapId;
                            w_b.mapped = 1;
                            d->active_mappings++;
                        }
                    } else {
                        rc = npud_dma_alloc_locked(d, &w_b, req.weight_len, SM8750_FASTRPC_MAP_READ);
                        if (rc == 0) memcpy(w_b.buf, payload + sizeof(req), req.weight_len);
                    }
                }

                if (rc == 0 && has_bias) {
                    rc = npud_dma_alloc_locked(d, &bias_b, req.bias_len, SM8750_FASTRPC_MAP_READ);
                    if (rc == 0) {
                        memcpy(bias_b.buf, payload + sizeof(req) + (w_surf ? 0u : req.weight_len), req.bias_len);
                    }
                }

                if (rc == 0 &&
                    (rc = npud_dma_alloc_locked(d, &p_b, psize, SM8750_FASTRPC_MAP_READ)) == 0 &&
                    (rc = npud_dma_alloc_locked(d, &st_b, sizeof(erhai_ml_stats_t),
                                                SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
                    memcpy(p_b.buf, &req.params, psize);
                    npud_dma_t ins[4] = { p_b, in_b, w_b, bias_b };
                    npud_dma_t outs[2] = { out_b, st_b };
                    rc = npud_invoke_ml_locked(d, req.ml_method, ins, has_bias ? 4u : 3u, outs, 2u);
                    if (rc == 0) {
                        memcpy(&resp.stats, st_b.buf, sizeof(resp.stats));
                        resp.wall_us = npud_now_us() - t0;
                        resp.zero_copy_mapped = 1u;
                        resp.in_surf_bytes = (uint32_t)in_alloc;
                        resp.out_surf_bytes = (uint32_t)out_alloc;
                    }
                }

                npud_dma_free_locked(d, &st_b);
                npud_dma_free_locked(d, &p_b);
                npud_dma_free_locked(d, &bias_b);
                npud_dma_free_locked(d, &w_b);
                npud_dma_free_locked(d, &out_b);
                npud_dma_free_locked(d, &in_b);

                if (rc != 0) d->failed_requests++;
                d->active_dsp_ops--;
                d->last_active_us = npud_now_us();
            }
            pthread_mutex_unlock(&d->dsp_lock);
        }
    }

    if (w_surf) {
        if (w_locked) IOSurfaceUnlock(w_surf, kIOSurfaceLockReadOnly, NULL);
        CFRelease(w_surf);
    }
    if (!in_place) {
        if (out_locked) IOSurfaceUnlock(out_surf, 0, NULL);
        CFRelease(out_surf);
    }
    if (in_locked) IOSurfaceUnlock(in_surf, in_lock_opts, NULL);
    CFRelease(in_surf);

    return erhai_npud_send_resp(fd, ERHAI_NPUD_OP_IOSURFACE_OP, req_id, rc,
                                rc == 0 ? &resp : NULL, rc == 0 ? (uint32_t)sizeof(resp) : 0u);
#endif
}

/* ---- N6-2 MIL/Espresso Graph Execution & Multi-IOSurface Zero-Copy ---- */

static void npud_graph_slot_free_locked(npud_daemon_t *d, npud_graph_slot_t *s) {
    if (!s || !s->used) return;
    npud_dma_free_locked(d, &s->llm_stats);
    npud_dma_free_locked(d, &s->llm_cfg);
    npud_dma_free_locked(d, &s->ml_stats);
    npud_dma_free_locked(d, &s->ml_params);
    for (uint32_t i = 0; i < ERHAI_MIL_MAX_TENSORS; ++i) {
        npud_dma_free_locked(d, &s->inter[i]);
    }
    npud_dma_free_locked(d, &s->weights);
    erhai_mil_destroy(s->graph);
    if (d->active_graphs > 0u) d->active_graphs--;
    memset(s, 0, sizeof(*s));
}

static npud_graph_slot_t *npud_find_graph(npud_client_t *c, uint32_t graph_id) {
    if (graph_id == 0u) return NULL;
    for (uint32_t i = 0; i < NPUD_MAX_CLIENT_GRAPHS; ++i) {
        if (c->graphs[i].used && c->graphs[i].graph_id == graph_id) {
            return &c->graphs[i];
        }
    }
    return NULL;
}

typedef struct {
    npud_daemon_t     *daemon;
    npud_graph_slot_t *slot;
} npud_graph_ctx_t;

static int npud_graph_run_ml_op(void *vctx, uint32_t ml_method,
                                const void *params, size_t params_len,
                                const erhai_mil_tensor_view_t *in_t,
                                uint32_t w_off, uint32_t w_len,
                                uint32_t b_off, uint32_t b_len,
                                const erhai_mil_tensor_view_t *out_t,
                                uint64_t *out_dsp_us) {
    npud_graph_ctx_t *gctx = (npud_graph_ctx_t *)vctx;
    npud_daemon_t *d = gctx->daemon;
    npud_graph_slot_t *s = gctx->slot;
    if (!d->ml_loaded || !in_t->backend_dma || !out_t->backend_dma ||
        params_len > s->ml_params.len) {
        return ENODEV;
    }
    memcpy(s->ml_params.buf, params, params_len);
    npud_dma_t p_view = s->ml_params;
    p_view.len = params_len;

    npud_dma_t in_view = *(const npud_dma_t *)in_t->backend_dma;
    in_view.len = in_t->len;
    npud_dma_t out_view = *(const npud_dma_t *)out_t->backend_dma;
    out_view.len = out_t->len;

    npud_dma_t w_view = s->weights;
    w_view.offset = w_off;
    w_view.len = w_len;

    npud_dma_t b_view = s->weights;
    b_view.offset = b_off;
    b_view.len = b_len;

    int has_bias = (b_len > 0u);
    npud_dma_t ins[4] = { p_view, in_view, w_view, b_view };
    npud_dma_t outs[2] = { out_view, s->ml_stats };
    int rc = npud_invoke_ml_locked(d, ml_method, ins, has_bias ? 4u : 3u, outs, 2u);
    if (rc == 0 && out_dsp_us) {
        const erhai_ml_stats_t *ms = (const erhai_ml_stats_t *)s->ml_stats.buf;
        *out_dsp_us = (uint64_t)((double)ms->dsp_hw_ticks / 19.2);
    }
    return rc;
}

static int npud_graph_run_llm_gemv(void *vctx, const erhai_llm_gemv_cfg_t *cfg,
                                   uint32_t w_off, uint32_t w_len,
                                   const erhai_mil_tensor_view_t *x_t,
                                   const erhai_mil_tensor_view_t *y_t,
                                   uint64_t *out_dsp_us) {
    npud_graph_ctx_t *gctx = (npud_graph_ctx_t *)vctx;
    npud_daemon_t *d = gctx->daemon;
    npud_graph_slot_t *s = gctx->slot;
    if (!d->llm_loaded || !x_t->backend_dma || !y_t->backend_dma) {
        return ENODEV;
    }
    memcpy(s->llm_cfg.buf, cfg, sizeof(*cfg));
    npud_dma_t w_view = s->weights;
    w_view.offset = w_off;
    w_view.len = w_len;
    npud_dma_t x_view = *(const npud_dma_t *)x_t->backend_dma;
    x_view.len = x_t->len;
    npud_dma_t y_view = *(const npud_dma_t *)y_t->backend_dma;
    y_view.len = y_t->len;

    npud_dma_t ins[3] = { s->llm_cfg, w_view, x_view };
    npud_dma_t outs[2] = { y_view, s->llm_stats };
    int rc = npud_invoke_llm_locked(d, ERHAI_LLM_METHOD_GEMV_BENCH, ins, 3u, outs, 2u);
    if (rc == 0 && out_dsp_us) {
        const erhai_llm_gemv_stats_t *ls = (const erhai_llm_gemv_stats_t *)s->llm_stats.buf;
        *out_dsp_us = (uint64_t)((double)ls->dsp_ticks / 19.2);
    }
    return rc;
}

static int npud_graph_run_llm_lora_gemv(void *vctx, const erhai_llm_lora_gemv_cfg_t *cfg,
                                        uint32_t w_off, uint32_t w_len,
                                        const erhai_mil_tensor_view_t *x_t,
                                        const erhai_mil_tensor_view_t *lora_t,
                                        const erhai_mil_tensor_view_t *y_t,
                                        uint64_t *out_dsp_us) {
    npud_graph_ctx_t *gctx = (npud_graph_ctx_t *)vctx;
    npud_daemon_t *d = gctx->daemon;
    npud_graph_slot_t *s = gctx->slot;
    if (!d->llm_loaded || !x_t->backend_dma || !lora_t || !lora_t->backend_dma || !y_t->backend_dma) {
        return ENODEV;
    }
    memcpy(s->llm_cfg.buf, cfg, sizeof(*cfg));
    npud_dma_t w_view = s->weights;
    w_view.offset = w_off;
    w_view.len = w_len;
    npud_dma_t x_view = *(const npud_dma_t *)x_t->backend_dma;
    x_view.len = x_t->len;
    npud_dma_t lora_view = *(const npud_dma_t *)lora_t->backend_dma;
    lora_view.len = lora_t->len;
    npud_dma_t y_view = *(const npud_dma_t *)y_t->backend_dma;
    y_view.len = y_t->len;

    npud_dma_t ins[4] = { s->llm_cfg, w_view, x_view, lora_view };
    npud_dma_t outs[2] = { y_view, s->llm_stats };
    int rc = npud_invoke_llm_locked(d, ERHAI_LLM_METHOD_LORA_GEMV, ins, 4u, outs, 2u);
    if (rc == 0 && out_dsp_us) {
        const erhai_llm_gemv_stats_t *ls = (const erhai_llm_gemv_stats_t *)s->llm_stats.buf;
        *out_dsp_us = (uint64_t)((double)ls->dsp_ticks / 19.2);
    }
    return rc;
}

static int npud_handle_graph_compile(npud_client_t *c, uint32_t req_id,
                                     const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (payload_len < sizeof(erhai_npud_graph_compile_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_COMPILE, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_graph_compile_req_t req;
    memcpy(&req, payload, sizeof(req));
    uint64_t expected = (uint64_t)sizeof(req) + req.ir_len + req.weights_len;
    if (expected != payload_len || req.ir_len == 0u || req.ir_len > ERHAI_MIL_MAX_IR_BYTES) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_COMPILE, req_id, EINVAL, NULL, 0u);
    }

    npud_graph_slot_t *slot = NULL;
    for (uint32_t i = 0; i < NPUD_MAX_CLIENT_GRAPHS; ++i) {
        if (!c->graphs[i].used) {
            slot = &c->graphs[i];
            break;
        }
    }
    if (!slot) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_COMPILE, req_id, ENOSPC, NULL, 0u);
    }

    const uint8_t *ir_ptr = payload + sizeof(req);
    const uint8_t *w_ptr = (req.weights_len > 0u) ? (ir_ptr + req.ir_len) : NULL;

    erhai_mil_compile_desc_t cdesc;
    memset(&cdesc, 0, sizeof(cdesc));
    cdesc.ir_data = ir_ptr;
    cdesc.ir_len = req.ir_len;
    cdesc.ir_format = req.ir_format;
    cdesc.weights_data = w_ptr;
    cdesc.weights_len = req.weights_len;
    cdesc.flags = req.flags;
    cdesc.gate = req.gate;

    erhai_mil_graph_t *graph = NULL;
    erhai_mil_compile_report_t report;
    int rc = erhai_mil_compile(&cdesc, &graph, &report);
    if (rc != 0) {
        pthread_mutex_lock(&d->dsp_lock);
        d->failed_requests++;
        pthread_mutex_unlock(&d->dsp_lock);
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_COMPILE, req_id, rc, NULL, 0u);
    }

    pthread_mutex_lock(&d->dsp_lock);
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    slot->graph = graph;
    d->active_graphs++;
    uint32_t mapped_bufs = 0u;
    uint64_t mapped_bytes = 0u;

    if (req.weights_len > 0u) {
        rc = npud_dma_alloc_locked(d, &slot->weights, req.weights_len, SM8750_FASTRPC_MAP_READ);
        if (rc == 0) {
            memcpy(slot->weights.buf, w_ptr, req.weights_len);
            mapped_bufs++;
            mapped_bytes += req.weights_len;
        }
    }
    if (rc == 0) {
        uint32_t nt = erhai_mil_graph_num_tensors(graph);
        for (uint32_t tid = 0; tid < nt; ++tid) {
            if (erhai_mil_graph_is_io_tensor(graph, tid)) continue;
            size_t tbytes = erhai_mil_graph_tensor_bytes(graph, tid);
            rc = npud_dma_alloc_locked(d, &slot->inter[tid], tbytes,
                                       SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);
            if (rc != 0) break;
            mapped_bufs++;
            mapped_bytes += tbytes;
        }
    }
    if (rc == 0) {
        if ((rc = npud_dma_alloc_locked(d, &slot->ml_params, 128u, SM8750_FASTRPC_MAP_READ)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &slot->ml_stats, sizeof(erhai_ml_stats_t),
                                        SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &slot->llm_cfg, sizeof(erhai_llm_gemv_cfg_t),
                                        SM8750_FASTRPC_MAP_READ)) == 0 &&
            (rc = npud_dma_alloc_locked(d, &slot->llm_stats, sizeof(erhai_llm_gemv_stats_t),
                                        SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
            mapped_bufs += 4u;
        }
    }

    erhai_npud_graph_compile_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    if (rc == 0) {
        slot->graph_id = ++d->next_graph_id;
        slot->mapped_buffers = mapped_bufs;
        slot->mapped_bytes = mapped_bytes;
        resp.graph_id = slot->graph_id;
        resp.mapped_buffers = mapped_bufs;
        resp.mapped_bytes = mapped_bytes;
        resp.report = report;
    } else {
        npud_graph_slot_free_locked(d, slot);
        d->failed_requests++;
    }
    pthread_mutex_unlock(&d->dsp_lock);

    return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_COMPILE, req_id, rc,
                                rc == 0 ? &resp : NULL, rc == 0 ? (uint32_t)sizeof(resp) : 0u);
}

static int npud_handle_graph_unload(npud_client_t *c, uint32_t req_id,
                                    const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (payload_len != sizeof(erhai_npud_graph_unload_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_UNLOAD, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_graph_unload_req_t req;
    memcpy(&req, payload, sizeof(req));
    npud_graph_slot_t *slot = npud_find_graph(c, req.graph_id);
    if (!slot) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_UNLOAD, req_id, ENOENT, NULL, 0u);
    }
    pthread_mutex_lock(&d->dsp_lock);
    npud_graph_slot_free_locked(d, slot);
    pthread_mutex_unlock(&d->dsp_lock);
    return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_UNLOAD, req_id, 0, NULL, 0u);
}

#ifdef __APPLE__
typedef struct {
    uint32_t     surf_id;
    IOSurfaceRef surf;
    int          locked;
    int          read_only;
    void        *base;
    size_t       alloc_sz;
    npud_dma_t   dma;
} npud_surf_bind_t;
#endif

static int npud_handle_graph_eval_iosurface(npud_client_t *c, uint32_t req_id,
                                            const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (payload_len < sizeof(erhai_npud_graph_eval_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_graph_eval_req_t req;
    memcpy(&req, payload, sizeof(req));
    if (req.num_inputs == 0u || req.num_inputs > ERHAI_MIL_MAX_IO ||
        req.num_outputs == 0u || req.num_outputs > ERHAI_MIL_MAX_IO) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id, EINVAL, NULL, 0u);
    }
    npud_graph_slot_t *slot = npud_find_graph(c, req.graph_id);
    if (!slot) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id, ENOENT, NULL, 0u);
    }

    uint64_t inline_in_total = 0u;
    uint64_t inline_out_total = 0u;
    int any_surface = 0;
    for (uint32_t i = 0; i < req.num_inputs; ++i) {
        if (req.in_lens[i] == 0u) {
            return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id, EINVAL, NULL, 0u);
        }
        if (req.in_surface_ids[i] != 0u) any_surface = 1;
        else inline_in_total += req.in_lens[i];
    }
    for (uint32_t i = 0; i < req.num_outputs; ++i) {
        if (req.out_lens[i] == 0u) {
            return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id, EINVAL, NULL, 0u);
        }
        if (req.out_surface_ids[i] != 0u) any_surface = 1;
        else inline_out_total += req.out_lens[i];
    }
    if ((uint64_t)sizeof(req) + inline_in_total != payload_len ||
        inline_out_total > ERHAI_NPUD_MAX_PAYLOAD - sizeof(erhai_npud_graph_eval_resp_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id, EINVAL, NULL, 0u);
    }
#ifndef __APPLE__
    if (any_surface) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id, ENOTSUP, NULL, 0u);
    }
#else
    (void)any_surface;
#endif

    int rc = 0;
    uint32_t zc_count = 0u;
    npud_dma_t inline_in_dma[ERHAI_MIL_MAX_IO];
    npud_dma_t inline_out_dma[ERHAI_MIL_MAX_IO];
    memset(inline_in_dma, 0, sizeof(inline_in_dma));
    memset(inline_out_dma, 0, sizeof(inline_out_dma));

#ifdef __APPLE__
    npud_surf_bind_t binds[ERHAI_MIL_MAX_IO * 2u];
    uint32_t num_binds = 0u;
    memset(binds, 0, sizeof(binds));

    /* Look up and lock all unique non-zero IOSurfaceIDs (inputs + outputs). */
    for (uint32_t pass = 0; pass < 2u && rc == 0; ++pass) {
        uint32_t cnt = (pass == 0u) ? req.num_inputs : req.num_outputs;
        for (uint32_t i = 0; i < cnt && rc == 0; ++i) {
            uint32_t sid = (pass == 0u) ? req.in_surface_ids[i] : req.out_surface_ids[i];
            uint32_t req_len = (pass == 0u) ? req.in_lens[i] : req.out_lens[i];
            if (sid == 0u) continue;
            int existing = -1;
            for (uint32_t b = 0; b < num_binds; ++b) {
                if (binds[b].surf_id == sid) { existing = (int)b; break; }
            }
            if (existing >= 0) {
                if (pass == 1u) binds[existing].read_only = 0;
                if (binds[existing].alloc_sz < req_len) rc = EINVAL;
                continue;
            }
            IOSurfaceRef sf = IOSurfaceLookup(sid);
            if (!sf) { rc = ENOENT; break; }
            binds[num_binds].surf_id = sid;
            binds[num_binds].surf = sf;
            binds[num_binds].read_only = (pass == 0u) ? 1 : 0;
            binds[num_binds].alloc_sz = IOSurfaceGetAllocSize(sf);
            if (binds[num_binds].alloc_sz < req_len) { rc = EINVAL; num_binds++; break; }
            num_binds++;
        }
    }
    for (uint32_t b = 0; b < num_binds && rc == 0; ++b) {
        IOSurfaceLockOptions lopt = binds[b].read_only ? kIOSurfaceLockReadOnly : 0;
        if (IOSurfaceLock(binds[b].surf, lopt, NULL) != kIOReturnSuccess) {
            rc = EACCES;
            break;
        }
        binds[b].locked = 1;
        binds[b].base = IOSurfaceGetBaseAddress(binds[b].surf);
        if (!binds[b].base || (((uintptr_t)binds[b].base & 4095u) != 0u)) {
            rc = EINVAL;
            break;
        }
    }
#endif

    erhai_npud_graph_eval_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint8_t *resp_buf = NULL;
    uint32_t resp_total = 0u;

    if (rc == 0) {
        pthread_mutex_lock(&d->dsp_lock);
        d->active_dsp_ops++;
        npud_ensure_awake_locked(d);

#ifdef __APPLE__
        /* Zero-copy map every locked IOSurface into CDSP SMMU. */
        for (uint32_t b = 0; b < num_binds && rc == 0; ++b) {
            uint32_t mflags = binds[b].read_only
                                  ? SM8750_FASTRPC_MAP_READ
                                  : (SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);
            size_t map_len = (binds[b].alloc_sz + 4095u) & ~(size_t)4095u;
            struct Sm8750FastRpcMemMapOut mo;
            memset(&mo, 0, sizeof(mo));
            rc = d->mock ? 0 : cdsprpc_mem_map(&d->sess, (uint64_t)(uintptr_t)binds[b].base,
                                               map_len, mflags, &mo);
            if (rc == 0) {
                binds[b].dma.buf = binds[b].base;
                binds[b].dma.len = binds[b].alloc_sz;
                binds[b].dma.map_id = d->mock ? 1u : mo.mapId;
                binds[b].dma.mapped = 1;
                binds[b].dma.owned_mem = 0;
                d->active_mappings++;
                zc_count++;
            }
        }
#endif

        erhai_mil_eval_desc_t edesc;
        memset(&edesc, 0, sizeof(edesc));
        edesc.num_inputs = req.num_inputs;
        edesc.num_outputs = req.num_outputs;
        edesc.flags = req.flags;
        const uint8_t *in_cursor = payload + sizeof(req);

        for (uint32_t i = 0; i < req.num_inputs && rc == 0; ++i) {
            edesc.in_surface_ids[i] = req.in_surface_ids[i];
            if (req.in_surface_ids[i] != 0u) {
#ifdef __APPLE__
                for (uint32_t b = 0; b < num_binds; ++b) {
                    if (binds[b].surf_id == req.in_surface_ids[i]) {
                        edesc.inputs[i].host_ptr = binds[b].base;
                        edesc.inputs[i].len = req.in_lens[i];
                        edesc.inputs[i].backend_dma = &binds[b].dma;
                        break;
                    }
                }
#endif
            } else {
                rc = npud_dma_alloc_locked(d, &inline_in_dma[i], req.in_lens[i], SM8750_FASTRPC_MAP_READ);
                if (rc == 0) {
                    memcpy(inline_in_dma[i].buf, in_cursor, req.in_lens[i]);
                    in_cursor += req.in_lens[i];
                    edesc.inputs[i].host_ptr = inline_in_dma[i].buf;
                    edesc.inputs[i].len = req.in_lens[i];
                    edesc.inputs[i].backend_dma = &inline_in_dma[i];
                }
            }
        }
        for (uint32_t i = 0; i < req.num_outputs && rc == 0; ++i) {
            edesc.out_surface_ids[i] = req.out_surface_ids[i];
            if (req.out_surface_ids[i] != 0u) {
#ifdef __APPLE__
                for (uint32_t b = 0; b < num_binds; ++b) {
                    if (binds[b].surf_id == req.out_surface_ids[i]) {
                        edesc.outputs[i].host_ptr = binds[b].base;
                        edesc.outputs[i].len = req.out_lens[i];
                        edesc.outputs[i].backend_dma = &binds[b].dma;
                        break;
                    }
                }
#endif
            } else {
                rc = npud_dma_alloc_locked(d, &inline_out_dma[i], req.out_lens[i],
                                           SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);
                if (rc == 0) {
                    edesc.outputs[i].host_ptr = inline_out_dma[i].buf;
                    edesc.outputs[i].len = req.out_lens[i];
                    edesc.outputs[i].backend_dma = &inline_out_dma[i];
                }
            }
        }

        erhai_mil_tensor_view_t inter_views[ERHAI_MIL_MAX_TENSORS];
        memset(inter_views, 0, sizeof(inter_views));
        uint32_t nt = erhai_mil_graph_num_tensors(slot->graph);
        for (uint32_t tid = 0; tid < nt; ++tid) {
            if (slot->inter[tid].mapped) {
                inter_views[tid].host_ptr = slot->inter[tid].buf;
                inter_views[tid].len = slot->inter[tid].len;
                inter_views[tid].backend_dma = &slot->inter[tid];
            }
        }
        edesc.intermediate_views = inter_views;
        edesc.num_intermediate_views = nt;

        if (rc == 0) {
            npud_graph_ctx_t gctx = { d, slot };
            erhai_mil_backend_t backend;
            backend.ctx = &gctx;
            backend.run_ml_op = npud_graph_run_ml_op;
            backend.run_llm_gemv = npud_graph_run_llm_gemv;
            backend.run_llm_lora_gemv = npud_graph_run_llm_lora_gemv;
            rc = erhai_mil_eval(slot->graph, &edesc, &backend, &resp.stats);
        }

        if (rc == 0) {
            resp.zero_copy_surfaces = zc_count;
            resp.inline_out_bytes = (uint32_t)inline_out_total;
            resp_total = (uint32_t)(sizeof(resp) + inline_out_total);
            resp_buf = (uint8_t *)malloc(resp_total);
            if (resp_buf) {
                memcpy(resp_buf, &resp, sizeof(resp));
                uint8_t *out_cursor = resp_buf + sizeof(resp);
                for (uint32_t i = 0; i < req.num_outputs; ++i) {
                    if (req.out_surface_ids[i] == 0u) {
                        memcpy(out_cursor, inline_out_dma[i].buf, req.out_lens[i]);
                        out_cursor += req.out_lens[i];
                    }
                }
            } else {
                rc = ENOMEM;
            }
        }

        for (uint32_t i = 0; i < ERHAI_MIL_MAX_IO; ++i) {
            npud_dma_free_locked(d, &inline_out_dma[i]);
            npud_dma_free_locked(d, &inline_in_dma[i]);
        }
#ifdef __APPLE__
        for (uint32_t b = 0; b < num_binds; ++b) {
            npud_dma_free_locked(d, &binds[b].dma);
        }
#endif
        if (rc != 0) d->failed_requests++;
        d->active_dsp_ops--;
        d->last_active_us = npud_now_us();
        pthread_mutex_unlock(&d->dsp_lock);
    }

#ifdef __APPLE__
    for (uint32_t b = 0; b < num_binds; ++b) {
        if (binds[b].locked) {
            IOSurfaceUnlock(binds[b].surf, binds[b].read_only ? kIOSurfaceLockReadOnly : 0, NULL);
        }
        if (binds[b].surf) CFRelease(binds[b].surf);
    }
#endif

    int wrc = erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE, req_id, rc,
                                   rc == 0 ? resp_buf : NULL, rc == 0 ? resp_total : 0u);
    free(resp_buf);
    return wrc;
}

static void npud_cnn_slot_free_locked(npud_daemon_t *d, npud_cnn_slot_t *s) {
    if (!s || !s->used) return;
    npud_dma_free_locked(d, &s->plan_dma);
    npud_dma_free_locked(d, &s->weights_dma);
    npud_dma_free_locked(d, &s->in_dma);
    npud_dma_free_locked(d, &s->scratch_dma);
    npud_dma_free_locked(d, &s->scratch_tiny_dma);
    npud_dma_free_locked(d, &s->out_dma);
    npud_dma_free_locked(d, &s->stats_dma);
    if (s->shm_base && s->shm_base != MAP_FAILED) {
        munmap(s->shm_base, s->shm_size);
    }
    if (s->shm_fd >= 0) {
        close(s->shm_fd);
    }
    if (s->shm_name[0] != '\0') {
        shm_unlink(s->shm_name);
    }
    memset(s, 0, sizeof(*s));
    s->shm_fd = -1;
}

static npud_cnn_slot_t *npud_client_find_cnn(npud_client_t *c, uint32_t cnn_id) {
    if (cnn_id == 0u) return NULL;
    for (uint32_t i = 0; i < NPUD_MAX_CLIENT_MODELS; ++i) {
        if (c->cnns[i].used && c->cnns[i].cnn_id == cnn_id) return &c->cnns[i];
    }
    return NULL;
}

static int npud_handle_cnn_load(npud_client_t *c, uint32_t req_id,
                                const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (!payload || payload_len < sizeof(erhai_npud_cnn_load_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_LOAD, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_cnn_load_req_t req;
    memcpy(&req, payload, sizeof(req));
    if (req.weights_len == 0u ||
        (uint64_t)sizeof(req) + req.weights_len > payload_len ||
        req.plan.num_layers == 0u || req.plan.num_layers > ERHAI_ML_CNN_MAX_LAYERS ||
        req.plan.H == 0u || req.plan.W == 0u || req.plan.W_pad < req.plan.W + 2u ||
        (req.plan.W_pad & 63u) != 0u || req.plan.max_C == 0u || req.plan.out_elems == 0u) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_LOAD, req_id, EINVAL, NULL, 0u);
    }

    uint64_t in_bytes = (uint64_t)req.plan.layers[0].Cin * req.plan.H * req.plan.W * 2ull;
    uint64_t scratch_bytes = 2ull * req.plan.max_C * (req.plan.H + 2u) * req.plan.W_pad * 2ull;
    uint64_t out_bytes = (uint64_t)req.plan.out_elems * 2ull;
    if (in_bytes == 0u || scratch_bytes == 0u || out_bytes == 0u ||
        scratch_bytes > 64ull * 1024ull * 1024ull) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_LOAD, req_id, EINVAL, NULL, 0u);
    }

    /* Pre-compute HMX 32x32 Croton weight layout offsets for all Conv3x3 FP16 layers */
    erhai_ml_cnn_plan_t packed_plan = req.plan;
    uint64_t weights_total = req.weights_len;
    for (uint32_t i = 0u; i < packed_plan.num_layers; ++i) {
        erhai_ml_cnn_layer_t *L = &packed_plan.layers[i];
        if (L->op == ERHAI_ML_CNN_OP_CONV3X3_F16 && L->w_hmx_off == 0u) {
            uint64_t raw_sz = (uint64_t)L->Cout * L->Cin * 9ull * 2ull;
            if ((uint64_t)L->w_off + raw_sz <= req.weights_len) {
                uint32_t hsz = erhai_ml_conv3x3_hmx_weight_bytes(L->Cin, L->Cout);
                if (hsz > 0u) {
                    weights_total = (weights_total + 2047ull) & ~2047ull;
                    if (weights_total + hsz <= 64ull * 1024ull * 1024ull) {
                        L->w_hmx_off = (uint32_t)weights_total;
                        weights_total += hsz;
                    }
                }
            }
        }
    }

    npud_cnn_slot_t *slot = NULL;
    uint32_t slot_idx = 0u;
    for (uint32_t i = 0; i < NPUD_MAX_CLIENT_MODELS; ++i) {
        if (!c->cnns[i].used) { slot = &c->cnns[i]; slot_idx = i; break; }
    }
    if (!slot) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_LOAD, req_id, ENOSPC, NULL, 0u);
    }

    int rc = 0;
    erhai_npud_cnn_load_resp_t resp;
    memset(&resp, 0, sizeof(resp));

    pthread_mutex_lock(&d->dsp_lock);
    if (!d->ml_loaded) {
        rc = ENODEV;
    } else {
        memset(slot, 0, sizeof(*slot));
        slot->used = 1;
        slot->shm_fd = -1;
        slot->cnn_id = 100u + slot_idx;
        slot->plan = packed_plan;
        slot->in_bytes = (uint32_t)in_bytes;
        slot->out_bytes = (uint32_t)out_bytes;

        rc = npud_dma_alloc_locked(d, &slot->plan_dma, sizeof(erhai_ml_cnn_plan_t), SM8750_FASTRPC_MAP_READ);
        if (rc == 0) rc = npud_dma_alloc_locked(d, &slot->weights_dma, (size_t)weights_total, SM8750_FASTRPC_MAP_READ);
        if (rc == 0) rc = npud_dma_alloc_locked(d, &slot->scratch_dma, (size_t)scratch_bytes,
                                                SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);
        if (rc == 0) rc = npud_dma_alloc_locked(d, &slot->scratch_tiny_dma, 4096u,
                                                SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);
        if (rc == 0) rc = npud_dma_alloc_locked(d, &slot->stats_dma, sizeof(erhai_ml_stats_t),
                                                SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);

        if (rc == 0) rc = npud_dma_alloc_locked(d, &slot->in_dma, (size_t)in_bytes, SM8750_FASTRPC_MAP_READ);
        if (rc == 0) rc = npud_dma_alloc_locked(d, &slot->out_dma, (size_t)out_bytes,
                                                SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);

        /* Create POSIX SHM transport ring for zero-socket-payload in/out transfer */
        if (rc == 0) {
            uint32_t in_aligned = (uint32_t)((in_bytes + 16383ull) & ~16383ull);
            uint32_t out_aligned = (uint32_t)((out_bytes + 16383ull) & ~16383ull);
            uint32_t shm_size = in_aligned + out_aligned;
            uint32_t uid = ++d->next_model_id;
            char sname[ERHAI_NPUD_CNN_SHM_NAME_MAX];
            snprintf(sname, sizeof(sname), "/enpu_%u_%u",
                     (unsigned)((uint32_t)getpid() & 0xffffu), uid);
            shm_unlink(sname);
            int sfd = shm_open(sname, O_CREAT | O_RDWR, 0600);
            void *sbase = MAP_FAILED;
            if (sfd >= 0) {
                if (ftruncate(sfd, (off_t)shm_size) == 0) {
                    sbase = mmap(NULL, shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
                }
                if (sbase != MAP_FAILED) {
                    memset(sbase, 0, shm_size);
                    slot->shm_fd = sfd;
                    slot->shm_size = shm_size;
                    slot->shm_in_off = 0u;
                    slot->shm_out_off = in_aligned;
                    slot->shm_base = sbase;
                    memcpy(slot->shm_name, sname, sizeof(slot->shm_name));
                } else {
                    close(sfd);
                    shm_unlink(sname);
                }
            }
        }

        if (rc == 0) {
            const uint8_t *raw_w = payload + sizeof(req);
            memcpy(slot->weights_dma.buf, raw_w, req.weights_len);
            for (uint32_t i = 0u; i < slot->plan.num_layers; ++i) {
                const erhai_ml_cnn_layer_t *L = &slot->plan.layers[i];
                if (L->op == ERHAI_ML_CNN_OP_CONV3X3_F16 && L->w_hmx_off != 0u) {
                    erhai_ml_pack_conv3x3_hmx_weights(
                        (uint16_t *)((uint8_t *)slot->weights_dma.buf + L->w_hmx_off),
                        (const uint16_t *)(raw_w + L->w_off),
                        L->Cin, L->Cout);
                }
            }
            memcpy(slot->plan_dma.buf, &slot->plan, sizeof(slot->plan));
            slot->mapped_bytes = sizeof(slot->plan) + weights_total + in_bytes +
                                 scratch_bytes + out_bytes + sizeof(erhai_ml_stats_t);
            resp.cnn_id = slot->cnn_id;
            resp.mapped_bytes = slot->mapped_bytes;
            if (slot->shm_base) {
                resp.shm_flags = ERHAI_NPUD_CNN_FLAG_USE_SHM;
                resp.shm_size = slot->shm_size;
                resp.shm_in_off = slot->shm_in_off;
                resp.shm_out_off = slot->shm_out_off;
                memcpy(resp.shm_name, slot->shm_name, sizeof(resp.shm_name));
            }
        } else {
            npud_cnn_slot_free_locked(d, slot);
            d->failed_requests++;
        }
    }
    pthread_mutex_unlock(&d->dsp_lock);

    return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_LOAD, req_id, rc,
                                rc == 0 ? &resp : NULL, rc == 0 ? (uint32_t)sizeof(resp) : 0u);
}

static int npud_handle_cnn_eval(npud_client_t *c, uint32_t req_id,
                                const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (!payload || payload_len < sizeof(erhai_npud_cnn_eval_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_EVAL, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_cnn_eval_req_t req;
    memcpy(&req, payload, sizeof(req));
    npud_cnn_slot_t *slot = npud_client_find_cnn(c, req.cnn_id);
    if (!slot) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_EVAL, req_id, ENOENT, NULL, 0u);
    }

    int rc = 0;
    int use_shm = ((req.flags & ERHAI_NPUD_CNN_FLAG_USE_SHM) != 0u) && (slot->shm_base != NULL);
    erhai_npud_cnn_eval_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint8_t *resp_buf = NULL;
    uint32_t resp_total = (uint32_t)sizeof(resp);
    uint64_t t0 = npud_now_us();

    if (!use_shm && req.in_surface_id == 0u &&
        (uint64_t)sizeof(req) + slot->in_bytes > payload_len) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_EVAL, req_id, EINVAL, NULL, 0u);
    }

#ifdef __APPLE__
    IOSurfaceRef in_surf = NULL;
    IOSurfaceRef out_surf = NULL;
    if (!use_shm && req.in_surface_id != 0u) {
        in_surf = IOSurfaceLookup(req.in_surface_id);
        if (!in_surf) rc = ENOENT;
    }
    if (rc == 0 && !use_shm && req.out_surface_id != 0u) {
        out_surf = IOSurfaceLookup(req.out_surface_id);
        if (!out_surf) rc = ENOENT;
    }
#else
    if (!use_shm && (req.in_surface_id != 0u || req.out_surface_id != 0u)) {
        rc = ENOTSUP;
    }
#endif

    if (rc == 0) {
        pthread_mutex_lock(&d->dsp_lock);
        d->active_dsp_ops++;
        if (!d->boost_active) npud_set_power_locked(d, 1, 0u);

        if (use_shm) {
            memcpy(slot->in_dma.buf, (const uint8_t *)slot->shm_base + slot->shm_in_off, slot->in_bytes);
        } else {
            if (req.in_surface_id == 0u) {
                memcpy(slot->in_dma.buf, payload + sizeof(req), slot->in_bytes);
            }
#ifdef __APPLE__
            else if (in_surf) {
                IOSurfaceLock(in_surf, kIOSurfaceLockReadOnly, NULL);
                size_t avail = IOSurfaceGetAllocSize(in_surf);
                if (avail < slot->in_bytes) {
                    rc = EINVAL;
                } else {
                    memcpy(slot->in_dma.buf, IOSurfaceGetBaseAddress(in_surf), slot->in_bytes);
                }
                IOSurfaceUnlock(in_surf, kIOSurfaceLockReadOnly, NULL);
            }
#endif
        }

        if (rc == 0) {
            const char *prof_env = getenv("ERHAI_NPUD_PROFILE");
            int do_prof = (prof_env && prof_env[0] == '1');
            uint64_t t_shm_done = do_prof ? npud_now_us() : 0ull;
            if (do_prof && !(slot->plan.flags & ERHAI_ML_FLAG_PROFILE)) {
                slot->plan.flags |= ERHAI_ML_FLAG_PROFILE;
                memcpy(slot->plan_dma.buf, &slot->plan, sizeof(slot->plan));
            }
            npud_dma_t ins[3]  = { slot->plan_dma, slot->in_dma, slot->weights_dma };
            int try_tiny = ((slot->plan.flags & ERHAI_ML_FLAG_DISABLE_HMX) == 0u);
            npud_dma_t outs[3] = { try_tiny ? slot->scratch_tiny_dma : slot->scratch_dma,
                                   slot->out_dma, slot->stats_dma };
            rc = npud_invoke_ml_locked(d, ERHAI_ML_METHOD_CNN_F16_EXEC, ins, 3u, outs, 3u);
            if (rc == -2 && try_tiny) {
                outs[0] = slot->scratch_dma;
                rc = npud_invoke_ml_locked(d, ERHAI_ML_METHOD_CNN_F16_EXEC, ins, 3u, outs, 3u);
            }
            uint64_t t_inv_done = do_prof ? npud_now_us() : 0ull;
            if (rc == 0) {
                memcpy(&resp.stats, slot->stats_dma.buf, sizeof(resp.stats));
                if (do_prof && try_tiny && slot->scratch_tiny_dma.buf) {
                    static uint32_t s_prof_cnt = 0u;
                    s_prof_cnt++;
                    if (s_prof_cnt == 10u || s_prof_cnt == 100u) {
                        uint64_t p[16];
                        memcpy(p, slot->scratch_tiny_dma.buf, sizeof(p));
                        fprintf(stderr,
                                "[erhai-npud][PROF #%u] npud_shm_in=%.3f ms fastrpc=%.3f ms dsp=%.3f ms | "
                                "w_cp=%.3f in_cp=%.3f | C1(p=%.3f h=%.3f u=%.3f) "
                                "C2(p=%.3f h=%.3f u=%.3f) C3(p=%.3f h=%.3f g=%.3f) dispatches=%llu\n",
                                s_prof_cnt,
                                (double)(t_shm_done - t0) / 1000.0,
                                (double)(t_inv_done - t_shm_done) / 1000.0,
                                (double)p[11] / 19200.0,
                                (double)p[12] / 19200.0,
                                (double)p[0] / 19200.0,
                                (double)p[1] / 19200.0, (double)p[2] / 19200.0, (double)p[3] / 19200.0,
                                (double)p[4] / 19200.0, (double)p[5] / 19200.0, (double)p[6] / 19200.0,
                                (double)p[7] / 19200.0, (double)p[8] / 19200.0, (double)p[9] / 19200.0,
                                (unsigned long long)p[13]);
                    }
                }
                if (use_shm) {
                    memcpy((uint8_t *)slot->shm_base + slot->shm_out_off, slot->out_dma.buf, slot->out_bytes);
                } else {
                    if (req.out_surface_id == 0u) {
                        resp_total = (uint32_t)sizeof(resp) + slot->out_bytes;
                        resp_buf = (uint8_t *)malloc(resp_total);
                        if (!resp_buf) {
                            rc = ENOMEM;
                        } else {
                            memcpy(resp_buf + sizeof(resp), slot->out_dma.buf, slot->out_bytes);
                        }
                    }
#ifdef __APPLE__
                    else if (out_surf) {
                        IOSurfaceLock(out_surf, 0, NULL);
                        uint8_t *op = (uint8_t *)IOSurfaceGetBaseAddress(out_surf);
                        size_t osz = IOSurfaceGetAllocSize(out_surf);
                        uint32_t stride = req.out_stride_bytes ? req.out_stride_bytes : 2u;
                        const uint16_t *src_out = (const uint16_t *)slot->out_dma.buf;
                        for (uint32_t i = 0u; i < slot->plan.out_elems; ++i) {
                            size_t off = (size_t)i * stride;
                            if (off + 2u <= osz) {
                                memcpy(op + off, &src_out[i], 2u);
                            }
                        }
                        IOSurfaceUnlock(out_surf, 0, NULL);
                    }
#endif
                }
            } else {
                if (d->verbose) {
                    fprintf(stderr, "[erhai-npud] CNN_EVAL invoke failed rc=%d use_shm=%d\n", rc, use_shm);
                }
                d->failed_requests++;
            }
        }
        d->active_dsp_ops--;
        d->last_active_us = npud_now_us();
        pthread_mutex_unlock(&d->dsp_lock);
    }

#ifdef __APPLE__
    if (in_surf) CFRelease(in_surf);
    if (out_surf) CFRelease(out_surf);
#endif

    resp.wall_us = npud_now_us() - t0;
    if (rc == 0 && resp_buf) {
        memcpy(resp_buf, &resp, sizeof(resp));
    }
    int wrc = erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_EVAL, req_id, rc,
                                   rc == 0 ? (resp_buf ? (const void *)resp_buf : (const void *)&resp) : NULL,
                                   rc == 0 ? resp_total : 0u);
    free(resp_buf);
    return wrc;
}

static int npud_handle_cnn_unload(npud_client_t *c, uint32_t req_id,
                                  const uint8_t *payload, uint32_t payload_len) {
    npud_daemon_t *d = c->daemon;
    if (!payload || payload_len < sizeof(erhai_npud_cnn_unload_req_t)) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_UNLOAD, req_id, EINVAL, NULL, 0u);
    }
    erhai_npud_cnn_unload_req_t req;
    memcpy(&req, payload, sizeof(req));
    npud_cnn_slot_t *slot = npud_client_find_cnn(c, req.cnn_id);
    if (!slot) {
        return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_UNLOAD, req_id, ENOENT, NULL, 0u);
    }
    pthread_mutex_lock(&d->dsp_lock);
    npud_cnn_slot_free_locked(d, slot);
    pthread_mutex_unlock(&d->dsp_lock);
    return erhai_npud_send_resp(c->fd, ERHAI_NPUD_OP_CNN_UNLOAD, req_id, 0, NULL, 0u);
}

static void *npud_client_thread(void *arg) {
    npud_client_t *c = (npud_client_t *)arg;
    npud_daemon_t *d = c->daemon;
    int abrupt_disconnect = 0;

    for (;;) {
        erhai_npud_req_hdr_t hdr;
        if (erhai_npud_read_full(c->fd, &hdr, sizeof(hdr)) != 0) {
            break;
        }
        int vrc = erhai_npud_validate_req_hdr(&hdr);
        if (vrc != 0) {
            pthread_mutex_lock(&d->dsp_lock);
            d->failed_requests++;
            pthread_mutex_unlock(&d->dsp_lock);
            (void)erhai_npud_send_resp(c->fd, hdr.opcode, hdr.req_id, vrc, NULL, 0u);
            abrupt_disconnect = 1;
            break;
        }

        uint8_t *payload = NULL;
        if (hdr.payload_len > 0u) {
            payload = (uint8_t *)malloc(hdr.payload_len);
            if (!payload) {
                (void)erhai_npud_send_resp(c->fd, hdr.opcode, hdr.req_id, ENOMEM, NULL, 0u);
                abrupt_disconnect = 1;
                break;
            }
            if (erhai_npud_read_full(c->fd, payload, hdr.payload_len) != 0) {
                free(payload);
                abrupt_disconnect = 1;
                break;
            }
        }

        pthread_mutex_lock(&d->dsp_lock);
        d->total_requests++;
        pthread_mutex_unlock(&d->dsp_lock);

        int wrc = 0;
        switch (hdr.opcode) {
        case ERHAI_NPUD_OP_PING: {
            erhai_npud_ping_resp_t pr;
            memset(&pr, 0, sizeof(pr));
            pr.abi_version = ERHAI_NPUD_PROTO_VERSION;
            pr.mock_mode = (uint32_t)d->mock;
            pr.userpd_boot_us = d->userpd_boot_us;
            pr.uptime_ms = (npud_now_us() - d->start_us) / 1000ull;
            wrc = erhai_npud_send_resp(c->fd, hdr.opcode, hdr.req_id, 0, &pr, (uint32_t)sizeof(pr));
            break;
        }
        case ERHAI_NPUD_OP_STATUS: {
            erhai_npud_status_t st;
            memset(&st, 0, sizeof(st));
            pthread_mutex_lock(&d->dsp_lock);
            st.abi_version = ERHAI_NPUD_PROTO_VERSION;
            st.mock_mode = (uint32_t)d->mock;
            st.cdsp_online = (uint32_t)d->cdsp_online;
            st.userpd_client_id = d->userpd_client_id;
            st.compute_cb = d->compute_cb;
            st.llm_loaded = (uint32_t)d->llm_loaded;
            st.ml_loaded = (uint32_t)d->ml_loaded;
            st.boost_active = (uint32_t)d->boost_active;
            st.perf_level = d->perf_level;
            st.active_mappings = d->active_mappings;
            st.active_graphs = d->active_graphs;
            st.vtcm_bytes = d->vtcm_bytes;
            st.userpd_boot_us = d->userpd_boot_us;
            st.uptime_ms = (npud_now_us() - d->start_us) / 1000ull;
            st.total_requests = d->total_requests;
            st.failed_requests = d->failed_requests;
            st.client_disconnects = d->client_disconnects;
            st.idle_downclock_count = d->idle_downclock_count;
            st.est_mhz = d->est_mhz;
            pthread_mutex_unlock(&d->dsp_lock);
            pthread_mutex_lock(&d->clients_lock);
            st.active_clients = d->active_clients;
            pthread_mutex_unlock(&d->clients_lock);
            wrc = erhai_npud_send_resp(c->fd, hdr.opcode, hdr.req_id, 0, &st, (uint32_t)sizeof(st));
            break;
        }
        case ERHAI_NPUD_OP_VISION_OP:
            wrc = npud_handle_vision(d, c->fd, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_LLM_GEMV:
            wrc = npud_handle_llm_gemv(d, c->fd, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_LLM_LOAD_MODEL:
            wrc = npud_handle_llm_load_model(c, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_LLM_UNLOAD_MODEL:
            wrc = npud_handle_llm_unload_model(c, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_LLM_PREFILL_DECODE:
            wrc = npud_handle_llm_step(c, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_IOSURFACE_OP:
            wrc = npud_handle_iosurface(d, c->fd, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_GRAPH_COMPILE:
            wrc = npud_handle_graph_compile(c, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE:
            wrc = npud_handle_graph_eval_iosurface(c, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_GRAPH_UNLOAD:
            wrc = npud_handle_graph_unload(c, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_CNN_LOAD:
            wrc = npud_handle_cnn_load(c, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_CNN_EVAL:
            wrc = npud_handle_cnn_eval(c, hdr.req_id, payload, hdr.payload_len);
            break;
        case ERHAI_NPUD_OP_CNN_UNLOAD:
            wrc = npud_handle_cnn_unload(c, hdr.req_id, payload, hdr.payload_len);
            break;
        default:
            pthread_mutex_lock(&d->dsp_lock);
            d->failed_requests++;
            pthread_mutex_unlock(&d->dsp_lock);
            wrc = erhai_npud_send_resp(c->fd, hdr.opcode, hdr.req_id, ENOTSUP, NULL, 0u);
            break;
        }

        free(payload);
        if (wrc != 0) {
            abrupt_disconnect = 1;
            break;
        }
    }

    /* Reclaim any DMA mappings/models/graphs/cnns still held by this client (e.g. kill -9). */
    int leaked_models = 0;
    int leaked_graphs = 0;
    pthread_mutex_lock(&d->dsp_lock);
    for (uint32_t i = 0; i < NPUD_MAX_CLIENT_MODELS; ++i) {
        if (c->models[i].used) {
            npud_model_slot_free_locked(d, &c->models[i]);
            leaked_models++;
        }
        if (c->cnns[i].used) {
            npud_cnn_slot_free_locked(d, &c->cnns[i]);
            leaked_models++;
        }
    }
    for (uint32_t i = 0; i < NPUD_MAX_CLIENT_GRAPHS; ++i) {
        if (c->graphs[i].used) {
            npud_graph_slot_free_locked(d, &c->graphs[i]);
            leaked_graphs++;
        }
    }
    if (abrupt_disconnect || leaked_models > 0 || leaked_graphs > 0) {
        d->client_disconnects++;
    }
    pthread_mutex_unlock(&d->dsp_lock);

    if (d->verbose && leaked_models > 0) {
        fprintf(stderr, "[erhai-npud] client disconnected: reclaimed %d mapped model(s)\n", leaked_models);
    }

    pthread_mutex_lock(&d->clients_lock);
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    if (d->active_clients > 0u) d->active_clients--;
    c->used = 0;
    pthread_mutex_unlock(&d->clients_lock);
    return NULL;
}

#ifdef __APPLE__
static npud_graph_slot_t *npud_ane_find_graph(npud_daemon_t *d, uint32_t graph_id) {
    if (graph_id == 0u) return NULL;
    for (uint32_t i = 0; i < 64u; ++i) {
        if (d->ane_graphs[i].used && d->ane_graphs[i].graph_id == graph_id) {
            return &d->ane_graphs[i];
        }
    }
    return NULL;
}

static void npud_ane_handle_compile(npud_daemon_t *d, const ErhaiAneBrokerJobOut *job,
                                    ErhaiAneBrokerCompleteIn *comp) {
    const ErhaiAneCompileIn *cin = &job->payload.compile;
    IOSurfaceRef ir_sf = NULL, w_sf = NULL;
    int ir_locked = 0, w_locked = 0;
    const void *ir_ptr = NULL;
    const void *w_ptr = NULL;
    int rc = 0;

    if (cin->ir_surface_id != 0u) {
        ir_sf = IOSurfaceLookup(cin->ir_surface_id);
        if (!ir_sf || IOSurfaceGetAllocSize(ir_sf) < cin->ir_len) {
            rc = ENOENT;
        } else if (IOSurfaceLock(ir_sf, kIOSurfaceLockReadOnly, NULL) != kIOReturnSuccess) {
            rc = EACCES;
        } else {
            ir_locked = 1;
            ir_ptr = IOSurfaceGetBaseAddress(ir_sf);
        }
    } else if (cin->ir_len <= ERHAI_ANE_MAX_INLINE_IR) {
        ir_ptr = cin->inline_ir;
    } else {
        rc = EINVAL;
    }

    if (rc == 0 && cin->weights_len > 0u) {
        w_sf = IOSurfaceLookup(cin->weights_surface_id);
        if (!w_sf || IOSurfaceGetAllocSize(w_sf) < cin->weights_len) {
            rc = ENOENT;
        } else if (IOSurfaceLock(w_sf, kIOSurfaceLockReadOnly, NULL) != kIOReturnSuccess) {
            rc = EACCES;
        } else {
            w_locked = 1;
            w_ptr = IOSurfaceGetBaseAddress(w_sf);
        }
    }

    erhai_mil_graph_t *graph = NULL;
    erhai_mil_compile_report_t report;
    memset(&report, 0, sizeof(report));
    if (rc == 0) {
        erhai_mil_compile_desc_t cdesc;
        memset(&cdesc, 0, sizeof(cdesc));
        cdesc.ir_data = ir_ptr;
        cdesc.ir_len = cin->ir_len;
        cdesc.ir_format = cin->ir_format;
        cdesc.weights_data = w_ptr;
        cdesc.weights_len = cin->weights_len;
        cdesc.flags = cin->flags;
        cdesc.gate.enable_gate = cin->enable_gate;
        cdesc.gate.verify_first_run = cin->verify_first_run;
        cdesc.gate.min_cosine = (cin->min_cosine_x1e6 > 0u) ? ((float)cin->min_cosine_x1e6 / 1e6f) : 0.999f;
        cdesc.gate.max_abs_err = (cin->max_abs_err_x1e6 > 0u) ? ((float)cin->max_abs_err_x1e6 / 1e6f) : 1e-2f;
        cdesc.gate.max_int_err = cin->max_int_err;
        rc = erhai_mil_compile(&cdesc, &graph, &report);
    }

    if (rc == 0) {
        pthread_mutex_lock(&d->dsp_lock);
        npud_graph_slot_t *slot = NULL;
        for (uint32_t i = 0; i < 64u; ++i) {
            if (!d->ane_graphs[i].used) { slot = &d->ane_graphs[i]; break; }
        }
        if (!slot) {
            erhai_mil_destroy(graph);
            rc = ENOSPC;
        } else {
            memset(slot, 0, sizeof(*slot));
            slot->used = 1;
            slot->graph = graph;
            d->active_graphs++;
            uint32_t mapped_bufs = 0u;
            uint64_t mapped_bytes = 0u;
            if (cin->weights_len > 0u && w_ptr) {
                rc = npud_dma_alloc_locked(d, &slot->weights, cin->weights_len, SM8750_FASTRPC_MAP_READ);
                if (rc == 0) {
                    memcpy(slot->weights.buf, w_ptr, cin->weights_len);
                    mapped_bufs++;
                    mapped_bytes += cin->weights_len;
                }
            }
            if (rc == 0) {
                uint32_t nt = erhai_mil_graph_num_tensors(graph);
                for (uint32_t tid = 0; tid < nt; ++tid) {
                    if (erhai_mil_graph_is_io_tensor(graph, tid)) continue;
                    size_t tbytes = erhai_mil_graph_tensor_bytes(graph, tid);
                    rc = npud_dma_alloc_locked(d, &slot->inter[tid], tbytes,
                                               SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);
                    if (rc != 0) break;
                    mapped_bufs++;
                    mapped_bytes += tbytes;
                }
            }
            if (rc == 0) {
                if ((rc = npud_dma_alloc_locked(d, &slot->ml_params, 128u, SM8750_FASTRPC_MAP_READ)) == 0 &&
                    (rc = npud_dma_alloc_locked(d, &slot->ml_stats, sizeof(erhai_ml_stats_t),
                                                SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
                    (rc = npud_dma_alloc_locked(d, &slot->llm_cfg, sizeof(erhai_llm_gemv_cfg_t),
                                                SM8750_FASTRPC_MAP_READ)) == 0 &&
                    (rc = npud_dma_alloc_locked(d, &slot->llm_stats, sizeof(erhai_llm_gemv_stats_t),
                                                SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
                    mapped_bufs += 4u;
                }
            }
            if (rc == 0) {
                slot->graph_id = ++d->next_graph_id;
                slot->mapped_buffers = mapped_bufs;
                slot->mapped_bytes = mapped_bytes;
                comp->broker_graph_id = slot->graph_id;
                comp->result.compile.num_tensors = report.num_tensors;
                comp->result.compile.num_nodes = report.num_nodes;
                comp->result.compile.cdsp_ml_nodes = report.cdsp_ml_nodes;
                comp->result.compile.cdsp_llm_nodes = report.cdsp_llm_nodes;
                comp->result.compile.cpu_nodes = report.cpu_nodes;
                comp->result.compile.unsupported_nodes = report.unsupported_nodes;
                comp->result.compile.num_inputs = report.num_inputs;
                comp->result.compile.num_outputs = report.num_outputs;
                for (uint32_t i = 0; i < ERHAI_ANE_MAX_IO; ++i) {
                    comp->result.compile.in_bytes[i] = report.in_bytes[i];
                    comp->result.compile.out_bytes[i] = report.out_bytes[i];
                }
            } else {
                npud_graph_slot_free_locked(d, slot);
            }
        }
        pthread_mutex_unlock(&d->dsp_lock);
    }

    if (w_locked) IOSurfaceUnlock(w_sf, kIOSurfaceLockReadOnly, NULL);
    if (w_sf) CFRelease(w_sf);
    if (ir_locked) IOSurfaceUnlock(ir_sf, kIOSurfaceLockReadOnly, NULL);
    if (ir_sf) CFRelease(ir_sf);
    comp->status = rc;
}

static void npud_ane_handle_eval(npud_daemon_t *d, const ErhaiAneBrokerJobOut *job,
                                 ErhaiAneBrokerCompleteIn *comp) {
    const ErhaiAneEvalIn *ein = &job->payload.eval;
    npud_surf_bind_t binds[ERHAI_MIL_MAX_IO * 2u];
    uint32_t num_binds = 0u;
    memset(binds, 0, sizeof(binds));
    int rc = 0;

    for (uint32_t pass = 0; pass < 2u && rc == 0; ++pass) {
        uint32_t cnt = (pass == 0u) ? ein->num_inputs : ein->num_outputs;
        for (uint32_t i = 0; i < cnt && rc == 0; ++i) {
            uint32_t sid = (pass == 0u) ? ein->in_surface_ids[i] : ein->out_surface_ids[i];
            uint32_t req_len = (pass == 0u) ? ein->in_lens[i] : ein->out_lens[i];
            int existing = -1;
            for (uint32_t b = 0; b < num_binds; ++b) {
                if (binds[b].surf_id == sid) { existing = (int)b; break; }
            }
            if (existing >= 0) {
                if (pass == 1u) binds[existing].read_only = 0;
                if (binds[existing].alloc_sz < req_len) rc = EINVAL;
                continue;
            }
            IOSurfaceRef sf = IOSurfaceLookup(sid);
            if (!sf) { rc = ENOENT; break; }
            binds[num_binds].surf_id = sid;
            binds[num_binds].surf = sf;
            binds[num_binds].read_only = (pass == 0u) ? 1 : 0;
            binds[num_binds].alloc_sz = IOSurfaceGetAllocSize(sf);
            if (binds[num_binds].alloc_sz < req_len) { rc = EINVAL; num_binds++; break; }
            num_binds++;
        }
    }
    for (uint32_t b = 0; b < num_binds && rc == 0; ++b) {
        IOSurfaceLockOptions lopt = binds[b].read_only ? kIOSurfaceLockReadOnly : 0;
        if (IOSurfaceLock(binds[b].surf, lopt, NULL) != kIOReturnSuccess) { rc = EACCES; break; }
        binds[b].locked = 1;
        binds[b].base = IOSurfaceGetBaseAddress(binds[b].surf);
        if (!binds[b].base || (((uintptr_t)binds[b].base & 4095u) != 0u)) { rc = EINVAL; break; }
    }

    if (rc == 0) {
        pthread_mutex_lock(&d->dsp_lock);
        npud_graph_slot_t *slot = npud_ane_find_graph(d, job->broker_graph_id);
        if (!slot) {
            rc = ENOENT;
        } else {
            d->active_dsp_ops++;
            npud_ensure_awake_locked(d);
            uint32_t zc_count = 0u;
            for (uint32_t b = 0; b < num_binds && rc == 0; ++b) {
                uint32_t mflags = binds[b].read_only
                                      ? SM8750_FASTRPC_MAP_READ
                                      : (SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE);
                size_t map_len = (binds[b].alloc_sz + 4095u) & ~(size_t)4095u;
                struct Sm8750FastRpcMemMapOut mo;
                memset(&mo, 0, sizeof(mo));
                rc = d->mock ? 0 : cdsprpc_mem_map(&d->sess, (uint64_t)(uintptr_t)binds[b].base,
                                                   map_len, mflags, &mo);
                if (rc == 0) {
                    binds[b].dma.buf = binds[b].base;
                    binds[b].dma.len = binds[b].alloc_sz;
                    binds[b].dma.map_id = d->mock ? 1u : mo.mapId;
                    binds[b].dma.mapped = 1;
                    binds[b].dma.owned_mem = 0;
                    d->active_mappings++;
                    zc_count++;
                }
            }
            if (rc == 0) {
                erhai_mil_eval_desc_t edesc;
                memset(&edesc, 0, sizeof(edesc));
                edesc.num_inputs = ein->num_inputs;
                edesc.num_outputs = ein->num_outputs;
                edesc.flags = ein->flags;
                for (uint32_t i = 0; i < ein->num_inputs; ++i) {
                    edesc.in_surface_ids[i] = ein->in_surface_ids[i];
                    for (uint32_t b = 0; b < num_binds; ++b) {
                        if (binds[b].surf_id == ein->in_surface_ids[i]) {
                            edesc.inputs[i].host_ptr = binds[b].base;
                            edesc.inputs[i].len = ein->in_lens[i];
                            edesc.inputs[i].backend_dma = &binds[b].dma;
                            break;
                        }
                    }
                }
                for (uint32_t i = 0; i < ein->num_outputs; ++i) {
                    edesc.out_surface_ids[i] = ein->out_surface_ids[i];
                    for (uint32_t b = 0; b < num_binds; ++b) {
                        if (binds[b].surf_id == ein->out_surface_ids[i]) {
                            edesc.outputs[i].host_ptr = binds[b].base;
                            edesc.outputs[i].len = ein->out_lens[i];
                            edesc.outputs[i].backend_dma = &binds[b].dma;
                            break;
                        }
                    }
                }
                erhai_mil_tensor_view_t inter_views[ERHAI_MIL_MAX_TENSORS];
                memset(inter_views, 0, sizeof(inter_views));
                uint32_t nt = erhai_mil_graph_num_tensors(slot->graph);
                for (uint32_t tid = 0; tid < nt; ++tid) {
                    if (slot->inter[tid].mapped) {
                        inter_views[tid].host_ptr = slot->inter[tid].buf;
                        inter_views[tid].len = slot->inter[tid].len;
                        inter_views[tid].backend_dma = &slot->inter[tid];
                    }
                }
                edesc.intermediate_views = inter_views;
                edesc.num_intermediate_views = nt;

                erhai_mil_eval_stats_t estats;
                memset(&estats, 0, sizeof(estats));
                npud_graph_ctx_t gctx = { d, slot };
                erhai_mil_backend_t backend;
                backend.ctx = &gctx;
                backend.run_ml_op = npud_graph_run_ml_op;
                backend.run_llm_gemv = npud_graph_run_llm_gemv;
                backend.run_llm_lora_gemv = npud_graph_run_llm_lora_gemv;
                rc = erhai_mil_eval(slot->graph, &edesc, &backend, &estats);
                if (rc == 0) {
                    comp->result.eval.cdsp_nodes_run = estats.cdsp_nodes_run;
                    comp->result.eval.cpu_nodes_run = estats.cpu_nodes_run;
                    comp->result.eval.gate_fallbacks = estats.gate_fallbacks;
                    comp->result.eval.unsupported_fallbacks = estats.unsupported_fallbacks;
                    comp->result.eval.backend_fallbacks = estats.backend_fallbacks;
                    comp->result.eval.last_fallback_reason = estats.last_fallback_reason;
                    comp->result.eval.zero_copy_surfaces = zc_count;
                    comp->result.eval.wall_us = estats.wall_us;
                    comp->result.eval.dsp_us = estats.dsp_us;
                    float wc = estats.worst_cos;
                    if (wc < 0.0f) wc = 0.0f;
                    if (wc > 1.0f) wc = 1.0f;
                    comp->result.eval.worst_cos_x1e6 = (uint32_t)(wc * 1e6f + 0.5f);
                    float me = estats.max_abs_err;
                    if (me < 0.0f) me = 0.0f;
                    if (me > 1000.0f) me = 1000.0f;
                    comp->result.eval.max_abs_err_x1e6 = (uint32_t)(me * 1e6f + 0.5f);
                }
            }
            for (uint32_t b = 0; b < num_binds; ++b) {
                npud_dma_free_locked(d, &binds[b].dma);
            }
            d->active_dsp_ops--;
            d->last_active_us = npud_now_us();
        }
        pthread_mutex_unlock(&d->dsp_lock);
    }

    for (uint32_t b = 0; b < num_binds; ++b) {
        if (binds[b].locked) {
            IOSurfaceUnlock(binds[b].surf, binds[b].read_only ? kIOSurfaceLockReadOnly : 0, NULL);
        }
        if (binds[b].surf) CFRelease(binds[b].surf);
    }
    comp->status = rc;
}

static void npud_mlp_slot_free_locked(npud_daemon_t *d, npud_mlp_slot_t *slot) {
    if (!slot || !slot->used) return;
    npud_dma_free_locked(d, &slot->stats_dma);
    npud_dma_free_locked(d, &slot->out_dma);
    npud_dma_free_locked(d, &slot->scratch_dma);
    npud_dma_free_locked(d, &slot->in_dma);
    npud_dma_free_locked(d, &slot->weights_dma);
    npud_dma_free_locked(d, &slot->plan_dma);
    memset(slot, 0, sizeof(*slot));
}

static npud_mlp_slot_t *npud_ane_find_mlp_locked(npud_daemon_t *d, uint64_t handle) {
    if (handle == 0ull) return NULL;
    for (uint32_t i = 0; i < 16u; ++i) {
        if (d->ane_mlps[i].used && d->ane_mlps[i].program_handle == handle) {
            return &d->ane_mlps[i];
        }
    }
    return NULL;
}

static void npud_vision_slot_free_locked(npud_daemon_t *d, npud_vision_slot_t *slot) {
    if (!slot || !slot->used) return;
    npud_dma_free_locked(d, &slot->stats_dma);
    npud_dma_free_locked(d, &slot->out_dma);
    npud_dma_free_locked(d, &slot->scratch_dma);
    npud_dma_free_locked(d, &slot->in_dma);
    npud_dma_free_locked(d, &slot->weights_dma);
    npud_dma_free_locked(d, &slot->plan_dma);
    memset(slot, 0, sizeof(*slot));
}

static npud_vision_slot_t *npud_ane_find_vision_locked(npud_daemon_t *d, uint64_t handle) {
    if (handle == 0ull) return NULL;
    for (uint32_t i = 0; i < 8u; ++i) {
        if (d->ane_visions[i].used && d->ane_visions[i].program_handle == handle) {
            return &d->ane_visions[i];
        }
    }
    return NULL;
}

static CFStringRef npud_cf_ane_sym(void *h, const char *sym, CFStringRef fallback) {
    if (h) {
        CFStringRef *p = (CFStringRef *)dlsym(h, sym);
        if (p && *p) return *p;
    }
    return fallback;
}

static void npud_cf_dict_set_s64(CFMutableDictionaryRef dict, CFStringRef key, int64_t val) {
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &val);
    if (num) {
        CFDictionarySetValue(dict, key, num);
        CFRelease(num);
    }
}

static void npud_cf_dict_set_s32(CFMutableDictionaryRef dict, CFStringRef key, int32_t val) {
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &val);
    if (num) {
        CFDictionarySetValue(dict, key, num);
        CFRelease(num);
    }
}

static int npud_cf_dict_get_u64(CFDictionaryRef dict, CFStringRef key, uint64_t *out) {
    CFTypeRef v = CFDictionaryGetValue(dict, key);
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID()) return 0;
    int64_t s = 0;
    if (!CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &s)) return 0;
    *out = (uint64_t)s;
    return 1;
}

static int npud_cf_dict_get_cstr(CFDictionaryRef dict, CFStringRef key, char *buf, size_t cap) {
    CFTypeRef v = CFDictionaryGetValue(dict, key);
    if (!v || CFGetTypeID(v) != CFStringGetTypeID()) return 0;
    return CFStringGetCString((CFStringRef)v, buf, (CFIndex)cap, kCFStringEncodingUTF8) ? 1 : 0;
}

static uint8_t *npud_read_iosurface_copy(npud_daemon_t *d, uint32_t client_id,
                                         uint32_t sid, size_t req_len, size_t *out_len) {
    if (sid == 0u) return NULL;
    IOSurfaceRef sf = IOSurfaceLookup(sid);
    if (sf) {
        uint8_t *copy = NULL;
        if (IOSurfaceLock(sf, kIOSurfaceLockReadOnly, NULL) == kIOReturnSuccess) {
            size_t alloc = IOSurfaceGetAllocSize(sf);
            size_t n = (req_len > 0u && req_len <= alloc) ? req_len : alloc;
            if (n > 0u && n <= ERHAI_ANE_MAX_WEIGHTS_BYTES) {
                copy = (uint8_t *)malloc(n + 1u);
                if (copy) {
                    memcpy(copy, IOSurfaceGetBaseAddress(sf), n);
                    copy[n] = '\0';
                    if (out_len) *out_len = n;
                }
            }
            IOSurfaceUnlock(sf, kIOSurfaceLockReadOnly, NULL);
        }
        CFRelease(sf);
        return copy;
    }
    if (!d || d->ane_broker_conn == IO_OBJECT_NULL || client_id == 0u) return NULL;
    size_t want = req_len;
    if (want == 0u) {
        uint64_t sc_in[4] = { client_id, sid, 0ull, 0ull };
        uint64_t sc_out[2] = { 0ull, 0ull };
        uint32_t sc_cnt = 2u;
        kern_return_t kr = IOConnectCallMethod(d->ane_broker_conn, ErhaiAneSelBrokerReadSurface,
                                               sc_in, 4u, NULL, 0u, sc_out, &sc_cnt, NULL, NULL);
        if (kr != KERN_SUCCESS || sc_cnt < 2u || sc_out[1] == 0ull || sc_out[1] > ERHAI_ANE_MAX_WEIGHTS_BYTES) {
            return NULL;
        }
        want = (size_t)sc_out[1];
    }
    if (want == 0u || want > ERHAI_ANE_MAX_WEIGHTS_BYTES) return NULL;
    uint8_t *copy = (uint8_t *)malloc(want + 1u);
    if (!copy) return NULL;
    uint64_t sc_in[4] = { client_id, sid, 0ull, (uint64_t)want };
    uint64_t sc_out[2] = { 0ull, 0ull };
    uint32_t sc_cnt = 2u;
    size_t out_sz = want;
    kern_return_t kr = IOConnectCallMethod(d->ane_broker_conn, ErhaiAneSelBrokerReadSurface,
                                           sc_in, 4u, NULL, 0u, sc_out, &sc_cnt, copy, &out_sz);
    if (kr != KERN_SUCCESS) {
        free(copy);
        return NULL;
    }
    size_t got = (sc_cnt >= 1u && sc_out[0] <= want) ? (size_t)sc_out[0] : out_sz;
    copy[got] = '\0';
    if (out_len) *out_len = got;
    return copy;
}

static int npud_write_iosurface(npud_daemon_t *d, uint32_t client_id,
                                uint32_t sid, const void *buf, size_t len, size_t max_len) {
    if (sid == 0u || !buf || len == 0u) return EINVAL;
    if (max_len > 0u && len > max_len) return ENOSPC;
    IOSurfaceRef sf = IOSurfaceLookup(sid);
    if (sf) {
        int rc = 0;
        if (IOSurfaceLock(sf, 0, NULL) != kIOReturnSuccess) {
            rc = EACCES;
        } else {
            size_t alloc = IOSurfaceGetAllocSize(sf);
            if (len > alloc) rc = ENOSPC;
            else memcpy(IOSurfaceGetBaseAddress(sf), buf, len);
            IOSurfaceUnlock(sf, 0, NULL);
        }
        CFRelease(sf);
        return rc;
    }
    if (!d || d->ane_broker_conn == IO_OBJECT_NULL || client_id == 0u) return ENOENT;
    uint64_t sc_in[4] = { client_id, sid, 0ull, (uint64_t)len };
    kern_return_t kr = IOConnectCallMethod(d->ane_broker_conn, ErhaiAneSelBrokerWriteSurface,
                                           sc_in, 4u, buf, len, NULL, NULL, NULL, NULL);
    return (kr == KERN_SUCCESS) ? 0 : EIO;
}

static int npud_read_iosurface_into(npud_daemon_t *d, uint32_t client_id,
                                    uint32_t sid, void *dst, size_t len,
                                    int *local_miss_hint) {
    if (sid == 0u || !dst || len == 0u) return EINVAL;
    if (!local_miss_hint || !*local_miss_hint) {
        IOSurfaceRef sf = IOSurfaceLookup(sid);
        if (sf) {
            int rc = 0;
            if (IOSurfaceLock(sf, kIOSurfaceLockReadOnly, NULL) != kIOReturnSuccess) {
                rc = EACCES;
            } else {
                size_t alloc = IOSurfaceGetAllocSize(sf);
                if (len > alloc) rc = EINVAL;
                else memcpy(dst, IOSurfaceGetBaseAddress(sf), len);
                IOSurfaceUnlock(sf, kIOSurfaceLockReadOnly, NULL);
            }
            CFRelease(sf);
            return rc;
        }
        if (local_miss_hint) *local_miss_hint = 1;
    }
    if (!d || d->ane_broker_conn == IO_OBJECT_NULL || client_id == 0u) return ENOENT;
    uint64_t sc_in[4] = { client_id, sid, 0ull, (uint64_t)len };
    uint64_t sc_out[2] = { 0ull, 0ull };
    uint32_t sc_cnt = 2u;
    size_t out_sz = len;
    kern_return_t kr = IOConnectCallMethod(d->ane_broker_conn, ErhaiAneSelBrokerReadSurface,
                                           sc_in, 4u, NULL, 0u, sc_out, &sc_cnt, dst, &out_sz);
    if (kr != KERN_SUCCESS) return EIO;
    size_t got = (sc_cnt >= 1u && sc_out[0] <= len) ? (size_t)sc_out[0] : out_sz;
    return (got >= len) ? 0 : EINVAL;
}

static int npud_write_iosurface_fast(npud_daemon_t *d, uint32_t client_id,
                                     uint32_t sid, const void *buf, size_t len,
                                     int *local_miss_hint) {
    if (sid == 0u || !buf || len == 0u) return EINVAL;
    if (!local_miss_hint || !*local_miss_hint) {
        IOSurfaceRef sf = IOSurfaceLookup(sid);
        if (sf) {
            int rc = 0;
            if (IOSurfaceLock(sf, 0, NULL) != kIOReturnSuccess) {
                rc = EACCES;
            } else {
                size_t alloc = IOSurfaceGetAllocSize(sf);
                if (len > alloc) rc = ENOSPC;
                else memcpy(IOSurfaceGetBaseAddress(sf), buf, len);
                IOSurfaceUnlock(sf, 0, NULL);
            }
            CFRelease(sf);
            return rc;
        }
        if (local_miss_hint) *local_miss_hint = 1;
    }
    if (!d || d->ane_broker_conn == IO_OBJECT_NULL || client_id == 0u) return ENOENT;
    uint64_t sc_in[4] = { client_id, sid, 0ull, (uint64_t)len };
    kern_return_t kr = IOConnectCallMethod(d->ane_broker_conn, ErhaiAneSelBrokerWriteSurface,
                                           sc_in, 4u, buf, len, NULL, NULL, NULL, NULL);
    return (kr == KERN_SUCCESS) ? 0 : EIO;
}

static uint8_t *npud_read_file_copy(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz <= 0 || (size_t)sz > ERHAI_ANE_MAX_WEIGHTS_BYTES) { fclose(fp); return NULL; }
    rewind(fp);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = fread(buf, 1u, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) { free(buf); return NULL; }
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

static CFDataRef npud_build_mlp_model_attrs_bplist(const erhai_mil_mlprogram_info_t *info) {
    void *h = dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_LAZY);
    CFStringRef kDesc    = npud_cf_ane_sym(h, "kANEFModelDescriptionKey", CFSTR("ANEFModelDescription"));
    CFStringRef kProcs   = npud_cf_ane_sym(h, "kANEFModelProceduresArrayKey", CFSTR("ANEFModelProcedures"));
    CFStringRef kInSyms  = npud_cf_ane_sym(h, "kANEFModelInputSymbolsArrayKey", CFSTR("kANEFModelInputSymbolsArrayKey"));
    CFStringRef kOutSyms = npud_cf_ane_sym(h, "kANEFModelOutputSymbolsArrayKey", CFSTR("kANEFModelOutputSymbolsArrayKey"));
    CFStringRef kInIdx   = npud_cf_ane_sym(h, "kANEFModelInputSymbolIndexArrayKey", CFSTR("kANEFModelInputSymbolIndexArray"));
    CFStringRef kOutIdx  = npud_cf_ane_sym(h, "kANEFModelOutputSymbolIndexArrayKey", CFSTR("kANEFModelOutputSymbolIndexArray"));
    CFStringRef kProcMap = npud_cf_ane_sym(h, "kANEFModelProcedureNameToIDMapKey", CFSTR("kANEFModelProcedureNameToIDMapKey"));

    CFStringRef inName = CFStringCreateWithCString(kCFAllocatorDefault,
                                                   info->in_name[0] ? info->in_name : "image",
                                                   kCFStringEncodingUTF8);
    CFStringRef outName = CFStringCreateWithCString(kCFAllocatorDefault,
                                                    info->out_name[0] ? info->out_name : "features",
                                                    kCFStringEncodingUTF8);
    int32_t zero32 = 0;
    CFNumberRef num0 = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &zero32);
    const void *inSymVals[1]  = { inName };
    const void *outSymVals[1] = { outName };
    const void *idxVals[1]    = { num0 };
    CFArrayRef inSymsArr  = CFArrayCreate(kCFAllocatorDefault, inSymVals, 1, &kCFTypeArrayCallBacks);
    CFArrayRef outSymsArr = CFArrayCreate(kCFAllocatorDefault, outSymVals, 1, &kCFTypeArrayCallBacks);
    CFArrayRef idxArr     = CFArrayCreate(kCFAllocatorDefault, idxVals, 1, &kCFTypeArrayCallBacks);

    CFMutableDictionaryRef proc0 = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                             &kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(proc0, kInSyms, inSymsArr);
    CFDictionarySetValue(proc0, kOutSyms, outSymsArr);
    CFDictionarySetValue(proc0, kInIdx, idxArr);
    CFDictionarySetValue(proc0, kOutIdx, idxArr);
    CFDictionarySetValue(proc0, CFSTR("ANEFModelProcedureName"), CFSTR("main"));
    CFDictionarySetValue(proc0, CFSTR("ANEFModelProcedureID"), num0);

    const void *procsVals[1] = { proc0 };
    CFArrayRef procsArr = CFArrayCreate(kCFAllocatorDefault, procsVals, 1, &kCFTypeArrayCallBacks);

    CFMutableDictionaryRef procMap = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                               &kCFTypeDictionaryKeyCallBacks,
                                                               &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(procMap, CFSTR("main"), num0);

    CFMutableDictionaryRef desc = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(desc, kInSyms, inSymsArr);
    CFDictionarySetValue(desc, kOutSyms, outSymsArr);
    CFDictionarySetValue(desc, kInIdx, idxArr);
    CFDictionarySetValue(desc, kOutIdx, idxArr);
    CFDictionarySetValue(desc, kProcs, procsArr);
    CFDictionarySetValue(desc, kProcMap, procMap);

    CFMutableDictionaryRef liveIn = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                              &kCFTypeDictionaryKeyCallBacks,
                                                              &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(liveIn, CFSTR("Name"), inName);
    CFDictionarySetValue(liveIn, CFSTR("Symbol"), inName);
    CFDictionarySetValue(liveIn, CFSTR("Type"), CFSTR("Float16"));
    npud_cf_dict_set_s32(liveIn, CFSTR("BatchSize"), 1);
    npud_cf_dict_set_s32(liveIn, CFSTR("Channels"), 1);
    npud_cf_dict_set_s32(liveIn, CFSTR("Height"), (int32_t)info->batch_m);
    npud_cf_dict_set_s32(liveIn, CFSTR("Width"), (int32_t)info->in_k);
    npud_cf_dict_set_s32(liveIn, CFSTR("RowStride"), (int32_t)(info->in_k * 2u));
    npud_cf_dict_set_s32(liveIn, CFSTR("PlaneStride"), (int32_t)(info->batch_m * info->in_k * 2u));

    CFMutableDictionaryRef liveOut = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                               &kCFTypeDictionaryKeyCallBacks,
                                                               &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(liveOut, CFSTR("Name"), outName);
    CFDictionarySetValue(liveOut, CFSTR("Symbol"), outName);
    CFDictionarySetValue(liveOut, CFSTR("Type"), CFSTR("Float16"));
    npud_cf_dict_set_s32(liveOut, CFSTR("BatchSize"), 1);
    npud_cf_dict_set_s32(liveOut, CFSTR("Channels"), 1);
    npud_cf_dict_set_s32(liveOut, CFSTR("Height"), (int32_t)info->batch_m);
    npud_cf_dict_set_s32(liveOut, CFSTR("Width"), (int32_t)info->out_n);
    npud_cf_dict_set_s32(liveOut, CFSTR("RowStride"), (int32_t)(info->out_n * 2u));
    npud_cf_dict_set_s32(liveOut, CFSTR("PlaneStride"), (int32_t)(info->batch_m * info->out_n * 2u));

    const void *liVals[1] = { liveIn };
    const void *loVals[1] = { liveOut };
    CFArrayRef liArr = CFArrayCreate(kCFAllocatorDefault, liVals, 1, &kCFTypeArrayCallBacks);
    CFArrayRef loArr = CFArrayCreate(kCFAllocatorDefault, loVals, 1, &kCFTypeArrayCallBacks);

    CFMutableDictionaryRef netSt = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                             &kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(netSt, CFSTR("LiveInputList"), liArr);
    CFDictionarySetValue(netSt, CFSTR("LiveOutputList"), loArr);

    const void *nsVals[1] = { netSt };
    CFArrayRef nsArr = CFArrayCreate(kCFAllocatorDefault, nsVals, 1, &kCFTypeArrayCallBacks);

    CFMutableDictionaryRef root = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(root, kDesc, desc);
    CFDictionarySetValue(root, CFSTR("NetworkStatusList"), nsArr);

    CFDataRef json_data = NULL;
    /* _ANEVirtualClient getModelAttribute: decodes ioSIDModelAttributes via NSJSONSerialization. */
    void *fnd = dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_LAZY);
    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY);
    if (fnd && objc) {
        typedef void *(*get_cls_fn)(const char *);
        typedef void *(*sel_reg_fn)(const char *);
        typedef void *(*pool_push_fn)(void);
        typedef void  (*pool_pop_fn)(void *);
        typedef void *(*json_send_fn)(void *, void *, void *, unsigned long, void **);
        get_cls_fn get_cls = (get_cls_fn)dlsym(objc, "objc_getClass");
        sel_reg_fn sel_reg = (sel_reg_fn)dlsym(objc, "sel_registerName");
        pool_push_fn ppush = (pool_push_fn)dlsym(objc, "objc_autoreleasePoolPush");
        pool_pop_fn ppop   = (pool_pop_fn)dlsym(objc, "objc_autoreleasePoolPop");
        json_send_fn send  = (json_send_fn)dlsym(objc, "objc_msgSend");
        if (get_cls && sel_reg && ppush && ppop && send) {
            void *pool = ppush();
            void *cls = get_cls("NSJSONSerialization");
            void *sel = sel_reg("dataWithJSONObject:options:error:");
            if (cls && sel) {
                void *ns_err = NULL;
                void *ns_data = send(cls, sel, (void *)root, 0ul, &ns_err);
                if (ns_data) {
                    json_data = (CFDataRef)CFRetain((CFTypeRef)ns_data);
                }
            }
            ppop(pool);
        }
    }
    if (!json_data) {
        json_data = CFPropertyListCreateData(kCFAllocatorDefault, root,
                                             kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    }

    CFRelease(root);
    CFRelease(nsArr);
    CFRelease(netSt);
    CFRelease(loArr);
    CFRelease(liArr);
    CFRelease(liveOut);
    CFRelease(liveIn);
    CFRelease(desc);
    CFRelease(procMap);
    CFRelease(procsArr);
    CFRelease(proc0);
    CFRelease(idxArr);
    CFRelease(outSymsArr);
    CFRelease(inSymsArr);
    CFRelease(num0);
    CFRelease(outName);
    CFRelease(inName);
    return json_data;
}

static void npud_vision_io_layout(uint32_t ndims, const uint32_t shape[4],
                                  uint32_t *out_c, uint32_t *out_h, uint32_t *out_w,
                                  uint32_t *out_rs_bytes, uint32_t *out_ps_bytes,
                                  uint32_t *out_total_bytes) {
    uint32_t C = 1u, H = 1u, W = 1u;
    if (ndims == 4u) {
        C = shape[1]; H = shape[2]; W = shape[3];
    } else if (ndims == 2u) {
        C = 1u; H = shape[0]; W = shape[1];
    } else if (ndims == 3u) {
        C = shape[0]; H = shape[1]; W = shape[2];
    } else {
        C = 1u; H = 1u; W = shape[0];
    }
    uint32_t rs = (H > 1u) ? ((W * 2u + 63u) & ~63u) : (W * 2u);
    uint32_t ps = H * rs;
    uint32_t tot = C * ps;
    if (out_c) *out_c = C;
    if (out_h) *out_h = H;
    if (out_w) *out_w = W;
    if (out_rs_bytes) *out_rs_bytes = rs;
    if (out_ps_bytes) *out_ps_bytes = ps;
    if (out_total_bytes) *out_total_bytes = tot;
}

static CFDataRef npud_build_vision_model_attrs_bplist(const erhai_mil_vision_info_t *info) {
    void *h = dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_LAZY);
    CFStringRef kDesc    = npud_cf_ane_sym(h, "kANEFModelDescriptionKey", CFSTR("ANEFModelDescription"));
    CFStringRef kProcs   = npud_cf_ane_sym(h, "kANEFModelProceduresArrayKey", CFSTR("ANEFModelProcedures"));
    CFStringRef kInSyms  = npud_cf_ane_sym(h, "kANEFModelInputSymbolsArrayKey", CFSTR("kANEFModelInputSymbolsArrayKey"));
    CFStringRef kOutSyms = npud_cf_ane_sym(h, "kANEFModelOutputSymbolsArrayKey", CFSTR("kANEFModelOutputSymbolsArrayKey"));
    CFStringRef kInIdx   = npud_cf_ane_sym(h, "kANEFModelInputSymbolIndexArrayKey", CFSTR("kANEFModelInputSymbolIndexArray"));
    CFStringRef kOutIdx  = npud_cf_ane_sym(h, "kANEFModelOutputSymbolIndexArrayKey", CFSTR("kANEFModelOutputSymbolIndexArray"));
    CFStringRef kProcMap = npud_cf_ane_sym(h, "kANEFModelProcedureNameToIDMapKey", CFSTR("kANEFModelProcedureNameToIDMapKey"));

    CFStringRef inName = CFStringCreateWithCString(kCFAllocatorDefault,
                                                   info->in_name[0] ? info->in_name : "input",
                                                   kCFStringEncodingUTF8);
    CFStringRef outName = CFStringCreateWithCString(kCFAllocatorDefault,
                                                    info->out_name[0] ? info->out_name : "output",
                                                    kCFStringEncodingUTF8);
    int32_t zero32 = 0;
    CFNumberRef num0 = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &zero32);
    const void *inSymVals[1]  = { inName };
    const void *outSymVals[1] = { outName };
    const void *idxVals[1]    = { num0 };
    CFArrayRef inSymsArr  = CFArrayCreate(kCFAllocatorDefault, inSymVals, 1, &kCFTypeArrayCallBacks);
    CFArrayRef outSymsArr = CFArrayCreate(kCFAllocatorDefault, outSymVals, 1, &kCFTypeArrayCallBacks);
    CFArrayRef idxArr     = CFArrayCreate(kCFAllocatorDefault, idxVals, 1, &kCFTypeArrayCallBacks);

    CFMutableDictionaryRef proc0 = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                             &kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(proc0, kInSyms, inSymsArr);
    CFDictionarySetValue(proc0, kOutSyms, outSymsArr);
    CFDictionarySetValue(proc0, kInIdx, idxArr);
    CFDictionarySetValue(proc0, kOutIdx, idxArr);
    CFDictionarySetValue(proc0, CFSTR("ANEFModelProcedureName"), CFSTR("main"));
    CFDictionarySetValue(proc0, CFSTR("ANEFModelProcedureID"), num0);

    const void *procsVals[1] = { proc0 };
    CFArrayRef procsArr = CFArrayCreate(kCFAllocatorDefault, procsVals, 1, &kCFTypeArrayCallBacks);

    CFMutableDictionaryRef procMap = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                               &kCFTypeDictionaryKeyCallBacks,
                                                               &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(procMap, CFSTR("main"), num0);

    CFMutableDictionaryRef desc = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(desc, kInSyms, inSymsArr);
    CFDictionarySetValue(desc, kOutSyms, outSymsArr);
    CFDictionarySetValue(desc, kInIdx, idxArr);
    CFDictionarySetValue(desc, kOutIdx, idxArr);
    CFDictionarySetValue(desc, kProcs, procsArr);
    CFDictionarySetValue(desc, kProcMap, procMap);

    uint32_t inC = 1, inH = 1, inW = 1, inRS = 0, inPS = 0;
    uint32_t outC = 1, outH = 1, outW = 1, outRS = 0, outPS = 0;
    npud_vision_io_layout(info->in_ndims, info->in_shape, &inC, &inH, &inW, &inRS, &inPS, NULL);
    npud_vision_io_layout(info->out_ndims, info->out_shape, &outC, &outH, &outW, &outRS, &outPS, NULL);

    CFMutableDictionaryRef liveIn = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                              &kCFTypeDictionaryKeyCallBacks,
                                                              &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(liveIn, CFSTR("Name"), inName);
    CFDictionarySetValue(liveIn, CFSTR("Symbol"), inName);
    CFDictionarySetValue(liveIn, CFSTR("Type"), CFSTR("Float16"));
    npud_cf_dict_set_s32(liveIn, CFSTR("BatchSize"), 1);
    npud_cf_dict_set_s32(liveIn, CFSTR("Channels"), (int32_t)inC);
    npud_cf_dict_set_s32(liveIn, CFSTR("Height"), (int32_t)inH);
    npud_cf_dict_set_s32(liveIn, CFSTR("Width"), (int32_t)inW);
    npud_cf_dict_set_s32(liveIn, CFSTR("RowStride"), (int32_t)inRS);
    npud_cf_dict_set_s32(liveIn, CFSTR("PlaneStride"), (int32_t)inPS);

    CFMutableDictionaryRef liveOut = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                               &kCFTypeDictionaryKeyCallBacks,
                                                               &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(liveOut, CFSTR("Name"), outName);
    CFDictionarySetValue(liveOut, CFSTR("Symbol"), outName);
    CFDictionarySetValue(liveOut, CFSTR("Type"), CFSTR("Float16"));
    npud_cf_dict_set_s32(liveOut, CFSTR("BatchSize"), 1);
    npud_cf_dict_set_s32(liveOut, CFSTR("Channels"), (int32_t)outC);
    npud_cf_dict_set_s32(liveOut, CFSTR("Height"), (int32_t)outH);
    npud_cf_dict_set_s32(liveOut, CFSTR("Width"), (int32_t)outW);
    npud_cf_dict_set_s32(liveOut, CFSTR("RowStride"), (int32_t)outRS);
    npud_cf_dict_set_s32(liveOut, CFSTR("PlaneStride"), (int32_t)outPS);

    const void *liVals[1] = { liveIn };
    const void *loVals[1] = { liveOut };
    CFArrayRef liArr = CFArrayCreate(kCFAllocatorDefault, liVals, 1, &kCFTypeArrayCallBacks);
    CFArrayRef loArr = CFArrayCreate(kCFAllocatorDefault, loVals, 1, &kCFTypeArrayCallBacks);

    CFMutableDictionaryRef netSt = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                             &kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(netSt, CFSTR("LiveInputList"), liArr);
    CFDictionarySetValue(netSt, CFSTR("LiveOutputList"), loArr);

    const void *nsVals[1] = { netSt };
    CFArrayRef nsArr = CFArrayCreate(kCFAllocatorDefault, nsVals, 1, &kCFTypeArrayCallBacks);

    CFMutableDictionaryRef root = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(root, kDesc, desc);
    CFDictionarySetValue(root, CFSTR("NetworkStatusList"), nsArr);

    CFDataRef json_data = NULL;
    void *fnd = dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_LAZY);
    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY);
    if (fnd && objc) {
        typedef void *(*get_cls_fn)(const char *);
        typedef void *(*sel_reg_fn)(const char *);
        typedef void *(*pool_push_fn)(void);
        typedef void  (*pool_pop_fn)(void *);
        typedef void *(*json_send_fn)(void *, void *, void *, unsigned long, void **);
        get_cls_fn get_cls = (get_cls_fn)dlsym(objc, "objc_getClass");
        sel_reg_fn sel_reg = (sel_reg_fn)dlsym(objc, "sel_registerName");
        pool_push_fn ppush = (pool_push_fn)dlsym(objc, "objc_autoreleasePoolPush");
        pool_pop_fn ppop   = (pool_pop_fn)dlsym(objc, "objc_autoreleasePoolPop");
        json_send_fn send  = (json_send_fn)dlsym(objc, "objc_msgSend");
        if (get_cls && sel_reg && ppush && ppop && send) {
            void *pool = ppush();
            void *cls = get_cls("NSJSONSerialization");
            void *sel = sel_reg("dataWithJSONObject:options:error:");
            if (cls && sel) {
                void *ns_err = NULL;
                void *ns_data = send(cls, sel, (void *)root, 0ul, &ns_err);
                if (ns_data) json_data = (CFDataRef)CFRetain((CFTypeRef)ns_data);
            }
            ppop(pool);
        }
    }
    if (!json_data) {
        json_data = CFPropertyListCreateData(kCFAllocatorDefault, root,
                                             kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    }

    CFRelease(root); CFRelease(nsArr); CFRelease(netSt);
    CFRelease(loArr); CFRelease(liArr); CFRelease(liveOut); CFRelease(liveIn);
    CFRelease(desc); CFRelease(procMap); CFRelease(procsArr); CFRelease(proc0);
    CFRelease(idxArr); CFRelease(outSymsArr); CFRelease(inSymsArr);
    CFRelease(num0); CFRelease(outName); CFRelease(inName);
    return json_data;
}

static void npud_ane_handle_virt_validate(npud_daemon_t *d, const ErhaiAneBrokerJobOut *job,
                                          ErhaiAneBrokerCompleteIn *comp) {
    const ErhaiAneVirtValidateIn *vin = &job->payload.virt_validate;
    if (vin->data_len < ERHAI_ANE_VIRT_VALIDATE_LEN) {
        comp->status = EINVAL;
        return;
    }
    /* _ANEVirtualClient SEL17 2040-byte validation request layout (macOS 26C91) */
    uint32_t out_sid = 0u;
    uint32_t file_sids[32];
    uint64_t out_len = 0ull;
    uint64_t file_lens[32];
    uint32_t num_files = 0u;
    memcpy(&out_sid, vin->data + 344u, sizeof(out_sid));
    memcpy(file_sids, vin->data + 348u, sizeof(file_sids));
    memcpy(&out_len, vin->data + 480u, sizeof(out_len));
    memcpy(file_lens, vin->data + 488u, sizeof(file_lens));
    memcpy(&num_files, vin->data + 2024u, sizeof(num_files));
    if (num_files > 32u) num_files = 32u;

    int mil_idx = -1;
    for (uint32_t i = 0u; i < num_files; ++i) {
        char fname[41];
        memcpy(fname, vin->data + 744u + (size_t)i * 40u, 40u);
        fname[40] = '\0';
        size_t fl = strlen(fname);
        if (strcmp(fname, "model.mil") == 0 || (fl >= 4u && strcmp(fname + fl - 4u, ".mil") == 0)) {
            mil_idx = (int)i;
            break;
        }
    }
    if (d->verbose) {
        fprintf(stderr, "[erhai-npud] virt-validate: num_files=%u mil_idx=%d out_sid=%u out_len=%llu file_sid=%u file_len=%llu\n",
                num_files, mil_idx, out_sid, (unsigned long long)out_len,
                (mil_idx >= 0) ? file_sids[mil_idx] : 0u,
                (mil_idx >= 0) ? (unsigned long long)file_lens[mil_idx] : 0ull);
    }
    if (mil_idx < 0 || file_sids[mil_idx] == 0u || file_lens[mil_idx] == 0ull || out_sid == 0u) {
        comp->status = ENOTSUP;
        return;
    }

    size_t mil_len = 0u;
    uint8_t *mil_buf = npud_read_iosurface_copy(d, job->client_id, file_sids[mil_idx], (size_t)file_lens[mil_idx], &mil_len);
    if (!mil_buf) {
        if (d->verbose) {
            fprintf(stderr, "[erhai-npud] virt-validate: read IOSurface(mil sid=%u) FAILED\n", file_sids[mil_idx]);
        }
        comp->status = ENOENT;
        return;
    }

    erhai_ml_mlp_plan_t plan;
    erhai_mil_mlprogram_info_t info;
    erhai_mil_vision_info_t vinfo;
    memset(&vinfo, 0, sizeof(vinfo));
    int is_vision = 0;
    int prc = erhai_mil_parse_mlprogram_mlp((const char *)mil_buf, mil_len,
                                            NULL, 0u, &plan, NULL, NULL, &info);
    if (prc != 0) {
        prc = erhai_mil_parse_mlprogram_vision((const char *)mil_buf, mil_len,
                                               NULL, 0u, NULL, NULL, NULL, &vinfo);
        if (prc == 0) is_vision = 1;
    }
    if (prc != 0) {
        free(mil_buf);
        if (d->verbose) {
            fprintf(stderr, "[erhai-npud] virt-validate: unsupported MLProgram (rc=%d), fail-closed\n", prc);
        }
        comp->status = ENOTSUP;
        return;
    }
    free(mil_buf);

    /* Build ANEValidateNetworkCreate bplist00 response (resultsVersion=0 matching _ANEVirtualClient) */
    CFMutableDictionaryRef root = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    npud_cf_dict_set_s32(root, CFSTR("resultsVersion"), 0);
    npud_cf_dict_set_s32(root, CFSTR("supportOptimizedIOBuffer"), 1);

    /* Populate op keys "0".."(num_entries-1)" covering graph I/O, consts, and all MIL ops */
    uint32_t num_entries = is_vision
        ? (vinfo.num_total_ops + vinfo.num_consts + 64u)
        : (info.num_total_ops + 24u);
    if (num_entries < 32u) num_entries = 32u;
    if (!is_vision && num_entries > 64u) num_entries = 64u;
    if (is_vision && num_entries > 768u) num_entries = 768u;
    for (uint32_t oi = 0u; oi < num_entries; ++oi) {
        char kbuf[16];
        snprintf(kbuf, sizeof(kbuf), "%u", oi);
        CFStringRef kstr = CFStringCreateWithCString(kCFAllocatorDefault, kbuf, kCFStringEncodingUTF8);
        CFMutableDictionaryRef entry = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                                 &kCFTypeDictionaryKeyCallBacks,
                                                                 &kCFTypeDictionaryValueCallBacks);
        npud_cf_dict_set_s32(entry, CFSTR("support"), 1);
        CFDictionarySetValue(entry, CFSTR("errorMsg"), CFSTR(""));
        CFDictionarySetValue(root, kstr, entry);
        CFRelease(entry);
        CFRelease(kstr);
    }

    CFDataRef bplist = CFPropertyListCreateData(kCFAllocatorDefault, root,
                                                kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    CFRelease(root);
    if (!bplist) {
        comp->status = ENOMEM;
        return;
    }

    size_t blen = (size_t)CFDataGetLength(bplist);
    int rc = npud_write_iosurface(d, job->client_id, out_sid, CFDataGetBytePtr(bplist), blen, (size_t)out_len);
    if (rc == 0) {
        comp->result.virt_validate.written_len = (uint64_t)blen;
        if (d->verbose) {
            if (is_vision) {
                fprintf(stderr, "[erhai-npud] virt-validate: ACCEPTED MLProgram Vision (%u ops, %u pw, %u dw, %u conv, %u bn_folded, bplist=%zu B)\n",
                        vinfo.num_total_ops, vinfo.num_pw_ops, vinfo.num_dw_ops, vinfo.num_conv_ops, vinfo.num_bn_folded, blen);
            } else {
                fprintf(stderr, "[erhai-npud] virt-validate: ACCEPTED MLProgram MLP (%u linear + %u relu, [%u,%u]->[%u,%u], bplist=%zu B)\n",
                        info.num_linear_ops, info.num_relu_ops,
                        info.batch_m, info.in_k, info.batch_m, info.out_n, blen);
            }
        }
    } else if (d->verbose) {
        fprintf(stderr, "[erhai-npud] virt-validate: write IOSurface(out_sid=%u, %zu B) FAILED rc=%d\n", out_sid, blen, rc);
    }
    CFRelease(bplist);
    comp->status = rc;
}

static void npud_ane_handle_virt_model_cmd(npud_daemon_t *d, const ErhaiAneBrokerJobOut *job,
                                           ErhaiAneBrokerCompleteIn *comp) {
    const ErhaiAneVirtDictIn *din = &job->payload.virt_dict;
    if (din->data_len == 0u || din->data_len > ERHAI_ANE_MAX_VIRT_DICT) {
        comp->status = EINVAL;
        return;
    }
    char *xml_buf = (char *)malloc((size_t)din->data_len + 1u);
    if (!xml_buf) { comp->status = ENOMEM; return; }
    memcpy(xml_buf, din->data, din->data_len);
    xml_buf[din->data_len] = '\0';
    if (d->verbose) {
        fprintf(stderr, "[erhai-npud] virt-SEL16 req (%u B): %.*s\n",
                din->data_len, (int)(din->data_len > 4096u ? 4096u : din->data_len), xml_buf);
    }

    CFStringRef err_str = NULL;
    CFTypeRef req_obj = IOCFUnserialize(xml_buf, kCFAllocatorDefault, 0, &err_str);
    free(xml_buf);
    if (err_str) CFRelease(err_str);
    if (!req_obj || CFGetTypeID(req_obj) != CFDictionaryGetTypeID()) {
        if (req_obj) CFRelease(req_obj);
        comp->status = EINVAL;
        return;
    }
    CFDictionaryRef req = (CFDictionaryRef)req_obj;
    CFMutableDictionaryRef resp = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, req);
    if (!resp) {
        CFRelease(req);
        comp->status = ENOMEM;
        return;
    }

    uint64_t cmd = 0ull;
    (void)npud_cf_dict_get_u64(req, CFSTR("command"), &cmd);

    if (cmd == 1ull) {
        /* COMPILE (compileModelLegacy): parse MLProgram MLP, cache under modelCacheURLIdentifier */
        uint64_t num_files = 0ull;
        (void)npud_cf_dict_get_u64(req, CFSTR("numModelFiles"), &num_files);
        if (num_files > 32ull) num_files = 32ull;

        uint8_t *mil_buf = NULL;
        size_t mil_len = 0u;
        uint8_t *wt_buf = NULL;
        size_t wt_len = 0u;

        for (uint32_t fi = 0u; fi < (uint32_t)num_files; ++fi) {
            char kn[32], ks[32], kl[32], fn[256];
            snprintf(kn, sizeof(kn), "fileName%u", fi);
            snprintf(ks, sizeof(ks), "fileIOSID%u", fi);
            snprintf(kl, sizeof(kl), "fileLength%u", fi);
            CFStringRef kfn = CFStringCreateWithCString(kCFAllocatorDefault, kn, kCFStringEncodingUTF8);
            CFStringRef kfs = CFStringCreateWithCString(kCFAllocatorDefault, ks, kCFStringEncodingUTF8);
            CFStringRef kfl = CFStringCreateWithCString(kCFAllocatorDefault, kl, kCFStringEncodingUTF8);
            uint64_t sid = 0ull, flen = 0ull;
            int has_name = npud_cf_dict_get_cstr(req, kfn, fn, sizeof(fn));
            (void)npud_cf_dict_get_u64(req, kfs, &sid);
            (void)npud_cf_dict_get_u64(req, kfl, &flen);
            CFRelease(kfn); CFRelease(kfs); CFRelease(kfl);
            if (!has_name || sid == 0ull || flen == 0ull) continue;
            size_t fnlen = strlen(fn);
            if (!mil_buf && (strcmp(fn, "model.mil") == 0 || (fnlen >= 4u && strcmp(fn + fnlen - 4u, ".mil") == 0))) {
                mil_buf = npud_read_iosurface_copy(d, job->client_id, (uint32_t)sid, (size_t)flen, &mil_len);
            } else if (!wt_buf && strstr(fn, "weight") != NULL && strstr(fn, ".bin") != NULL) {
                wt_buf = npud_read_iosurface_copy(d, job->client_id, (uint32_t)sid, (size_t)flen, &wt_len);
            }
        }
        if (mil_buf && !wt_buf) {
            char mpath[512];
            if (npud_cf_dict_get_cstr(req, CFSTR("modelFilePath"), mpath, sizeof(mpath))) {
                char *slash = strrchr(mpath, '/');
                if (slash) {
                    *slash = '\0';
                    char wpath[600];
                    snprintf(wpath, sizeof(wpath), "%s/weights/weight.bin", mpath);
                    wt_buf = npud_read_file_copy(wpath, &wt_len);
                    if (!wt_buf) {
                        snprintf(wpath, sizeof(wpath), "%s/weights/weights.bin", mpath);
                        wt_buf = npud_read_file_copy(wpath, &wt_len);
                    }
                }
            }
        }

        erhai_ml_mlp_plan_t plan;
        erhai_mil_mlprogram_info_t info;
        erhai_ml_vis_plan_t vplan;
        erhai_mil_vision_info_t vinfo;
        uint8_t *packed_wts = NULL;
        uint32_t packed_wts_len = 0u;
        int is_vision = 0;
        memset(&plan, 0, sizeof(plan));
        memset(&info, 0, sizeof(info));
        memset(&vplan, 0, sizeof(vplan));
        memset(&vinfo, 0, sizeof(vinfo));
        int comp_rc = ENOTSUP;
        if (mil_buf && wt_buf) {
            int prc = erhai_mil_parse_mlprogram_mlp((const char *)mil_buf, mil_len,
                                                    wt_buf, wt_len,
                                                    &plan, &packed_wts, &packed_wts_len, &info);
            if (prc == 0 && packed_wts && packed_wts_len > 0u) {
                comp_rc = 0;
            } else {
                free(packed_wts);
                packed_wts = NULL;
                packed_wts_len = 0u;
                prc = erhai_mil_parse_mlprogram_vision((const char *)mil_buf, mil_len,
                                                       wt_buf, wt_len,
                                                       &vplan, &packed_wts, &packed_wts_len, &vinfo);
                if (prc == 0 && packed_wts && packed_wts_len > 0u) {
                    comp_rc = 0;
                    is_vision = 1;
                }
            }
        }
        free(mil_buf);
        free(wt_buf);

        if (comp_rc == 0) {
            char cid[64];
            pthread_mutex_lock(&d->dsp_lock);
            d->next_ane_cache_id++;
            if (!is_vision) {
                uint32_t idx = (uint32_t)(d->next_ane_cache_id % 16ull);
                snprintf(cid, sizeof(cid), "erhai_mlp_%08llx", (unsigned long long)d->next_ane_cache_id);
                npud_compiled_mlp_t *cs = &d->ane_compiled_mlps[idx];
                free(cs->packed_wts);
                memset(cs, 0, sizeof(*cs));
                cs->used = 1;
                snprintf(cs->cache_id, sizeof(cs->cache_id), "%s", cid);
                cs->plan = plan;
                cs->info = info;
                cs->packed_wts = packed_wts;
                cs->packed_wts_len = packed_wts_len;
            } else {
                uint32_t idx = (uint32_t)(d->next_ane_cache_id % 8ull);
                snprintf(cid, sizeof(cid), "erhai_vis_%08llx", (unsigned long long)d->next_ane_cache_id);
                npud_compiled_vision_t *cs = &d->ane_compiled_visions[idx];
                free(cs->packed_wts);
                memset(cs, 0, sizeof(*cs));
                cs->used = 1;
                snprintf(cs->cache_id, sizeof(cs->cache_id), "%s", cid);
                cs->plan = vplan;
                cs->info = vinfo;
                cs->packed_wts = packed_wts;
                cs->packed_wts_len = packed_wts_len;
            }
            pthread_mutex_unlock(&d->dsp_lock);

            CFStringRef cid_str = CFStringCreateWithCString(kCFAllocatorDefault, cid, kCFStringEncodingUTF8);
            if (cid_str) {
                CFDictionarySetValue(resp, CFSTR("modelCacheURLIdentifier"), cid_str);
                CFRelease(cid_str);
            }
            CFDictionarySetValue(resp, CFSTR("success"), kCFBooleanTrue);
            npud_cf_dict_set_s32(resp, CFSTR("state"), 2);
            npud_cf_dict_set_s32(resp, CFSTR("errorCode"), 0);
            npud_cf_dict_set_s32(resp, CFSTR("errorLength"), 0);
            if (!is_vision) {
                printf("[erhai-npud] virt-COMPILE: cache_id=%s MLProgram MLP %u layers [%u,%u]->[%u,%u] packed_wts=%u B\n",
                       cid, plan.num_layers, info.batch_m, info.in_k, info.batch_m, info.out_n, packed_wts_len);
            } else {
                printf("[erhai-npud] virt-COMPILE: cache_id=%s MLProgram Vision %u ops [%u,%u,%u]->[%u,%u,%u] slots=%u packed_wts=%u B\n",
                       cid, vplan.num_ops, vplan.in_C, vplan.in_H, vplan.in_W,
                       vplan.out_C, vplan.out_H, vplan.out_W, vplan.num_slots, packed_wts_len);
            }
            fflush(stdout);
        } else {
            free(packed_wts);
            CFDictionarySetValue(resp, CFSTR("success"), kCFBooleanFalse);
            npud_cf_dict_set_s32(resp, CFSTR("state"), 0);
            npud_cf_dict_set_s32(resp, CFSTR("errorCode"), comp_rc);
            if (d->verbose) {
                fprintf(stderr, "[erhai-npud] virt-COMPILE: fail-closed rc=%d\n", comp_rc);
            }
        }
    } else if (cmd == 2ull) {
        /* LOAD: parse MLProgram model.mil + weights/weight.bin or look up compiled cache_id */
        uint64_t num_files = 0ull;
        (void)npud_cf_dict_get_u64(req, CFSTR("numModelFiles"), &num_files);
        if (num_files > 32ull) num_files = 32ull;

        uint8_t *mil_buf = NULL;
        size_t mil_len = 0u;
        uint8_t *wt_buf = NULL;
        size_t wt_len = 0u;

        for (uint32_t fi = 0u; fi < (uint32_t)num_files; ++fi) {
            char kn[32], ks[32], kl[32], fn[256];
            snprintf(kn, sizeof(kn), "fileName%u", fi);
            snprintf(ks, sizeof(ks), "fileIOSID%u", fi);
            snprintf(kl, sizeof(kl), "fileLength%u", fi);
            CFStringRef kfn = CFStringCreateWithCString(kCFAllocatorDefault, kn, kCFStringEncodingUTF8);
            CFStringRef kfs = CFStringCreateWithCString(kCFAllocatorDefault, ks, kCFStringEncodingUTF8);
            CFStringRef kfl = CFStringCreateWithCString(kCFAllocatorDefault, kl, kCFStringEncodingUTF8);
            uint64_t sid = 0ull, flen = 0ull;
            int has_name = npud_cf_dict_get_cstr(req, kfn, fn, sizeof(fn));
            (void)npud_cf_dict_get_u64(req, kfs, &sid);
            (void)npud_cf_dict_get_u64(req, kfl, &flen);
            CFRelease(kfn); CFRelease(kfs); CFRelease(kfl);
            if (!has_name || sid == 0ull || flen == 0ull) continue;
            size_t fnlen = strlen(fn);
            if (!mil_buf && (strcmp(fn, "model.mil") == 0 || (fnlen >= 4u && strcmp(fn + fnlen - 4u, ".mil") == 0))) {
                mil_buf = npud_read_iosurface_copy(d, job->client_id, (uint32_t)sid, (size_t)flen, &mil_len);
            } else if (!wt_buf && strstr(fn, "weight") != NULL && strstr(fn, ".bin") != NULL) {
                wt_buf = npud_read_iosurface_copy(d, job->client_id, (uint32_t)sid, (size_t)flen, &wt_len);
            }
        }

        if (mil_buf && !wt_buf) {
            /* Fallback: read <dirname(modelFilePath)>/weights/weight.bin from filesystem */
            char mpath[512];
            if (npud_cf_dict_get_cstr(req, CFSTR("modelFilePath"), mpath, sizeof(mpath))) {
                char *slash = strrchr(mpath, '/');
                if (slash) {
                    *slash = '\0';
                    char wpath[600];
                    snprintf(wpath, sizeof(wpath), "%s/weights/weight.bin", mpath);
                    wt_buf = npud_read_file_copy(wpath, &wt_len);
                    if (!wt_buf) {
                        snprintf(wpath, sizeof(wpath), "%s/weights/weights.bin", mpath);
                        wt_buf = npud_read_file_copy(wpath, &wt_len);
                    }
                }
            }
        }

        int load_rc = ENOTSUP;
        int is_vision = 0;
        erhai_ml_mlp_plan_t plan;
        erhai_mil_mlprogram_info_t info;
        erhai_ml_vis_plan_t vplan;
        erhai_mil_vision_info_t vinfo;
        uint8_t *packed_wts = NULL;
        uint32_t packed_wts_len = 0u;
        memset(&plan, 0, sizeof(plan));
        memset(&info, 0, sizeof(info));
        memset(&vplan, 0, sizeof(vplan));
        memset(&vinfo, 0, sizeof(vinfo));

        if (mil_buf && wt_buf) {
            int prc = erhai_mil_parse_mlprogram_mlp((const char *)mil_buf, mil_len,
                                                    wt_buf, wt_len,
                                                    &plan, &packed_wts, &packed_wts_len, &info);
            if (prc == 0 && packed_wts && packed_wts_len > 0u) {
                load_rc = 0;
            } else {
                free(packed_wts);
                packed_wts = NULL;
                packed_wts_len = 0u;
                prc = erhai_mil_parse_mlprogram_vision((const char *)mil_buf, mil_len,
                                                       wt_buf, wt_len,
                                                       &vplan, &packed_wts, &packed_wts_len, &vinfo);
                if (prc == 0 && packed_wts && packed_wts_len > 0u) {
                    load_rc = 0;
                    is_vision = 1;
                }
            }
        } else {
            /* Check compiled cache by modelCacheURLIdentifier (E5RT loadModelLegacy path) */
            char cid[64];
            memset(cid, 0, sizeof(cid));
            if (npud_cf_dict_get_cstr(req, CFSTR("modelCacheURLIdentifier"), cid, sizeof(cid)) ||
                npud_cf_dict_get_cstr(req, CFSTR("cacheURLIdentifier"), cid, sizeof(cid))) {
                pthread_mutex_lock(&d->dsp_lock);
                for (uint32_t ci = 0u; ci < 16u; ++ci) {
                    npud_compiled_mlp_t *cs = &d->ane_compiled_mlps[ci];
                    if (cs->used && strcmp(cs->cache_id, cid) == 0 && cs->packed_wts && cs->packed_wts_len > 0u) {
                        packed_wts = (uint8_t *)malloc(cs->packed_wts_len);
                        if (packed_wts) {
                            memcpy(packed_wts, cs->packed_wts, cs->packed_wts_len);
                            packed_wts_len = cs->packed_wts_len;
                            plan = cs->plan;
                            info = cs->info;
                            load_rc = 0;
                        } else {
                            load_rc = ENOMEM;
                        }
                        break;
                    }
                }
                if (load_rc == ENOTSUP) {
                    for (uint32_t ci = 0u; ci < 8u; ++ci) {
                        npud_compiled_vision_t *cs = &d->ane_compiled_visions[ci];
                        if (cs->used && strcmp(cs->cache_id, cid) == 0 && cs->packed_wts && cs->packed_wts_len > 0u) {
                            packed_wts = (uint8_t *)malloc(cs->packed_wts_len);
                            if (packed_wts) {
                                memcpy(packed_wts, cs->packed_wts, cs->packed_wts_len);
                                packed_wts_len = cs->packed_wts_len;
                                vplan = cs->plan;
                                vinfo = cs->info;
                                is_vision = 1;
                                load_rc = 0;
                            } else {
                                load_rc = ENOMEM;
                            }
                            break;
                        }
                    }
                }
                pthread_mutex_unlock(&d->dsp_lock);
                if (load_rc == ENOTSUP) load_rc = ENOENT;
            }
        }
        free(mil_buf);
        free(wt_buf);

        uint64_t handle = 0ull;
        if (load_rc == 0 && !is_vision) {
            pthread_mutex_lock(&d->dsp_lock);
            if (!d->ml_loaded) {
                load_rc = ENODEV;
            } else {
                npud_mlp_slot_t *slot = NULL;
                for (uint32_t i = 0u; i < 16u; ++i) {
                    if (!d->ane_mlps[i].used) { slot = &d->ane_mlps[i]; break; }
                }
                if (!slot) {
                    load_rc = ENOSPC;
                } else {
                    memset(slot, 0, sizeof(*slot));
                    slot->used = 1;
                    slot->plan = plan;
                    slot->in_bytes  = plan.M * plan.layers[0].K * 2u;
                    slot->out_bytes = plan.M * plan.layers[plan.num_layers - 1u].N * 2u;
                    uint32_t max_dim = plan.layers[0].K;
                    for (uint32_t li = 0u; li < plan.num_layers; ++li) {
                        if (plan.layers[li].K > max_dim) max_dim = plan.layers[li].K;
                        if (plan.layers[li].N > max_dim) max_dim = plan.layers[li].N;
                    }
                    uint32_t scratch_bytes = plan.M * max_dim * 4u;
                    if (scratch_bytes < 4096u) scratch_bytes = 4096u;
                    if ((load_rc = npud_dma_alloc_locked(d, &slot->plan_dma, sizeof(plan), SM8750_FASTRPC_MAP_READ)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &slot->weights_dma, packed_wts_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &slot->in_dma, slot->in_bytes, SM8750_FASTRPC_MAP_READ)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &slot->scratch_dma, scratch_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &slot->out_dma, slot->out_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &slot->stats_dma, sizeof(erhai_ml_stats_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
                        slot->cache_tag = ++d->next_mlp_cache_tag;
                        if (slot->cache_tag == 0u) slot->cache_tag = ++d->next_mlp_cache_tag;
                        plan.reserved = slot->cache_tag;
                        slot->plan.reserved = slot->cache_tag;
                        slot->cached_vtcm_epoch = 0u;
                        memcpy(slot->plan_dma.buf, &plan, sizeof(plan));
                        memcpy(slot->weights_dma.buf, packed_wts, packed_wts_len);
                        if (d->next_ane_program_handle < 0x1000ull) d->next_ane_program_handle = 0x1000ull;
                        slot->program_handle = ++d->next_ane_program_handle;
                        slot->mapped_bytes = sizeof(plan) + packed_wts_len + slot->in_bytes + scratch_bytes + slot->out_bytes + sizeof(erhai_ml_stats_t);
                        handle = slot->program_handle;
                    } else {
                        npud_mlp_slot_free_locked(d, slot);
                    }
                }
            }
            pthread_mutex_unlock(&d->dsp_lock);
        } else if (load_rc == 0 && is_vision) {
            pthread_mutex_lock(&d->dsp_lock);
            if (!d->ml_loaded) {
                load_rc = ENODEV;
            } else {
                npud_vision_slot_t *vslot = NULL;
                for (uint32_t i = 0u; i < 8u; ++i) {
                    if (!d->ane_visions[i].used) { vslot = &d->ane_visions[i]; break; }
                }
                if (!vslot) {
                    load_rc = ENOSPC;
                } else {
                    memset(vslot, 0, sizeof(*vslot));
                    vslot->used = 1;
                    uint32_t in_rs = 0u, in_ps = 0u, in_tot = 0u;
                    uint32_t out_rs = 0u, out_ps = 0u, out_tot = 0u;
                    npud_vision_io_layout(vinfo.in_ndims, vinfo.in_shape,
                                          NULL, NULL, NULL, &in_rs, &in_ps, &in_tot);
                    npud_vision_io_layout(vinfo.out_ndims, vinfo.out_shape,
                                          NULL, NULL, NULL, &out_rs, &out_ps, &out_tot);
                    if (vplan.in_H == 1u && vplan.in_W == 1u) {
                        vplan.in_row_stride_elems = 1u;
                        vplan.in_plane_stride_elems = 1u;
                    } else {
                        vplan.in_row_stride_elems = in_rs / 2u;
                        vplan.in_plane_stride_elems = in_ps / 2u;
                    }
                    if (vplan.out_H == 1u && vplan.out_W == 1u) {
                        vplan.out_row_stride_elems = 1u;
                        vplan.out_plane_stride_elems = 1u;
                    } else {
                        vplan.out_row_stride_elems = out_rs / 2u;
                        vplan.out_plane_stride_elems = out_ps / 2u;
                    }
                    vslot->plan = vplan;
                    vslot->in_bytes = in_tot;
                    vslot->out_bytes = out_tot;
                    uint32_t scratch_bytes = (vinfo.total_slot_bytes <= 6750000ull)
                        ? 4096u
                        : (uint32_t)(vinfo.total_slot_bytes + 65536u);
                    if ((load_rc = npud_dma_alloc_locked(d, &vslot->plan_dma, sizeof(vplan), SM8750_FASTRPC_MAP_READ)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &vslot->weights_dma, packed_wts_len, SM8750_FASTRPC_MAP_READ)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &vslot->in_dma, vslot->in_bytes, SM8750_FASTRPC_MAP_READ)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &vslot->scratch_dma, scratch_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &vslot->out_dma, vslot->out_bytes, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0 &&
                        (load_rc = npud_dma_alloc_locked(d, &vslot->stats_dma, 256u, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE)) == 0) {
                        memcpy(vslot->plan_dma.buf, &vplan, sizeof(vplan));
                        memcpy(vslot->weights_dma.buf, packed_wts, packed_wts_len);
                        if (d->next_ane_program_handle < 0x1000ull) d->next_ane_program_handle = 0x1000ull;
                        vslot->program_handle = ++d->next_ane_program_handle;
                        vslot->mapped_bytes = sizeof(vplan) + packed_wts_len + vslot->in_bytes + scratch_bytes + vslot->out_bytes + sizeof(erhai_ml_stats_t);
                        handle = vslot->program_handle;
                    } else {
                        npud_vision_slot_free_locked(d, vslot);
                    }
                }
            }
            pthread_mutex_unlock(&d->dsp_lock);
        }
        free(packed_wts);

        if (load_rc == 0 && handle != 0ull) {
            /* Populate ioSIDModelAttributes IOSurface if provided by _ANEVirtualClient */
            uint64_t attr_sid = 0ull;
            if (npud_cf_dict_get_u64(req, CFSTR("ioSIDModelAttributes"), &attr_sid) && attr_sid != 0ull) {
                CFDataRef attrs = is_vision
                    ? npud_build_vision_model_attrs_bplist(&vinfo)
                    : npud_build_mlp_model_attrs_bplist(&info);
                if (attrs) {
                    size_t alen = (size_t)CFDataGetLength(attrs);
                    int wrc = npud_write_iosurface(d, job->client_id, (uint32_t)attr_sid,
                                                   CFDataGetBytePtr(attrs), alen, 0u);
                    if (wrc == 0) {
                        npud_cf_dict_set_s64(resp, CFSTR("modelAttributeLength"), (int64_t)alen);
                    }
                    if (d->verbose) {
                        fprintf(stderr, "[erhai-npud] virt-LOAD: write attr_sid=%llu (%zu B) rc=%d\n",
                                (unsigned long long)attr_sid, alen, wrc);
                    }
                    CFRelease(attrs);
                }
            }
            npud_cf_dict_set_s64(resp, CFSTR("programHandle"), (int64_t)handle);
            npud_cf_dict_set_s64(resp, CFSTR("intermediateBufferHandle"), 2);
            npud_cf_dict_set_s32(resp, CFSTR("queueDepth"), 16);
            CFDictionarySetValue(resp, CFSTR("success"), kCFBooleanTrue);
            npud_cf_dict_set_s32(resp, CFSTR("state"), 3);
            npud_cf_dict_set_s32(resp, CFSTR("errorCode"), 0);
            npud_cf_dict_set_s32(resp, CFSTR("errorLength"), 0);
            if (!is_vision) {
                printf("[erhai-npud] virt-LOAD: handle=0x%llx MLProgram MLP %u layers [%u,%u]->[%u,%u] packed_wts=%u B\n",
                       (unsigned long long)handle, plan.num_layers,
                       info.batch_m, info.in_k, info.batch_m, info.out_n, packed_wts_len);
            } else {
                printf("[erhai-npud] virt-LOAD: handle=0x%llx MLProgram Vision %u ops [%u,%u,%u]->[%u,%u,%u] slots=%u packed_wts=%u B\n",
                       (unsigned long long)handle, vplan.num_ops,
                       vplan.in_C, vplan.in_H, vplan.in_W,
                       vplan.out_C, vplan.out_H, vplan.out_W,
                       vplan.num_slots, packed_wts_len);
            }
            fflush(stdout);
        } else {
            CFDictionarySetValue(resp, CFSTR("success"), kCFBooleanFalse);
            npud_cf_dict_set_s32(resp, CFSTR("state"), 0);
            npud_cf_dict_set_s32(resp, CFSTR("errorCode"), load_rc);
            if (d->verbose) {
                fprintf(stderr, "[erhai-npud] virt-LOAD: fail-closed rc=%d\n", load_rc);
            }
        }
    } else if (cmd == 3ull) {
        /* UNLOAD */
        uint64_t handle = 0ull;
        (void)npud_cf_dict_get_u64(req, CFSTR("programHandle"), &handle);
        pthread_mutex_lock(&d->dsp_lock);
        npud_mlp_slot_t *slot = npud_ane_find_mlp_locked(d, handle);
        if (slot) npud_mlp_slot_free_locked(d, slot);
        npud_vision_slot_t *vslot = npud_ane_find_vision_locked(d, handle);
        if (vslot) npud_vision_slot_free_locked(d, vslot);
        pthread_mutex_unlock(&d->dsp_lock);
        CFDictionarySetValue(resp, CFSTR("success"), kCFBooleanTrue);
        npud_cf_dict_set_s32(resp, CFSTR("state"), 0);
        npud_cf_dict_set_s32(resp, CFSTR("errorCode"), 0);
        npud_cf_dict_set_s32(resp, CFSTR("errorLength"), 0);
    } else {
        CFDictionarySetValue(resp, CFSTR("success"), kCFBooleanTrue);
        npud_cf_dict_set_s32(resp, CFSTR("errorCode"), 0);
    }

    CFDataRef ser = IOCFSerialize(resp, 1);
    CFRelease(resp);
    CFRelease(req);
    if (!ser) {
        comp->status = ENOMEM;
        return;
    }
    size_t slen = (size_t)CFDataGetLength(ser);
    if (slen > ERHAI_ANE_MAX_VIRT_DICT) {
        CFRelease(ser);
        comp->status = ENOSPC;
        return;
    }
    memcpy(comp->result.virt_dict.data, CFDataGetBytePtr(ser), slen);
    comp->result.virt_dict.data_len = (uint32_t)slen;
    CFRelease(ser);
    comp->status = 0;
}

typedef struct {
    uint64_t count;
    uint64_t sum_gap_us;
    uint64_t sum_lock_us;
    uint64_t sum_read_us;
    uint64_t sum_rpc_us;
    uint64_t sum_dsp_us;
    uint64_t sum_write_us;
    uint64_t sum_comp_us;
    uint64_t sum_cycles;
    uint32_t last_hmx;
    uint32_t last_tiles;
} npud_virt_eval_prof_t;

static void npud_ane_handle_virt_eval(npud_daemon_t *d, const ErhaiAneBrokerJobOut *job,
                                      ErhaiAneBrokerCompleteIn *comp,
                                      npud_virt_eval_prof_t *prof) {
    const ErhaiAneVirtEvalIn *ein = &job->payload.virt_eval;
    if (ein->program_handle == 0ull || ein->in_surface_id == 0u || ein->out_surface_id == 0u) {
        comp->status = EINVAL;
        return;
    }
    int rc = 0;
    uint64_t t0 = npud_now_us();
    pthread_mutex_lock(&d->dsp_lock);
    npud_mlp_slot_t *slot = npud_ane_find_mlp_locked(d, ein->program_handle);
    npud_vision_slot_t *vslot = slot ? NULL : npud_ane_find_vision_locked(d, ein->program_handle);
    if (!slot && !vslot) {
        rc = ENOENT;
    } else if (slot) {
        d->active_dsp_ops++;
        npud_ensure_awake_locked(d);
        uint64_t t_lock = prof ? npud_now_us() : 0ull;

        rc = npud_read_iosurface_into(d, job->client_id, ein->in_surface_id,
                                      slot->in_dma.buf, slot->in_bytes,
                                      &slot->surface_local_miss);
        uint64_t t_read = prof ? npud_now_us() : 0ull;

        if (rc == 0) {
            int tried_cached = 0;
            if (slot->cached_vtcm_epoch != 0u && slot->cached_vtcm_epoch == d->ml_vtcm_epoch) {
                npud_dma_t cins[2]  = { slot->plan_dma, slot->in_dma };
                npud_dma_t couts[2] = { slot->out_dma, slot->stats_dma };
                rc = npud_invoke_ml_locked(d, ERHAI_ML_METHOD_MLP_F16_CACHED_EXEC, cins, 2u, couts, 2u);
                tried_cached = 1;
            }
            if (!tried_cached || rc == ERHAI_ML_ERR_CACHE_MISS) {
                npud_dma_t ins[3]  = { slot->plan_dma, slot->in_dma, slot->weights_dma };
                npud_dma_t outs[3] = { slot->scratch_dma, slot->out_dma, slot->stats_dma };
                rc = npud_invoke_ml_locked(d, ERHAI_ML_METHOD_MLP_F16_EXEC, ins, 3u, outs, 3u);
                if (rc == 0) {
                    slot->cached_vtcm_epoch = d->ml_vtcm_epoch;
                }
            }
        }
        uint64_t t_rpc = prof ? npud_now_us() : 0ull;

        if (rc == 0) {
            rc = npud_write_iosurface_fast(d, job->client_id, ein->out_surface_id,
                                           slot->out_dma.buf, slot->out_bytes,
                                           &slot->surface_local_miss);
            if (rc == 0) {
                uint64_t t_write = npud_now_us();
                comp->result.virt_eval.hw_exec_ns = (t_write - t0) * 1000ull;
                if (prof) {
                    const erhai_ml_stats_t *st = (const erhai_ml_stats_t *)slot->stats_dma.buf;
                    prof->sum_lock_us  += (t_lock - t0);
                    prof->sum_read_us  += (t_read - t_lock);
                    prof->sum_rpc_us   += (t_rpc - t_read);
                    prof->sum_write_us += (t_write - t_rpc);
                    prof->sum_dsp_us   += (st->dsp_hw_ticks * 1000ull) / 19200ull;
                    prof->sum_cycles   += st->dsp_cycles;
                    prof->last_hmx      = st->used_hmx;
                    prof->last_tiles    = st->hmx_tiles;
                }
            }
        }
        d->active_dsp_ops--;
        d->last_active_us = npud_now_us();
    } else {
        /* Vision DAG execution (HMX 32x32 FP16 + 6xHVX 128B in 8 MiB VTCM) */
        d->active_dsp_ops++;
        npud_ensure_awake_locked(d);
        uint64_t t_lock = prof ? npud_now_us() : 0ull;

        rc = npud_read_iosurface_into(d, job->client_id, ein->in_surface_id,
                                      vslot->in_dma.buf, vslot->in_bytes,
                                      &vslot->surface_local_miss);
        uint64_t t_read = prof ? npud_now_us() : 0ull;

        if (rc == 0) {
            if (prof) {
                ((erhai_ml_vis_plan_t *)vslot->plan_dma.buf)->flags |= ERHAI_ML_FLAG_PROFILE;
            }
            npud_dma_t ins[3]  = { vslot->plan_dma, vslot->in_dma, vslot->weights_dma };
            npud_dma_t outs[3] = { vslot->scratch_dma, vslot->out_dma, vslot->stats_dma };
            rc = npud_invoke_ml_locked(d, ERHAI_ML_METHOD_VISION_F16_EXEC, ins, 3u, outs, 3u);
            /* Vision DAG uses VTCM directly; invalidate cached MLP VTCM epoch so next MLP reloads cleanly */
            d->ml_vtcm_epoch++;
        }
        uint64_t t_rpc = prof ? npud_now_us() : 0ull;

        if (rc == 0) {
            rc = npud_write_iosurface_fast(d, job->client_id, ein->out_surface_id,
                                           vslot->out_dma.buf, vslot->out_bytes,
                                           &vslot->surface_local_miss);
            if (rc == 0) {
                uint64_t t_write = npud_now_us();
                comp->result.virt_eval.hw_exec_ns = (t_write - t0) * 1000ull;
                if (prof) {
                    const erhai_ml_stats_t *st = (const erhai_ml_stats_t *)vslot->stats_dma.buf;
                    prof->sum_lock_us  += (t_lock - t0);
                    prof->sum_read_us  += (t_read - t_lock);
                    prof->sum_rpc_us   += (t_rpc - t_read);
                    prof->sum_write_us += (t_write - t_rpc);
                    prof->sum_dsp_us   += (st->dsp_hw_ticks * 1000ull) / 19200ull;
                    prof->sum_cycles   += st->dsp_cycles;
                    prof->last_hmx      = st->used_hmx;
                    prof->last_tiles    = st->hmx_tiles;
                }
            }
        }
        d->active_dsp_ops--;
        d->last_active_us = npud_now_us();
    }
    pthread_mutex_unlock(&d->dsp_lock);
    comp->status = rc;
}

static void *npud_ane_broker_thread(void *arg) {
    npud_daemon_t *d = (npud_daemon_t *)arg;
    (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault,
                                                   IOServiceMatching(ERHAI_ANE_SERVICE_VIRTIO));
    if (!svc) {
        fprintf(stderr, "[erhai-npud] --ane-bridge: %s service not found\n", ERHAI_ANE_SERVICE_VIRTIO);
        return NULL;
    }
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), ErhaiAneClientTypeBroker, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || conn == IO_OBJECT_NULL) {
        fprintf(stderr, "[erhai-npud] --ane-bridge: IOServiceOpen(broker) failed kr=0x%x\n", kr);
        return NULL;
    }
    d->ane_broker_conn = conn;
    printf("[erhai-npud] --ane-bridge: connected to %s as privileged broker\n", ERHAI_ANE_SERVICE_VIRTIO);
    fflush(stdout);

    const char *prof_env = getenv("ERHAI_NPUD_PROFILE");
    int do_prof = (prof_env && prof_env[0] == '1');
    npud_virt_eval_prof_t prof;
    memset(&prof, 0, sizeof(prof));
    uint64_t prev_comp_done_us = 0ull;

    while (!g_stop) {
        ErhaiAneBrokerDequeueIn deq_in;
        deq_in.timeout_ms = 500u;
        deq_in.reserved = 0u;
        ErhaiAneBrokerJobOut job;
        memset(&job, 0, sizeof(job));
        size_t out_sz = sizeof(job);
        kr = IOConnectCallStructMethod(conn, ErhaiAneSelBrokerDequeue,
                                       &deq_in, sizeof(deq_in), &job, &out_sz);
        if (kr == kIOReturnTimeout || kr == kIOReturnAborted) {
            prev_comp_done_us = 0ull;
            continue;
        }
        if (kr != KERN_SUCCESS) {
            fprintf(stderr, "[erhai-npud] --ane-bridge: dequeue failed kr=0x%x\n", kr);
            break;
        }
        uint64_t t_deq_done = do_prof ? npud_now_us() : 0ull;

        ErhaiAneBrokerCompleteIn comp;
        memset(&comp, 0, sizeof(comp));
        comp.job_id = job.job_id;

        if (job.op == ErhaiAneOpCompile) {
            npud_ane_handle_compile(d, &job, &comp);
        } else if (job.op == ErhaiAneOpEvaluate) {
            npud_ane_handle_eval(d, &job, &comp);
        } else if (job.op == ErhaiAneOpUnload) {
            pthread_mutex_lock(&d->dsp_lock);
            npud_graph_slot_t *slot = npud_ane_find_graph(d, job.broker_graph_id);
            if (slot) npud_graph_slot_free_locked(d, slot);
            pthread_mutex_unlock(&d->dsp_lock);
            comp.status = 0;
        } else if (job.op == ErhaiAneOpVirtValidate) {
            npud_ane_handle_virt_validate(d, &job, &comp);
        } else if (job.op == ErhaiAneOpVirtModelCmd) {
            npud_ane_handle_virt_model_cmd(d, &job, &comp);
        } else if (job.op == ErhaiAneOpVirtEval) {
            npud_ane_handle_virt_eval(d, &job, &comp, do_prof ? &prof : NULL);
        } else {
            comp.status = ENOTSUP;
        }

        pthread_mutex_lock(&d->dsp_lock);
        d->total_requests++;
        if (comp.status == 0) d->ane_jobs_completed++;
        else { d->ane_jobs_failed++; d->failed_requests++; }
        pthread_mutex_unlock(&d->dsp_lock);

        uint64_t t_comp0 = do_prof ? npud_now_us() : 0ull;
        size_t zero = 0;
        (void)IOConnectCallStructMethod(conn, ErhaiAneSelBrokerComplete,
                                        &comp, sizeof(comp), NULL, &zero);
        if (do_prof && job.op == ErhaiAneOpVirtEval && comp.status == 0) {
            uint64_t t_comp1 = npud_now_us();
            if (prev_comp_done_us != 0ull && t_deq_done >= prev_comp_done_us) {
                prof.sum_gap_us += (t_deq_done - prev_comp_done_us);
            }
            prof.sum_comp_us += (t_comp1 - t_comp0);
            prof.count++;
            prev_comp_done_us = t_comp1;
            if (prof.count >= 10u) {
                uint64_t n = prof.count;
                fprintf(stderr,
                        "[erhai-npud-prof] n=%llu avg_us: gap=%.1f lock=%.1f read=%.1f rpc=%.1f (dsp=%.1f cyc=%.0f hmx=%u tiles=%u) write=%.1f comp=%.1f total_cycle=%.1f\n",
                        (unsigned long long)n,
                        (double)prof.sum_gap_us / (double)n,
                        (double)prof.sum_lock_us / (double)n,
                        (double)prof.sum_read_us / (double)n,
                        (double)prof.sum_rpc_us / (double)n,
                        (double)prof.sum_dsp_us / (double)n,
                        (double)prof.sum_cycles / (double)n,
                        prof.last_hmx, prof.last_tiles,
                        (double)prof.sum_write_us / (double)n,
                        (double)prof.sum_comp_us / (double)n,
                        (double)(prof.sum_gap_us + prof.sum_lock_us + prof.sum_read_us +
                                 prof.sum_rpc_us + prof.sum_write_us + prof.sum_comp_us) / (double)n);
                fflush(stderr);
                memset(&prof, 0, sizeof(prof));
            }
        }
    }

    d->ane_broker_conn = IO_OBJECT_NULL;
    IOServiceClose(conn);
    pthread_mutex_lock(&d->dsp_lock);
    for (uint32_t i = 0; i < 64u; ++i) {
        if (d->ane_graphs[i].used) npud_graph_slot_free_locked(d, &d->ane_graphs[i]);
    }
    for (uint32_t i = 0; i < 16u; ++i) {
        if (d->ane_mlps[i].used) npud_mlp_slot_free_locked(d, &d->ane_mlps[i]);
        if (d->ane_compiled_mlps[i].used) {
            free(d->ane_compiled_mlps[i].packed_wts);
            memset(&d->ane_compiled_mlps[i], 0, sizeof(d->ane_compiled_mlps[i]));
        }
    }
    for (uint32_t i = 0; i < 8u; ++i) {
        if (d->ane_visions[i].used) npud_vision_slot_free_locked(d, &d->ane_visions[i]);
        if (d->ane_compiled_visions[i].used) {
            free(d->ane_compiled_visions[i].packed_wts);
            memset(&d->ane_compiled_visions[i], 0, sizeof(d->ane_compiled_visions[i]));
        }
    }
    pthread_mutex_unlock(&d->dsp_lock);
    printf("[erhai-npud] --ane-bridge: broker stopped (completed=%llu failed=%llu)\n",
           (unsigned long long)d->ane_jobs_completed, (unsigned long long)d->ane_jobs_failed);
    fflush(stdout);
    return NULL;
}
#endif

static void npud_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [--socket <path>] [--dir <skel_dir>] [--shell <shell_path>]\n"
            "          [--idle-ms <ms>] [--ane-bridge] [--mock] [--verbose]\n",
            prog);
}

int main(int argc, char **argv) {
    npud_daemon_t d;
    memset(&d, 0, sizeof(d));
    snprintf(d.sock_path, sizeof(d.sock_path), "%s", ERHAI_NPUD_DEFAULT_SOCK);
    snprintf(d.skel_dir, sizeof(d.skel_dir), "/var/tmp/npu-n4-2");
    d.idle_ms = 3000u; /* 3 s idle downclock threshold */
    d.ml_vtcm_epoch = 1u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            snprintf(d.sock_path, sizeof(d.sock_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            snprintf(d.skel_dir, sizeof(d.skel_dir), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) {
            snprintf(d.shell_path, sizeof(d.shell_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--idle-ms") == 0 && i + 1 < argc) {
            d.idle_ms = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--ane-bridge") == 0) {
            d.ane_bridge = 1;
        } else if (strcmp(argv[i], "--mock") == 0) {
            d.mock = 1;
        } else if (strcmp(argv[i], "--verbose") == 0 || strcmp(argv[i], "-v") == 0) {
            d.verbose = 1;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            npud_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            npud_usage(argv[0]);
            return 2;
        }
    }

    if (d.shell_path[0] == '\0') {
        snprintf(d.shell_path, sizeof(d.shell_path), "%s/fastrpc_shell_unsigned_3", d.skel_dir);
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = npud_on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    pthread_mutex_init(&d.dsp_lock, NULL);
    pthread_mutex_init(&d.clients_lock, NULL);
    pthread_mutex_init(&d.idle_lock, NULL);
    pthread_cond_init(&d.idle_cond, NULL);
    for (uint32_t i = 0; i < NPUD_MAX_CLIENTS; ++i) d.clients[i].fd = -1;

    int rc = npud_open_userpd(&d);
    if (rc != 0) {
        fprintf(stderr, "[erhai-npud] startup failed rc=%d\n", rc);
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(d.sock_path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "[erhai-npud] socket path too long: %s\n", d.sock_path);
        npud_close_userpd(&d);
        return 1;
    }

    unlink(d.sock_path);
    int listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        npud_close_userpd(&d);
        return 1;
    }
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, d.sock_path, strlen(d.sock_path) + 1u);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(listen_fd);
        npud_close_userpd(&d);
        return 1;
    }
    chmod(d.sock_path, 0666);
    if (listen(listen_fd, 32) != 0) {
        perror("listen");
        close(listen_fd);
        unlink(d.sock_path);
        npud_close_userpd(&d);
        return 1;
    }

    if (pthread_create(&d.idle_thr, NULL, npud_idle_thread, &d) == 0) {
        d.idle_thr_started = 1;
    }
#ifdef __APPLE__
    if (d.ane_bridge) {
        if (pthread_create(&d.ane_thr, NULL, npud_ane_broker_thread, &d) == 0) {
            d.ane_thr_started = 1;
        }
    }
#endif

    printf("[erhai-npud] listening on %s (mock=%d idle_ms=%u ane_bridge=%d)\n",
           d.sock_path, d.mock, d.idle_ms, d.ane_bridge);
    fflush(stdout);

    while (!g_stop) {
        struct pollfd pfd;
        pfd.fd = listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, (int)NPUD_ACCEPT_POLL_MS);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0 || !(pfd.revents & POLLIN)) continue;

        int cfd = accept(listen_fd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            continue;
        }

        pthread_mutex_lock(&d.clients_lock);
        npud_client_t *slot = NULL;
        for (uint32_t i = 0; i < NPUD_MAX_CLIENTS; ++i) {
            if (!d.clients[i].used) {
                slot = &d.clients[i];
                slot->used = 1;
                slot->fd = cfd;
                slot->daemon = &d;
                memset(slot->models, 0, sizeof(slot->models));
                memset(slot->graphs, 0, sizeof(slot->graphs));
                d.active_clients++;
                break;
            }
        }
        pthread_mutex_unlock(&d.clients_lock);

        if (!slot) {
            close(cfd);
            continue;
        }

        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&slot->thr, &attr, npud_client_thread, slot) != 0) {
            pthread_mutex_lock(&d.clients_lock);
            close(cfd);
            slot->fd = -1;
            slot->used = 0;
            if (d.active_clients > 0u) d.active_clients--;
            pthread_mutex_unlock(&d.clients_lock);
        }
        pthread_attr_destroy(&attr);
    }

    close(listen_fd);
    unlink(d.sock_path);

    /* Wake idle thread and wait for it to exit. */
    pthread_mutex_lock(&d.idle_lock);
    d.idle_stop = 1;
    pthread_cond_signal(&d.idle_cond);
    pthread_mutex_unlock(&d.idle_lock);
    if (d.idle_thr_started) {
        pthread_join(d.idle_thr, NULL);
    }
    if (d.ane_thr_started) {
        pthread_join(d.ane_thr, NULL);
    }

    /* Shut down any remaining client sockets and wait for client threads to drain. */
    pthread_mutex_lock(&d.clients_lock);
    for (uint32_t i = 0; i < NPUD_MAX_CLIENTS; ++i) {
        if (d.clients[i].used && d.clients[i].fd >= 0) {
            shutdown(d.clients[i].fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&d.clients_lock);

    /* Bounded 2 s drain wait for detached client threads to clean up and exit. */
    for (int wait_iter = 0; wait_iter < 200; ++wait_iter) {
        pthread_mutex_lock(&d.clients_lock);
        uint32_t rem = d.active_clients;
        pthread_mutex_unlock(&d.clients_lock);
        if (rem == 0u) break;
        struct timespec ts = { 0, 10000000L }; /* 10 ms poll step */
        nanosleep(&ts, NULL);
    }

    npud_close_userpd(&d);
    pthread_cond_destroy(&d.idle_cond);
    pthread_mutex_destroy(&d.idle_lock);
    pthread_mutex_destroy(&d.clients_lock);
    pthread_mutex_destroy(&d.dsp_lock);

    printf("[erhai-npud] graceful shutdown complete (remaining_mappings=%u total_reqs=%llu)\n",
           d.active_mappings, (unsigned long long)d.total_requests);
    fflush(stdout);
    return 0;
}
