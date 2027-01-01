/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "cdsprpc.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

static int iokit_ior_to_errno(kern_return_t kr)
{
    switch (kr) {
    case KERN_SUCCESS:           return 0;
    case kIOReturnBadArgument:   return EINVAL;
    case kIOReturnNoMemory:      return ENOMEM;
    case kIOReturnNoResources:   return ENOSPC;
    case kIOReturnNotFound:      return ENOENT;
    case kIOReturnBusy:          return EBUSY;
    case kIOReturnTimeout:       return ETIMEDOUT;
    case kIOReturnNotPrivileged: return EPERM;
    case kIOReturnNotReady:      return EAGAIN;
    default:                     return EIO;
    }
}

static int iokit_call_struct(void *ctx, uint32_t selector,
                             const void *in_buf, size_t in_len,
                             void *out_buf, size_t *out_len)
{
    io_connect_t conn = (io_connect_t)(uintptr_t)ctx;
    size_t sz = out_len ? *out_len : 0u;
    kern_return_t kr = IOConnectCallStructMethod(conn, selector, in_buf, in_len,
                                                 out_buf, out_len ? &sz : NULL);
    if (out_len) *out_len = sz;
    return iokit_ior_to_errno(kr);
}

static void iokit_close_conn(void *ctx)
{
    io_connect_t conn = (io_connect_t)(uintptr_t)ctx;
    if (conn) IOServiceClose(conn);
}

int cdsprpc_open_iokit(cdsprpc_session_t *sess)
{
    if (!sess) return EINVAL;
    CFMutableDictionaryRef match = IOServiceMatching(SM8750_FASTRPC_SERVICE_NAME);
    if (!match) return ENOMEM;
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, match);
    if (!svc) return ENODEV;
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0u, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || !conn) return EIO;
    cdsprpc_transport_t tr = { (void *)(uintptr_t)conn, iokit_call_struct, iokit_close_conn };
    int rc = cdsprpc_open_with_transport(sess, &tr);
    if (rc != 0) IOServiceClose(conn);
    return rc;
}
#endif

int cdsprpc_open_with_transport(cdsprpc_session_t *sess, const cdsprpc_transport_t *transport)
{
    if (!sess || !transport || !transport->call) return EINVAL;
    memset(sess, 0, sizeof(*sess));
    sess->transport = *transport;
    sess->open = 1;
    struct Sm8750FastRpcDspInfo info;
    int rc = cdsprpc_get_dsp_info(sess, &info);
    if (rc != 0 || info.abiVersion != SM8750_FASTRPC_ABI_VERSION) {
        sess->open = 0;
        return rc != 0 ? rc : EPROTO;
    }
    sess->compute_cb = info.computeCb;
    return 0;
}

void cdsprpc_close(cdsprpc_session_t *sess)
{
    if (!sess || !sess->open) return;
    if (sess->transport.close) sess->transport.close(sess->transport.ctx);
    memset(sess, 0, sizeof(*sess));
}

int cdsprpc_get_dsp_info(cdsprpc_session_t *sess, struct Sm8750FastRpcDspInfo *out)
{
    if (!sess || !sess->open || !out) return EINVAL;
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodGetDspInfo,
                                  NULL, 0u, out, &out_len);
    if (rc != 0) return rc;
    return (out_len == sizeof(*out)) ? 0 : EPROTO;
}

int cdsprpc_init_attach(cdsprpc_session_t *sess, uint32_t domain, uint32_t compute_cb,
                        struct Sm8750FastRpcInitAttachOut *out)
{
    if (!sess || !sess->open || !out || domain > 15u) return EINVAL;
    struct Sm8750FastRpcInitAttachIn in = { domain, compute_cb, 0u, 0u };
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodInitAttach,
                                  &in, sizeof(in), out, &out_len);
    if (rc != 0) return rc;
    if (out_len != sizeof(*out)) return EPROTO;
    sess->client_id = out->clientId;
    sess->compute_cb = out->computeCb;
    return 0;
}

int cdsprpc_init_create_unsigned(cdsprpc_session_t *sess, uint32_t domain, uint32_t compute_cb,
                                 uint32_t shell_map_id, uint32_t shell_bytes, uint32_t init_mem_bytes,
                                 struct Sm8750FastRpcInitCreateUnsignedOut *out)
{
    if (!sess || !sess->open || !out || domain > 15u || !shell_map_id || !shell_bytes) return EINVAL;
    struct Sm8750FastRpcInitCreateUnsignedIn in = {
        domain, compute_cb, shell_map_id, shell_bytes, init_mem_bytes,
        SM8750_FASTRPC_ATTR_UNSIGNED_MODULE
    };
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodInitCreateUnsigned,
                                  &in, sizeof(in), out, &out_len);
    if (rc != 0) return rc;
    if (out_len != sizeof(*out)) return EPROTO;
    sess->client_id = out->clientId;
    sess->compute_cb = out->computeCb;
    return 0;
}

int cdsprpc_mem_map(cdsprpc_session_t *sess, uint64_t user_va, uint64_t length, uint32_t flags,
                    struct Sm8750FastRpcMemMapOut *out)
{
    if (!sess || !sess->open || !out || !user_va || !length ||
        !flags || (flags & ~SM8750_FASTRPC_MAP_VALID_MASK) != 0u) return EINVAL;
    struct Sm8750FastRpcMemMapIn in = { user_va, length, flags, 0u };
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodMemMap,
                                  &in, sizeof(in), out, &out_len);
    if (rc != 0) return rc;
    return (out_len == sizeof(*out)) ? 0 : EPROTO;
}

int cdsprpc_mem_unmap(cdsprpc_session_t *sess, uint32_t map_id)
{
    if (!sess || !sess->open || !map_id) return EINVAL;
    struct Sm8750FastRpcMemUnmapIn in = { map_id, 0u };
    return sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodMemUnmap,
                                &in, sizeof(in), NULL, NULL);
}

