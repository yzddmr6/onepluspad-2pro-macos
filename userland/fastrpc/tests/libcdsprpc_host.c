/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../cdsprpc.h"

typedef struct {
    uint32_t abi_ver;
    uint32_t last_selector;
    int closed;
} mock_ctx_t;

static int mock_call(void *vctx, uint32_t selector,
                     const void *in_buf, size_t in_len,
                     void *out_buf, size_t *out_len)
{
    mock_ctx_t *ctx = (mock_ctx_t *)vctx;
    ctx->last_selector = selector;
    switch (selector) {
    case Sm8750FastRpcMethodGetDspInfo: {
        assert(out_buf && out_len && *out_len == sizeof(struct Sm8750FastRpcDspInfo));
        struct Sm8750FastRpcDspInfo info = {0};
        info.abiVersion = ctx->abi_ver;
        info.cdspOnline = 1u;
        info.computeCb = 2u;
        info.dspArch = SM8750_FASTRPC_DSP_ARCH_V79;
        memcpy(out_buf, &info, sizeof(info));
        return 0;
    }
    case Sm8750FastRpcMethodInitAttach: {
        assert(in_len == sizeof(struct Sm8750FastRpcInitAttachIn));
        const struct Sm8750FastRpcInitAttachIn *in = (const struct Sm8750FastRpcInitAttachIn *)in_buf;
        struct Sm8750FastRpcInitAttachOut out = { 101u, in->computeCb ? in->computeCb : 2u, 0, 0 };
        memcpy(out_buf, &out, sizeof(out));
        return 0;
    }
    case Sm8750FastRpcMethodInitCreateUnsigned: {
        assert(in_len == sizeof(struct Sm8750FastRpcInitCreateUnsignedIn));
        const struct Sm8750FastRpcInitCreateUnsignedIn *in = (const struct Sm8750FastRpcInitCreateUnsignedIn *)in_buf;
        assert(in->attrs == SM8750_FASTRPC_ATTR_UNSIGNED_MODULE);
        struct Sm8750FastRpcInitCreateUnsignedOut out = { 102u, 2u, 0, 0 };
        memcpy(out_buf, &out, sizeof(out));
        return 0;
    }
    case Sm8750FastRpcMethodMemMap: {
        assert(in_len == sizeof(struct Sm8750FastRpcMemMapIn));
        const struct Sm8750FastRpcMemMapIn *in = (const struct Sm8750FastRpcMemMapIn *)in_buf;
        struct Sm8750FastRpcMemMapOut out = { 7u, 0x10000000u, (2ull << 32) | 0x10000000u, (in->length + 4095ull) & ~4095ull };
        memcpy(out_buf, &out, sizeof(out));
        return 0;
    }
    case Sm8750FastRpcMethodMemUnmap:
        assert(in_len == sizeof(struct Sm8750FastRpcMemUnmapIn));
        return 0;
    case Sm8750FastRpcMethodInvoke: {
        assert(in_len == sizeof(struct Sm8750FastRpcInvokeIn));
        struct Sm8750FastRpcInvokeOut out = { -3, 0 };
        memcpy(out_buf, &out, sizeof(out));
        return 0;
    }
    case Sm8750FastRpcMethodControl: {
        assert(in_len == sizeof(struct Sm8750FastRpcControlIn));
        const struct Sm8750FastRpcControlIn *in = (const struct Sm8750FastRpcControlIn *)in_buf;
        struct Sm8750FastRpcControlOut out = { in->perfLevel, in->perfLevel ? 1u : 0u, 0u, 0u };
        memcpy(out_buf, &out, sizeof(out));
        return 0;
    }
    default:
        return EINVAL;
    }
}

static void mock_close(void *vctx)
{
    ((mock_ctx_t *)vctx)->closed = 1;
}

