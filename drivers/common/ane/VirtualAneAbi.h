// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room Virtual Apple Neural Engine (ANE) IOKit UserClient ABI
// shared between ErhaiVirtualAneUc.cpp (kernel), erhai-npud (broker),
// and erhai-npu-ane-verify (client).
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ERHAI_ANE_ABI_VERSION        1u
#define ERHAI_ANE_SERVICE_VIRTIO     "AppleVirtIONeuralEngineDevice"
#define ERHAI_ANE_SERVICE_H11        "H11ANEIn"
#define ERHAI_ANE_USERCLIENT_CLASS   "AppleVirtIONeuralEngineDeviceUserClient"

#define ERHAI_ANE_MAX_IO             8u
#define ERHAI_ANE_MAX_INLINE_IR      3072u
#define ERHAI_ANE_MAX_VIRT_DICT      3072u
#define ERHAI_ANE_VIRT_VALIDATE_LEN  2040u
#define ERHAI_ANE_MAX_IR_BYTES       (1024u * 1024u)
#define ERHAI_ANE_MAX_WEIGHTS_BYTES  (64u * 1024u * 1024u)
#define ERHAI_ANE_DEFAULT_TIMEOUT_MS 5000u
#define ERHAI_ANE_MAX_TIMEOUT_MS     30000u

/* IOServiceOpen connection types */
enum {
    ErhaiAneClientTypeApp    = 0u,
    ErhaiAneClientTypeBroker = 1u,
};

/* IOUserClient externalMethod selectors */
enum {
    /* App client selectors (type == ErhaiAneClientTypeApp or Broker) */
    ErhaiAneSelGetInfo         = 0u,
    ErhaiAneSelCompileModel    = 1u,
    ErhaiAneSelLoadModel       = 2u,
    ErhaiAneSelEvaluate        = 3u,
    ErhaiAneSelUnloadModel     = 4u,

    /* _ANEVirtualClient passthrough selectors (type == ErhaiAneClientTypeApp) */
    ErhaiAneSelVirtNegotiate   = 15u,
    ErhaiAneSelVirtModelCmd    = 16u,
    ErhaiAneSelVirtValidate    = 17u,
    ErhaiAneSelVirtDeviceInfo  = 18u,
    ErhaiAneSelVirtEvaluate    = 19u,

    /* Privileged broker selectors (type == ErhaiAneClientTypeBroker only) */
    ErhaiAneSelBrokerDequeue      = 16u,
    ErhaiAneSelBrokerComplete     = 17u,
    ErhaiAneSelBrokerHeartbeat    = 18u,
    ErhaiAneSelBrokerReadSurface  = 19u,
    ErhaiAneSelBrokerWriteSurface = 20u,
};

/* Broker job opcodes */
enum {
    ErhaiAneOpNone         = 0u,
    ErhaiAneOpCompile      = 1u,
    ErhaiAneOpLoad         = 2u,
    ErhaiAneOpEvaluate     = 3u,
    ErhaiAneOpUnload       = 4u,
    ErhaiAneOpVirtValidate = 5u,
    ErhaiAneOpVirtModelCmd = 6u,
    ErhaiAneOpVirtEval     = 7u,
};

typedef struct {
    uint32_t abi_version;
    uint32_t num_anes;
    uint32_t num_cores;
    uint32_t ane_board_type;
    uint32_t ane_subtype;
    uint32_t broker_online;
    uint32_t active_clients;
    uint32_t active_models;
    uint32_t queued_jobs;
    uint32_t inflight_jobs;
    uint32_t cdsp_online;
    uint32_t reserved;
    uint64_t cdsp_generation;
    uint64_t completed_jobs;
    uint64_t failed_jobs;
    uint64_t unsupported_calls;
    char     ane_arch[16];
    char     backend_name[48];
} ErhaiAneDeviceInfoOut;

typedef struct {
    uint32_t ir_format;          /* ERHAI_MIL_FMT_* (0=auto,1=espresso,2=mil_text,3=mil_bin) */
    uint32_t ir_surface_id;      /* IOSurfaceID holding IR bytes (0 = use inline_ir) */
    uint32_t ir_len;             /* IR byte length */
    uint32_t weights_surface_id; /* Optional IOSurfaceID holding weights (0 = none) */
    uint32_t weights_len;        /* Weights byte length */
    uint32_t flags;              /* Compile flags */
    uint32_t enable_gate;        /* 1 = enable accuracy gate */
    uint32_t verify_first_run;   /* 1 = verify first eval against CPU ref */
    uint32_t min_cosine_x1e6;    /* e.g. 999000 for 0.999 */
    uint32_t max_abs_err_x1e6;   /* e.g. 10000 for 0.01 */
    int32_t  max_int_err;        /* e.g. 0 for bit-exact i8 */
    uint32_t timeout_ms;         /* 0 = default (5000 ms) */
    uint8_t  inline_ir[ERHAI_ANE_MAX_INLINE_IR];
} ErhaiAneCompileIn;

