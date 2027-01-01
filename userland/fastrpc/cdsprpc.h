/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../../drivers/common/fastrpc/FastRpcAbi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*cdsprpc_call_fn)(void *ctx, uint32_t selector,
                               const void *in_buf, size_t in_len,
                               void *out_buf, size_t *out_len);

typedef struct {
    void *ctx;
    cdsprpc_call_fn call;
    void (*close)(void *ctx);
} cdsprpc_transport_t;

typedef struct {
    cdsprpc_transport_t transport;
    int open;
    uint32_t client_id;
    uint32_t compute_cb;
} cdsprpc_session_t;

int cdsprpc_open_with_transport(cdsprpc_session_t *sess, const cdsprpc_transport_t *transport);
void cdsprpc_close(cdsprpc_session_t *sess);
int cdsprpc_get_dsp_info(cdsprpc_session_t *sess, struct Sm8750FastRpcDspInfo *out);
int cdsprpc_init_attach(cdsprpc_session_t *sess, uint32_t domain, uint32_t compute_cb,
                        struct Sm8750FastRpcInitAttachOut *out);
int cdsprpc_init_create_unsigned(cdsprpc_session_t *sess, uint32_t domain, uint32_t compute_cb,
                                 uint32_t shell_map_id, uint32_t shell_bytes, uint32_t init_mem_bytes,
                                 struct Sm8750FastRpcInitCreateUnsignedOut *out);
int cdsprpc_mem_map(cdsprpc_session_t *sess, uint64_t user_va, uint64_t length, uint32_t flags,
                    struct Sm8750FastRpcMemMapOut *out);
int cdsprpc_mem_unmap(cdsprpc_session_t *sess, uint32_t map_id);
int cdsprpc_invoke(cdsprpc_session_t *sess, const struct Sm8750FastRpcInvokeIn *in,
                   struct Sm8750FastRpcInvokeOut *out);
int cdsprpc_async_submit(cdsprpc_session_t *sess, const struct Sm8750FastRpcAsyncSubmitIn *in,
                         struct Sm8750FastRpcAsyncSubmitOut *out);
int cdsprpc_async_poll(cdsprpc_session_t *sess, uint32_t max_events, uint32_t timeout_ms,
                       struct Sm8750FastRpcAsyncPollOut *out);
int cdsprpc_async_cancel(cdsprpc_session_t *sess, uint64_t ticket, uint64_t job_id,
                         struct Sm8750FastRpcAsyncCancelOut *out);
int cdsprpc_control(cdsprpc_session_t *sess, const struct Sm8750FastRpcControlIn *in,
                    struct Sm8750FastRpcControlOut *out);

#ifdef __APPLE__
int cdsprpc_open_iokit(cdsprpc_session_t *sess);
#endif

/* Userspace dspqueue async completion wrapper with exact-once callback dispatch. */
#define CDSPRPC_DSPQUEUE_MAX_INFLIGHT 64u

typedef void (*cdsprpc_async_cb_t)(void *user, const struct Sm8750FastRpcAsyncEvent *ev);

typedef struct {
    int active;
    uint64_t ticket;
    uint64_t job_id;
    cdsprpc_async_cb_t cb;
    void *user;
} cdsprpc_dspqueue_slot_t;

typedef struct {
    cdsprpc_session_t *sess;
    uint32_t max_inflight;
    uint32_t inflight_count;
    int disconnected;
    uint64_t submitted;
    uint64_t completed;
    cdsprpc_dspqueue_slot_t slots[CDSPRPC_DSPQUEUE_MAX_INFLIGHT];
} cdsprpc_dspqueue_t;

int cdsprpc_dspqueue_init(cdsprpc_dspqueue_t *q, cdsprpc_session_t *sess, uint32_t max_inflight);
int cdsprpc_dspqueue_submit(cdsprpc_dspqueue_t *q, uint64_t job_id,
                            const struct Sm8750FastRpcInvokeIn *inv,
                            cdsprpc_async_cb_t cb, void *user, uint64_t *out_ticket);