int cdsprpc_invoke(cdsprpc_session_t *sess, const struct Sm8750FastRpcInvokeIn *in,
                   struct Sm8750FastRpcInvokeOut *out)
{
    if (!sess || !sess->open || !in || !out || in->argCount > SM8750_FASTRPC_MAX_ARGS) return EINVAL;
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodInvoke,
                                  in, sizeof(*in), out, &out_len);
    if (rc != 0) return rc;
    return (out_len == sizeof(*out)) ? 0 : EPROTO;
}

int cdsprpc_async_submit(cdsprpc_session_t *sess, const struct Sm8750FastRpcAsyncSubmitIn *in,
                         struct Sm8750FastRpcAsyncSubmitOut *out)
{
    if (!sess || !sess->open || !in || !out || !in->jobId ||
        in->invoke.argCount > SM8750_FASTRPC_MAX_ARGS) return EINVAL;
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodAsyncSubmit,
                                  in, sizeof(*in), out, &out_len);
    if (rc != 0) return rc;
    return (out_len == sizeof(*out)) ? 0 : EPROTO;
}

int cdsprpc_async_poll(cdsprpc_session_t *sess, uint32_t max_events, uint32_t timeout_ms,
                       struct Sm8750FastRpcAsyncPollOut *out)
{
    if (!sess || !sess->open || !out) return EINVAL;
    uint32_t want = max_events ? max_events : SM8750_FASTRPC_ASYNC_MAX_BATCH;
    if (want > SM8750_FASTRPC_ASYNC_MAX_BATCH) want = SM8750_FASTRPC_ASYNC_MAX_BATCH;
    struct Sm8750FastRpcAsyncPollIn in = { want, timeout_ms };
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodAsyncPoll,
                                  &in, sizeof(in), out, &out_len);
    if (rc != 0) return rc;
    if (out_len != sizeof(*out) || out->count > want) return EPROTO;
    return 0;
}

int cdsprpc_async_cancel(cdsprpc_session_t *sess, uint64_t ticket, uint64_t job_id,
                         struct Sm8750FastRpcAsyncCancelOut *out)
{
    if (!sess || !sess->open || !ticket || !out) return EINVAL;
    struct Sm8750FastRpcAsyncCancelIn in = { ticket, job_id };
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodAsyncCancel,
                                  &in, sizeof(in), out, &out_len);
    if (rc != 0) return rc;
    return (out_len == sizeof(*out)) ? 0 : EPROTO;
}

int cdsprpc_control(cdsprpc_session_t *sess, const struct Sm8750FastRpcControlIn *in,
                    struct Sm8750FastRpcControlOut *out)
{
    if (!sess || !sess->open || !in || !out || in->reserved != 0u) return EINVAL;
    if (in->request < Sm8750FastRpcControlSetPerf ||
        in->request > Sm8750FastRpcControlTriggerSsr) return EINVAL;
    if ((in->request == Sm8750FastRpcControlSetPerf ||
         in->request == Sm8750FastRpcControlQueryPerf ||
         in->request == Sm8750FastRpcControlPowerSelfTest) &&
        in->perfLevel > Sm8750FastRpcPerfTurbo) return EINVAL;
    size_t out_len = sizeof(*out);
    int rc = sess->transport.call(sess->transport.ctx, Sm8750FastRpcMethodControl,
                                  in, sizeof(*in), out, &out_len);
    if (rc != 0) return rc;
    return (out_len == sizeof(*out)) ? 0 : EPROTO;
}

/* ==================== Userspace dspqueue Wrapper ==================== */

int cdsprpc_dspqueue_init(cdsprpc_dspqueue_t *q, cdsprpc_session_t *sess, uint32_t max_inflight)
{
    if (!q || !sess || !sess->open || !max_inflight || max_inflight > CDSPRPC_DSPQUEUE_MAX_INFLIGHT) {
        return EINVAL;
    }
    memset(q, 0, sizeof(*q));
    q->sess = sess;
    q->max_inflight = max_inflight;
    return 0;
}

int cdsprpc_dspqueue_submit(cdsprpc_dspqueue_t *q, uint64_t job_id,
                            const struct Sm8750FastRpcInvokeIn *inv,
                            cdsprpc_async_cb_t cb, void *user, uint64_t *out_ticket)
{
    if (!q || !q->sess || !job_id || !inv) return EINVAL;
    if (q->disconnected || !q->sess->open) return ENOTCONN;
    if (q->inflight_count >= q->max_inflight) return EAGAIN;

    uint32_t free_idx = q->max_inflight;
    for (uint32_t i = 0u; i < q->max_inflight; ++i) {
        if (q->slots[i].active) {
            if (q->slots[i].job_id == job_id) return EEXIST;
        } else if (free_idx == q->max_inflight) {
            free_idx = i;
        }
    }
    if (free_idx == q->max_inflight) return EAGAIN;

    struct Sm8750FastRpcAsyncSubmitIn sub;
    sub.jobId = job_id;
    sub.invoke = *inv;
    struct Sm8750FastRpcAsyncSubmitOut out;
    memset(&out, 0, sizeof(out));
    int rc = cdsprpc_async_submit(q->sess, &sub, &out);
    if (rc != 0) return rc;
    if (out.ticket == 0u) return EPROTO;

    /* Reject transport echoing an already-active ticket. */
    for (uint32_t i = 0u; i < q->max_inflight; ++i) {
        if (q->slots[i].active && q->slots[i].ticket == out.ticket) return EPROTO;
    }

    q->slots[free_idx].active = 1;
    q->slots[free_idx].ticket = out.ticket;
    q->slots[free_idx].job_id = job_id;
    q->slots[free_idx].cb = cb;
    q->slots[free_idx].user = user;
    ++q->inflight_count;
    ++q->submitted;
    if (out_ticket) *out_ticket = out.ticket;
    return 0;
}

