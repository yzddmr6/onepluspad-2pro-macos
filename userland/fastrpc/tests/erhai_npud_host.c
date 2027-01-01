/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan/UBSan test for erhai-npud (--mock) & erhai-npu-ctl:
 * protocol validation, malformed packet rejection, truncated stream handling,
 * multi-client concurrency, kill -9 disconnect reclaim, GGUF load/decode,
 * idle downclock + wake-on-demand, and SIGTERM graceful exit.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../erhai_npud_proto.h"

static void sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
}

static int query_status(const char *sock, erhai_npud_status_t *out) {
    int fd = erhai_npud_connect(sock);
    if (fd < 0) return -1;
    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    int rc = -1;
    if (erhai_npud_send_req(fd, ERHAI_NPUD_OP_STATUS, 1u, NULL, 0u) == 0 &&
        erhai_npud_recv_resp(fd, &rh, &pl) == 0 && rh.status == 0 &&
        rh.payload_len == sizeof(*out)) {
        memcpy(out, pl, sizeof(*out));
        rc = 0;
    }
    free(pl);
    close(fd);
    return rc;
}

static void test_header_validation(void) {
    erhai_npud_req_hdr_t h;
    memset(&h, 0, sizeof(h));
    assert(erhai_npud_validate_req_hdr(NULL) == EINVAL);

    h.magic = 0x12345678u;
    h.version = ERHAI_NPUD_PROTO_VERSION;
    assert(erhai_npud_validate_req_hdr(&h) == EPROTO);

    h.magic = ERHAI_NPUD_MAGIC;
    h.version = 99u;
    assert(erhai_npud_validate_req_hdr(&h) == EPROTONOSUPPORT);

    h.version = ERHAI_NPUD_PROTO_VERSION;
    h.payload_len = ERHAI_NPUD_MAX_PAYLOAD + 1u;
    assert(erhai_npud_validate_req_hdr(&h) == EMSGSIZE);

    h.payload_len = 64u;
    assert(erhai_npud_validate_req_hdr(&h) == 0);
}

static void test_malformed_packets(const char *sock) {
    /* 1. Bad magic */
    {
        int fd = erhai_npud_connect(sock);
        assert(fd >= 0);
        erhai_npud_req_hdr_t h = { 0xdeadbeefu, ERHAI_NPUD_PROTO_VERSION, ERHAI_NPUD_OP_PING, 0u, 1u, 0u };
        assert(erhai_npud_write_full(fd, &h, sizeof(h)) == 0);
        erhai_npud_resp_hdr_t rh;
        uint8_t *pl = NULL;
        assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
        assert(rh.status == EPROTO);
        free(pl);
        close(fd);
    }
    /* 2. Bad version */
    {
        int fd = erhai_npud_connect(sock);
        assert(fd >= 0);
        erhai_npud_req_hdr_t h = { ERHAI_NPUD_MAGIC, 42u, ERHAI_NPUD_OP_PING, 0u, 2u, 0u };
        assert(erhai_npud_write_full(fd, &h, sizeof(h)) == 0);
        erhai_npud_resp_hdr_t rh;
        uint8_t *pl = NULL;
        assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
        assert(rh.status == EPROTONOSUPPORT);
        free(pl);
        close(fd);
    }
    /* 3. Oversized payload */
    {
        int fd = erhai_npud_connect(sock);
        assert(fd >= 0);
        erhai_npud_req_hdr_t h = { ERHAI_NPUD_MAGIC, ERHAI_NPUD_PROTO_VERSION, ERHAI_NPUD_OP_PING, 0u, 3u,
                                   ERHAI_NPUD_MAX_PAYLOAD + 1u };
        assert(erhai_npud_write_full(fd, &h, sizeof(h)) == 0);
        erhai_npud_resp_hdr_t rh;
        uint8_t *pl = NULL;
        assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
        assert(rh.status == EMSGSIZE);
        free(pl);
        close(fd);
    }
    /* 4. Unknown opcode + truncated VISION_OP on same persistent connection */
    {
        int fd = erhai_npud_connect(sock);
        assert(fd >= 0);
        erhai_npud_resp_hdr_t rh;
        uint8_t *pl = NULL;
        assert(erhai_npud_send_req(fd, 999u, 4u, NULL, 0u) == 0);
        assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
        assert(rh.status == ENOTSUP);
        free(pl);

        uint8_t tiny[4] = { 1, 2, 3, 4 };
        assert(erhai_npud_send_req(fd, ERHAI_NPUD_OP_VISION_OP, 5u, tiny, sizeof(tiny)) == 0);
        assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
        assert(rh.status == EINVAL);
        free(pl);

        erhai_npud_iosurface_req_t ireq;
        memset(&ireq, 0, sizeof(ireq));
        assert(erhai_npud_send_req(fd, ERHAI_NPUD_OP_IOSURFACE_OP, 6u, &ireq, (uint32_t)sizeof(ireq)) == 0);
        assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
        assert(rh.status == EINVAL);
        free(pl);
        close(fd);
    }
    /* 5. Truncated stream mid-payload (abrupt EOF) */
    {
        int fd = erhai_npud_connect(sock);
        assert(fd >= 0);
        erhai_npud_req_hdr_t h = { ERHAI_NPUD_MAGIC, ERHAI_NPUD_PROTO_VERSION, ERHAI_NPUD_OP_VISION_OP, 0u, 7u, 1024u };
        assert(erhai_npud_write_full(fd, &h, sizeof(h)) == 0);
        uint8_t partial[8] = { 0 };
        assert(erhai_npud_write_full(fd, partial, sizeof(partial)) == 0);
        close(fd);
    }
}

