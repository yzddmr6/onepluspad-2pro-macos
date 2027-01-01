/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Shared binary IPC protocol between erhai-npud (persistent single-UserPD
 * SM8750 CDSP daemon) and local clients (erhai-npu-ctl, vision/LLM tools).
 */
#pragma once

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "erhai_llm_abi.h"
#include "erhai_mil_graph.h"
#include "erhai_ml_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ERHAI_NPUD_MAGIC         0x4455504Eu /* "NPUD" */
#define ERHAI_NPUD_PROTO_VERSION 1u
#define ERHAI_NPUD_DEFAULT_SOCK  "/var/tmp/erhai-npud.sock"
#define ERHAI_NPUD_MAX_PAYLOAD   (128u * 1024u * 1024u)

enum {
    ERHAI_NPUD_OP_PING                 = 1u,
    ERHAI_NPUD_OP_STATUS               = 2u,
    ERHAI_NPUD_OP_VISION_OP            = 3u,
    ERHAI_NPUD_OP_LLM_GEMV             = 4u,
    ERHAI_NPUD_OP_LLM_PREFILL_DECODE   = 5u,
    ERHAI_NPUD_OP_IOSURFACE_OP         = 6u,
    ERHAI_NPUD_OP_LLM_LOAD_MODEL       = 7u,
    ERHAI_NPUD_OP_LLM_UNLOAD_MODEL     = 8u,
    ERHAI_NPUD_OP_GRAPH_COMPILE        = 9u,
    ERHAI_NPUD_OP_GRAPH_EVAL_IOSURFACE = 10u,
    ERHAI_NPUD_OP_GRAPH_UNLOAD         = 11u,
    ERHAI_NPUD_OP_CNN_LOAD             = 12u,
    ERHAI_NPUD_OP_CNN_EVAL             = 13u,
    ERHAI_NPUD_OP_CNN_UNLOAD           = 14u,
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t opcode;
    uint32_t flags;
    uint32_t req_id;
    uint32_t payload_len;
} erhai_npud_req_hdr_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t opcode;
    int32_t  status;
    uint32_t req_id;
    uint32_t payload_len;
} erhai_npud_resp_hdr_t;

typedef struct {
    uint32_t abi_version;
    uint32_t mock_mode;
    uint64_t userpd_boot_us;
    uint64_t uptime_ms;
} erhai_npud_ping_resp_t;

typedef struct {
    uint32_t abi_version;
    uint32_t mock_mode;
    uint32_t cdsp_online;
    uint32_t userpd_client_id;
    uint32_t compute_cb;
    uint32_t llm_loaded;
    uint32_t ml_loaded;
    uint32_t boost_active;
    uint32_t perf_level;
    uint32_t active_clients;
    uint32_t active_mappings;
    uint32_t active_graphs;
    uint32_t vtcm_bytes;
    uint64_t userpd_boot_us;
    uint64_t uptime_ms;
    uint64_t total_requests;
    uint64_t failed_requests;
    uint64_t client_disconnects;
    uint64_t idle_downclock_count;
    double   est_mhz;
} erhai_npud_status_t;

/* VISION_OP request header (followed by in0, in1, in2 raw bytes). */
typedef struct {
    uint32_t ml_method;
    uint32_t in0_len;
    uint32_t in1_len;
    uint32_t in2_len;
    uint32_t out_len;
    uint32_t reserved;
    union {
        erhai_ml_gemm_params_t       gemm;
        erhai_ml_conv_dw3x3_params_t dw3x3;
        erhai_ml_conv_pw1x1_params_t pw1x1;
    } params;
} erhai_npud_vision_req_t;

/* VISION_OP response header (followed by out raw bytes). */
typedef struct {
    erhai_ml_stats_t stats;
    uint64_t         wall_us;
    uint32_t         out_len;
    uint32_t         reserved;
} erhai_npud_vision_resp_t;

/* LLM_GEMV request header (followed by weight bytes, then x vector bytes). */
typedef struct {
    erhai_llm_gemv_cfg_t cfg;
    uint32_t             w_len;
    uint32_t             x_len;
} erhai_npud_llm_gemv_req_t;

/* LLM_GEMV response header (followed by y output bytes). */
typedef struct {
    erhai_llm_gemv_stats_t stats;
    uint64_t               wall_us;
    uint32_t               y_len;
    uint32_t               reserved;
} erhai_npud_llm_gemv_resp_t;

/* LLM_LOAD_MODEL request header (followed by attn, ffn, norms bytes). */
typedef struct {
    uint32_t attn_len;
    uint32_t ffn_len;
    uint32_t norms_len;
    uint32_t kv_bytes;
    uint32_t max_hidden_bytes;
    uint32_t reserved;
} erhai_npud_llm_load_req_t;