int cdsprpc_dspqueue_drain(cdsprpc_dspqueue_t *q, uint32_t timeout_ms, uint32_t *out_dispatched)
{
    if (!q || !q->sess) return EINVAL;
    if (out_dispatched) *out_dispatched = 0u;
    if (q->disconnected || !q->sess->open) return ENOTCONN;

    struct Sm8750FastRpcAsyncPollOut poll_out;
    memset(&poll_out, 0, sizeof(poll_out));
    int rc = cdsprpc_async_poll(q->sess, SM8750_FASTRPC_ASYNC_MAX_BATCH, timeout_ms, &poll_out);
    if (rc != 0) return rc;

    uint32_t dispatched = 0u;
    for (uint32_t e = 0u; e < poll_out.count; ++e) {
        const struct Sm8750FastRpcAsyncEvent *ev = &poll_out.events[e];
        for (uint32_t i = 0u; i < q->max_inflight; ++i) {
            if (q->slots[i].active && q->slots[i].ticket == ev->ticket &&
                q->slots[i].job_id == ev->jobId) {
                cdsprpc_async_cb_t cb = q->slots[i].cb;
                void *user = q->slots[i].user;
                memset(&q->slots[i], 0, sizeof(q->slots[i]));
                if (q->inflight_count > 0u) --q->inflight_count;
                ++q->completed;
                ++dispatched;
                if (cb) cb(user, ev);
                break;
            }
        }
    }
    if (out_dispatched) *out_dispatched = dispatched;
    return 0;
}

int cdsprpc_dspqueue_cancel(cdsprpc_dspqueue_t *q, uint64_t ticket)
{
    if (!q || !q->sess || !ticket) return EINVAL;
    if (q->disconnected || !q->sess->open) return ENOTCONN;
    uint32_t found = q->max_inflight;
    for (uint32_t i = 0u; i < q->max_inflight; ++i) {
        if (q->slots[i].active && q->slots[i].ticket == ticket) {
            found = i;
            break;
        }
    }
    if (found == q->max_inflight) return ENOENT;
    struct Sm8750FastRpcAsyncCancelOut out = { 0u, 0u };
    int rc = cdsprpc_async_cancel(q->sess, ticket, q->slots[found].job_id, &out);
    if (rc != 0) return rc;
    return out.cancelled ? 0 : ENOENT;
}

uint32_t cdsprpc_dspqueue_disconnect(cdsprpc_dspqueue_t *q, uint32_t status)
{
    if (!q) return 0u;
    q->disconnected = 1;
    uint32_t flushed = 0u;
    int32_t rc = (status == Sm8750FastRpcAsyncSsrAborted) ? -ESHUTDOWN : -ECONNRESET;
    for (uint32_t i = 0u; i < q->max_inflight; ++i) {
        if (!q->slots[i].active) continue;
        struct Sm8750FastRpcAsyncEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.jobId = q->slots[i].job_id;
        ev.ticket = q->slots[i].ticket;
        ev.dspRet = rc;
        ev.status = status;
        cdsprpc_async_cb_t cb = q->slots[i].cb;
        void *user = q->slots[i].user;
        memset(&q->slots[i], 0, sizeof(q->slots[i]));
        if (q->inflight_count > 0u) --q->inflight_count;
        ++q->completed;
        ++flushed;
        if (cb) cb(user, &ev);
    }
    return flushed;
}

void cdsprpc_dspqueue_destroy(cdsprpc_dspqueue_t *q)
{
    if (!q) return;
    cdsprpc_dspqueue_disconnect(q, Sm8750FastRpcAsyncDisconnected);
    memset(q, 0, sizeof(*q));
}

/* ==================== apps_std Whitelisted Read-Only File Service ==================== */

static int has_traversal_or_bad_chars(const char *s)
{
    if (!s || !*s) return 1;
    for (const char *p = s; *p; ++p) {
        if (*p == '\\' || (unsigned char)*p < 0x20u) return 1;
        if (p[0] == '.' && p[1] == '.') {
            int start_ok = (p == s || p[-1] == '/');
            int end_ok = (p[2] == '\0' || p[2] == '/');
            if (start_ok && end_ok) return 1;
        }
    }
    return 0;
}

int cdsprpc_apps_std_init(cdsprpc_apps_std_t *svc, const char *const *dirs, uint32_t dir_count)
{
    if (!svc || !dirs || !dir_count || dir_count > CDSPRPC_APPS_STD_MAX_DIRS) return EINVAL;
    memset(svc, 0, sizeof(*svc));
    for (uint32_t i = 0; i < dir_count; ++i) {
        if (!dirs[i] || dirs[i][0] != '/' || has_traversal_or_bad_chars(dirs[i])) return EINVAL;
        svc->dirs[i] = dirs[i];
    }
    svc->dir_count = dir_count;
    return 0;
}

void cdsprpc_apps_std_destroy(cdsprpc_apps_std_t *svc)
{
    if (!svc) return;
    for (uint32_t i = 0; i < CDSPRPC_APPS_STD_MAX_FDS; ++i) {
        if (svc->fds[i].used && svc->fds[i].fp) {
            fclose((FILE *)svc->fds[i].fp);
        }
    }
    memset(svc, 0, sizeof(*svc));
}

int cdsprpc_apps_std_resolve_path(const cdsprpc_apps_std_t *svc, const char *req,
                                  char *out_path, size_t out_cap)
{
    if (!svc || !svc->dir_count || !req || !*req || !out_path || out_cap < 4u) return EINVAL;
    const char *p = req;
    if (strncmp(p, "file:///", 8u) == 0) p += 8u;
    while (strncmp(p, "./", 2u) == 0) p += 2u;

    char clean[CDSPRPC_APPS_STD_PATH_CAP];
    size_t len = 0u;
    while (p[len] && p[len] != '?' && p[len] != ';') {
        if (len + 1u >= sizeof(clean)) return ENAMETOOLONG;
        clean[len] = p[len];
        ++len;
    }
    clean[len] = '\0';
    if (len == 0u || has_traversal_or_bad_chars(clean)) return EACCES;

    /* Reject absolute paths unless they fall strictly inside a whitelisted root. */
    if (clean[0] == '/') {
        for (uint32_t i = 0; i < svc->dir_count; ++i) {
            size_t dlen = strlen(svc->dirs[i]);
            if (strncmp(clean, svc->dirs[i], dlen) == 0 && clean[dlen] == '/') {
                struct stat st;
                if (stat(clean, &st) == 0 && S_ISREG(st.st_mode)) {
                    if (len + 1u > out_cap) return ENAMETOOLONG;
                    memcpy(out_path, clean, len + 1u);
                    return 0;
                }
                return ENOENT;
            }
        }
        return EACCES;
    }

    /* Relative names must be plain filenames (no directory separators) resolved in whitelist order. */
    if (strchr(clean, '/') != NULL) return EACCES;

    for (uint32_t i = 0; i < svc->dir_count; ++i) {
        int n = snprintf(out_path, out_cap, "%s/%s", svc->dirs[i], clean);
        if (n <= 0 || (size_t)n >= out_cap) continue;
        struct stat st;
        if (stat(out_path, &st) == 0 && S_ISREG(st.st_mode)) return 0;
    }
    return ENOENT;
}