int main(void)
{
    /* 1. Transport ABI checks */
    mock_ctx_t bad_ctx = { 99u, 0u, 0 };
    cdsprpc_transport_t bad_tr = { &bad_ctx, mock_call, mock_close };
    cdsprpc_session_t sess;
    assert(cdsprpc_open_with_transport(&sess, &bad_tr) == EPROTO);

    mock_ctx_t ctx = { SM8750_FASTRPC_ABI_VERSION, 0u, 0 };
    cdsprpc_transport_t tr = { &ctx, mock_call, mock_close };
    assert(cdsprpc_open_with_transport(&sess, &tr) == 0);
    assert(sess.compute_cb == 2u);

    struct Sm8750FastRpcMemMapOut map_out;
    assert(cdsprpc_mem_map(&sess, 0u, 4096u, SM8750_FASTRPC_MAP_READ, &map_out) == EINVAL);
    assert(cdsprpc_mem_map(&sess, 0x10000u, 4096u, SM8750_FASTRPC_MAP_EXEC_SHELL, &map_out) == 0);
    assert(map_out.mapId == 7u && map_out.dspAddr64 == ((2ull << 32) | 0x10000000u));

    struct Sm8750FastRpcInitCreateUnsignedOut cu_out;
    assert(cdsprpc_init_create_unsigned(&sess, 3u, 2u, 0u, 4096u, 0u, &cu_out) == EINVAL);
    assert(cdsprpc_init_create_unsigned(&sess, 3u, 2u, map_out.mapId, 4096u, 0u, &cu_out) == 0);
    assert(sess.client_id == 102u);

    struct Sm8750FastRpcInvokeIn inv = {0};
    struct Sm8750FastRpcInvokeOut inv_out = {0};
    inv.argCount = SM8750_FASTRPC_MAX_ARGS + 1u;
    assert(cdsprpc_invoke(&sess, &inv, &inv_out) == EINVAL);
    inv.argCount = 1u;
    inv.handle = 5u;
    inv.ctrlMapId = map_out.mapId;
    assert(cdsprpc_invoke(&sess, &inv, &inv_out) == 0 && inv_out.dspRet == -3);

    struct Sm8750FastRpcControlIn ctl_in = { Sm8750FastRpcControlSetPerf, Sm8750FastRpcPerfTurbo, 0u, 0u };
    struct Sm8750FastRpcControlOut ctl_out = {0};
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == 0 && ctl_out.activePerfLevel == Sm8750FastRpcPerfTurbo && ctl_out.dvfsVoteCount == 1u);
    ctl_in.perfLevel = 99u;
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == EINVAL);

    /* N3-2 / N3-3 / N3-1 extended control opcodes */
    ctl_in = (struct Sm8750FastRpcControlIn){ Sm8750FastRpcControlReserveVtcm, 0u, 4u * 1024u * 1024u, 0u };
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == 0);
    ctl_in = (struct Sm8750FastRpcControlIn){ Sm8750FastRpcControlQueryVtcm, 0u, 0u, 0u };
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == 0);
    ctl_in = (struct Sm8750FastRpcControlIn){ Sm8750FastRpcControlReleaseVtcm, 0u, 4u * 1024u * 1024u, 0u };
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == 0);
    ctl_in = (struct Sm8750FastRpcControlIn){ Sm8750FastRpcControlPowerSelfTest, 1u, 0u, 0u };
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == 0);
    ctl_in = (struct Sm8750FastRpcControlIn){ Sm8750FastRpcControlPowerSelfTest, 99u, 0u, 0u };
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == EINVAL);
    ctl_in = (struct Sm8750FastRpcControlIn){ Sm8750FastRpcControlTriggerSsr, 0u, 0u, 0u };
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == 0);
    ctl_in = (struct Sm8750FastRpcControlIn){ 99u, 0u, 0u, 0u };
    assert(cdsprpc_control(&sess, &ctl_in, &ctl_out) == EINVAL);

    assert(cdsprpc_mem_unmap(&sess, map_out.mapId) == 0);
    cdsprpc_close(&sess);
    assert(ctx.closed == 1);

    /* 2. apps_std whitelist & read-only file service checks */
    char dir_tmpl[] = "/tmp/cdsprpc-apps-std-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    assert(dir != NULL);

    char skel_path[256];
    snprintf(skel_path, sizeof(skel_path), "%s/libcalc_skel.so", dir);
    FILE *fp = fopen(skel_path, "wb");
    assert(fp != NULL);
    const char payload[] = "HEXAGON_V79_SKEL";
    assert(fwrite(payload, 1u, sizeof(payload) - 1u, fp) == sizeof(payload) - 1u);
    fclose(fp);

    const char *dirs[1] = { dir };
    cdsprpc_apps_std_t svc;
    assert(cdsprpc_apps_std_init(&svc, dirs, 1u) == 0);

    char out_path[CDSPRPC_APPS_STD_PATH_CAP];
    assert(cdsprpc_apps_std_resolve_path(&svc, "../etc/passwd", out_path, sizeof(out_path)) == EACCES);
    assert(cdsprpc_apps_std_resolve_path(&svc, "/etc/passwd", out_path, sizeof(out_path)) == EACCES);
    assert(cdsprpc_apps_std_resolve_path(&svc, "sub/libcalc_skel.so", out_path, sizeof(out_path)) == EACCES);
    assert(cdsprpc_apps_std_resolve_path(&svc, "file:///libcalc_skel.so?sym&_modver=1.0", out_path, sizeof(out_path)) == 0);
    assert(strcmp(out_path, skel_path) == 0);

    uint32_t fd = 0u;
    assert(cdsprpc_apps_std_fopen_ro(&svc, "libcalc_skel.so;dom=cdsp", &fd) == 0 && fd == 1u);
    uint64_t flen = 0u;
    assert(cdsprpc_apps_std_flen(&svc, fd, &flen) == 0 && flen == sizeof(payload) - 1u);
    assert(cdsprpc_apps_std_fseek(&svc, fd, 8, SEEK_SET) == 0);
    assert(cdsprpc_apps_std_fseek(&svc, fd, 999, SEEK_SET) == EINVAL);

    char buf[16] = {0};
    size_t got = 0u;
    assert(cdsprpc_apps_std_fread(&svc, fd, buf, 8u, &got) == 0 && got == 8u);
    assert(memcmp(buf, "V79_SKEL", 8u) == 0);
    assert(cdsprpc_apps_std_fclose(&svc, fd) == 0);
    assert(cdsprpc_apps_std_fclose(&svc, fd) == EBADF);

    cdsprpc_apps_std_destroy(&svc);
    unlink(skel_path);
    rmdir(dir);

    /* 3. Userspace dspqueue backpressure, cancel, duplicate-dedup & disconnect checks */
    extern void test_dspqueue_userspace(void);
    extern void test_listener_dispatch(void);
    test_dspqueue_userspace();
    test_listener_dispatch();
    return 0;
}