static void test_idle_downclock_and_wake(const char *sock) {
    /* Wait > 250 ms idle threshold so idle monitor downclocks CDSP. */
    erhai_npud_status_t st;
    int downclocked = 0;
    for (int i = 0; i < 20; ++i) {
        sleep_ms(50u); /* 50 ms poll for 250 ms idle downclock */
        assert(query_status(sock, &st) == 0);
        if (st.idle_downclock_count >= 1u && st.boost_active == 0u) {
            downclocked = 1;
            break;
        }
    }
    assert(downclocked == 1);

    /* Send a VISION_OP CAP_PROBE to trigger on-demand wake back to Turbo. */
    int fd = erhai_npud_connect(sock);
    assert(fd >= 0);
    erhai_npud_vision_req_t vreq;
    memset(&vreq, 0, sizeof(vreq));
    vreq.ml_method = ERHAI_ML_METHOD_CAP_PROBE;
    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    assert(erhai_npud_send_req(fd, ERHAI_NPUD_OP_VISION_OP, 700u, &vreq, (uint32_t)sizeof(vreq)) == 0);
    assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
    assert(rh.status == 0);
    free(pl);
    close(fd);

    assert(query_status(sock, &st) == 0);
    assert(st.boost_active == 1u);
}

static void test_cnn_hmx_shm(const char *sock) {
    const uint32_t H = 8u, W = 8u, W_pad = 64u, C0 = 3u, C1 = 16u, Cout = 4u;
    erhai_ml_cnn_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.H = H; plan.W = W; plan.W_pad = W_pad; plan.max_C = C1; plan.out_elems = Cout;
    plan.num_threads = 6u; plan.num_layers = 4u;

    uint32_t off = 0u;
    uint32_t w1_off = off; off += C1 * C0 * 9u * 2u; off = (off + 3u) & ~3u;
    uint32_t fc_w_off = off; off += Cout * C1 * 4u;
    uint32_t fc_b_off = off; off += Cout * 4u;

    plan.layers[0].op = ERHAI_ML_CNN_OP_CONV3X3_F16;
    plan.layers[0].Cin = C0; plan.layers[0].Cout = C1; plan.layers[0].fused_relu = 1u; plan.layers[0].w_off = w1_off;
    plan.layers[1].op = ERHAI_ML_CNN_OP_GAP_F16;
    plan.layers[1].Cin = C1; plan.layers[1].Cout = C1;
    plan.layers[2].op = ERHAI_ML_CNN_OP_FC_F32;
    plan.layers[2].Cin = C1; plan.layers[2].Cout = Cout; plan.layers[2].has_bias = 1u;
    plan.layers[2].w_off = fc_w_off; plan.layers[2].b_off = fc_b_off;
    plan.layers[3].op = ERHAI_ML_CNN_OP_SOFTMAX_F32;
    plan.layers[3].Cin = Cout; plan.layers[3].Cout = Cout;

    size_t lreq_sz = sizeof(erhai_npud_cnn_load_req_t) + off;
    uint8_t *lreq_buf = (uint8_t *)calloc(lreq_sz, 1u);
    assert(lreq_buf != NULL);
    erhai_npud_cnn_load_req_t lreq;
    memset(&lreq, 0, sizeof(lreq));
    lreq.plan = plan;
    lreq.weights_len = off;
    memcpy(lreq_buf, &lreq, sizeof(lreq));
    /* Non-zero FP16 weights and biases */
    uint16_t *w1 = (uint16_t *)(lreq_buf + sizeof(lreq) + w1_off);
    for (uint32_t i = 0u; i < C1 * C0 * 9u; ++i) w1[i] = 0x2c00u; /* 0.0625 */
    float *fc_w = (float *)(lreq_buf + sizeof(lreq) + fc_w_off);
    for (uint32_t i = 0u; i < Cout * C1; ++i) fc_w[i] = 0.1f;
    float *fc_b = (float *)(lreq_buf + sizeof(lreq) + fc_b_off);
    for (uint32_t o = 0u; o < Cout; ++o) fc_b[o] = 0.1f * (float)o;

    int fd = erhai_npud_connect(sock);
    assert(fd >= 0);
    erhai_npud_resp_hdr_t rh;
    uint8_t *pl = NULL;
    assert(erhai_npud_send_req(fd, ERHAI_NPUD_OP_CNN_LOAD, 800u, lreq_buf, (uint32_t)lreq_sz) == 0);
    free(lreq_buf);
    assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
    assert(rh.status == 0 && rh.payload_len >= sizeof(erhai_npud_cnn_load_resp_t));
    erhai_npud_cnn_load_resp_t lresp;
    memcpy(&lresp, pl, sizeof(lresp));
    free(pl);
    assert(lresp.cnn_id != 0u);
    assert((lresp.shm_flags & ERHAI_NPUD_CNN_FLAG_USE_SHM) != 0u);
    assert(lresp.shm_name[0] == '/');
    assert(lresp.shm_size > 0u);

    int sfd = shm_open(lresp.shm_name, O_RDWR, 0);
    assert(sfd >= 0);
    void *sbase = mmap(NULL, lresp.shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    assert(sbase != MAP_FAILED);
    uint16_t *in_p = (uint16_t *)((uint8_t *)sbase + lresp.shm_in_off);
    for (uint32_t i = 0u; i < C0 * H * W; ++i) in_p[i] = 0x3800u; /* 0.5 */

    erhai_npud_cnn_eval_req_t ereq;
    memset(&ereq, 0, sizeof(ereq));
    ereq.cnn_id = lresp.cnn_id;
    ereq.flags = ERHAI_NPUD_CNN_FLAG_USE_SHM;
    assert(erhai_npud_send_req(fd, ERHAI_NPUD_OP_CNN_EVAL, 801u, &ereq, (uint32_t)sizeof(ereq)) == 0);
    assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
    assert(rh.status == 0 && rh.payload_len == sizeof(erhai_npud_cnn_eval_resp_t));
    erhai_npud_cnn_eval_resp_t eresp;
    memcpy(&eresp, pl, sizeof(eresp));
    free(pl);
    assert(eresp.stats.used_hmx == 1u);
    assert(eresp.stats.hmx_tiles > 0u);

    const uint16_t *out_p = (const uint16_t *)((const uint8_t *)sbase + lresp.shm_out_off);
    assert(out_p[Cout - 1u] > out_p[0]);
    munmap(sbase, lresp.shm_size);
    close(sfd);

    erhai_npud_cnn_unload_req_t ureq = { lresp.cnn_id, 0u };
    assert(erhai_npud_send_req(fd, ERHAI_NPUD_OP_CNN_UNLOAD, 802u, &ureq, (uint32_t)sizeof(ureq)) == 0);
    assert(erhai_npud_recv_resp(fd, &rh, &pl) == 0);
    assert(rh.status == 0);
    free(pl);
    close(fd);

    erhai_npud_status_t st;
    assert(query_status(sock, &st) == 0);
    assert(st.active_mappings == 0u);
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <erhai-npud> <erhai-npu-ctl> <sock_path>\n", argv[0]);
        return 2;
    }
    const char *npud_bin = argv[1];
    const char *ctl_bin = argv[2];
    const char *sock = argv[3];

    test_header_validation();

    unlink(sock);
    pid_t daemon_pid = fork();
    assert(daemon_pid >= 0);
    if (daemon_pid == 0) {
        execl(npud_bin, npud_bin, "--mock", "--socket", sock, "--idle-ms", "250", (char *)NULL);
        _exit(127);
    }

    int ready = 0;
    for (int i = 0; i < 60; ++i) {
        int fd = erhai_npud_connect(sock);
        if (fd >= 0) {
            close(fd);
            ready = 1;
            break;
        }
        sleep_ms(50u); /* 50 ms wait for mock daemon listen socket */
    }
    assert(ready == 1);

    test_malformed_packets(sock);

    /* Run erhai-npu-ctl end-to-end suite (status, vision, concurrency, kill-9, GGUF). */
    pid_t ctl_pid = fork();
    assert(ctl_pid >= 0);
    if (ctl_pid == 0) {
        execl(ctl_bin, ctl_bin,
              "--socket", sock,
              "--status",
              "--vision",
              "--concurrency", "4",
              "--iters", "3",
              "--kill-test",
              "--gguf-synth", "tiny",
              "--prefill", "4",
              "--decode", "2",
              (char *)NULL);
        _exit(127);
    }
    int ctl_status = 0;
    assert(waitpid(ctl_pid, &ctl_status, 0) == ctl_pid);
    assert(WIFEXITED(ctl_status) && WEXITSTATUS(ctl_status) == 0);

    test_cnn_hmx_shm(sock);
    test_idle_downclock_and_wake(sock);

    /* Graceful SIGTERM shutdown and socket cleanup verification. */
    assert(kill(daemon_pid, SIGTERM) == 0);
    int d_status = 0;
    assert(waitpid(daemon_pid, &d_status, 0) == daemon_pid);
    assert(WIFEXITED(d_status) && WEXITSTATUS(d_status) == 0);

    struct stat sb;
    assert(stat(sock, &sb) != 0);

    printf("erhai_npud_host: ALL PASS\n");
    return 0;
}