int cdsprpc_apps_std_fopen_ro(cdsprpc_apps_std_t *svc, const char *req, uint32_t *out_fd)
{
    if (!svc || !req || !out_fd) return EINVAL;
    char resolved[CDSPRPC_APPS_STD_PATH_CAP];
    int rc = cdsprpc_apps_std_resolve_path(svc, req, resolved, sizeof(resolved));
    if (rc != 0) return rc;

    uint32_t slot = CDSPRPC_APPS_STD_MAX_FDS;
    for (uint32_t i = 0; i < CDSPRPC_APPS_STD_MAX_FDS; ++i) {
        if (!svc->fds[i].used) { slot = i; break; }
    }
    if (slot == CDSPRPC_APPS_STD_MAX_FDS) return EMFILE;

    FILE *fp = fopen(resolved, "rb");
    if (!fp) return errno ? errno : EIO;
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        fclose(fp);
        return EACCES;
    }
    svc->fds[slot].used = 1;
    svc->fds[slot].fp = fp;
    svc->fds[slot].size = (uint64_t)st.st_size;
    svc->fds[slot].pos = 0u;
    *out_fd = slot + 1u;
    return 0;
}

static cdsprpc_apps_std_fd_t *lookup_fd(cdsprpc_apps_std_t *svc, uint32_t fd)
{
    if (!svc || fd == 0u || fd > CDSPRPC_APPS_STD_MAX_FDS) return NULL;
    cdsprpc_apps_std_fd_t *f = &svc->fds[fd - 1u];
    return f->used ? f : NULL;
}

int cdsprpc_apps_std_flen(const cdsprpc_apps_std_t *svc, uint32_t fd, uint64_t *out_len)
{
    if (!svc || !out_len || fd == 0u || fd > CDSPRPC_APPS_STD_MAX_FDS) return EINVAL;
    const cdsprpc_apps_std_fd_t *f = &svc->fds[fd - 1u];
    if (!f->used) return EBADF;
    *out_len = f->size;
    return 0;
}

int cdsprpc_apps_std_fseek(cdsprpc_apps_std_t *svc, uint32_t fd, int64_t offset, int whence)
{
    cdsprpc_apps_std_fd_t *f = lookup_fd(svc, fd);
    if (!f) return EBADF;
    int64_t base = 0;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = (int64_t)f->pos;
    else if (whence == SEEK_END) base = (int64_t)f->size;
    else return EINVAL;
    if ((offset > 0 && base > INT64_MAX - offset) || (offset < 0 && base < INT64_MIN - offset))
        return EINVAL;
    int64_t target = base + offset;
    if (target < 0 || (uint64_t)target > f->size) return EINVAL;
    if (fseek((FILE *)f->fp, (long)target, SEEK_SET) != 0) return EIO;
    f->pos = (uint64_t)target;
    return 0;
}

int cdsprpc_apps_std_fread(cdsprpc_apps_std_t *svc, uint32_t fd, void *buf, size_t len, size_t *out_read)
{
    if (!buf || !out_read) return EINVAL;
    cdsprpc_apps_std_fd_t *f = lookup_fd(svc, fd);
    if (!f) return EBADF;
    size_t got = fread(buf, 1u, len, (FILE *)f->fp);
    f->pos += got;
    *out_read = got;
    return ferror((FILE *)f->fp) ? EIO : 0;
}

int cdsprpc_apps_std_fclose(cdsprpc_apps_std_t *svc, uint32_t fd)
{
    cdsprpc_apps_std_fd_t *f = lookup_fd(svc, fd);
    if (!f) return EBADF;
    fclose((FILE *)f->fp);
    memset(f, 0, sizeof(*f));
    return 0;
}

/* ==================== remotectl & adsp_default_listener Reverse RPC ==================== */

#define LISTENER_SC(m, in, out) (((uint32_t)(m) << 24) | ((uint32_t)(in) << 16) | ((uint32_t)(out) << 8))
#define LISTENER_HANDLE_REMOTECTL 0u
#define LISTENER_HANDLE_LISTENER  3u
#define LISTENER_LOCAL_REMOTECTL  0u
#define LISTENER_LOCAL_STD        1u
#define LISTENER_METHOD_OPEN      0u
#define LISTENER_METHOD_CLOSE     1u
#define LISTENER_METHOD_INIT2     3u
#define LISTENER_METHOD_NEXT2     4u
#define LISTENER_EXTENDED_METHOD  31u
#define LISTENER_MAX_BUFS         8u

#define AEE_OK           0
#define AEE_EFAILED      1
#define AEE_ENOMEMORY    0x002
#define AEE_EBADPARM     0x00e
#define AEE_EUNSUPPORTED 0x014
#define AEE_EINTERRUPTED 0x02e