typedef struct {
    uint32_t model_id;
    uint32_t mapped_buffers;
    uint64_t mapped_bytes;
} erhai_npud_llm_load_resp_t;

typedef struct {
    uint32_t model_id;
    uint32_t reserved;
} erhai_npud_llm_unload_req_t;

/*
 * LLM_PREFILL_DECODE request header:
 * - If model_id != 0: payload carries only hidden[hidden_len]; daemon uses
 *   the client's mapped attn/ffn/norms/kv buffers (reset_kv=1 zeroes KV).
 * - If model_id == 0: stateless payload carries attn, ffn, norms, hidden, kv.
 */
typedef struct {
    uint32_t             model_id;
    uint32_t             reset_kv;
    erhai_llm_step_cfg_t cfg;
    uint32_t             attn_len;
    uint32_t             ffn_len;
    uint32_t             norms_len;
    uint32_t             hidden_len;
    uint32_t             kv_len;
    uint32_t             reserved;
} erhai_npud_llm_step_req_t;

/* LLM_PREFILL_DECODE response header (followed by updated hidden bytes). */
typedef struct {
    erhai_llm_step_stats_t stats;
    uint64_t               wall_us;
    uint32_t               hidden_len;
    uint32_t               reserved;
} erhai_npud_llm_step_resp_t;

/*
 * IOSURFACE_OP request header (zero-copy via macOS global IOSurfaceID):
 * - in_surface_id and out_surface_id are looked up with IOSurfaceLookup().
 * - weight_surface_id may be non-zero (zero-copy weights) or 0 (inline weights).
 * - Optional inline payload: [inline_weights if weight_surface_id==0][bias].
 */
typedef struct {
    uint32_t ml_method;
    uint32_t in_surface_id;
    uint32_t weight_surface_id;
    uint32_t out_surface_id;
    uint32_t in_len;
    uint32_t weight_len;
    uint32_t bias_len;
    uint32_t out_len;
    union {
        erhai_ml_gemm_params_t       gemm;
        erhai_ml_conv_dw3x3_params_t dw3x3;
        erhai_ml_conv_pw1x1_params_t pw1x1;
    } params;
} erhai_npud_iosurface_req_t;

typedef struct {
    erhai_ml_stats_t stats;
    uint64_t         wall_us;
    uint32_t         zero_copy_mapped;
    uint32_t         in_surf_bytes;
    uint32_t         out_surf_bytes;
    uint32_t         reserved;
} erhai_npud_iosurface_resp_t;

/*
 * GRAPH_COMPILE request header (followed by ir_len bytes, then weights_len bytes).
 */
typedef struct {
    uint32_t             ir_format;   /* ERHAI_MIL_FMT_* */
    uint32_t             ir_len;
    uint32_t             weights_len;
    uint32_t             flags;
    erhai_mil_gate_cfg_t gate;
} erhai_npud_graph_compile_req_t;

typedef struct {
    uint32_t                   graph_id;
    uint32_t                   mapped_buffers;
    uint64_t                   mapped_bytes;
    erhai_mil_compile_report_t report;
} erhai_npud_graph_compile_resp_t;

/*
 * GRAPH_EVAL_IOSURFACE request header:
 * - Non-zero in_surface_ids[i] / out_surface_ids[i] are looked up via macOS
 *   IOSurfaceLookup() and mapped zero-copy into CDSP SMMU.
 * - Zero surface IDs use inline IPC payload bytes (for --mock host tests or
 *   non-IOSurface callers): payload carries concatenated inline input bytes.
 */
typedef struct {
    uint32_t graph_id;
    uint32_t flags; /* ERHAI_MIL_EVAL_FLAG_* */
    uint32_t num_inputs;
    uint32_t num_outputs;
    uint32_t in_surface_ids[ERHAI_MIL_MAX_IO];
    uint32_t out_surface_ids[ERHAI_MIL_MAX_IO];
    uint32_t in_lens[ERHAI_MIL_MAX_IO];
    uint32_t out_lens[ERHAI_MIL_MAX_IO];
} erhai_npud_graph_eval_req_t;

/* GRAPH_EVAL_IOSURFACE response header (followed by inline output bytes if any). */
typedef struct {
    erhai_mil_eval_stats_t stats;
    uint32_t               zero_copy_surfaces;
    uint32_t               inline_out_bytes;
} erhai_npud_graph_eval_resp_t;

typedef struct {
    uint32_t graph_id;
    uint32_t reserved;
} erhai_npud_graph_unload_req_t;

#define ERHAI_NPUD_CNN_SHM_NAME_MAX 32u
#define ERHAI_NPUD_CNN_FLAG_USE_SHM (1u << 0)