int cdsprpc_dspqueue_drain(cdsprpc_dspqueue_t *q, uint32_t timeout_ms, uint32_t *out_dispatched);
int cdsprpc_dspqueue_cancel(cdsprpc_dspqueue_t *q, uint64_t ticket);
uint32_t cdsprpc_dspqueue_disconnect(cdsprpc_dspqueue_t *q, uint32_t status);
void cdsprpc_dspqueue_destroy(cdsprpc_dspqueue_t *q);

/* Whitelisted read-only apps_std reverse file service skeleton. */
#define CDSPRPC_APPS_STD_MAX_FDS  32u
#define CDSPRPC_APPS_STD_MAX_DIRS 8u
#define CDSPRPC_APPS_STD_PATH_CAP 256u

typedef struct {
    int used;
    void *fp;
    uint64_t size;
    uint64_t pos;
} cdsprpc_apps_std_fd_t;

typedef struct {
    const char *dirs[CDSPRPC_APPS_STD_MAX_DIRS];
    uint32_t dir_count;
    cdsprpc_apps_std_fd_t fds[CDSPRPC_APPS_STD_MAX_FDS];
} cdsprpc_apps_std_t;

int cdsprpc_apps_std_init(cdsprpc_apps_std_t *svc, const char *const *dirs, uint32_t dir_count);
void cdsprpc_apps_std_destroy(cdsprpc_apps_std_t *svc);
int cdsprpc_apps_std_resolve_path(const cdsprpc_apps_std_t *svc, const char *req,
                                  char *out_path, size_t out_cap);
int cdsprpc_apps_std_fopen_ro(cdsprpc_apps_std_t *svc, const char *req, uint32_t *out_fd);
int cdsprpc_apps_std_flen(const cdsprpc_apps_std_t *svc, uint32_t fd, uint64_t *out_len);
int cdsprpc_apps_std_fseek(cdsprpc_apps_std_t *svc, uint32_t fd, int64_t offset, int whence);
int cdsprpc_apps_std_fread(cdsprpc_apps_std_t *svc, uint32_t fd, void *buf, size_t len, size_t *out_read);
int cdsprpc_apps_std_fclose(cdsprpc_apps_std_t *svc, uint32_t fd);

/* Forward remotectl_open / remotectl_close helpers (handle 0). */
int cdsprpc_remotectl_open(cdsprpc_session_t *sess, const char *uri,
                           uint32_t *out_handle, char *err_buf, size_t err_cap);
int cdsprpc_remotectl_close(cdsprpc_session_t *sess, uint32_t handle);

/* Reverse RPC (adsp_default_listener + adsp_listener_next2 + apps_std) service. */
#define CDSPRPC_LISTENER_IN_CAP  (64u * 1024u)
#define CDSPRPC_LISTENER_OUT_CAP (1024u * 1024u)

typedef struct {
    cdsprpc_apps_std_t std;
    char library_path[CDSPRPC_APPS_STD_PATH_CAP];
    uint64_t calls;
    uint64_t opens;
    uint64_t reads;
    uint64_t bytes_read;
    uint64_t missing;
    uint64_t unknown;
} cdsprpc_listener_core_t;

void cdsprpc_listener_core_init(cdsprpc_listener_core_t *core, const char *const *dirs, uint32_t dir_count);
void cdsprpc_listener_core_destroy(cdsprpc_listener_core_t *core);
int32_t cdsprpc_listener_dispatch_blob(cdsprpc_listener_core_t *core,
                                       uint32_t handle, uint32_t sc,
                                       const uint8_t *in_blob, uint32_t in_len,
                                       uint8_t *out_blob, uint32_t out_cap,
                                       uint32_t *out_len);

typedef struct cdsprpc_listener cdsprpc_listener_t;
int cdsprpc_listener_start(cdsprpc_session_t *sess, const char *const *dirs, uint32_t dir_count,
                           cdsprpc_listener_t **out_listener);
void cdsprpc_listener_stop(cdsprpc_listener_t *listener);
void cdsprpc_listener_stats(const cdsprpc_listener_t *listener,
                            uint64_t *calls, uint64_t *opens, uint64_t *reads, uint64_t *bytes_read);

#ifdef __cplusplus
}
#endif