static void le_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void le_put64(uint8_t *p, uint64_t v)
{
    le_put32(p, (uint32_t)(v & 0xffffffffu));
    le_put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t le_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int cdsprpc_remotectl_open(cdsprpc_session_t *sess, const char *uri,
                           uint32_t *out_handle, char *err_buf, size_t err_cap)
{
    if (!sess || !sess->open || !uri || !*uri || !out_handle) return EINVAL;
    size_t uri_len = strlen(uri) + 1u;
    if (uri_len > 1024u) return ENAMETOOLONG;
    uint32_t err_len = 256u;

    void *raw = NULL;
    if (posix_memalign(&raw, 4096u, 4096u) != 0 || !raw) return ENOMEM;
    uint8_t *page = (uint8_t *)raw;
    memset(page, 0, 4096u);

    /* Offsets inside 4 KiB bounce page: in0@0 (8B), in1@64 (uri_len), out0@1280 (8B), out1@1344 (256B). */
    le_put32(page + 0u, (uint32_t)uri_len);
    le_put32(page + 4u, err_len);
    memcpy(page + 64u, uri, uri_len);

    struct Sm8750FastRpcMemMapOut map_out;
    int rc = cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)page, 4096u,
                             SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &map_out);
    if (rc != 0) {
        free(page);
        return rc;
    }

    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    inv.handle = LISTENER_HANDLE_REMOTECTL;
    inv.sc = LISTENER_SC(LISTENER_METHOD_OPEN, 2u, 2u);
    inv.argCount = 4u;
    inv.timeoutMs = 10000u;
    inv.args[0].mapId = map_out.mapId; inv.args[0].offset = 0u;    inv.args[0].length = 8u;                 inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
    inv.args[1].mapId = map_out.mapId; inv.args[1].offset = 64u;   inv.args[1].length = (uint32_t)uri_len;  inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
    inv.args[2].mapId = map_out.mapId; inv.args[2].offset = 1280u; inv.args[2].length = 8u;                 inv.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
    inv.args[3].mapId = map_out.mapId; inv.args[3].offset = 1344u; inv.args[3].length = err_len;            inv.args[3].flags = SM8750_FASTRPC_MAP_WRITE;

    rc = cdsprpc_invoke(sess, &inv, &out);
    uint32_t handle = le_get32(page + 1280u);
    int32_t dlerr = (int32_t)le_get32(page + 1284u);
    if (err_buf && err_cap > 0u) {
        size_t copy_n = err_cap - 1u;
        if (copy_n > err_len) copy_n = err_len;
        memcpy(err_buf, page + 1344u, copy_n);
        err_buf[copy_n] = '\0';
    }
    (void)cdsprpc_mem_unmap(sess, map_out.mapId);
    free(page);

    if (rc != 0) return rc;
    if (out.dspRet != 0) return EIO;
    if (dlerr != 0) return ENOENT;
    *out_handle = handle;
    return 0;
}

int cdsprpc_remotectl_close(cdsprpc_session_t *sess, uint32_t handle)
{
    if (!sess || !sess->open || !handle) return EINVAL;
    void *raw = NULL;
    if (posix_memalign(&raw, 4096u, 4096u) != 0 || !raw) return ENOMEM;
    uint8_t *page = (uint8_t *)raw;
    memset(page, 0, 4096u);
    le_put32(page + 0u, handle);
    le_put32(page + 4u, 0u);

    struct Sm8750FastRpcMemMapOut map_out;
    int rc = cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)page, 4096u,
                             SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &map_out);
    if (rc != 0) {
        free(page);
        return rc;
    }
    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    inv.handle = LISTENER_HANDLE_REMOTECTL;
    inv.sc = LISTENER_SC(LISTENER_METHOD_CLOSE, 1u, 2u);
    inv.argCount = 3u;
    inv.timeoutMs = 5000u;
    inv.args[0].mapId = map_out.mapId; inv.args[0].offset = 0u;  inv.args[0].length = 8u; inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
    inv.args[1].mapId = map_out.mapId; inv.args[1].offset = 64u; inv.args[1].length = 4u; inv.args[1].flags = SM8750_FASTRPC_MAP_WRITE;
    inv.args[2].mapId = 0u;            inv.args[2].offset = 0u;  inv.args[2].length = 0u; inv.args[2].flags = 0u;

    rc = cdsprpc_invoke(sess, &inv, &out);
    (void)cdsprpc_mem_unmap(sess, map_out.mapId);
    free(page);
    if (rc != 0) return rc;
    return (out.dspRet == 0) ? 0 : EIO;
}

typedef struct {
    uint8_t *p;
    uint32_t n;
} listener_buf_t;

typedef struct {
    listener_buf_t in[LISTENER_MAX_BUFS];
    listener_buf_t out[LISTENER_MAX_BUFS];
    uint32_t in_count;
    uint32_t out_count;
    uint32_t method;
} listener_call_t;

static int text_valid(const listener_buf_t *b)
{
    return b && b->p && b->n > 0u && b->p[b->n - 1u] == '\0';
}

static int mode_is_ro(const listener_buf_t *b)
{
    if (!text_valid(b)) return 0;
    const char *m = (const char *)b->p;
    if (m[0] != 'r') return 0;
    for (size_t i = 0; m[i]; ++i) {
        if (m[i] == '+' || m[i] == 'w' || m[i] == 'a') return 0;
    }
    return 1;
}

static int32_t listener_handle_remotectl(cdsprpc_listener_core_t *core, const listener_call_t *k)
{
    if (k->out_count < 2u) return AEE_EBADPARM;
    if (k->method == LISTENER_METHOD_OPEN) {
        if (k->in_count < 2u || !text_valid(&k->in[1]) || k->out[0].n < 8u) return AEE_EBADPARM;
        const char *name = (const char *)k->in[1].p;
        if (strcmp(name, "apps_std") == 0) {
            le_put32(k->out[0].p, LISTENER_LOCAL_STD);
            return AEE_OK;
        }
        ++core->unknown;
        return -5;
    }
    if (k->method == LISTENER_METHOD_CLOSE) return AEE_OK;
    return AEE_EUNSUPPORTED;
}

