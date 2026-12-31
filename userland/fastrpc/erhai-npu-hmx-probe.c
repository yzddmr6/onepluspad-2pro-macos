/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room SM8750 Hexagon v79 HMX hardware lock & 32x32 FP16 matrix engine
 * probe runner (erhai-npu-hmx-probe) for macOS arm64e.
 */
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "cdsprpc.h"
#include "hexagon_hmx_isa.h"

#define XO_HZ 19200000.0

static uint64_t now_us(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ull + (uint64_t)tv.tv_usec;
}

static uint32_t make_sc(uint32_t method, uint32_t in_n, uint32_t out_n) {
    return (method << 24) | (in_n << 16) | (out_n << 8);
}

static void *read_entire_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    void *buf = NULL;
    if (posix_memalign(&buf, 4096u, ((size_t)sz + 4095u) & ~(size_t)4095u) != 0) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

typedef struct {
    void    *buf;
    size_t   len;
    uint32_t map_id;
} probe_buf_t;

static int probe_buf_alloc(cdsprpc_session_t *s, probe_buf_t *b, size_t len, uint32_t flags) {
    memset(b, 0, sizeof(*b));
    size_t aligned = (len + 4095u) & ~(size_t)4095u;
    if (posix_memalign(&b->buf, 4096u, aligned) != 0) return ENOMEM;
    memset(b->buf, 0, aligned);
    b->len = len;
    struct Sm8750FastRpcMemMapOut mo;
    memset(&mo, 0, sizeof(mo));
    int rc = cdsprpc_mem_map(s, (uint64_t)(uintptr_t)b->buf, (uint64_t)aligned, flags, &mo);
    if (rc != 0) {
        free(b->buf);
        b->buf = NULL;
        return rc;
    }
    b->map_id = mo.mapId;
    return 0;
}

static void probe_buf_free(cdsprpc_session_t *s, probe_buf_t *b) {
    if (b->map_id) cdsprpc_mem_unmap(s, b->map_id);
    free(b->buf);
    memset(b, 0, sizeof(*b));
}