typedef struct {
    uint64_t next_ticket;
    struct Sm8750FastRpcAsyncEvent ready[8];
    uint32_t ready_count;
} async_mock_ctx_t;

typedef struct {
    uint32_t calls;
    uint32_t ok_calls;
    uint32_t cancel_calls;
    uint32_t disc_calls;
    uint64_t last_job;
} cb_stats_t;

static void on_async_done(void *user, const struct Sm8750FastRpcAsyncEvent *ev)
{
    cb_stats_t *st = (cb_stats_t *)user;
    ++st->calls;
    st->last_job = ev->jobId;
    if (ev->status == Sm8750FastRpcAsyncOk) ++st->ok_calls;
    else if (ev->status == Sm8750FastRpcAsyncCancelled) ++st->cancel_calls;
    else if (ev->status == Sm8750FastRpcAsyncDisconnected) ++st->disc_calls;
}

static int async_mock_call(void *vctx, uint32_t selector,
                           const void *in_buf, size_t in_len,
                           void *out_buf, size_t *out_len)
{
    async_mock_ctx_t *m = (async_mock_ctx_t *)vctx;
    switch (selector) {
    case Sm8750FastRpcMethodGetDspInfo: {
        struct Sm8750FastRpcDspInfo info = {0};
        info.abiVersion = SM8750_FASTRPC_ABI_VERSION;
        info.cdspOnline = 1u;
        info.computeCb = 2u;
        info.dspArch = SM8750_FASTRPC_DSP_ARCH_V79;
        memcpy(out_buf, &info, sizeof(info));
        *out_len = sizeof(info);
        return 0;
    }
    case Sm8750FastRpcMethodAsyncSubmit: {
        assert(in_len == sizeof(struct Sm8750FastRpcAsyncSubmitIn));
        struct Sm8750FastRpcAsyncSubmitOut out = { ++m->next_ticket, 1u, 0u };
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    case Sm8750FastRpcMethodAsyncCancel: {
        assert(in_len == sizeof(struct Sm8750FastRpcAsyncCancelIn));
        const struct Sm8750FastRpcAsyncCancelIn *in = (const struct Sm8750FastRpcAsyncCancelIn *)in_buf;
        struct Sm8750FastRpcAsyncCancelOut out = { 1u, 0u };
        if (m->ready_count < 8u) {
            struct Sm8750FastRpcAsyncEvent ev = { in->jobId, in->ticket, -ECANCELED, Sm8750FastRpcAsyncCancelled, 10u };
            m->ready[m->ready_count++] = ev;
        }
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    case Sm8750FastRpcMethodAsyncPoll: {
        assert(in_len == sizeof(struct Sm8750FastRpcAsyncPollIn));
        struct Sm8750FastRpcAsyncPollOut out;
        memset(&out, 0, sizeof(out));
        out.count = m->ready_count;
        for (uint32_t i = 0u; i < m->ready_count; ++i) out.events[i] = m->ready[i];
        m->ready_count = 0u;
        memcpy(out_buf, &out, sizeof(out));
        *out_len = sizeof(out);
        return 0;
    }
    default:
        return EINVAL;
    }
}

void test_dspqueue_userspace(void)
{
    async_mock_ctx_t m = {0};
    cdsprpc_transport_t tr = { &m, async_mock_call, NULL };
    cdsprpc_session_t sess;
    assert(cdsprpc_open_with_transport(&sess, &tr) == 0);

    cdsprpc_dspqueue_t q;
    assert(cdsprpc_dspqueue_init(&q, &sess, 0u) == EINVAL);
    assert(cdsprpc_dspqueue_init(&q, &sess, 2u) == 0);

    struct Sm8750FastRpcInvokeIn inv = {0};
    inv.handle = 7u;
    inv.ctrlMapId = 1u;

    cb_stats_t st = {0};
    uint64_t t1 = 0u, t2 = 0u, t3 = 0u;
    assert(cdsprpc_dspqueue_submit(&q, 11u, &inv, on_async_done, &st, &t1) == 0 && t1 == 1u);
    assert(cdsprpc_dspqueue_submit(&q, 11u, &inv, on_async_done, &st, &t2) == EEXIST);
    assert(cdsprpc_dspqueue_submit(&q, 12u, &inv, on_async_done, &st, &t2) == 0 && t2 == 2u);
    /* Backpressure at max_inflight == 2 */
    assert(cdsprpc_dspqueue_submit(&q, 13u, &inv, on_async_done, &st, &t3) == EAGAIN);

    /* Inject DUPLICATE completion for ticket 1 into mock poll ring: callback must fire ONCE. */
    struct Sm8750FastRpcAsyncEvent dup_ev = { 11u, t1, 0, Sm8750FastRpcAsyncOk, 120u };
    m.ready[m.ready_count++] = dup_ev;
    m.ready[m.ready_count++] = dup_ev;
    uint32_t dispatched = 0u;
    assert(cdsprpc_dspqueue_drain(&q, 0u, &dispatched) == 0);
    assert(dispatched == 1u && st.calls == 1u && st.ok_calls == 1u);

    /* Cancel ticket 2 and drain -> exactly 1 cancel callback; second cancel returns ENOENT. */
    assert(cdsprpc_dspqueue_cancel(&q, t2) == 0);
    assert(cdsprpc_dspqueue_drain(&q, 0u, &dispatched) == 0);
    assert(dispatched == 1u && st.calls == 2u && st.cancel_calls == 1u);
    assert(cdsprpc_dspqueue_cancel(&q, t2) == ENOENT);

    /* Submit ticket 3, then disconnect -> exactly 1 disconnect callback, no double flush. */
    assert(cdsprpc_dspqueue_submit(&q, 13u, &inv, on_async_done, &st, &t3) == 0 && t3 == 3u);
    assert(cdsprpc_dspqueue_disconnect(&q, Sm8750FastRpcAsyncDisconnected) == 1u);
    assert(cdsprpc_dspqueue_disconnect(&q, Sm8750FastRpcAsyncDisconnected) == 0u);
    assert(st.calls == 3u && st.disc_calls == 1u);
    assert(cdsprpc_dspqueue_submit(&q, 14u, &inv, on_async_done, &st, &t3) == ENOTCONN);

    cdsprpc_dspqueue_destroy(&q);
    cdsprpc_close(&sess);
}

static uint32_t pack_in_buf(uint8_t *dst, uint32_t at, const void *src, uint32_t len)
{
    dst[at + 0] = (uint8_t)(len & 0xffu);
    dst[at + 1] = (uint8_t)((len >> 8) & 0xffu);
    dst[at + 2] = (uint8_t)((len >> 16) & 0xffu);
    dst[at + 3] = (uint8_t)((len >> 24) & 0xffu);
    at += 4u;
    if (!len) return at;
    at = (at + 7u) & ~7u;
    memcpy(dst + at, src, len);
    return at + len;
}

static uint32_t pack_out_len(uint8_t *dst, uint32_t at, uint32_t len)
{
    dst[at + 0] = (uint8_t)(len & 0xffu);
    dst[at + 1] = (uint8_t)((len >> 8) & 0xffu);
    dst[at + 2] = (uint8_t)((len >> 16) & 0xffu);
    dst[at + 3] = (uint8_t)((len >> 24) & 0xffu);
    return at + 4u;
}

void test_listener_dispatch(void)
{
    char dir_tmpl[] = "/tmp/cdsprpc-listener-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    assert(dir != NULL);
    char path[256];
    snprintf(path, sizeof(path), "%s/liberhai_calc_skel.so", dir);
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    const char body[] = "ELF_V79_CALC_SKEL";
    assert(fwrite(body, 1u, sizeof(body) - 1u, fp) == sizeof(body) - 1u);
    fclose(fp);

    const char *dirs[1] = { dir };
    cdsprpc_listener_core_t core;
    cdsprpc_listener_core_init(&core, dirs, 1u);

    uint8_t inb[512], outb[512];
    uint32_t out_len = 0u;

    /* 1) remotectl_open("apps_std") -> handle 1 */
    memset(inb, 0, sizeof(inb));
    uint32_t at = 0u;
    uint32_t hdr[2] = { 9u, 64u };
    at = pack_in_buf(inb, at, hdr, 8u);
    at = pack_in_buf(inb, at, "apps_std", 9u);
    at = pack_out_len(inb, at, 8u);
    at = pack_out_len(inb, at, 64u);
    assert(cdsprpc_listener_dispatch_blob(&core, 0u, (0u << 24) | (2u << 16) | (2u << 8),
                                          inb, at, outb, sizeof(outb), &out_len) == 0);
    assert(out_len > 8u && outb[8] == 1u);

    /* 2) apps_std fopen_with_env (method 19, 5 in, 1 out) */
    memset(inb, 0, sizeof(inb));
    at = 0u;
    uint32_t dummy = 0u;
    at = pack_in_buf(inb, at, &dummy, 4u);
    at = pack_in_buf(inb, at, "ADSP_LIBRARY_PATH", 18u);
    at = pack_in_buf(inb, at, ";", 2u);
    at = pack_in_buf(inb, at, "liberhai_calc_skel.so", 22u);
    at = pack_in_buf(inb, at, "r", 2u);
    at = pack_out_len(inb, at, 4u);
    assert(cdsprpc_listener_dispatch_blob(&core, 1u, (19u << 24) | (5u << 16) | (1u << 8),
                                          inb, at, outb, sizeof(outb), &out_len) == 0);
    uint32_t fd = (uint32_t)outb[8];
    assert(fd == 1u && core.opens == 1u);

    /* 3) apps_std fread (method 4, 1 in, 2 out) */
    memset(inb, 0, sizeof(inb));
    at = 0u;
    uint32_t rreq[2] = { fd, 17u };
    at = pack_in_buf(inb, at, rreq, 8u);
    at = pack_out_len(inb, at, 8u);
    at = pack_out_len(inb, at, 32u);
    assert(cdsprpc_listener_dispatch_blob(&core, 1u, (4u << 24) | (1u << 16) | (2u << 8),
                                          inb, at, outb, sizeof(outb), &out_len) == 0);
    assert(core.reads == 1u && core.bytes_read == 17u);

    /* 4) apps_std fclose (method 3, 1 in, 0 out) */
    memset(inb, 0, sizeof(inb));
    at = pack_in_buf(inb, 0u, &fd, 4u);
    assert(cdsprpc_listener_dispatch_blob(&core, 1u, (3u << 24) | (1u << 16) | (0u << 8),
                                          inb, at, outb, sizeof(outb), &out_len) == 0);

    /* 5) Reject write mode "w" */
    memset(inb, 0, sizeof(inb));
    at = 0u;
    at = pack_in_buf(inb, at, &dummy, 4u);
    at = pack_in_buf(inb, at, "liberhai_calc_skel.so", 22u);
    at = pack_in_buf(inb, at, "w", 2u);
    at = pack_out_len(inb, at, 4u);
    assert(cdsprpc_listener_dispatch_blob(&core, 1u, (0u << 24) | (3u << 16) | (1u << 8),
                                          inb, at, outb, sizeof(outb), &out_len) != 0);

    /* 6) Extended method 36 (fopen_with_env_fd) must return AEE_EUNSUPPORTED (0x14) so shell falls back to method 19. */
    memset(inb, 0, sizeof(inb));
    at = 0u;
    uint32_t ext36 = 36u;
    at = pack_in_buf(inb, at, &ext36, 4u);
    at = pack_in_buf(inb, at, "ADSP_LIBRARY_PATH", 18u);
    at = pack_in_buf(inb, at, ";", 2u);
    at = pack_in_buf(inb, at, "./liberhai_calc_skel.so", 24u);
    at = pack_in_buf(inb, at, "r", 2u);
    at = pack_out_len(inb, at, 8u);
    assert(cdsprpc_listener_dispatch_blob(&core, 1u, (31u << 24) | (5u << 16) | (1u << 8),
                                          inb, at, outb, sizeof(outb), &out_len) == 0x14);

    /* 7) Leading "./" prefix resolves cleanly inside whitelisted directory. */
    char resolved[CDSPRPC_APPS_STD_PATH_CAP];
    assert(cdsprpc_apps_std_resolve_path(&core.std, "./liberhai_calc_skel.so", resolved, sizeof(resolved)) == 0);

    cdsprpc_listener_core_destroy(&core);
    unlink(path);
    rmdir(dir);
}
