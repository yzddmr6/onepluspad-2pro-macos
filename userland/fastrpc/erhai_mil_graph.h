/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room MIL / Espresso lightweight graph parser, subgraph partitioner,
 * accuracy-gated executor, and CPU reference runtime for SM8750 Hexagon CDSP.
 *
 * Designed for N6-2 (erhai-npud zero-copy IOSurface offload) with a standard
 * C API ready for direct forwarding from N6-3 (virtual ANE IOUserClient).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "erhai_llm_abi.h"
#include "erhai_ml_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ERHAI_MIL_ABI_VERSION      1u
#define ERHAI_MIL_BIN_MAGIC        0x4C494D45u /* "EMIL" */
#define ERHAI_MIL_MAX_IO           8u
#define ERHAI_MIL_MAX_TENSORS      64u
#define ERHAI_MIL_MAX_NODES        64u
#define ERHAI_MIL_MAX_NAME         48u
#define ERHAI_MIL_MAX_IR_BYTES     (1024u * 1024u)
#define ERHAI_MIL_MAX_TENSOR_BYTES (32u * 1024u * 1024u)
#define ERHAI_MIL_MAX_JSON_DEPTH   16u

/* IR format selector */
enum {
    ERHAI_MIL_FMT_AUTO          = 0u,
    ERHAI_MIL_FMT_ESPRESSO_JSON = 1u,
    ERHAI_MIL_FMT_MIL_TEXT      = 2u,
    ERHAI_MIL_FMT_MIL_BIN       = 3u,
};

/* CoreML / Espresso / MIL operator opcodes */
enum {
    ERHAI_MIL_OP_UNSUPPORTED    = 0u,
    ERHAI_MIL_OP_CONV           = 1u,  /* 1x1 pointwise conv (i8/f32), optional fused relu6 */
    ERHAI_MIL_OP_DEPTHWISE_CONV = 2u,  /* 3x3 depthwise conv (i8/f32) */
    ERHAI_MIL_OP_LINEAR         = 3u,  /* Y = X * W^T (+ b) */
    ERHAI_MIL_OP_MATMUL         = 4u,  /* C = A * B^T */
    ERHAI_MIL_OP_LAYER_NORM     = 5u,  /* LayerNorm along last dim */
    ERHAI_MIL_OP_RMS_NORM       = 6u,  /* RMSNorm along last dim */
    ERHAI_MIL_OP_SOFTMAX        = 7u,  /* Softmax along last dim */
    ERHAI_MIL_OP_SILU           = 8u,  /* x * sigmoid(x) */
    ERHAI_MIL_OP_GELU           = 9u,  /* tanh-approx GELU */
    ERHAI_MIL_OP_RELU           = 10u, /* max(0, x) */
    ERHAI_MIL_OP_RELU6          = 11u, /* clamp(x, 0, 6) or i8 clamp */
    ERHAI_MIL_OP_ADD            = 12u, /* elementwise A + B */
    ERHAI_MIL_OP_MUL            = 13u, /* elementwise A * B */
};

/* Tensor element data types */
enum {
    ERHAI_MIL_DTYPE_F32 = 0u,
    ERHAI_MIL_DTYPE_F16 = 1u,
    ERHAI_MIL_DTYPE_I8  = 2u,
    ERHAI_MIL_DTYPE_I32 = 3u,
};

/* Compiled subgraph execution target per node */
enum {
    ERHAI_MIL_TARGET_CPU_REF  = 0u,
    ERHAI_MIL_TARGET_CDSP_ML  = 1u, /* liberhai_ml_skel.so (HVX 128B vision/i8) */
    ERHAI_MIL_TARGET_CDSP_LLM = 2u, /* liberhai_llm_skel.so (HMX/HVX quantized linear) */
};

/* Accuracy gate fallback reasons */
enum {
    ERHAI_MIL_FALLBACK_NONE        = 0u,
    ERHAI_MIL_FALLBACK_UNSUPPORTED = 1u,
    ERHAI_MIL_FALLBACK_SHAPE       = 2u,
    ERHAI_MIL_FALLBACK_BACKEND_ERR = 3u,
    ERHAI_MIL_FALLBACK_NAN_INF     = 4u,
    ERHAI_MIL_FALLBACK_ACCURACY    = 5u,
};