static int32_t listener_handle_apps_std(cdsprpc_listener_core_t *core, const listener_call_t *k)
{
    switch (k->method) {
    case 0u: { /* fopen(name, mode) */
        if (k->in_count < 3u || !text_valid(&k->in[1]) || !mode_is_ro(&k->in[2]) ||
            k->out_count < 1u || k->out[0].n < 4u) return AEE_EBADPARM;
        uint32_t fd = 0u;
        if (cdsprpc_apps_std_fopen_ro(&core->std, (const char *)k->in[1].p, &fd) != 0) {
            ++core->missing;
            return AEE_EFAILED;
        }
        ++core->opens;
        le_put32(k->out[0].p, fd);
        return AEE_OK;
    }
    case 19u: { /* fopen_with_env(env, delimiter, name, mode) */
        if (k->in_count < 5u || !text_valid(&k->in[3]) || !mode_is_ro(&k->in[4]) ||
            k->out_count < 1u || k->out[0].n < 4u) return AEE_EBADPARM;
        uint32_t fd = 0u;
        if (cdsprpc_apps_std_fopen_ro(&core->std, (const char *)k->in[3].p, &fd) != 0) {
            ++core->missing;
            return AEE_EFAILED;
        }
        ++core->opens;
        le_put32(k->out[0].p, fd);
        return AEE_OK;
    }
    case 2u: case 14u: case 17u: case 18u: case 23u:
        return AEE_OK;
    case 3u: { /* fclose */
        if (k->in_count < 1u || k->in[0].n < 4u) return AEE_EBADPARM;
        return cdsprpc_apps_std_fclose(&core->std, le_get32(k->in[0].p)) == 0 ? AEE_OK : AEE_EBADPARM;
    }
    case 4u: { /* fread(fd, len) -> out[0]={nread, eof}, out[1]=bytes */
        if (k->in_count < 1u || k->in[0].n < 8u || k->out_count < 2u || k->out[0].n < 8u) return AEE_EBADPARM;
        uint32_t fd = le_get32(k->in[0].p);
        uint32_t asked = le_get32(k->in[0].p + 4u);
        if (asked > k->out[1].n) return AEE_EBADPARM;
        size_t got = 0u;
        if (cdsprpc_apps_std_fread(&core->std, fd, k->out[1].p, asked, &got) != 0) return AEE_EFAILED;
        ++core->reads;
        core->bytes_read += got;
        le_put32(k->out[0].p, (uint32_t)got);
        le_put32(k->out[0].p + 4u, got < asked ? 1u : 0u);
        return AEE_OK;
    }
    case 8u: { /* ftell */
        if (k->in_count < 1u || k->in[0].n < 4u || k->out_count < 1u || k->out[0].n < 4u) return AEE_EBADPARM;
        cdsprpc_apps_std_fd_t *f = lookup_fd(&core->std, le_get32(k->in[0].p));
        if (!f) return AEE_EBADPARM;
        le_put32(k->out[0].p, (uint32_t)f->pos);
        return AEE_OK;
    }
    case 9u: { /* fseek */
        if (k->in_count < 1u || k->in[0].n < 12u) return AEE_EBADPARM;
        uint32_t fd = le_get32(k->in[0].p);
        int32_t off = (int32_t)le_get32(k->in[0].p + 4u);
        uint32_t wh = le_get32(k->in[0].p + 8u);
        int whence = (wh == 0u) ? SEEK_SET : (wh == 1u) ? SEEK_CUR : (wh == 2u) ? SEEK_END : -1;
        if (whence < 0) return AEE_EFAILED;
        return cdsprpc_apps_std_fseek(&core->std, fd, (int64_t)off, whence) == 0 ? AEE_OK : AEE_EFAILED;
    }
    case 10u: { /* flen */
        if (k->in_count < 1u || k->in[0].n < 4u || k->out_count < 1u || k->out[0].n < 8u) return AEE_EBADPARM;
        uint64_t len = 0u;
        if (cdsprpc_apps_std_flen(&core->std, le_get32(k->in[0].p), &len) != 0) return AEE_EBADPARM;
        le_put64(k->out[0].p, len);
        return AEE_OK;
    }
    case 11u: { /* rewind */
        if (k->in_count < 1u || k->in[0].n < 4u) return AEE_EBADPARM;
        return cdsprpc_apps_std_fseek(&core->std, le_get32(k->in[0].p), 0, SEEK_SET) == 0 ? AEE_OK : AEE_EBADPARM;
    }
    case 12u: { /* feof */
        if (k->in_count < 1u || k->in[0].n < 4u || k->out_count < 1u || k->out[0].n < 4u) return AEE_EBADPARM;
        cdsprpc_apps_std_fd_t *f = lookup_fd(&core->std, le_get32(k->in[0].p));
        if (!f) return AEE_EBADPARM;
        le_put32(k->out[0].p, f->pos >= f->size ? 1u : 0u);
        return AEE_OK;
    }
    case 13u: { /* ferror */
        if (k->in_count < 1u || k->in[0].n < 4u || k->out_count < 1u || k->out[0].n < 4u) return AEE_EBADPARM;
        le_put32(k->out[0].p, 0u);
        return AEE_OK;
    }
    case 15u: /* fprint */
        return AEE_OK;
    case 16u: { /* getenv */
        if (k->in_count < 2u || !text_valid(&k->in[1]) || k->out_count < 2u || k->out[0].n < 4u) return AEE_EBADPARM;
        const char *name = (const char *)k->in[1].p;
        if (strcmp(name, "ADSP_LIBRARY_PATH") != 0 && strcmp(name, "DSP_LIBRARY_PATH") != 0) {
            return AEE_EFAILED;
        }
        size_t n = strlen(core->library_path) + 1u;
        le_put32(k->out[0].p, (uint32_t)n);
        if (k->out[1].n > 0u) {
            size_t room = (n < k->out[1].n) ? n : k->out[1].n;
            memcpy(k->out[1].p, core->library_path, room - 1u);
            k->out[1].p[room - 1u] = '\0';
        }
        return AEE_OK;
    }
    case 22u: { /* fileExists */
        if (k->in_count < 2u || !text_valid(&k->in[1]) || k->out_count < 1u || k->out[0].n < 1u) return AEE_EBADPARM;
        char resolved[CDSPRPC_APPS_STD_PATH_CAP];
        int ok = cdsprpc_apps_std_resolve_path(&core->std, (const char *)k->in[1].p, resolved, sizeof(resolved)) == 0;
        k->out[0].p[0] = ok ? 1u : 0u;
        return AEE_OK;
    }
    case 31u: { /* fstat */
        if (k->in_count < 2u || !text_valid(&k->in[1]) || k->out_count < 1u || k->out[0].n < 96u) return AEE_EBADPARM;
        char resolved[CDSPRPC_APPS_STD_PATH_CAP];
        if (cdsprpc_apps_std_resolve_path(&core->std, (const char *)k->in[1].p, resolved, sizeof(resolved)) != 0) {
            ++core->missing;
            return AEE_EFAILED;
        }
        struct stat st;
        if (stat(resolved, &st) != 0) return AEE_EFAILED;
        le_put32(k->out[0].p + 24u, 0100444u);
        le_put32(k->out[0].p + 28u, 1u);
        le_put64(k->out[0].p + 40u, (uint64_t)st.st_size);
        return AEE_OK;
    }
    default:
        ++core->unknown;
        return AEE_EUNSUPPORTED;
    }
}