typedef struct {
    int32_t  status;
    uint32_t model_handle;
    uint32_t num_tensors;
    uint32_t num_nodes;
    uint32_t cdsp_ml_nodes;
    uint32_t cdsp_llm_nodes;
    uint32_t cpu_nodes;
    uint32_t unsupported_nodes;
    uint32_t num_inputs;
    uint32_t num_outputs;
    uint32_t in_bytes[ERHAI_ANE_MAX_IO];
    uint32_t out_bytes[ERHAI_ANE_MAX_IO];
} ErhaiAneCompileOut;

typedef struct {
    uint32_t model_handle;
    uint32_t flags;
} ErhaiAneModelOpIn;

typedef struct {
    int32_t  status;
    uint32_t model_handle;
    uint32_t loaded;
    uint32_t reserved;
} ErhaiAneModelOpOut;

typedef struct {
    uint32_t model_handle;
    uint32_t flags; /* ERHAI_MIL_EVAL_FLAG_* */
    uint32_t num_inputs;
    uint32_t num_outputs;
    uint32_t in_surface_ids[ERHAI_ANE_MAX_IO];
    uint32_t out_surface_ids[ERHAI_ANE_MAX_IO];
    uint32_t in_lens[ERHAI_ANE_MAX_IO];
    uint32_t out_lens[ERHAI_ANE_MAX_IO];
    uint32_t timeout_ms;
    uint32_t reserved;
} ErhaiAneEvalIn;

typedef struct {
    int32_t  status;
    uint32_t cdsp_nodes_run;
    uint32_t cpu_nodes_run;
    uint32_t gate_fallbacks;
    uint32_t unsupported_fallbacks;
    uint32_t backend_fallbacks;
    uint32_t last_fallback_reason;
    uint32_t zero_copy_surfaces;
    uint64_t wall_us;
    uint64_t dsp_us;
    uint32_t worst_cos_x1e6;
    uint32_t max_abs_err_x1e6;
} ErhaiAneEvalOut;

typedef struct {
    uint32_t data_len;
    uint32_t timeout_ms;
    uint8_t  data[ERHAI_ANE_VIRT_VALIDATE_LEN];
} ErhaiAneVirtValidateIn;

typedef struct {
    int32_t  status;
    uint32_t reserved;
    uint64_t written_len;
} ErhaiAneVirtValidateOut;

typedef struct {
    uint32_t data_len;
    uint32_t timeout_ms;
    uint8_t  data[ERHAI_ANE_MAX_VIRT_DICT];
} ErhaiAneVirtDictIn;

typedef struct {
    int32_t  status;
    uint32_t data_len;
    uint8_t  data[ERHAI_ANE_MAX_VIRT_DICT];
} ErhaiAneVirtDictOut;

typedef struct {
    uint64_t program_handle;
    uint32_t in_surface_id;
    uint32_t out_surface_id;
    uint32_t flags;
    uint32_t timeout_ms;
} ErhaiAneVirtEvalIn;

typedef struct {
    int32_t  status;
    uint32_t reserved;
    uint64_t hw_exec_ns;
} ErhaiAneVirtEvalOut;

typedef struct {
    uint32_t timeout_ms;
    uint32_t reserved;
} ErhaiAneBrokerDequeueIn;

typedef struct {
    uint32_t job_id;
    uint32_t op;              /* ErhaiAneOp* */
    uint32_t client_id;
    uint32_t model_handle;
    uint32_t broker_graph_id; /* Existing erhai-npud graph_id for Eval/Unload */
    uint32_t reserved;
    union {
        ErhaiAneCompileIn      compile;
        ErhaiAneEvalIn         eval;
        ErhaiAneModelOpIn      model;
        ErhaiAneVirtValidateIn virt_validate;
        ErhaiAneVirtDictIn     virt_dict;
        ErhaiAneVirtEvalIn     virt_eval;
    } payload;
} ErhaiAneBrokerJobOut;

typedef struct {
    uint32_t job_id;
    int32_t  status;          /* 0 = success, else POSIX errno */
    uint32_t broker_graph_id; /* Returned by broker on Compile */
    uint32_t reserved;
    union {
        ErhaiAneCompileOut      compile;
        ErhaiAneEvalOut         eval;
        ErhaiAneModelOpOut      model;
        ErhaiAneVirtValidateOut virt_validate;
        ErhaiAneVirtDictOut     virt_dict;
        ErhaiAneVirtEvalOut     virt_eval;
    } result;
} ErhaiAneBrokerCompleteIn;

typedef struct {
    uint32_t cdsp_online;
    uint32_t active_graphs;
    uint32_t active_mappings;
    uint32_t reserved;
} ErhaiAneBrokerHeartbeatIn;

#ifdef __cplusplus
}
#endif