/* Evaluation control flags */
#define ERHAI_MIL_EVAL_FLAG_FORCE_CPU       (1u << 0) /* Run entire graph on CPU reference */
#define ERHAI_MIL_EVAL_FLAG_VERIFY_ACCURACY (1u << 1) /* Force accuracy gate check this eval */
#define ERHAI_MIL_EVAL_FLAG_INJECT_NAN      (1u << 2) /* Test hook: inject NaN in CDSP output */
#define ERHAI_MIL_EVAL_FLAG_INJECT_ERR      (1u << 3) /* Test hook: inject error > threshold */

/* Compact binary MIL IR wire structs (for N6-2 & N6-3 virtual ANE forwarding) */
typedef struct {
    uint32_t magic;       /* ERHAI_MIL_BIN_MAGIC ("EMIL") */
    uint32_t version;     /* ERHAI_MIL_ABI_VERSION */
    uint32_t num_tensors;
    uint32_t num_nodes;
    uint32_t num_inputs;
    uint32_t num_outputs;
    uint32_t input_ids[ERHAI_MIL_MAX_IO];
    uint32_t output_ids[ERHAI_MIL_MAX_IO];
} erhai_mil_bin_hdr_t;

typedef struct {
    char     name[ERHAI_MIL_MAX_NAME];
    uint32_t dtype;
    uint32_t ndims;
    uint32_t shape[4];
} erhai_mil_bin_tensor_t;

typedef struct {
    char     name[ERHAI_MIL_MAX_NAME];
    uint32_t op;
    uint32_t in0;
    uint32_t in1;        /* UINT32_MAX if unused */
    uint32_t out;
    uint32_t H;
    uint32_t W;
    uint32_t Cin;
    uint32_t Cout;
    uint32_t M;
    uint32_t N;
    uint32_t K;
    uint32_t kernel_size;
    uint32_t quant_type;  /* ERHAI_QUANT_* */
    uint32_t weight_layout; /* ERHAI_LAYOUT_* */
    uint32_t weights_offset;
    uint32_t weights_len;
    uint32_t bias_offset;
    uint32_t bias_len;
    int32_t  mult;
    uint32_t shift;
    int32_t  out_min;
    int32_t  out_max;
    uint32_t has_relu6;
    float    eps;
} erhai_mil_bin_node_t;

/* Accuracy gate configuration */
typedef struct {
    uint32_t enable_gate;      /* 1 = enable NaN/Inf + accuracy verification gate */
    uint32_t verify_first_run; /* 1 = verify first eval against CPU reference */
    float    min_cosine;       /* default 0.999f */
    float    max_abs_err;      /* default 1e-2f (float) */
    int32_t  max_int_err;      /* default 0 (bit-exact i8/i32) */
} erhai_mil_gate_cfg_t;

static inline erhai_mil_gate_cfg_t erhai_mil_gate_default(void) {
    erhai_mil_gate_cfg_t g;
    g.enable_gate = 1u;
    g.verify_first_run = 1u;
    g.min_cosine = 0.999f;
    g.max_abs_err = 1e-2f;
    g.max_int_err = 0;
    return g;
}

/* Standard C API compile descriptor (N6-3 Virtual ANE ready) */
typedef struct {
    const void          *ir_data;
    uint32_t             ir_len;
    uint32_t             ir_format; /* ERHAI_MIL_FMT_* */
    const void          *weights_data;
    uint32_t             weights_len;
    uint32_t             flags;
    erhai_mil_gate_cfg_t gate;
} erhai_mil_compile_desc_t;

typedef struct {
    uint32_t num_tensors;
    uint32_t num_nodes;
    uint32_t cdsp_ml_nodes;
    uint32_t cdsp_llm_nodes;
    uint32_t cpu_nodes;
    uint32_t unsupported_nodes;
    uint32_t num_inputs;
    uint32_t num_outputs;
    uint32_t in_bytes[ERHAI_MIL_MAX_IO];
    uint32_t out_bytes[ERHAI_MIL_MAX_IO];
    uint64_t total_intermediate_bytes;
} erhai_mil_compile_report_t;