typedef struct {
    erhai_ml_cnn_plan_t plan;
    uint32_t            weights_len;
    uint32_t            reserved;
} erhai_npud_cnn_load_req_t;

typedef struct {
    uint32_t cnn_id;
    uint32_t shm_flags;    /* ERHAI_NPUD_CNN_FLAG_USE_SHM when POSIX SHM is active */
    uint64_t mapped_bytes;
    uint32_t shm_size;     /* total SHM size in bytes */
    uint32_t shm_in_off;   /* byte offset of input FP16 buffer in SHM */
    uint32_t shm_out_off;  /* byte offset of output FP16 buffer in SHM */
    uint32_t reserved;
    char     shm_name[ERHAI_NPUD_CNN_SHM_NAME_MAX];
} erhai_npud_cnn_load_resp_t;

typedef struct {
    uint32_t cnn_id;
    uint32_t in_surface_id;
    uint32_t out_surface_id;
    uint32_t out_stride_bytes;
    uint32_t flags;        /* ERHAI_NPUD_CNN_FLAG_USE_SHM */
    uint32_t reserved;
} erhai_npud_cnn_eval_req_t;

typedef struct {
    erhai_ml_stats_t stats;
    uint64_t         wall_us;
} erhai_npud_cnn_eval_resp_t;

typedef struct {
    uint32_t cnn_id;
    uint32_t reserved;
} erhai_npud_cnn_unload_req_t;

static inline int erhai_npud_read_full(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static inline int erhai_npud_write_full(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static inline int erhai_npud_validate_req_hdr(const erhai_npud_req_hdr_t *h) {
    if (!h) return EINVAL;
    if (h->magic != ERHAI_NPUD_MAGIC) return EPROTO;
    if (h->version != ERHAI_NPUD_PROTO_VERSION) return EPROTONOSUPPORT;
    if (h->payload_len > ERHAI_NPUD_MAX_PAYLOAD) return EMSGSIZE;
    return 0;
}

static inline int erhai_npud_connect(const char *sock_path) {
    if (!sock_path || !sock_path[0]) sock_path = ERHAI_NPUD_DEFAULT_SOCK;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1u);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

static inline int erhai_npud_send_req(int fd, uint32_t opcode, uint32_t req_id,
                                      const void *payload, uint32_t payload_len) {
    erhai_npud_req_hdr_t hdr;
    hdr.magic = ERHAI_NPUD_MAGIC;
    hdr.version = ERHAI_NPUD_PROTO_VERSION;
    hdr.opcode = opcode;
    hdr.flags = 0u;
    hdr.req_id = req_id;
    hdr.payload_len = payload_len;
    if (erhai_npud_write_full(fd, &hdr, sizeof(hdr)) != 0) return -1;
    if (payload_len > 0u && payload) {
        if (erhai_npud_write_full(fd, payload, payload_len) != 0) return -1;
    }
    return 0;
}

static inline int erhai_npud_send_resp(int fd, uint32_t opcode, uint32_t req_id,
                                       int32_t status, const void *payload, uint32_t payload_len) {
    erhai_npud_resp_hdr_t hdr;
    hdr.magic = ERHAI_NPUD_MAGIC;
    hdr.version = ERHAI_NPUD_PROTO_VERSION;
    hdr.opcode = opcode;
    hdr.status = status;
    hdr.req_id = req_id;
    hdr.payload_len = payload_len;
    if (erhai_npud_write_full(fd, &hdr, sizeof(hdr)) != 0) return -1;
    if (payload_len > 0u && payload) {
        if (erhai_npud_write_full(fd, payload, payload_len) != 0) return -1;
    }
    return 0;
}

static inline int erhai_npud_recv_resp(int fd, erhai_npud_resp_hdr_t *out_hdr,
                                       uint8_t **out_payload) {
    if (out_payload) *out_payload = NULL;
    if (erhai_npud_read_full(fd, out_hdr, sizeof(*out_hdr)) != 0) return -1;
    if (out_hdr->magic != ERHAI_NPUD_MAGIC ||
        out_hdr->version != ERHAI_NPUD_PROTO_VERSION ||
        out_hdr->payload_len > ERHAI_NPUD_MAX_PAYLOAD) {
        errno = EPROTO;
        return -1;
    }
    if (out_hdr->payload_len > 0u) {
        uint8_t *buf = (uint8_t *)malloc(out_hdr->payload_len);
        if (!buf) return -1;
        if (erhai_npud_read_full(fd, buf, out_hdr->payload_len) != 0) {
            free(buf);
            return -1;
        }
        if (out_payload) *out_payload = buf;
        else free(buf);
    }
    return 0;
}

#ifdef __cplusplus
}
#endif
