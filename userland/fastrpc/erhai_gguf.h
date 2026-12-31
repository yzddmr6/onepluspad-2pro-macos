/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room minimal GGUF v2/v3 read-only parser (zero external dependencies).
 * Supports inspecting Llama-family hyperparameters and locating Q4_0 / Q8_0 /
 * F32 tensors in a mapped/read GGUF file buffer.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ERHAI_GGUF_MAGIC 0x46554747u /* "GGUF" little-endian */
#define ERHAI_GGUF_DEFAULT_ALIGNMENT 32u

enum {
    ERHAI_GGUF_TYPE_UINT8   = 0u,
    ERHAI_GGUF_TYPE_INT8    = 1u,
    ERHAI_GGUF_TYPE_UINT16  = 2u,
    ERHAI_GGUF_TYPE_INT16   = 3u,
    ERHAI_GGUF_TYPE_UINT32  = 4u,
    ERHAI_GGUF_TYPE_INT32   = 5u,
    ERHAI_GGUF_TYPE_FLOAT32 = 6u,
    ERHAI_GGUF_TYPE_BOOL    = 7u,
    ERHAI_GGUF_TYPE_STRING  = 8u,
    ERHAI_GGUF_TYPE_ARRAY   = 9u,
    ERHAI_GGUF_TYPE_UINT64  = 10u,
    ERHAI_GGUF_TYPE_INT64   = 11u,
    ERHAI_GGUF_TYPE_FLOAT64 = 12u,
};

typedef struct {
    char     name[128];
    uint32_t n_dims;
    uint64_t dims[4];
    uint32_t ggml_type;
    uint64_t offset; /* byte offset relative to data_offset */
} erhai_gguf_tensor_t;

typedef struct {
    uint32_t version;
    uint64_t tensor_count;
    uint64_t kv_count;
    uint32_t alignment;
    uint64_t data_offset;

    /* Parsed Llama-family hyperparameters (0 if absent) */
    uint32_t dim;
    uint32_t hidden_dim;
    uint32_t n_layers;
    uint32_t n_heads;
    uint32_t n_kv_heads;
    uint32_t max_seq_len;
    float    rope_theta;
    float    rms_eps;

    erhai_gguf_tensor_t *tensors;
    uint32_t             tensors_cap;
} erhai_gguf_t;

static inline int erhai_gguf_read_bytes(const uint8_t *buf, size_t len, size_t *pos,
                                        void *dst, size_t n) {
    if (*pos > len || n > len - *pos) return -1;
    if (dst && n > 0) memcpy(dst, buf + *pos, n);
    *pos += n;
    return 0;
}

static inline int erhai_gguf_read_u32(const uint8_t *buf, size_t len, size_t *pos, uint32_t *out) {
    return erhai_gguf_read_bytes(buf, len, pos, out, 4u);
}

static inline int erhai_gguf_read_u64(const uint8_t *buf, size_t len, size_t *pos, uint64_t *out) {
    return erhai_gguf_read_bytes(buf, len, pos, out, 8u);
}

static inline int erhai_gguf_read_f32(const uint8_t *buf, size_t len, size_t *pos, float *out) {
    return erhai_gguf_read_bytes(buf, len, pos, out, 4u);
}

static inline int erhai_gguf_read_str(const uint8_t *buf, size_t len, size_t *pos,
                                      char *out, size_t out_cap) {
    uint64_t slen = 0;
    if (erhai_gguf_read_u64(buf, len, pos, &slen) != 0) return -1;
    if (slen > len - *pos) return -1;
    if (out && out_cap > 0) {
        size_t copy = (slen < out_cap - 1u) ? (size_t)slen : (out_cap - 1u);
        if (copy > 0) memcpy(out, buf + *pos, copy);
        out[copy] = '\0';
    }
    *pos += (size_t)slen;
    return 0;
}

static inline int erhai_gguf_skip_value(const uint8_t *buf, size_t len, size_t *pos,
                                        uint32_t vtype, int depth) {
    if (depth > 8) return -1;
    switch (vtype) {
    case ERHAI_GGUF_TYPE_UINT8:
    case ERHAI_GGUF_TYPE_INT8:
    case ERHAI_GGUF_TYPE_BOOL:
        return erhai_gguf_read_bytes(buf, len, pos, NULL, 1u);
    case ERHAI_GGUF_TYPE_UINT16:
    case ERHAI_GGUF_TYPE_INT16:
        return erhai_gguf_read_bytes(buf, len, pos, NULL, 2u);
    case ERHAI_GGUF_TYPE_UINT32:
    case ERHAI_GGUF_TYPE_INT32:
    case ERHAI_GGUF_TYPE_FLOAT32:
        return erhai_gguf_read_bytes(buf, len, pos, NULL, 4u);
    case ERHAI_GGUF_TYPE_UINT64:
    case ERHAI_GGUF_TYPE_INT64:
    case ERHAI_GGUF_TYPE_FLOAT64:
        return erhai_gguf_read_bytes(buf, len, pos, NULL, 8u);
    case ERHAI_GGUF_TYPE_STRING:
        return erhai_gguf_read_str(buf, len, pos, NULL, 0u);
    case ERHAI_GGUF_TYPE_ARRAY: {
        uint32_t elem_type = 0;
        uint64_t count = 0;
        if (erhai_gguf_read_u32(buf, len, pos, &elem_type) != 0) return -1;
        if (erhai_gguf_read_u64(buf, len, pos, &count) != 0) return -1;
        if (count > 16u * 1024u * 1024u) return -1;
        for (uint64_t i = 0; i < count; ++i) {
            if (erhai_gguf_skip_value(buf, len, pos, elem_type, depth + 1) != 0) return -1;
        }
        return 0;
    }
    default:
        return -1;
    }
}