/* Runtime tensor view passed to CDSP backends (supports zero-copy IOSurface DMA) */
typedef struct {
    void  *host_ptr;
    size_t len;
    void  *backend_dma; /* opaque backend DMA descriptor (e.g. npud_dma_t *) */
} erhai_mil_tensor_view_t;

/* Backend dispatch callbacks implemented by erhai-npud (or NULL for CPU-only) */
typedef struct {
    void *ctx;
    int (*run_ml_op)(void *ctx, uint32_t ml_method,
                     const void *params, size_t params_len,
                     const erhai_mil_tensor_view_t *in_t,
                     uint32_t w_off, uint32_t w_len,
                     uint32_t b_off, uint32_t b_len,
                     const erhai_mil_tensor_view_t *out_t,
                     uint64_t *out_dsp_us);
    int (*run_llm_gemv)(void *ctx, const erhai_llm_gemv_cfg_t *cfg,
                        uint32_t w_off, uint32_t w_len,
                        const erhai_mil_tensor_view_t *x_t,
                        const erhai_mil_tensor_view_t *y_t,
                        uint64_t *out_dsp_us);
    int (*run_llm_lora_gemv)(void *ctx, const erhai_llm_lora_gemv_cfg_t *cfg,
                             uint32_t w_off, uint32_t w_len,
                             const erhai_mil_tensor_view_t *x_t,
                             const erhai_mil_tensor_view_t *lora_t,
                             const erhai_mil_tensor_view_t *y_t,
                             uint64_t *out_dsp_us);
} erhai_mil_backend_t;

/* Standard C API evaluation descriptor (N6-3 Virtual ANE ready) */
typedef struct {
    uint32_t                num_inputs;
    uint32_t                num_outputs;
    uint32_t                in_surface_ids[ERHAI_MIL_MAX_IO];
    uint32_t                out_surface_ids[ERHAI_MIL_MAX_IO];
    erhai_mil_tensor_view_t inputs[ERHAI_MIL_MAX_IO];
    erhai_mil_tensor_view_t outputs[ERHAI_MIL_MAX_IO];
    /* Optional pre-mapped intermediate tensor buffers (NULL = internal heap) */
    erhai_mil_tensor_view_t *intermediate_views;
    uint32_t                 num_intermediate_views;
    uint32_t                 flags;
} erhai_mil_eval_desc_t;

typedef struct {
    uint64_t wall_us;
    uint64_t dsp_us;
    uint32_t cdsp_nodes_run;
    uint32_t cpu_nodes_run;
    uint32_t gate_fallbacks;
    uint32_t unsupported_fallbacks;
    uint32_t backend_fallbacks;
    uint32_t last_fallback_reason;
    float    worst_cos;
    float    max_abs_err;
} erhai_mil_eval_stats_t;

typedef struct erhai_mil_graph erhai_mil_graph_t;

/* Compile IR + weights into an executable partitioned graph plan. */
int erhai_mil_compile(const erhai_mil_compile_desc_t *desc,
                      erhai_mil_graph_t **out_graph,
                      erhai_mil_compile_report_t *out_report);

/* Query tensor metadata for backend pre-allocation of intermediate DMA buffers. */
uint32_t erhai_mil_graph_num_tensors(const erhai_mil_graph_t *graph);
size_t   erhai_mil_graph_tensor_bytes(const erhai_mil_graph_t *graph, uint32_t tid);
int      erhai_mil_graph_is_io_tensor(const erhai_mil_graph_t *graph, uint32_t tid);

/* Execute compiled graph with CDSP backend + accuracy-gated automatic fallback. */
int erhai_mil_eval(erhai_mil_graph_t *graph,
                   const erhai_mil_eval_desc_t *eval,
                   const erhai_mil_backend_t *backend,
                   erhai_mil_eval_stats_t *out_stats);