static int run_vtcm_case(cdsprpc_session_t *sess,
                         uint32_t skel_handle,
                         const char *label,
                         uint32_t exec_mode,
                         uint32_t iters,
                         uint32_t flags,
                         const uint16_t *A,
                         const uint16_t *B,
                         const uint16_t *Ref,
                         int verify_ref) {
    probe_buf_t ein_b, ta_b, tb_b, tout_b, eout_b;
    memset(&ein_b, 0, sizeof(ein_b));
    memset(&ta_b, 0, sizeof(ta_b));
    memset(&tb_b, 0, sizeof(tb_b));
    memset(&tout_b, 0, sizeof(tout_b));
    memset(&eout_b, 0, sizeof(eout_b));

    if (probe_buf_alloc(sess, &ein_b, sizeof(erhai_hmx_exec_in_t), SM8750_FASTRPC_MAP_READ) != 0 ||
        probe_buf_alloc(sess, &ta_b, ERHAI_HMX_TILE_BYTES, SM8750_FASTRPC_MAP_READ) != 0 ||
        probe_buf_alloc(sess, &tb_b, ERHAI_HMX_TILE_BYTES, SM8750_FASTRPC_MAP_READ) != 0 ||
        probe_buf_alloc(sess, &tout_b, ERHAI_HMX_TILE_BYTES, SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0 ||
        probe_buf_alloc(sess, &eout_b, sizeof(erhai_hmx_exec_out_t), SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        fprintf(stderr, "[%s] probe_buf_alloc failed\n", label);
        probe_buf_free(sess, &ein_b);
        probe_buf_free(sess, &ta_b);
        probe_buf_free(sess, &tb_b);
        probe_buf_free(sess, &tout_b);
        probe_buf_free(sess, &eout_b);
        return 1;
    }

    erhai_hmx_exec_in_t *ein = (erhai_hmx_exec_in_t *)ein_b.buf;
    ein->exec_mode = exec_mode;
    ein->iters = iters;
    ein->vtcm_bytes = 256u * 1024u;
    ein->flags = flags;
    memcpy(ta_b.buf, A, ERHAI_HMX_TILE_BYTES);
    memcpy(tb_b.buf, B, ERHAI_HMX_TILE_BYTES);

    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut io;
    memset(&inv, 0, sizeof(inv));
    memset(&io, 0, sizeof(io));
    inv.handle = skel_handle;
    inv.sc = make_sc(ERHAI_HMX_METHOD_VTCM_EXEC, 3u, 2u);
    inv.argCount = 5u;
    inv.timeoutMs = 10000u;
    inv.args[0].mapId = ein_b.map_id;  inv.args[0].length = (uint32_t)ein_b.len;
    inv.args[1].mapId = ta_b.map_id;   inv.args[1].length = (uint32_t)ta_b.len;
    inv.args[2].mapId = tb_b.map_id;   inv.args[2].length = (uint32_t)tb_b.len;
    inv.args[3].mapId = tout_b.map_id; inv.args[3].length = (uint32_t)tout_b.len;
    inv.args[4].mapId = eout_b.map_id; inv.args[4].length = (uint32_t)eout_b.len;

    int rc = cdsprpc_invoke(sess, &inv, &io);
    if (rc != 0 || io.dspRet != 0) {
        fprintf(stderr, "[%s] VTCM_EXEC invoke failed rc=%d dspRet=0x%x\n",
                label, rc, (unsigned)io.dspRet);
        rc = 1;
    } else {
        const erhai_hmx_exec_out_t *eo = (const erhai_hmx_exec_out_t *)eout_b.buf;
        const uint16_t *C = (const uint16_t *)tout_b.buf;
        uint32_t bit_mism = 0u;
        float max_abs_err = 0.0f;
        uint32_t nonzero = 0u;
        for (uint32_t i = 0; i < ERHAI_HMX_TILE_ELEMS; ++i) {
            if (C[i] != 0u) nonzero++;
            if (verify_ref && Ref) {
                if (C[i] != Ref[i]) bit_mism++;
                float diff = fabsf(erhai_hmx_fp16_to_f32(C[i]) - erhai_hmx_fp16_to_f32(Ref[i]));
                if (diff > max_abs_err) max_abs_err = diff;
            }
        }
        double hmx_us = ((double)eo->hmx_ticks * 1e6) / XO_HZ;
        double per_iter_us = iters ? (hmx_us / (double)iters) : hmx_us;
        /* 32x32x32 matmul = 65536 FLOPs per tile */
        double tflops = (hmx_us > 0.0 && iters > 0u)
                            ? (((double)iters * 65536.0) / (hmx_us * 1e6))
                            : 0.0;
        printf("\n=== [%s] mode=%u iters=%u flags=0x%x ===\n", label, exec_mode, iters, flags);
        printf("  status=%d power_up=%d hmx_lock=%d hmx_unlock=%d aligned=%u/%u/%u/%u bias0=0x%08x\n",
               eo->status, eo->rc_power_up, eo->rc_hmx_lock, eo->rc_hmx_unlock,
               eo->vtcm_a_aligned, eo->vtcm_b_aligned, eo->vtcm_out_aligned, eo->vtcm_bias_aligned,
               eo->bias_word0);
        printf("  nonzero=%u/1024 bit_mism=%u max_abs_err=%.6f hmx_ticks=%llu (%.2f us, %.4f us/tile, %.3f TFLOPS)\n",
               nonzero, bit_mism, max_abs_err,
               (unsigned long long)eo->hmx_ticks, hmx_us, per_iter_us, tflops);
        if (verify_ref && bit_mism > 0u) {
            printf("  first 8 outputs (got vs ref):");
            for (uint32_t i = 0; i < 8u; ++i) {
                printf(" [%u]=0x%04x(%.3f)/0x%04x(%.3f)",
                       i, C[i], erhai_hmx_fp16_to_f32(C[i]),
                       Ref[i], erhai_hmx_fp16_to_f32(Ref[i]));
            }
            printf("\n");
        }
        if (eo->status != 0) rc = 1;
        else if (verify_ref && max_abs_err > 1e-2f) rc = 1;
    }

    probe_buf_free(sess, &ein_b);
    probe_buf_free(sess, &ta_b);
    probe_buf_free(sess, &tb_b);
    probe_buf_free(sess, &tout_b);
    probe_buf_free(sess, &eout_b);
    return rc;
}

int main(int argc, char **argv) {
    const char *dir = "/var/tmp/npu-n5-2a";
    const char *shell_path = "/var/tmp/npu-n5-1/fastrpc_shell_unsigned_3";
    int step1_only = 0;
    int run_clracc = 0;
    int run_matmul = 0;
    int run_bench = 0;
    int run_blk = 0;
    uint32_t bench_iters = 10000u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) dir = argv[++i];
        else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) shell_path = argv[++i];
        else if (strcmp(argv[i], "--step1") == 0) step1_only = 1;
        else if (strcmp(argv[i], "--clracc") == 0) run_clracc = 1;
        else if (strcmp(argv[i], "--matmul") == 0) run_matmul = 1;
        else if (strcmp(argv[i], "--bench") == 0) run_bench = 1;
        else if (strcmp(argv[i], "--blk") == 0) run_blk = 1;
        else if (strcmp(argv[i], "--all") == 0) {
            run_clracc = 1;
            run_matmul = 1;
            run_bench = 1;
        }
        else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            bench_iters = (uint32_t)strtoul(argv[++i], NULL, 0);
        }
    }
    if (!step1_only && !run_clracc && !run_matmul && !run_bench && !run_blk) {
        step1_only = 1;
    }

    cdsprpc_session_t sess;
    if (cdsprpc_open_iokit(&sess) != 0) {
        fprintf(stderr, "cdsprpc_open_iokit failed\n");
        return 1;
    }

    size_t shell_sz = 0;
    void *shell_buf = read_entire_file(shell_path, &shell_sz);
    if (!shell_buf) {
        fprintf(stderr, "failed to read shell: %s\n", shell_path);
        cdsprpc_close(&sess);
        return 1;
    }

    struct Sm8750FastRpcMemMapOut shell_mo;
    memset(&shell_mo, 0, sizeof(shell_mo));
    uint32_t shell_aligned = (uint32_t)((shell_sz + 4095u) & ~(size_t)4095u);
    if (cdsprpc_mem_map(&sess, (uint64_t)(uintptr_t)shell_buf, (uint64_t)shell_aligned,
                        SM8750_FASTRPC_MAP_READ, &shell_mo) != 0) {
        fprintf(stderr, "cdsprpc_mem_map(shell) failed\n");
        free(shell_buf);
        cdsprpc_close(&sess);
        return 1;
    }
    uint32_t shell_map_id = shell_mo.mapId;

    uint64_t t0 = now_us();
    struct Sm8750FastRpcInitCreateUnsignedOut uo;
    memset(&uo, 0, sizeof(uo));
    int rc = cdsprpc_init_create_unsigned(&sess, Sm8750FastRpcDomainCompute, 2u,
                                          shell_map_id, (uint32_t)shell_sz,
                                          8u * 1024u * 1024u, &uo);
    if (rc != 0 || uo.dspRet != 0) {
        fprintf(stderr, "INIT_CREATE_UNSIGNED failed rc=%d dspRet=0x%x\n", rc, (unsigned)uo.dspRet);
        cdsprpc_mem_unmap(&sess, shell_map_id);
        free(shell_buf);
        cdsprpc_close(&sess);
        return 1;
    }
    printf("[HMX-PROBE] INIT_CREATE_UNSIGNED: client_id=0x%x cb=%u (%llu us)\n",
           uo.clientId, uo.computeCb, (unsigned long long)(now_us() - t0));

    const char *dirs[1] = { dir };
    cdsprpc_listener_t *listener = NULL;
    if (cdsprpc_listener_start(&sess, dirs, 1u, &listener) != 0) {
        fprintf(stderr, "cdsprpc_listener_start failed\n");
        cdsprpc_mem_unmap(&sess, shell_map_id);
        free(shell_buf);
        cdsprpc_close(&sess);
        return 1;
    }

    uint32_t skel_handle = 0;
    char errbuf[256] = {0};
    rc = cdsprpc_remotectl_open(&sess,
                                "file:///liberhai_hmx_probe_skel.so?erhai_hmx_probe_skel_handle_invoke&_modver=1.0",
                                &skel_handle, errbuf, sizeof(errbuf));
    if (rc != 0) {
        fprintf(stderr, "remotectl_open(liberhai_hmx_probe_skel.so) failed rc=%d err=%s\n", rc, errbuf);
        cdsprpc_listener_stop(listener);
        cdsprpc_mem_unmap(&sess, shell_map_id);
        free(shell_buf);
        cdsprpc_close(&sess);
        return 1;
    }
    printf("[HMX-PROBE] remotectl_open(liberhai_hmx_probe_skel.so): handle=0x%x\n", skel_handle);

    /* Step 1: Hardware Lock & Power Probe */
    probe_buf_t out_b;
    if (probe_buf_alloc(&sess, &out_b, sizeof(erhai_hmx_probe_out_t),
                        SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE) != 0) {
        fprintf(stderr, "probe_buf_alloc(out_b) failed\n");
        rc = 1;
        goto cleanup;
    }

    struct Sm8750FastRpcInvokeIn inv;
    struct Sm8750FastRpcInvokeOut io;
    memset(&inv, 0, sizeof(inv));
    memset(&io, 0, sizeof(io));
    inv.handle = skel_handle;
    inv.sc = make_sc(ERHAI_HMX_METHOD_HW_PROBE, 0u, 1u);
    inv.argCount = 1u;
    inv.timeoutMs = 10000u;
    inv.args[0].mapId = out_b.map_id;
    inv.args[0].length = (uint32_t)out_b.len;
    rc = cdsprpc_invoke(&sess, &inv, &io);
    if (rc != 0 || io.dspRet != 0) {
        fprintf(stderr, "HW_PROBE invoke failed rc=%d dspRet=0x%x\n", rc, (unsigned)io.dspRet);
        probe_buf_free(&sess, &out_b);
        rc = 1;
        goto cleanup;
    }

    const erhai_hmx_probe_out_t *p = (const erhai_hmx_probe_out_t *)out_b.buf;
    printf("\n=== [STEP 1] SM8750 Unsigned UserPD HMX Power & Lock ===\n");
    printf("  abi_version        = %u\n", p->abi_version);
    printf("  sym_mask           = 0x%04x\n", p->sym_mask);
    printf("  HAP_power_set(HMX) : power_up=%d (0x%x)  power_down=%d (0x%x)\n",
           p->rc_power_up, (unsigned)p->rc_power_up, p->rc_power_down, (unsigned)p->rc_power_down);
    printf("  hmx_clk_limit      : rc=%d (0x%x)  limit=%u\n",
           p->rc_clk_query, (unsigned)p->rc_clk_query, p->hmx_clk_limit);
    printf("  compute_resource   : attr_init=%d set_hmx=%d set_vtcm=%d ctx_id=0x%x vtcm_ptr=0x%08x\n",
           p->rc_attr_init, p->rc_set_hmx, p->rc_set_vtcm, p->cr_ctx_id, p->vtcm_ptr_lo);
    printf("  cr_hmx_lock/unlock : lock=%d unlock=%d | lock2=%d unlock2=%d | release=%d\n",
           p->rc_cr_hmx_lock, p->rc_cr_hmx_unlock, p->rc_cr_hmx_lock2, p->rc_cr_hmx_unlock2, p->rc_cr_release);
    printf("  qurt_hmx_lock      : lock=%d unlock=%d\n",
           p->rc_qurt_hmx_lock, p->rc_qurt_hmx_unlock);
    probe_buf_free(&sess, &out_b);

    /* Prepare test matrices: Identity I, asymmetric B, full-rank small A */
    uint16_t I_mat[ERHAI_HMX_TILE_ELEMS];
    uint16_t B_mat[ERHAI_HMX_TILE_ELEMS];
    uint16_t A_mat[ERHAI_HMX_TILE_ELEMS];
    uint16_t Ref_AB[ERHAI_HMX_TILE_ELEMS];
    for (uint32_t i = 0; i < 32u; ++i) {
        for (uint32_t j = 0; j < 32u; ++j) {
            I_mat[i * 32u + j] = (i == j) ? ERHAI_HMX_FP16_ONE : ERHAI_HMX_FP16_ZERO;
            /* Exact binary fractions for bit-exact FP16 verification */
            float bv = (float)(((int)(i % 5u) - 2) * 0.5f + (float)(j % 4u) * 0.25f);
            float av = (float)(((int)((i + j) % 3u) - 1) * 0.5f + (i == j ? 1.0f : 0.0f));
            B_mat[i * 32u + j] = erhai_hmx_f32_to_fp16(bv);
            A_mat[i * 32u + j] = erhai_hmx_f32_to_fp16(av);
        }
    }
    erhai_hmx_ref_matmul_fp16_32x32(A_mat, B_mat, Ref_AB);

    /* Safe plumbing check */
    rc = run_vtcm_case(&sess, skel_handle, "STEP 1B: VTCM Plumbing (Ref I*B=B)",
                       ERHAI_HMX_EXEC_PLUMBING, 1u, 0u, I_mat, B_mat, B_mat, 1);
    if (rc != 0) goto cleanup;

    if (run_clracc) {
        rc = run_vtcm_case(&sess, skel_handle, "STEP 2A: HMX mxclracc.hf",
                           ERHAI_HMX_EXEC_CLRACC_ONLY, 16u, 0u, I_mat, B_mat, NULL, 0);
        if (rc != 0) goto cleanup;
    }

    if (run_matmul) {
        rc = run_vtcm_case(&sess, skel_handle, "STEP 2B: HMX FP16 32x32 I * B == B (:deep)",
                           ERHAI_HMX_EXEC_FP16_DEEP, 1u, 0u, I_mat, B_mat, B_mat, 1);
        if (rc != 0) goto cleanup;

        rc = run_vtcm_case(&sess, skel_handle, "STEP 2C: HMX FP16 32x32 A * B == C (:deep)",
                           ERHAI_HMX_EXEC_FP16_DEEP, 1u, 0u, A_mat, B_mat, Ref_AB, 1);
        if (rc != 0) goto cleanup;
    }

    if (run_blk) {
        rc = run_vtcm_case(&sess, skel_handle, "STEP 2D: HMX FP16 32x32 I * B == B (blk)",
                           ERHAI_HMX_EXEC_FP16_BLK, 1u, 0u, I_mat, B_mat, B_mat, 1);
        if (rc != 0) goto cleanup;
    }

    if (run_bench) {
        rc = run_vtcm_case(&sess, skel_handle, "STEP 3A: HMX FP16 End-to-End Tile Latency",
                           ERHAI_HMX_EXEC_FP16_DEEP, bench_iters, 0u, A_mat, B_mat, Ref_AB, 1);
        if (rc != 0) goto cleanup;

        rc = run_vtcm_case(&sess, skel_handle, "STEP 3B: HMX FP16 Sustained MAC Throughput",
                           ERHAI_HMX_EXEC_FP16_MACLOOP, bench_iters, 0u, I_mat, B_mat, NULL, 0);
        if (rc != 0) goto cleanup;
    }

cleanup:
    if (skel_handle) cdsprpc_remotectl_close(&sess, skel_handle);
    cdsprpc_listener_stop(listener);
    cdsprpc_mem_unmap(&sess, shell_map_id);
    free(shell_buf);
    cdsprpc_close(&sess);
    if (rc == 0) printf("\nerhai-npu-hmx-probe: PASS\n");
    return rc;
}