void cdsprpc_listener_core_init(cdsprpc_listener_core_t *core, const char *const *dirs, uint32_t dir_count)
{
    if (!core) return;
    memset(core, 0, sizeof(*core));
    if (dirs && dir_count) {
        (void)cdsprpc_apps_std_init(&core->std, dirs, dir_count);
        snprintf(core->library_path, sizeof(core->library_path), "%s", dirs[0]);
    }
}

void cdsprpc_listener_core_destroy(cdsprpc_listener_core_t *core)
{
    if (!core) return;
    cdsprpc_apps_std_destroy(&core->std);
    memset(core, 0, sizeof(*core));
}

int32_t cdsprpc_listener_dispatch_blob(cdsprpc_listener_core_t *core,
                                       uint32_t handle, uint32_t sc,
                                       const uint8_t *in_blob, uint32_t in_len,
                                       uint8_t *out_blob, uint32_t out_cap,
                                       uint32_t *out_len)
{
    if (!core || !out_len) return AEE_EBADPARM;
    *out_len = 0u;
    listener_call_t k;
    memset(&k, 0, sizeof(k));
    k.in_count = (sc >> 16) & 0xffu;
    k.out_count = (sc >> 8) & 0xffu;
    k.method = (sc >> 24) & 0x1fu;
    if (k.in_count > LISTENER_MAX_BUFS || k.out_count > LISTENER_MAX_BUFS || (sc & 0xffu) != 0u) {
        return AEE_EBADPARM;
    }

    uint32_t at = 0u;
    uint32_t written = 0u;
    for (uint32_t i = 0; i < k.in_count; ++i) {
        if (at > in_len || in_len - at < 4u) return AEE_EBADPARM;
        uint32_t n = le_get32(in_blob + at);
        at += 4u;
        k.in[i].n = n;
        k.in[i].p = (uint8_t *)in_blob;
        if (!n) continue;
        at = (at + 7u) & ~7u;
        if (at > in_len || n > in_len - at) return AEE_EBADPARM;
        k.in[i].p = (uint8_t *)(in_blob + at);
        at += n;
    }
    for (uint32_t i = 0; i < k.out_count; ++i) {
        if (at > in_len || in_len - at < 4u) return AEE_EBADPARM;
        uint32_t n = le_get32(in_blob + at);
        at += 4u;
        if (written > out_cap || out_cap - written < 4u) return AEE_ENOMEMORY;
        le_put32(out_blob + written, n);
        written += 4u;
        k.out[i].n = n;
        k.out[i].p = out_blob;
        if (!n) continue;
        written = (written + 7u) & ~7u;
        if (written > out_cap || n > out_cap - written) return AEE_ENOMEMORY;
        k.out[i].p = out_blob + written;
        memset(out_blob + written, 0, n);
        written += n;
    }
    if (k.method == LISTENER_EXTENDED_METHOD) {
        if (!k.in_count || k.in[0].n < 4u) return AEE_EBADPARM;
        k.method = le_get32(k.in[0].p);
    }

    ++core->calls;
    int32_t rc = AEE_EUNSUPPORTED;
    if (handle == LISTENER_LOCAL_REMOTECTL) {
        rc = listener_handle_remotectl(core, &k);
    } else if (handle == LISTENER_LOCAL_STD) {
        rc = listener_handle_apps_std(core, &k);
    } else {
        ++core->unknown;
    }
    if (rc == AEE_OK) *out_len = written;
    return rc;
}

struct cdsprpc_listener {
    cdsprpc_session_t *sess;
    cdsprpc_listener_core_t core;
    uint8_t *arena;
    uint32_t arena_bytes;
    uint32_t arena_map_id;
    pthread_t thread;
    int thread_started;
    volatile int stop_flag;
};

/* Arena layout (1280 KiB): primIn@0 (64B), primOut@64 (64B), inBlob@4096 (64KiB), outBlob@131072 (1MiB). */
#define LISTENER_ARENA_BYTES  (1280u * 1024u)
#define LISTENER_OFF_PRIM_IN  0u
#define LISTENER_OFF_PRIM_OUT 64u
#define LISTENER_OFF_IN_BLOB  4096u
#define LISTENER_OFF_OUT_BLOB 131072u