/* Destroy compiled graph and free all internal memory. */
void erhai_mil_destroy(erhai_mil_graph_t *graph);

/* Utility: element byte size and op name helpers. */
size_t      erhai_mil_dtype_size(uint32_t dtype);
const char *erhai_mil_op_name(uint32_t op);

/* Core ML MLProgram (model.mil + weights/weight.bin BLOBFILE) FP16 linear/relu parser */
typedef struct {
    char     in_name[ERHAI_MIL_MAX_NAME];
    char     out_name[ERHAI_MIL_MAX_NAME];
    uint32_t batch_m;
    uint32_t in_k;
    uint32_t out_n;
    uint32_t num_linear_ops;
    uint32_t num_relu_ops;
    uint32_t num_total_ops;
} erhai_mil_mlprogram_info_t;

/*
 * Parse standard Core ML MLProgram text (program(1.0) / program(1.3), ios16)
 * consisting of FP16 linear + optional relu ops backed by BLOBFILE weight.bin.
 * - If weight_bin == NULL: validates op whitelist and shapes only (for SEL17).
 * - If weight_bin != NULL: extracts BLOBFILE FP16 weights/biases, pre-packs
 *   Hexagon v79 HMX 32x32 Croton tiles, and outputs erhai_ml_mlp_plan_t +
 *   malloc'd packed_wts buffer (caller frees *out_packed_wts).
 * Returns 0 on success, -ENOTSUP if any unsupported op/dtype is present, or -EINVAL.
 */
int erhai_mil_parse_mlprogram_mlp(const char *mil_text, size_t mil_len,
                                  const uint8_t *weight_bin, size_t weight_bin_len,
                                  erhai_ml_mlp_plan_t *out_plan,
                                  uint8_t **out_packed_wts,
                                  uint32_t *out_packed_wts_len,
                                  erhai_mil_mlprogram_info_t *out_info);

/* Core ML MLProgram FP16 Vision DAG parser (MobileNetV2, U-Net, CNNs, etc.) */
typedef struct {
    char     in_name[ERHAI_MIL_MAX_NAME];
    char     out_name[ERHAI_MIL_MAX_NAME];
    uint32_t in_ndims;
    uint32_t in_shape[4];  /* NCHW for 4D, or [1,1,M,K] / [M,K] */
    uint32_t out_ndims;
    uint32_t out_shape[4]; /* NCHW for 4D, or [M,N] for 2D */
    uint32_t num_conv_ops;
    uint32_t num_dw_ops;
    uint32_t num_pw_ops;
    uint32_t num_bn_folded;
    uint32_t num_total_ops;
    uint32_t num_consts;
    uint32_t num_slots;
    uint64_t total_slot_bytes;
} erhai_mil_vision_info_t;

/*
 * Parse standard Core ML MLProgram text (program(1.0) / program(1.3)) for
 * general FP16 Vision DAGs (Conv3x3, PW1x1, DW3x3, BatchNorm folding, ReLU/
 * ReLU6/Clip/SiLU/HardSwish/Sigmoid, Add/Mul/Sub, GAP/AvgPool/MaxPool,
 * UpsampleNearest/ResizeBilinear, Concat, Linear, Softmax).
 * - If weight_bin == NULL: validates op whitelist, shapes, and liveness only.
 * - If weight_bin != NULL: resolves BLOBFILE weights, folds BatchNorm into
 *   preceding Conv weights/biases, pre-packs HMX 32x32 Croton & DW3x3 [9,Cp]
 *   weights, and outputs erhai_ml_vis_plan_t + malloc'd packed_wts buffer.
 * Returns 0 on success, -ENOTSUP if unsupported, or -EINVAL/-ENOMEM.
 */
int erhai_mil_parse_mlprogram_vision(const char *mil_text, size_t mil_len,
                                     const uint8_t *weight_bin, size_t weight_bin_len,
                                     erhai_ml_vis_plan_t *out_plan,
                                     uint8_t **out_packed_wts,
                                     uint32_t *out_packed_wts_len,
                                     erhai_mil_vision_info_t *out_info);

#ifdef __cplusplus
}
#endif