static inline void erhai_gguf_free(erhai_gguf_t *g) {
    if (!g) return;
    free(g->tensors);
    memset(g, 0, sizeof(*g));
}

static inline int erhai_gguf_parse(const uint8_t *buf, size_t len, erhai_gguf_t *out) {
    if (!buf || !out || len < 24u) return -1;
    memset(out, 0, sizeof(*out));
    out->alignment = ERHAI_GGUF_DEFAULT_ALIGNMENT;
    out->rope_theta = 500000.0f;
    out->rms_eps = 1e-5f;

    size_t pos = 0;
    uint32_t magic = 0;
    if (erhai_gguf_read_u32(buf, len, &pos, &magic) != 0 || magic != ERHAI_GGUF_MAGIC) return -1;
    if (erhai_gguf_read_u32(buf, len, &pos, &out->version) != 0) return -1;
    if (out->version < 2u || out->version > 3u) return -1;
    if (erhai_gguf_read_u64(buf, len, &pos, &out->tensor_count) != 0) return -1;
    if (erhai_gguf_read_u64(buf, len, &pos, &out->kv_count) != 0) return -1;
    if (out->tensor_count > 65536u || out->kv_count > 65536u) return -1;

    for (uint64_t i = 0; i < out->kv_count; ++i) {
        char key[128];
        uint32_t vtype = 0;
        if (erhai_gguf_read_str(buf, len, &pos, key, sizeof(key)) != 0) return -1;
        if (erhai_gguf_read_u32(buf, len, &pos, &vtype) != 0) return -1;

        int handled = 0;
        if (vtype == ERHAI_GGUF_TYPE_UINT32) {
            uint32_t val = 0;
            if (erhai_gguf_read_u32(buf, len, &pos, &val) != 0) return -1;
            handled = 1;
            if (strcmp(key, "general.alignment") == 0 && val >= 1u && (val & (val - 1u)) == 0u) {
                out->alignment = val;
            } else if (strstr(key, ".embedding_length")) {
                out->dim = val;
            } else if (strstr(key, ".feed_forward_length")) {
                out->hidden_dim = val;
            } else if (strstr(key, ".block_count")) {
                out->n_layers = val;
            } else if (strstr(key, ".attention.head_count_kv")) {
                out->n_kv_heads = val;
            } else if (strstr(key, ".attention.head_count")) {
                out->n_heads = val;
            } else if (strstr(key, ".context_length")) {
                out->max_seq_len = val;
            }
        } else if (vtype == ERHAI_GGUF_TYPE_FLOAT32) {
            float val = 0.0f;
            if (erhai_gguf_read_f32(buf, len, &pos, &val) != 0) return -1;
            handled = 1;
            if (strstr(key, ".rope.freq_base")) {
                out->rope_theta = val;
            } else if (strstr(key, ".attention.layer_norm_rms_epsilon")) {
                out->rms_eps = val;
            }
        }
        if (!handled) {
            if (erhai_gguf_skip_value(buf, len, &pos, vtype, 0) != 0) return -1;
        }
    }

    if (out->tensor_count > 0u) {
        out->tensors = (erhai_gguf_tensor_t *)calloc((size_t)out->tensor_count, sizeof(erhai_gguf_tensor_t));
        if (!out->tensors) return -1;
        out->tensors_cap = (uint32_t)out->tensor_count;
    }

    for (uint64_t i = 0; i < out->tensor_count; ++i) {
        erhai_gguf_tensor_t *t = &out->tensors[i];
        if (erhai_gguf_read_str(buf, len, &pos, t->name, sizeof(t->name)) != 0) goto fail;
        if (erhai_gguf_read_u32(buf, len, &pos, &t->n_dims) != 0 || t->n_dims > 4u) goto fail;
        for (uint32_t d = 0; d < t->n_dims; ++d) {
            if (erhai_gguf_read_u64(buf, len, &pos, &t->dims[d]) != 0) goto fail;
        }
        if (erhai_gguf_read_u32(buf, len, &pos, &t->ggml_type) != 0) goto fail;
        if (erhai_gguf_read_u64(buf, len, &pos, &t->offset) != 0) goto fail;
    }

    uint64_t align = out->alignment ? out->alignment : ERHAI_GGUF_DEFAULT_ALIGNMENT;
    out->data_offset = ((uint64_t)pos + align - 1u) & ~(align - 1u);
    if (out->data_offset > len) goto fail;
    return 0;

fail:
    erhai_gguf_free(out);
    return -1;
}

static inline const erhai_gguf_tensor_t *erhai_gguf_find_tensor(const erhai_gguf_t *g,
                                                                 const char *name) {
    if (!g || !name || !g->tensors) return NULL;
    for (uint64_t i = 0; i < g->tensor_count; ++i) {
        if (strcmp(g->tensors[i].name, name) == 0) return &g->tensors[i];
    }
    return NULL;
}

#ifdef __cplusplus
}
#endif