static void *listener_thread_main(void *arg)
{
    struct cdsprpc_listener *l = (struct cdsprpc_listener *)arg;
    uint32_t rctx = 0u;
    int32_t result = AEE_EFAILED;
    uint32_t out_len = 0u;

    while (!l->stop_flag && l->sess && l->sess->open) {
        le_put32(l->arena + LISTENER_OFF_PRIM_IN + 0u, rctx);
        le_put32(l->arena + LISTENER_OFF_PRIM_IN + 4u, (uint32_t)result);
        le_put32(l->arena + LISTENER_OFF_PRIM_IN + 8u, out_len);
        le_put32(l->arena + LISTENER_OFF_PRIM_IN + 12u, CDSPRPC_LISTENER_IN_CAP);

        struct Sm8750FastRpcInvokeIn inv;
        struct Sm8750FastRpcInvokeOut out;
        memset(&inv, 0, sizeof(inv));
        memset(&out, 0, sizeof(out));
        inv.handle = LISTENER_HANDLE_LISTENER;
        inv.sc = LISTENER_SC(LISTENER_METHOD_NEXT2, 2u, 2u);
        inv.argCount = 4u;
        inv.timeoutMs = 30000u;
        inv.args[0].mapId = l->arena_map_id; inv.args[0].offset = LISTENER_OFF_PRIM_IN;  inv.args[0].length = 16u;                     inv.args[0].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[1].mapId = l->arena_map_id; inv.args[1].offset = LISTENER_OFF_OUT_BLOB; inv.args[1].length = out_len;                 inv.args[1].flags = SM8750_FASTRPC_MAP_READ;
        inv.args[2].mapId = l->arena_map_id; inv.args[2].offset = LISTENER_OFF_PRIM_OUT; inv.args[2].length = 16u;                     inv.args[2].flags = SM8750_FASTRPC_MAP_WRITE;
        inv.args[3].mapId = l->arena_map_id; inv.args[3].offset = LISTENER_OFF_IN_BLOB;  inv.args[3].length = CDSPRPC_LISTENER_IN_CAP; inv.args[3].flags = SM8750_FASTRPC_MAP_WRITE;

        int rc = cdsprpc_invoke(l->sess, &inv, &out);
        if (rc != 0 || l->stop_flag) break;
        out_len = 0u;
        if (out.dspRet != 0) {
            if (out.dspRet == AEE_EINTERRUPTED) {
                rctx = 0u;
                result = AEE_EFAILED;
                continue;
            }
            break;
        }
        rctx = le_get32(l->arena + LISTENER_OFF_PRIM_OUT + 0u);
        uint32_t handle = le_get32(l->arena + LISTENER_OFF_PRIM_OUT + 4u);
        uint32_t sc = le_get32(l->arena + LISTENER_OFF_PRIM_OUT + 8u);
        uint32_t in_len = le_get32(l->arena + LISTENER_OFF_PRIM_OUT + 12u);
        if (in_len > CDSPRPC_LISTENER_IN_CAP) {
            result = AEE_EBADPARM;
            out_len = 0u;
            continue;
        }
        result = cdsprpc_listener_dispatch_blob(&l->core, handle, sc,
                                                l->arena + LISTENER_OFF_IN_BLOB, in_len,
                                                l->arena + LISTENER_OFF_OUT_BLOB, CDSPRPC_LISTENER_OUT_CAP,
                                                &out_len);
    }
    return NULL;
}

int cdsprpc_listener_start(cdsprpc_session_t *sess, const char *const *dirs, uint32_t dir_count,
                           cdsprpc_listener_t **out_listener)
{
    if (!sess || !sess->open || !dirs || !dir_count || !out_listener) return EINVAL;
    *out_listener = NULL;

    /* 1) remotectl_open("adsp_default_listener") */
    uint32_t lh = 0u;
    char err[128];
    int rc = cdsprpc_remotectl_open(sess, "adsp_default_listener", &lh, err, sizeof(err));
    if (rc != 0) return rc;

    /* 2) adsp_default_listener_register (method 0, 0 args) */
    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut out;
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    inv.handle = lh;
    inv.sc = LISTENER_SC(0u, 0u, 0u);
    inv.argCount = 0u;
    inv.timeoutMs = 5000u;
    rc = cdsprpc_invoke(sess, &inv, &out);
    if (rc != 0 || out.dspRet != 0) {
        (void)cdsprpc_remotectl_close(sess, lh);
        return rc ? rc : EIO;
    }

    /* 3) remotectl_close(lh) */
    (void)cdsprpc_remotectl_close(sess, lh);

    /* 4) adsp_listener_init2 (handle 3, method 3, 0 args) */
    memset(&inv, 0, sizeof(inv));
    memset(&out, 0, sizeof(out));
    inv.handle = LISTENER_HANDLE_LISTENER;
    inv.sc = LISTENER_SC(LISTENER_METHOD_INIT2, 0u, 0u);
    inv.argCount = 0u;
    inv.timeoutMs = 5000u;
    rc = cdsprpc_invoke(sess, &inv, &out);
    if (rc != 0 || out.dspRet != 0) return rc ? rc : EIO;

    struct cdsprpc_listener *l = (struct cdsprpc_listener *)calloc(1u, sizeof(*l));
    if (!l) return ENOMEM;
    l->sess = sess;
    l->arena_bytes = LISTENER_ARENA_BYTES;
    cdsprpc_listener_core_init(&l->core, dirs, dir_count);

    void *raw = NULL;
    if (posix_memalign(&raw, 4096u, l->arena_bytes) != 0 || !raw) {
        cdsprpc_listener_core_destroy(&l->core);
        free(l);
        return ENOMEM;
    }
    l->arena = (uint8_t *)raw;
    memset(l->arena, 0, l->arena_bytes);

    struct Sm8750FastRpcMemMapOut map_out;
    rc = cdsprpc_mem_map(sess, (uint64_t)(uintptr_t)l->arena, l->arena_bytes,
                         SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE, &map_out);
    if (rc != 0) {
        free(l->arena);
        cdsprpc_listener_core_destroy(&l->core);
        free(l);
        return rc;
    }
    l->arena_map_id = map_out.mapId;

    if (pthread_create(&l->thread, NULL, listener_thread_main, l) != 0) {
        (void)cdsprpc_mem_unmap(sess, l->arena_map_id);
        free(l->arena);
        cdsprpc_listener_core_destroy(&l->core);
        free(l);
        return EAGAIN;
    }
    l->thread_started = 1;
    *out_listener = l;
    return 0;
}

void cdsprpc_listener_stop(cdsprpc_listener_t *listener)
{
    if (!listener) return;
    listener->stop_flag = 1;
    if (listener->thread_started) {
        (void)pthread_join(listener->thread, NULL);
        listener->thread_started = 0;
    }
    if (listener->sess && listener->sess->open && listener->arena_map_id) {
        (void)cdsprpc_mem_unmap(listener->sess, listener->arena_map_id);
    }
    free(listener->arena);
    cdsprpc_listener_core_destroy(&listener->core);
    free(listener);
}

void cdsprpc_listener_stats(const cdsprpc_listener_t *listener,
                            uint64_t *calls, uint64_t *opens, uint64_t *reads, uint64_t *bytes_read)
{
    if (!listener) return;
    if (calls) *calls = listener->core.calls;
    if (opens) *opens = listener->core.opens;
    if (reads) *reads = listener->core.reads;
    if (bytes_read) *bytes_read = listener->core.bytes_read;
}
