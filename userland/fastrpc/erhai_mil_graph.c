/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Clean-room MIL / Espresso lightweight graph parser, subgraph partitioner,
 * accuracy-gated executor, and CPU reference runtime for SM8750 Hexagon CDSP.
 */
#ifndef __APPLE__
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "erhai_mil_graph.h"
#include "erhai_llm_ref.h"
#include "erhai_ml_ref.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    char     name[ERHAI_MIL_MAX_NAME];
    uint32_t dtype;
    uint32_t ndims;
    uint32_t shape[4];
    size_t   numel;
    size_t   nbytes;
    int      is_input;
    int      is_output;
    int      io_index;
} mil_tensor_t;

typedef struct {
    char     name[ERHAI_MIL_MAX_NAME];
    uint32_t op;
    uint32_t target; /* ERHAI_MIL_TARGET_* */
    uint32_t in0;
    uint32_t in1;    /* UINT32_MAX if unused */
    uint32_t out;
    uint32_t H;
    uint32_t W;
    uint32_t Cin;
    uint32_t Cout;
    uint32_t M;
    uint32_t N;
    uint32_t K;
    uint32_t kernel_size;
    uint32_t quant_type;
    uint32_t weight_layout;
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
} mil_node_t;

struct erhai_mil_graph {
    uint32_t             num_tensors;
    uint32_t             num_nodes;
    uint32_t             num_inputs;
    uint32_t             num_outputs;
    uint32_t             input_ids[ERHAI_MIL_MAX_IO];
    uint32_t             output_ids[ERHAI_MIL_MAX_IO];
    mil_tensor_t         tensors[ERHAI_MIL_MAX_TENSORS];
    mil_node_t           nodes[ERHAI_MIL_MAX_NODES];
    uint8_t             *weights_copy;
    uint32_t             weights_len;
    erhai_mil_gate_cfg_t gate;
    uint64_t             eval_count;
};

static uint64_t mil_now_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

size_t erhai_mil_dtype_size(uint32_t dtype) {
    switch (dtype) {
    case ERHAI_MIL_DTYPE_F32: return 4u;
    case ERHAI_MIL_DTYPE_F16: return 2u;
    case ERHAI_MIL_DTYPE_I8:  return 1u;
    case ERHAI_MIL_DTYPE_I32: return 4u;
    default: return 0u;
    }
}

const char *erhai_mil_op_name(uint32_t op) {
    switch (op) {
    case ERHAI_MIL_OP_CONV:           return "conv";
    case ERHAI_MIL_OP_DEPTHWISE_CONV: return "depthwise_conv";
    case ERHAI_MIL_OP_LINEAR:         return "linear";
    case ERHAI_MIL_OP_MATMUL:         return "matmul";
    case ERHAI_MIL_OP_LAYER_NORM:     return "layer_norm";
    case ERHAI_MIL_OP_RMS_NORM:       return "rms_norm";
    case ERHAI_MIL_OP_SOFTMAX:        return "softmax";
    case ERHAI_MIL_OP_SILU:           return "silu";
    case ERHAI_MIL_OP_GELU:           return "gelu";
    case ERHAI_MIL_OP_RELU:           return "relu";
    case ERHAI_MIL_OP_RELU6:          return "relu6";
    case ERHAI_MIL_OP_ADD:            return "add";
    case ERHAI_MIL_OP_MUL:            return "mul";
    default:                          return "unsupported";
    }
}

static uint32_t mil_parse_op_name(const char *s) {
    if (!s || !s[0]) return ERHAI_MIL_OP_UNSUPPORTED;
    if (strcmp(s, "conv") == 0 || strcmp(s, "convolution") == 0 ||
        strcmp(s, "pointwise_conv") == 0) return ERHAI_MIL_OP_CONV;
    if (strcmp(s, "depthwise_conv") == 0 || strcmp(s, "depthwise_convolution") == 0 ||
        strcmp(s, "dw_conv") == 0) return ERHAI_MIL_OP_DEPTHWISE_CONV;
    if (strcmp(s, "linear") == 0 || strcmp(s, "inner_product") == 0) return ERHAI_MIL_OP_LINEAR;
    if (strcmp(s, "matmul") == 0 || strcmp(s, "batch_matmul") == 0) return ERHAI_MIL_OP_MATMUL;
    if (strcmp(s, "layer_norm") == 0 || strcmp(s, "layernorm") == 0) return ERHAI_MIL_OP_LAYER_NORM;
    if (strcmp(s, "rms_norm") == 0 || strcmp(s, "rmsnorm") == 0) return ERHAI_MIL_OP_RMS_NORM;
    if (strcmp(s, "softmax") == 0) return ERHAI_MIL_OP_SOFTMAX;
    if (strcmp(s, "silu") == 0 || strcmp(s, "swish") == 0) return ERHAI_MIL_OP_SILU;
    if (strcmp(s, "gelu") == 0) return ERHAI_MIL_OP_GELU;
    if (strcmp(s, "relu") == 0) return ERHAI_MIL_OP_RELU;
    if (strcmp(s, "relu6") == 0) return ERHAI_MIL_OP_RELU6;
    if (strcmp(s, "add") == 0 || strcmp(s, "elementwise_add") == 0) return ERHAI_MIL_OP_ADD;
    if (strcmp(s, "mul") == 0 || strcmp(s, "elementwise_mul") == 0) return ERHAI_MIL_OP_MUL;
    return ERHAI_MIL_OP_UNSUPPORTED;
}

static int mil_parse_dtype_name(const char *s, uint32_t *out) {
    if (!s || !out) return EINVAL;
    if (strcmp(s, "f32") == 0 || strcmp(s, "fp32") == 0 || strcmp(s, "float32") == 0) {
        *out = ERHAI_MIL_DTYPE_F32; return 0;
    }
    if (strcmp(s, "f16") == 0 || strcmp(s, "fp16") == 0 || strcmp(s, "float16") == 0) {
        *out = ERHAI_MIL_DTYPE_F16; return 0;
    }
    if (strcmp(s, "i8") == 0 || strcmp(s, "int8") == 0) {
        *out = ERHAI_MIL_DTYPE_I8; return 0;
    }
    if (strcmp(s, "i32") == 0 || strcmp(s, "int32") == 0) {
        *out = ERHAI_MIL_DTYPE_I32; return 0;
    }
    return EINVAL;
}

static uint32_t mil_parse_quant_name(const char *s) {
    if (!s || !s[0]) return ERHAI_QUANT_F32;
    if (strcmp(s, "q4_0") == 0 || strcmp(s, "Q4_0") == 0) return ERHAI_QUANT_Q4_0;
    if (strcmp(s, "q8_0") == 0 || strcmp(s, "Q8_0") == 0) return ERHAI_QUANT_Q8_0;
    if (strcmp(s, "q4_128") == 0 || strcmp(s, "Q4_128") == 0) return ERHAI_QUANT_Q4_128;
    if (strcmp(s, "lut2") == 0 || strcmp(s, "LUT2") == 0) return ERHAI_QUANT_LUT2;
    if (strcmp(s, "lut4") == 0 || strcmp(s, "LUT4") == 0) return ERHAI_QUANT_LUT4;
    if (strcmp(s, "i8") == 0 || strcmp(s, "int8") == 0) return ERHAI_QUANT_I8;
    return ERHAI_QUANT_F32;
}

static uint32_t mil_parse_layout_name(const char *s) {
    if (s && (strcmp(s, "v128") == 0 || strcmp(s, "v128_4row") == 0 || strcmp(s, "V128_4ROW") == 0)) {
        return ERHAI_LAYOUT_V128_4ROW;
    }
    return ERHAI_LAYOUT_PLANAR;
}

static int mil_compute_tensor_size(mil_tensor_t *t) {
    size_t esz = erhai_mil_dtype_size(t->dtype);
    if (esz == 0u || t->ndims == 0u || t->ndims > 4u) return EINVAL;
    uint64_t numel = 1u;
    for (uint32_t i = 0; i < t->ndims; ++i) {
        if (t->shape[i] == 0u || t->shape[i] > 16777216u) return EINVAL;
        numel *= (uint64_t)t->shape[i];
        if (numel > ERHAI_MIL_MAX_TENSOR_BYTES) return EOVERFLOW;
    }
    uint64_t nbytes = numel * (uint64_t)esz;
    if (nbytes == 0u || nbytes > ERHAI_MIL_MAX_TENSOR_BYTES) return EOVERFLOW;
    t->numel = (size_t)numel;
    t->nbytes = (size_t)nbytes;
    return 0;
}

static int mil_find_tensor(const erhai_mil_graph_t *g, const char *name) {
    if (!name || !name[0]) return -1;
    for (uint32_t i = 0; i < g->num_tensors; ++i) {
        if (strcmp(g->tensors[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static int mil_add_or_get_tensor(erhai_mil_graph_t *g, const char *name,
                                 uint32_t dtype, uint32_t ndims,
                                 const uint32_t shape[4], uint32_t *out_id) {
    if (!name || !name[0] || strlen(name) >= ERHAI_MIL_MAX_NAME) return EINVAL;
    int existing = mil_find_tensor(g, name);
    if (existing >= 0) {
        *out_id = (uint32_t)existing;
        return 0;
    }
    if (g->num_tensors >= ERHAI_MIL_MAX_TENSORS) return ENOSPC;
    uint32_t id = g->num_tensors++;
    mil_tensor_t *t = &g->tensors[id];
    memset(t, 0, sizeof(*t));
    memcpy(t->name, name, strlen(name) + 1u);
    t->dtype = dtype;
    t->ndims = ndims;
    for (uint32_t i = 0; i < ndims && i < 4u; ++i) t->shape[i] = shape[i];
    t->io_index = -1;
    int rc = mil_compute_tensor_size(t);
    if (rc != 0) {
        g->num_tensors--;
        return rc;
    }
    *out_id = id;
    return 0;
}

/* Infer output tensor shape/dtype from node parameters & input tensor */
static int mil_infer_output_tensor(erhai_mil_graph_t *g, const mil_node_t *n,
                                   const char *out_name, uint32_t explicit_dtype,
                                   int has_explicit_dtype, uint32_t *out_id) {
    if (n->in0 >= g->num_tensors) return EINVAL;
    const mil_tensor_t *in0 = &g->tensors[n->in0];
    uint32_t dtype = has_explicit_dtype ? explicit_dtype : in0->dtype;
    uint32_t ndims = in0->ndims;
    uint32_t shape[4] = { in0->shape[0], in0->shape[1], in0->shape[2], in0->shape[3] };

    if (n->op == ERHAI_MIL_OP_DEPTHWISE_CONV) {
        uint32_t H = n->H ? n->H : (in0->ndims >= 3u ? in0->shape[0] : 0u);
        uint32_t W = n->W ? n->W : (in0->ndims >= 3u ? in0->shape[1] : 0u);
        uint32_t C = n->Cin ? n->Cin : (in0->ndims >= 3u ? in0->shape[2] : 0u);
        ndims = 3u;
        shape[0] = H; shape[1] = W; shape[2] = C; shape[3] = 0u;
    } else if (n->op == ERHAI_MIL_OP_CONV) {
        uint32_t H = n->H ? n->H : (in0->ndims >= 3u ? in0->shape[0] : 0u);
        uint32_t W = n->W ? n->W : (in0->ndims >= 3u ? in0->shape[1] : 0u);
        uint32_t Cout = n->Cout ? n->Cout : (in0->ndims >= 3u ? in0->shape[2] : 0u);
        ndims = 3u;
        shape[0] = H; shape[1] = W; shape[2] = Cout; shape[3] = 0u;
    } else if (n->op == ERHAI_MIL_OP_LINEAR || n->op == ERHAI_MIL_OP_MATMUL) {
        uint32_t M = n->M ? n->M : 1u;
        uint32_t N = n->N ? n->N : n->Cout;
        if (!has_explicit_dtype && in0->dtype == ERHAI_MIL_DTYPE_I8 &&
            n->quant_type == ERHAI_QUANT_I8) {
            dtype = ERHAI_MIL_DTYPE_I32;
        }
        ndims = 2u;
        shape[0] = M; shape[1] = N; shape[2] = 0u; shape[3] = 0u;
    }
    return mil_add_or_get_tensor(g, out_name, dtype, ndims, shape, out_id);
}

/* ============================================================================
 * 1. Bounded Zero-Dependency JSON Parser for Standard .espresso.net IR
 * ============================================================================ */

typedef struct {
    const char *buf;
    size_t      len;
    size_t      pos;
    uint32_t    depth;
} json_cur_t;

static void json_skip_ws(json_cur_t *c) {
    while (c->pos < c->len) {
        unsigned char ch = (unsigned char)c->buf[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') c->pos++;
        else break;
    }
}

static int json_expect(json_cur_t *c, char ch) {
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != ch) return EINVAL;
    c->pos++;
    return 0;
}

static int json_parse_string(json_cur_t *c, char *out, size_t out_cap) {
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != '"') return EINVAL;
    c->pos++;
    size_t w = 0u;
    while (c->pos < c->len) {
        char ch = c->buf[c->pos++];
        if (ch == '"') {
            if (out && out_cap > 0u) out[w < out_cap ? w : (out_cap - 1u)] = '\0';
            return 0;
        }
        if (ch == '\\') {
            if (c->pos >= c->len) return EINVAL;
            ch = c->buf[c->pos++];
        } else if ((unsigned char)ch < 0x20u) {
            return EINVAL;
        }
        if (out && w + 1u < out_cap) out[w++] = ch;
    }
    return EINVAL;
}

static int json_parse_number(json_cur_t *c, double *out_val) {
    json_skip_ws(c);
    if (c->pos >= c->len) return EINVAL;
    size_t start = c->pos;
    if (c->buf[c->pos] == '-') c->pos++;
    if (c->pos >= c->len || !isdigit((unsigned char)c->buf[c->pos])) return EINVAL;
    while (c->pos < c->len && isdigit((unsigned char)c->buf[c->pos])) c->pos++;
    if (c->pos < c->len && c->buf[c->pos] == '.') {
        c->pos++;
        if (c->pos >= c->len || !isdigit((unsigned char)c->buf[c->pos])) return EINVAL;
        while (c->pos < c->len && isdigit((unsigned char)c->buf[c->pos])) c->pos++;
    }
    if (c->pos < c->len && (c->buf[c->pos] == 'e' || c->buf[c->pos] == 'E')) {
        c->pos++;
        if (c->pos < c->len && (c->buf[c->pos] == '+' || c->buf[c->pos] == '-')) c->pos++;
        if (c->pos >= c->len || !isdigit((unsigned char)c->buf[c->pos])) return EINVAL;
        while (c->pos < c->len && isdigit((unsigned char)c->buf[c->pos])) c->pos++;
    }
    size_t nlen = c->pos - start;
    if (nlen == 0u || nlen >= 64u) return EINVAL;
    char tmp[64];
    memcpy(tmp, c->buf + start, nlen);
    tmp[nlen] = '\0';
    char *endp = NULL;
    double v = strtod(tmp, &endp);
    if (!endp || *endp != '\0' || !isfinite(v)) return EINVAL;
    if (out_val) *out_val = v;
    return 0;
}

static int json_skip_value(json_cur_t *c) {
    json_skip_ws(c);
    if (c->pos >= c->len) return EINVAL;
    if (c->depth >= ERHAI_MIL_MAX_JSON_DEPTH) return EOVERFLOW;
    char ch = c->buf[c->pos];
    if (ch == '"') return json_parse_string(c, NULL, 0u);
    if (ch == '{') {
        c->depth++;
        c->pos++;
        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] == '}') {
            c->pos++;
            c->depth--;
            return 0;
        }
        for (;;) {
            if (json_parse_string(c, NULL, 0u) != 0) return EINVAL;
            if (json_expect(c, ':') != 0) return EINVAL;
            if (json_skip_value(c) != 0) return EINVAL;
            json_skip_ws(c);
            if (c->pos >= c->len) return EINVAL;
            if (c->buf[c->pos] == ',') { c->pos++; continue; }
            if (c->buf[c->pos] == '}') { c->pos++; c->depth--; return 0; }
            return EINVAL;
        }
    }
    if (ch == '[') {
        c->depth++;
        c->pos++;
        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] == ']') {
            c->pos++;
            c->depth--;
            return 0;
        }
        for (;;) {
            if (json_skip_value(c) != 0) return EINVAL;
            json_skip_ws(c);
            if (c->pos >= c->len) return EINVAL;
            if (c->buf[c->pos] == ',') { c->pos++; continue; }
            if (c->buf[c->pos] == ']') { c->pos++; c->depth--; return 0; }
            return EINVAL;
        }
    }
    if (ch == 't' && c->pos + 4u <= c->len && memcmp(c->buf + c->pos, "true", 4u) == 0) {
        c->pos += 4u; return 0;
    }
    if (ch == 'f' && c->pos + 5u <= c->len && memcmp(c->buf + c->pos, "false", 5u) == 0) {
        c->pos += 5u; return 0;
    }
    if (ch == 'n' && c->pos + 4u <= c->len && memcmp(c->buf + c->pos, "null", 4u) == 0) {
        c->pos += 4u; return 0;
    }
    return json_parse_number(c, NULL);
}

static int json_parse_inputs_array(json_cur_t *c, erhai_mil_graph_t *g) {
    if (json_expect(c, '[') != 0) return EINVAL;
    json_skip_ws(c);
    if (c->pos < c->len && c->buf[c->pos] == ']') { c->pos++; return 0; }
    for (;;) {
        if (json_expect(c, '{') != 0) return EINVAL;
        char name[ERHAI_MIL_MAX_NAME] = {0};
        uint32_t dtype = ERHAI_MIL_DTYPE_F32;
        uint32_t shape[4] = {0};
        uint32_t ndims = 0u;

        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] != '}') {
            for (;;) {
                char key[32] = {0};
                if (json_parse_string(c, key, sizeof(key)) != 0) return EINVAL;
                if (json_expect(c, ':') != 0) return EINVAL;
                if (strcmp(key, "name") == 0) {
                    if (json_parse_string(c, name, sizeof(name)) != 0) return EINVAL;
                } else if (strcmp(key, "dtype") == 0) {
                    char ds[16] = {0};
                    if (json_parse_string(c, ds, sizeof(ds)) != 0) return EINVAL;
                    if (mil_parse_dtype_name(ds, &dtype) != 0) return EINVAL;
                } else if (strcmp(key, "shape") == 0) {
                    if (json_expect(c, '[') != 0) return EINVAL;
                    ndims = 0u;
                    json_skip_ws(c);
                    if (c->pos < c->len && c->buf[c->pos] != ']') {
                        for (;;) {
                            double v = 0.0;
                            if (json_parse_number(c, &v) != 0 || v <= 0.0 || v > 16777216.0) return EINVAL;
                            if (ndims >= 4u) return EINVAL;
                            shape[ndims++] = (uint32_t)v;
                            json_skip_ws(c);
                            if (c->pos >= c->len) return EINVAL;
                            if (c->buf[c->pos] == ',') { c->pos++; continue; }
                            if (c->buf[c->pos] == ']') { c->pos++; break; }
                            return EINVAL;
                        }
                    } else {
                        c->pos++;
                    }
                } else {
                    if (json_skip_value(c) != 0) return EINVAL;
                }
                json_skip_ws(c);
                if (c->pos >= c->len) return EINVAL;
                if (c->buf[c->pos] == ',') { c->pos++; continue; }
                if (c->buf[c->pos] == '}') { c->pos++; break; }
                return EINVAL;
            }
        } else {
            c->pos++;
        }

        if (!name[0] || ndims == 0u || g->num_inputs >= ERHAI_MIL_MAX_IO) return EINVAL;
        uint32_t tid = 0u;
        int rc = mil_add_or_get_tensor(g, name, dtype, ndims, shape, &tid);
        if (rc != 0) return rc;
        g->tensors[tid].is_input = 1;
        g->tensors[tid].io_index = (int)g->num_inputs;
        g->input_ids[g->num_inputs++] = tid;

        json_skip_ws(c);
        if (c->pos >= c->len) return EINVAL;
        if (c->buf[c->pos] == ',') { c->pos++; continue; }
        if (c->buf[c->pos] == ']') { c->pos++; return 0; }
        return EINVAL;
    }
}

static int json_parse_layers_array(json_cur_t *c, erhai_mil_graph_t *g) {
    if (json_expect(c, '[') != 0) return EINVAL;
    json_skip_ws(c);
    if (c->pos < c->len && c->buf[c->pos] == ']') { c->pos++; return 0; }
    for (;;) {
        if (g->num_nodes >= ERHAI_MIL_MAX_NODES) return ENOSPC;
        if (json_expect(c, '{') != 0) return EINVAL;
        mil_node_t n;
        memset(&n, 0, sizeof(n));
        n.in0 = UINT32_MAX;
        n.in1 = UINT32_MAX;
        n.out = UINT32_MAX;
        n.mult = 1;
        n.out_min = -128;
        n.out_max = 127;
        n.eps = 1e-5f;

        char type_s[ERHAI_MIL_MAX_NAME] = {0};
        char bot0[ERHAI_MIL_MAX_NAME] = {0};
        char bot1[ERHAI_MIL_MAX_NAME] = {0};
        char top[ERHAI_MIL_MAX_NAME] = {0};
        uint32_t out_dtype = ERHAI_MIL_DTYPE_F32;
        int has_out_dtype = 0;

        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] != '}') {
            for (;;) {
                char key[32] = {0};
                if (json_parse_string(c, key, sizeof(key)) != 0) return EINVAL;
                if (json_expect(c, ':') != 0) return EINVAL;
                double num = 0.0;
                char sval[ERHAI_MIL_MAX_NAME] = {0};

                if (strcmp(key, "name") == 0) {
                    if (json_parse_string(c, n.name, sizeof(n.name)) != 0) return EINVAL;
                } else if (strcmp(key, "type") == 0) {
                    if (json_parse_string(c, type_s, sizeof(type_s)) != 0) return EINVAL;
                } else if (strcmp(key, "bottom") == 0) {
                    if (json_parse_string(c, bot0, sizeof(bot0)) != 0) return EINVAL;
                    /* Espresso allows comma-separated multi-bottom "a,b" */
                    char *comma = strchr(bot0, ',');
                    if (comma) {
                        *comma = '\0';
                        snprintf(bot1, sizeof(bot1), "%s", comma + 1);
                    }
                } else if (strcmp(key, "bottom2") == 0) {
                    if (json_parse_string(c, bot1, sizeof(bot1)) != 0) return EINVAL;
                } else if (strcmp(key, "top") == 0) {
                    if (json_parse_string(c, top, sizeof(top)) != 0) return EINVAL;
                } else if (strcmp(key, "quant") == 0) {
                    if (json_parse_string(c, sval, sizeof(sval)) != 0) return EINVAL;
                    n.quant_type = mil_parse_quant_name(sval);
                } else if (strcmp(key, "layout") == 0) {
                    if (json_parse_string(c, sval, sizeof(sval)) != 0) return EINVAL;
                    n.weight_layout = mil_parse_layout_name(sval);
                } else if (strcmp(key, "out_dtype") == 0 || strcmp(key, "dtype") == 0) {
                    if (json_parse_string(c, sval, sizeof(sval)) != 0) return EINVAL;
                    if (mil_parse_dtype_name(sval, &out_dtype) != 0) return EINVAL;
                    has_out_dtype = 1;
                } else if (strcmp(key, "H") == 0 || strcmp(key, "Ny") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.H = (uint32_t)num;
                } else if (strcmp(key, "W") == 0 || strcmp(key, "Nx") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.W = (uint32_t)num;
                } else if (strcmp(key, "C") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.Cin = (uint32_t)num; n.Cout = (uint32_t)num;
                } else if (strcmp(key, "Cin") == 0 || strcmp(key, "nB") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.Cin = (uint32_t)num;
                } else if (strcmp(key, "Cout") == 0 || strcmp(key, "nC") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.Cout = (uint32_t)num;
                } else if (strcmp(key, "M") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.M = (uint32_t)num;
                } else if (strcmp(key, "N") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.N = (uint32_t)num;
                } else if (strcmp(key, "K") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.K = (uint32_t)num;
                } else if (strcmp(key, "K_size") == 0 || strcmp(key, "kernel_size") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.kernel_size = (uint32_t)num;
                } else if (strcmp(key, "weights_offset") == 0 || strcmp(key, "w_off") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.weights_offset = (uint32_t)num;
                } else if (strcmp(key, "weights_len") == 0 || strcmp(key, "w_len") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.weights_len = (uint32_t)num;
                } else if (strcmp(key, "bias_offset") == 0 || strcmp(key, "b_off") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.bias_offset = (uint32_t)num;
                } else if (strcmp(key, "bias_len") == 0 || strcmp(key, "b_len") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0) return EINVAL;
                    n.bias_len = (uint32_t)num;
                } else if (strcmp(key, "mult") == 0) {
                    if (json_parse_number(c, &num) != 0) return EINVAL;
                    n.mult = (int32_t)num;
                } else if (strcmp(key, "shift") == 0) {
                    if (json_parse_number(c, &num) != 0 || num < 0.0 || num > 62.0) return EINVAL;
                    n.shift = (uint32_t)num;
                } else if (strcmp(key, "out_min") == 0) {
                    if (json_parse_number(c, &num) != 0) return EINVAL;
                    n.out_min = (int32_t)num;
                } else if (strcmp(key, "out_max") == 0) {
                    if (json_parse_number(c, &num) != 0) return EINVAL;
                    n.out_max = (int32_t)num;
                } else if (strcmp(key, "has_relu6") == 0 || strcmp(key, "fused_relu6") == 0) {
                    if (json_parse_number(c, &num) != 0) return EINVAL;
                    n.has_relu6 = (num != 0.0) ? 1u : 0u;
                } else if (strcmp(key, "eps") == 0) {
                    if (json_parse_number(c, &num) != 0 || num <= 0.0) return EINVAL;
                    n.eps = (float)num;
                } else {
                    if (json_skip_value(c) != 0) return EINVAL;
                }

                json_skip_ws(c);
                if (c->pos >= c->len) return EINVAL;
                if (c->buf[c->pos] == ',') { c->pos++; continue; }
                if (c->buf[c->pos] == '}') { c->pos++; break; }
                return EINVAL;
            }
        } else {
            c->pos++;
        }

        if (!type_s[0] || !bot0[0] || !top[0]) return EINVAL;
        n.op = mil_parse_op_name(type_s);
        int i0 = mil_find_tensor(g, bot0);
        if (i0 < 0) return EINVAL;
        n.in0 = (uint32_t)i0;
        if (bot1[0]) {
            int i1 = mil_find_tensor(g, bot1);
            if (i1 < 0) return EINVAL;
            n.in1 = (uint32_t)i1;
        }
        if (n.has_relu6 && n.out_min < 0) n.out_min = 0;

        int rc = mil_infer_output_tensor(g, &n, top, out_dtype, has_out_dtype, &n.out);
        if (rc != 0) return rc;
        g->nodes[g->num_nodes++] = n;

        json_skip_ws(c);
        if (c->pos >= c->len) return EINVAL;
        if (c->buf[c->pos] == ',') { c->pos++; continue; }
        if (c->buf[c->pos] == ']') { c->pos++; return 0; }
        return EINVAL;
    }
}

static int mil_parse_espresso_json(erhai_mil_graph_t *g, const char *buf, size_t len) {
    json_cur_t c;
    c.buf = buf;
    c.len = len;
    c.pos = 0u;
    c.depth = 0u;

    char output_names[ERHAI_MIL_MAX_IO][ERHAI_MIL_MAX_NAME];
    uint32_t n_out_names = 0u;
    memset(output_names, 0, sizeof(output_names));

    if (json_expect(&c, '{') != 0) return EINVAL;
    json_skip_ws(&c);
    if (c.pos >= c.len || c.buf[c.pos] == '}') return EINVAL;

    for (;;) {
        char key[32] = {0};
        if (json_parse_string(&c, key, sizeof(key)) != 0) return EINVAL;
        if (json_expect(&c, ':') != 0) return EINVAL;
        if (strcmp(key, "inputs") == 0) {
            int rc = json_parse_inputs_array(&c, g);
            if (rc != 0) return rc;
        } else if (strcmp(key, "layers") == 0) {
            int rc = json_parse_layers_array(&c, g);
            if (rc != 0) return rc;
        } else if (strcmp(key, "outputs") == 0) {
            if (json_expect(&c, '[') != 0) return EINVAL;
            json_skip_ws(&c);
            if (c.pos < c.len && c.buf[c.pos] != ']') {
                for (;;) {
                    if (n_out_names >= ERHAI_MIL_MAX_IO) return EINVAL;
                    if (json_parse_string(&c, output_names[n_out_names], ERHAI_MIL_MAX_NAME) != 0) {
                        return EINVAL;
                    }
                    n_out_names++;
                    json_skip_ws(&c);
                    if (c.pos >= c.len) return EINVAL;
                    if (c.buf[c.pos] == ',') { c.pos++; continue; }
                    if (c.buf[c.pos] == ']') { c.pos++; break; }
                    return EINVAL;
                }
            } else {
                c.pos++;
            }
        } else {
            if (json_skip_value(&c) != 0) return EINVAL;
        }
        json_skip_ws(&c);
        if (c.pos >= c.len) return EINVAL;
        if (c.buf[c.pos] == ',') { c.pos++; continue; }
        if (c.buf[c.pos] == '}') { c.pos++; break; }
        return EINVAL;
    }

    json_skip_ws(&c);
    if (c.pos != c.len) return EINVAL;

    if (n_out_names == 0u || g->num_inputs == 0u || g->num_nodes == 0u) return EINVAL;
    for (uint32_t i = 0; i < n_out_names; ++i) {
        int tid = mil_find_tensor(g, output_names[i]);
        if (tid < 0) return EINVAL;
        g->tensors[tid].is_output = 1;
        g->tensors[tid].io_index = (int)g->num_outputs;
        g->output_ids[g->num_outputs++] = (uint32_t)tid;
    }
    return 0;
}

/* ============================================================================
 * 2. Bounded Simplified MIL Text IR Parser
 * Format:
 *   input %x : f32[1,2048]
 *   %h = rms_norm(%x, w_off=0, eps=1e-5)
 *   %g = linear(%h, N=2048, K=2048, quant=q4_0, w_off=8192)
 *   output %y
 * ============================================================================ */

static char *mil_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0u && (isspace((unsigned char)s[n - 1u]) || s[n - 1u] == ';')) {
        s[--n] = '\0';
    }
    return s;
}

static const char *mil_strip_pct(const char *s) {
    return (s && s[0] == '%') ? (s + 1) : s;
}

static int mil_parse_text_ir(erhai_mil_graph_t *g, const char *buf, size_t len) {
    char *copy = (char *)malloc(len + 1u);
    if (!copy) return ENOMEM;
    memcpy(copy, buf, len);
    copy[len] = '\0';

    int rc = 0;
    char *save_line = NULL;
    char *line = strtok_r(copy, "\r\n", &save_line);
    while (line && rc == 0) {
        char *p = mil_trim(line);
        if (p[0] == '\0' || p[0] == '#' || (p[0] == '/' && p[1] == '/')) {
            line = strtok_r(NULL, "\r\n", &save_line);
            continue;
        }
        if (strncmp(p, "input ", 6u) == 0) {
            if (g->num_inputs >= ERHAI_MIL_MAX_IO) { rc = EINVAL; break; }
            char *colon = strchr(p + 6, ':');
            if (!colon) { rc = EINVAL; break; }
            *colon = '\0';
            const char *tname = mil_strip_pct(mil_trim(p + 6));
            char *spec = mil_trim(colon + 1);
            char *lbr = strchr(spec, '[');
            char *rbr = lbr ? strchr(lbr + 1, ']') : NULL;
            if (!lbr || !rbr || rbr[1] != '\0') { rc = EINVAL; break; }
            *lbr = '\0';
            *rbr = '\0';
            uint32_t dtype = 0u;
            if (mil_parse_dtype_name(mil_trim(spec), &dtype) != 0) { rc = EINVAL; break; }
            uint32_t shape[4] = {0};
            uint32_t ndims = 0u;
            char *save_dim = NULL;
            char *dtok = strtok_r(lbr + 1, ",x", &save_dim);
            while (dtok) {
                char *endp = NULL;
                unsigned long v = strtoul(mil_trim(dtok), &endp, 10);
                if (!endp || *endp != '\0' || v == 0ul || v > 16777216ul || ndims >= 4u) {
                    rc = EINVAL; break;
                }
                shape[ndims++] = (uint32_t)v;
                dtok = strtok_r(NULL, ",x", &save_dim);
            }
            if (rc != 0 || ndims == 0u) { rc = EINVAL; break; }
            uint32_t tid = 0u;
            rc = mil_add_or_get_tensor(g, tname, dtype, ndims, shape, &tid);
            if (rc != 0) break;
            g->tensors[tid].is_input = 1;
            g->tensors[tid].io_index = (int)g->num_inputs;
            g->input_ids[g->num_inputs++] = tid;
        } else if (strncmp(p, "output ", 7u) == 0) {
            if (g->num_outputs >= ERHAI_MIL_MAX_IO) { rc = EINVAL; break; }
            const char *tname = mil_strip_pct(mil_trim(p + 7));
            int tid = mil_find_tensor(g, tname);
            if (tid < 0) { rc = EINVAL; break; }
            g->tensors[tid].is_output = 1;
            g->tensors[tid].io_index = (int)g->num_outputs;
            g->output_ids[g->num_outputs++] = (uint32_t)tid;
        } else if (p[0] == '%') {
            if (g->num_nodes >= ERHAI_MIL_MAX_NODES) { rc = ENOSPC; break; }
            char *eq = strchr(p, '=');
            char *lp = eq ? strchr(eq + 1, '(') : NULL;
            char *rp = lp ? strrchr(lp + 1, ')') : NULL;
            if (!eq || !lp || !rp || rp[1] != '\0') { rc = EINVAL; break; }
            *eq = '\0';
            *lp = '\0';
            *rp = '\0';
            const char *out_name = mil_strip_pct(mil_trim(p));
            const char *op_str = mil_trim(eq + 1);

            mil_node_t n;
            memset(&n, 0, sizeof(n));
            snprintf(n.name, sizeof(n.name), "%s", out_name);
            n.op = mil_parse_op_name(op_str);
            n.in0 = UINT32_MAX;
            n.in1 = UINT32_MAX;
            n.out = UINT32_MAX;
            n.mult = 1;
            n.out_min = -128;
            n.out_max = 127;
            n.eps = 1e-5f;
            uint32_t out_dtype = ERHAI_MIL_DTYPE_F32;
            int has_out_dtype = 0;

            char *save_arg = NULL;
            char *arg = strtok_r(lp + 1, ",", &save_arg);
            while (arg && rc == 0) {
                char *a = mil_trim(arg);
                char *aeq = strchr(a, '=');
                if (!aeq) {
                    const char *ref = mil_strip_pct(a);
                    int tid = mil_find_tensor(g, ref);
                    if (tid < 0) { rc = EINVAL; break; }
                    if (n.in0 == UINT32_MAX) n.in0 = (uint32_t)tid;
                    else if (n.in1 == UINT32_MAX) n.in1 = (uint32_t)tid;
                    else { rc = EINVAL; break; }
                } else {
                    *aeq = '\0';
                    const char *k = mil_trim(a);
                    const char *v = mil_trim(aeq + 1);
                    if (strcmp(k, "quant") == 0) n.quant_type = mil_parse_quant_name(v);
                    else if (strcmp(k, "layout") == 0) n.weight_layout = mil_parse_layout_name(v);
                    else if (strcmp(k, "dtype") == 0 || strcmp(k, "out_dtype") == 0) {
                        if (mil_parse_dtype_name(v, &out_dtype) != 0) { rc = EINVAL; break; }
                        has_out_dtype = 1;
                    } else if (strcmp(k, "H") == 0) n.H = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "W") == 0) n.W = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "C") == 0) { n.Cin = (uint32_t)strtoul(v, NULL, 10); n.Cout = n.Cin; }
                    else if (strcmp(k, "Cin") == 0) n.Cin = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "Cout") == 0) n.Cout = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "M") == 0) n.M = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "N") == 0) n.N = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "K") == 0) n.K = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "w_off") == 0) n.weights_offset = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "w_len") == 0) n.weights_len = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "b_off") == 0) n.bias_offset = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "b_len") == 0) n.bias_len = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "mult") == 0) n.mult = (int32_t)strtol(v, NULL, 10);
                    else if (strcmp(k, "shift") == 0) n.shift = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "out_min") == 0) n.out_min = (int32_t)strtol(v, NULL, 10);
                    else if (strcmp(k, "out_max") == 0) n.out_max = (int32_t)strtol(v, NULL, 10);
                    else if (strcmp(k, "relu6") == 0) n.has_relu6 = (uint32_t)strtoul(v, NULL, 10);
                    else if (strcmp(k, "eps") == 0) n.eps = strtof(v, NULL);
                    else { rc = EINVAL; break; }
                }
                arg = strtok_r(NULL, ",", &save_arg);
            }
            if (rc != 0 || n.in0 == UINT32_MAX) { rc = EINVAL; break; }
            if (n.has_relu6 && n.out_min < 0) n.out_min = 0;
            rc = mil_infer_output_tensor(g, &n, out_name, out_dtype, has_out_dtype, &n.out);
            if (rc != 0) break;
            g->nodes[g->num_nodes++] = n;
        } else {
            rc = EINVAL;
            break;
        }
        line = strtok_r(NULL, "\r\n", &save_line);
    }

    free(copy);
    if (rc != 0) return rc;
    if (g->num_inputs == 0u || g->num_outputs == 0u || g->num_nodes == 0u) return EINVAL;
    return 0;
}

/* ============================================================================
 * 3. Bounded Binary MIL IR Parser ("EMIL")
 * ============================================================================ */

static int mil_parse_bin_ir(erhai_mil_graph_t *g, const uint8_t *buf, size_t len) {
    if (len < sizeof(erhai_mil_bin_hdr_t)) return EINVAL;
    erhai_mil_bin_hdr_t hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != ERHAI_MIL_BIN_MAGIC || hdr.version != ERHAI_MIL_ABI_VERSION) return EINVAL;
    if (hdr.num_tensors == 0u || hdr.num_tensors > ERHAI_MIL_MAX_TENSORS ||
        hdr.num_nodes == 0u || hdr.num_nodes > ERHAI_MIL_MAX_NODES ||
        hdr.num_inputs == 0u || hdr.num_inputs > ERHAI_MIL_MAX_IO ||
        hdr.num_outputs == 0u || hdr.num_outputs > ERHAI_MIL_MAX_IO) {
        return EINVAL;
    }
    uint64_t need = (uint64_t)sizeof(erhai_mil_bin_hdr_t) +
                    (uint64_t)hdr.num_tensors * sizeof(erhai_mil_bin_tensor_t) +
                    (uint64_t)hdr.num_nodes * sizeof(erhai_mil_bin_node_t);
    if (need != len) return EINVAL;

    const uint8_t *p = buf + sizeof(hdr);
    for (uint32_t i = 0; i < hdr.num_tensors; ++i) {
        erhai_mil_bin_tensor_t bt;
        memcpy(&bt, p, sizeof(bt));
        p += sizeof(bt);
        bt.name[ERHAI_MIL_MAX_NAME - 1u] = '\0';
        uint32_t tid = 0u;
        int rc = mil_add_or_get_tensor(g, bt.name, bt.dtype, bt.ndims, bt.shape, &tid);
        if (rc != 0) return rc;
    }
    for (uint32_t i = 0; i < hdr.num_inputs; ++i) {
        if (hdr.input_ids[i] >= g->num_tensors) return EINVAL;
        g->tensors[hdr.input_ids[i]].is_input = 1;
        g->tensors[hdr.input_ids[i]].io_index = (int)i;
        g->input_ids[i] = hdr.input_ids[i];
    }
    g->num_inputs = hdr.num_inputs;
    for (uint32_t i = 0; i < hdr.num_outputs; ++i) {
        if (hdr.output_ids[i] >= g->num_tensors) return EINVAL;
        g->tensors[hdr.output_ids[i]].is_output = 1;
        g->tensors[hdr.output_ids[i]].io_index = (int)i;
        g->output_ids[i] = hdr.output_ids[i];
    }
    g->num_outputs = hdr.num_outputs;

    for (uint32_t i = 0; i < hdr.num_nodes; ++i) {
        erhai_mil_bin_node_t bn;
        memcpy(&bn, p, sizeof(bn));
        p += sizeof(bn);
        if (bn.in0 >= g->num_tensors || bn.out >= g->num_tensors) return EINVAL;
        if (bn.in1 != UINT32_MAX && bn.in1 >= g->num_tensors) return EINVAL;
        mil_node_t *n = &g->nodes[g->num_nodes++];
        memset(n, 0, sizeof(*n));
        bn.name[ERHAI_MIL_MAX_NAME - 1u] = '\0';
        memcpy(n->name, bn.name, ERHAI_MIL_MAX_NAME);
        n->op = bn.op;
        n->in0 = bn.in0;
        n->in1 = bn.in1;
        n->out = bn.out;
        n->H = bn.H; n->W = bn.W; n->Cin = bn.Cin; n->Cout = bn.Cout;
        n->M = bn.M; n->N = bn.N; n->K = bn.K;
        n->kernel_size = bn.kernel_size;
        n->quant_type = bn.quant_type;
        n->weight_layout = bn.weight_layout;
        n->weights_offset = bn.weights_offset;
        n->weights_len = bn.weights_len;
        n->bias_offset = bn.bias_offset;
        n->bias_len = bn.bias_len;
        n->mult = bn.mult;
        n->shift = bn.shift;
        n->out_min = bn.out_min;
        n->out_max = bn.out_max;
        n->has_relu6 = bn.has_relu6;
        n->eps = bn.eps > 0.0f ? bn.eps : 1e-5f;
    }
    return 0;
}

/* ============================================================================
 * 4. Subgraph Partitioner & Bounds Verification
 * ============================================================================ */

static int mil_check_range(uint32_t off, uint32_t len, uint32_t total) {
    if (len == 0u) return 0;
    if ((uint64_t)off + (uint64_t)len > (uint64_t)total) return EINVAL;
    return 0;
}

static int mil_validate_and_partition(erhai_mil_graph_t *g, erhai_mil_compile_report_t *rep) {
    memset(rep, 0, sizeof(*rep));
    rep->num_tensors = g->num_tensors;
    rep->num_nodes = g->num_nodes;
    rep->num_inputs = g->num_inputs;
    rep->num_outputs = g->num_outputs;

    for (uint32_t i = 0; i < g->num_inputs; ++i) {
        rep->in_bytes[i] = (uint32_t)g->tensors[g->input_ids[i]].nbytes;
    }
    for (uint32_t i = 0; i < g->num_outputs; ++i) {
        rep->out_bytes[i] = (uint32_t)g->tensors[g->output_ids[i]].nbytes;
    }
    for (uint32_t i = 0; i < g->num_tensors; ++i) {
        if (!g->tensors[i].is_input && !g->tensors[i].is_output) {
            rep->total_intermediate_bytes += g->tensors[i].nbytes;
        }
    }

    for (uint32_t i = 0; i < g->num_nodes; ++i) {
        mil_node_t *n = &g->nodes[i];
        const mil_tensor_t *in0 = &g->tensors[n->in0];
        const mil_tensor_t *out = &g->tensors[n->out];
        n->target = ERHAI_MIL_TARGET_CPU_REF;

        switch (n->op) {
        case ERHAI_MIL_OP_DEPTHWISE_CONV: {
            if (n->H == 0u && in0->ndims >= 3u) n->H = in0->shape[0];
            if (n->W == 0u && in0->ndims >= 3u) n->W = in0->shape[1];
            if (n->Cin == 0u && in0->ndims >= 3u) n->Cin = in0->shape[2];
            if (n->H == 0u || n->W == 0u || n->Cin == 0u) return EINVAL;
            if ((uint64_t)n->H * n->W * n->Cin != in0->numel || out->numel != in0->numel) return EINVAL;
            if (n->weights_len == 0u) n->weights_len = 9u * n->Cin;
            if (n->bias_len == 0u) n->bias_len = n->Cin * (uint32_t)sizeof(int32_t);
            if (mil_check_range(n->weights_offset, n->weights_len, g->weights_len) != 0 ||
                mil_check_range(n->bias_offset, n->bias_len, g->weights_len) != 0) return EINVAL;
            if (in0->dtype == ERHAI_MIL_DTYPE_I8 && out->dtype == ERHAI_MIL_DTYPE_I8 &&
                n->Cin >= 4u && (n->Cin & 3u) == 0u && (n->kernel_size == 0u || n->kernel_size == 3u)) {
                n->target = ERHAI_MIL_TARGET_CDSP_ML;
            }
            break;
        }
        case ERHAI_MIL_OP_CONV: {
            if (n->H == 0u && in0->ndims >= 3u) n->H = in0->shape[0];
            if (n->W == 0u && in0->ndims >= 3u) n->W = in0->shape[1];
            if (n->Cin == 0u && in0->ndims >= 3u) n->Cin = in0->shape[2];
            if (n->Cout == 0u && out->ndims >= 3u) n->Cout = out->shape[2];
            if (n->H == 0u || n->W == 0u || n->Cin == 0u || n->Cout == 0u) return EINVAL;
            if ((uint64_t)n->H * n->W * n->Cin != in0->numel ||
                (uint64_t)n->H * n->W * n->Cout != out->numel) return EINVAL;
            if (n->weights_len == 0u) n->weights_len = n->Cout * n->Cin;
            if (n->bias_len == 0u) n->bias_len = n->Cout * (uint32_t)sizeof(int32_t);
            if (mil_check_range(n->weights_offset, n->weights_len, g->weights_len) != 0 ||
                mil_check_range(n->bias_offset, n->bias_len, g->weights_len) != 0) return EINVAL;
            if (in0->dtype == ERHAI_MIL_DTYPE_I8 && out->dtype == ERHAI_MIL_DTYPE_I8 &&
                n->Cin >= 4u && n->Cout >= 4u && (n->kernel_size == 0u || n->kernel_size == 1u)) {
                n->target = ERHAI_MIL_TARGET_CDSP_ML;
            }
            break;
        }
        case ERHAI_MIL_OP_LINEAR:
        case ERHAI_MIL_OP_MATMUL: {
            if (n->M == 0u) n->M = 1u;
            if (n->K == 0u) n->K = (uint32_t)(in0->numel / n->M);
            if (n->N == 0u) n->N = n->Cout ? n->Cout : (uint32_t)(out->numel / n->M);
            if (n->M == 0u || n->N == 0u || n->K == 0u) return EINVAL;
            if ((uint64_t)n->M * n->K != in0->numel || (uint64_t)n->M * n->N != out->numel) return EINVAL;
            if (in0->dtype == ERHAI_MIL_DTYPE_I8 && out->dtype == ERHAI_MIL_DTYPE_I32) {
                n->quant_type = ERHAI_QUANT_I8;
                if (n->weights_len == 0u) n->weights_len = n->N * n->K;
                if (mil_check_range(n->weights_offset, n->weights_len, g->weights_len) != 0) return EINVAL;
                if (n->N >= 4u && n->K >= 16u) {
                    n->target = ERHAI_MIL_TARGET_CDSP_ML;
                }
            } else if (in0->dtype == ERHAI_MIL_DTYPE_F32 && out->dtype == ERHAI_MIL_DTYPE_F32) {
                size_t wneed = erhai_llm_matrix_bytes(n->N, n->K, n->quant_type, n->weight_layout);
                if (n->weights_len == 0u) n->weights_len = (uint32_t)wneed;
                if (n->weights_len < wneed) return EINVAL;
                if (mil_check_range(n->weights_offset, n->weights_len, g->weights_len) != 0) return EINVAL;
                if (n->bias_len > 0u) {
                    if (n->bias_len < n->N * sizeof(float)) return EINVAL;
                    if (mil_check_range(n->bias_offset, n->bias_len, g->weights_len) != 0) return EINVAL;
                }
                if (n->M == 1u && n->N >= 4u && n->K >= 32u && (n->K % 32u) == 0u &&
                    (n->quant_type == ERHAI_QUANT_Q4_0 || n->quant_type == ERHAI_QUANT_Q8_0 ||
                     n->quant_type == ERHAI_QUANT_Q4_128 || n->quant_type == ERHAI_QUANT_LUT2 ||
                     n->quant_type == ERHAI_QUANT_LUT4)) {
                    int k_ok = 1;
                    if (n->quant_type == ERHAI_QUANT_Q4_128 && (n->K % 128u) != 0u) k_ok = 0;
                    if (n->quant_type == ERHAI_QUANT_LUT2 && (n->K % ERHAI_QK_LUT2) != 0u) k_ok = 0;
                    if (n->quant_type == ERHAI_QUANT_LUT4 && (n->K % ERHAI_QK_LUT4) != 0u) k_ok = 0;
                    if (k_ok) {
                        n->target = ERHAI_MIL_TARGET_CDSP_LLM;
                    }
                }
            } else {
                return EINVAL;
            }
            break;
        }
        case ERHAI_MIL_OP_RMS_NORM:
        case ERHAI_MIL_OP_LAYER_NORM: {
            if (in0->dtype != ERHAI_MIL_DTYPE_F32 || out->dtype != ERHAI_MIL_DTYPE_F32 ||
                in0->numel != out->numel) return EINVAL;
            if (n->weights_len > 0u) {
                if (mil_check_range(n->weights_offset, n->weights_len, g->weights_len) != 0) return EINVAL;
            }
            if (n->bias_len > 0u) {
                if (mil_check_range(n->bias_offset, n->bias_len, g->weights_len) != 0) return EINVAL;
            }
            break;
        }
        case ERHAI_MIL_OP_ADD:
        case ERHAI_MIL_OP_MUL: {
            if (n->in1 == UINT32_MAX || n->in1 >= g->num_tensors) return EINVAL;
            const mil_tensor_t *in1 = &g->tensors[n->in1];
            if (in0->dtype != in1->dtype || in0->dtype != out->dtype ||
                in0->numel != in1->numel || in0->numel != out->numel) return EINVAL;
            break;
        }
        case ERHAI_MIL_OP_SOFTMAX:
        case ERHAI_MIL_OP_SILU:
        case ERHAI_MIL_OP_GELU:
        case ERHAI_MIL_OP_RELU:
        case ERHAI_MIL_OP_RELU6: {
            if (in0->dtype != out->dtype || in0->numel != out->numel) return EINVAL;
            break;
        }
        case ERHAI_MIL_OP_UNSUPPORTED:
        default:
            n->target = ERHAI_MIL_TARGET_CPU_REF;
            rep->unsupported_nodes++;
            break;
        }

        if (n->target == ERHAI_MIL_TARGET_CDSP_ML) rep->cdsp_ml_nodes++;
        else if (n->target == ERHAI_MIL_TARGET_CDSP_LLM) rep->cdsp_llm_nodes++;
        else rep->cpu_nodes++;
    }

    return 0;
}

/* ============================================================================
 * 5. CPU Reference Execution for All 13 Ops + Accuracy Gate Helpers
 * ============================================================================ */

static void mil_unpack_v128_q4_0_to_planar(const uint8_t *v128, uint8_t *planar,
                                           uint32_t N, uint32_t K) {
    uint32_t nb = K / ERHAI_QK4_0;
    size_t qs_bytes = (size_t)nb * 16u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    const uint8_t *src = v128;
    for (uint32_t r = 0; r < N; r += 4u) {
        for (uint32_t b = 0; b < nb; b += 32u) {
            for (uint32_t rr = 0; rr < 4u; ++rr) {
                uint8_t *row_qs = planar + (size_t)(r + rr) * row_bytes;
                uint16_t *row_d = (uint16_t *)(row_qs + qs_bytes);
                memcpy(row_d + b, src, 64u);
                src += 64u;
            }
            for (uint32_t g = 0; g < 4u; ++g) {
                size_t boff = (size_t)(b + g * 8u) * 16u;
                for (uint32_t rr = 0; rr < 4u; ++rr) {
                    uint8_t *row_qs = planar + (size_t)(r + rr) * row_bytes;
                    memcpy(row_qs + boff, src, 128u);
                    src += 128u;
                }
            }
        }
    }
}

static void mil_unpack_v128_q8_0_to_planar(const uint8_t *v128, uint8_t *planar,
                                           uint32_t N, uint32_t K) {
    uint32_t nb = K / ERHAI_QK8_0;
    size_t qs_bytes = (size_t)nb * 32u;
    size_t row_bytes = qs_bytes + (size_t)nb * sizeof(uint16_t);
    const uint8_t *src = v128;
    for (uint32_t r = 0; r < N; r += 4u) {
        for (uint32_t b = 0; b < nb; b += 32u) {
            for (uint32_t rr = 0; rr < 4u; ++rr) {
                uint8_t *row_qs = planar + (size_t)(r + rr) * row_bytes;
                uint16_t *row_d = (uint16_t *)(row_qs + qs_bytes);
                memcpy(row_d + b, src, 64u);
                src += 64u;
            }
            for (uint32_t g = 0; g < 8u; ++g) {
                size_t boff = (size_t)(b + g * 4u) * 32u;
                for (uint32_t rr = 0; rr < 4u; ++rr) {
                    uint8_t *row_qs = planar + (size_t)(r + rr) * row_bytes;
                    memcpy(row_qs + boff, src, 128u);
                    src += 128u;
                }
            }
        }
    }
}

static int mil_exec_node_cpu(const erhai_mil_graph_t *g, const mil_node_t *n,
                             const void *in0_p, const void *in1_p, void *out_p) {
    const mil_tensor_t *t0 = &g->tensors[n->in0];
    const mil_tensor_t *to = &g->tensors[n->out];
    const uint8_t *w_base = g->weights_copy;

    switch (n->op) {
    case ERHAI_MIL_OP_DEPTHWISE_CONV: {
        erhai_ml_conv_dw3x3_params_t p;
        memset(&p, 0, sizeof(p));
        p.H = n->H; p.W = n->W; p.C = n->Cin;
        p.mult = n->mult; p.shift = n->shift;
        p.out_min = n->out_min; p.out_max = n->out_max;
        erhai_ml_ref_conv2d_dw3x3_i8_scalar(
            (const erhai_i8_t *)in0_p,
            (const erhai_i8_t *)(w_base + n->weights_offset),
            (const erhai_i32_t *)(w_base + n->bias_offset),
            (erhai_i8_t *)out_p, &p);
        return 0;
    }
    case ERHAI_MIL_OP_CONV: {
        erhai_ml_conv_pw1x1_params_t p;
        memset(&p, 0, sizeof(p));
        p.H = n->H; p.W = n->W; p.Cin = n->Cin; p.Cout = n->Cout;
        p.mult = n->mult; p.shift = n->shift;
        p.out_min = n->has_relu6 ? (n->out_min < 0 ? 0 : n->out_min) : n->out_min;
        p.out_max = n->out_max;
#if defined(__aarch64__) && defined(__ARM_NEON)
        erhai_ml_ref_conv2d_pw1x1_i8_neon(
            (const erhai_i8_t *)in0_p,
            (const erhai_i8_t *)(w_base + n->weights_offset),
            (const erhai_i32_t *)(w_base + n->bias_offset),
            (erhai_i8_t *)out_p, &p);
#else
        erhai_ml_ref_conv2d_pw1x1_i8_scalar(
            (const erhai_i8_t *)in0_p,
            (const erhai_i8_t *)(w_base + n->weights_offset),
            (const erhai_i32_t *)(w_base + n->bias_offset),
            (erhai_i8_t *)out_p, &p);
#endif
        return 0;
    }
    case ERHAI_MIL_OP_LINEAR:
    case ERHAI_MIL_OP_MATMUL: {
        const uint8_t *wp = w_base + n->weights_offset;
        if (t0->dtype == ERHAI_MIL_DTYPE_I8 && to->dtype == ERHAI_MIL_DTYPE_I32) {
            if (n->M == 1u) {
#if defined(__aarch64__) && defined(__ARM_NEON)
                erhai_ml_ref_gemv_i8_i32_neon((const erhai_i8_t *)in0_p, (const erhai_i8_t *)wp,
                                              (erhai_i32_t *)out_p, n->N, n->K);
#else
                erhai_ml_ref_gemv_i8_i32_scalar((const erhai_i8_t *)in0_p, (const erhai_i8_t *)wp,
                                                (erhai_i32_t *)out_p, n->N, n->K);
#endif
            } else {
#if defined(__aarch64__) && defined(__ARM_NEON)
                erhai_ml_ref_gemm_i8_i32_neon((const erhai_i8_t *)in0_p, (const erhai_i8_t *)wp,
                                              (erhai_i32_t *)out_p, n->M, n->N, n->K);
#else
                erhai_ml_ref_gemm_i8_i32_scalar((const erhai_i8_t *)in0_p, (const erhai_i8_t *)wp,
                                                (erhai_i32_t *)out_p, n->M, n->N, n->K);
#endif
            }
            return 0;
        }
        /* FP32 activations x quantized or FP32 weights */
        const float *x = (const float *)in0_p;
        float *y = (float *)out_p;
        uint8_t *tmp_planar = NULL;
        const uint8_t *w_use = wp;
        if (n->weight_layout == ERHAI_LAYOUT_V128_4ROW && erhai_llm_can_v128_4row(n->N, n->K) &&
            (n->quant_type == ERHAI_QUANT_Q4_0 || n->quant_type == ERHAI_QUANT_Q8_0 ||
             n->quant_type == ERHAI_QUANT_LUT2 || n->quant_type == ERHAI_QUANT_LUT4)) {
            size_t pbytes = erhai_llm_matrix_bytes(n->N, n->K, n->quant_type, ERHAI_LAYOUT_PLANAR);
            tmp_planar = (uint8_t *)malloc(pbytes);
            if (!tmp_planar) return ENOMEM;
            if (n->quant_type == ERHAI_QUANT_Q4_0) {
                mil_unpack_v128_q4_0_to_planar(wp, tmp_planar, n->N, n->K);
            } else if (n->quant_type == ERHAI_QUANT_Q8_0) {
                mil_unpack_v128_q8_0_to_planar(wp, tmp_planar, n->N, n->K);
            } else if (n->quant_type == ERHAI_QUANT_LUT2) {
                uint32_t ng = n->K / ERHAI_QK_LUT2;
                size_t ib = (size_t)ng * 128u;
                size_t rb = ib + (size_t)ng * 8u;
                const uint8_t *in = wp;
                for (uint32_t r = 0; r < n->N; r += 4u) {
                    for (uint32_t g = 0; g < ng; g += 2u) {
                        for (uint32_t rr = 0; rr < 4u; ++rr) {
                            uint8_t *ri = tmp_planar + (size_t)(r + rr) * rb;
                            memcpy(ri + ib + (size_t)g * 8u, in, 16u);
                            in += 16u;
                        }
                        in += 64u;
                        for (uint32_t sub = 0; sub < 2u; ++sub) {
                            size_t ioff = (size_t)(g + sub) * 128u;
                            for (uint32_t rr = 0; rr < 4u; ++rr) {
                                uint8_t *ri = tmp_planar + (size_t)(r + rr) * rb;
                                memcpy(ri + ioff, in, 128u);
                                in += 128u;
                            }
                        }
                    }
                }
            } else {
                uint32_t ng = n->K / ERHAI_QK_LUT4;
                size_t ib = (size_t)ng * 128u;
                size_t rb = ib + (size_t)ng * 32u;
                const uint8_t *in = wp;
                for (uint32_t r = 0; r < n->N; r += 4u) {
                    for (uint32_t g = 0; g < ng; g += 4u) {
                        for (uint32_t rr = 0; rr < 4u; ++rr) {
                            uint8_t *ri = tmp_planar + (size_t)(r + rr) * rb;
                            memcpy(ri + ib + (size_t)g * 32u, in, 128u);
                            in += 128u;
                        }
                        for (uint32_t sub = 0; sub < 4u; ++sub) {
                            size_t ioff = (size_t)(g + sub) * 128u;
                            for (uint32_t rr = 0; rr < 4u; ++rr) {
                                uint8_t *ri = tmp_planar + (size_t)(r + rr) * rb;
                                memcpy(ri + ioff, in, 128u);
                                in += 128u;
                            }
                        }
                    }
                }
            }
            w_use = tmp_planar;
        }
        for (uint32_t m = 0; m < n->M; ++m) {
            const float *xm = x + (size_t)m * n->K;
            float *ym = y + (size_t)m * n->N;
            if (in1_p != NULL && (n->quant_type == ERHAI_QUANT_LUT2 || n->quant_type == ERHAI_QUANT_LUT4 ||
                                  n->quant_type == ERHAI_QUANT_Q4_0 || n->quant_type == ERHAI_QUANT_Q8_0 ||
                                  n->quant_type == ERHAI_QUANT_Q4_128)) {
                size_t lora_len = (n->in1 != UINT32_MAX) ? g->tensors[n->in1].nbytes : 0u;
                int lrc = erhai_llm_ref_lora_gemv(w_use, xm, (const uint8_t *)in1_p, lora_len,
                                                  ym, n->N, n->K, n->quant_type, 1u);
                if (lrc != 0) { free(tmp_planar); return EINVAL; }
            } else if (n->quant_type == ERHAI_QUANT_Q4_0) {
                erhai_llm_ref_gemv_q4_0(w_use, xm, ym, n->N, n->K);
            } else if (n->quant_type == ERHAI_QUANT_Q8_0) {
                erhai_llm_ref_gemv_q8_0(w_use, xm, ym, n->N, n->K);
            } else if (n->quant_type == ERHAI_QUANT_Q4_128) {
                erhai_llm_ref_gemv_q4_128(w_use, xm, ym, n->N, n->K);
            } else if (n->quant_type == ERHAI_QUANT_LUT2) {
                erhai_llm_ref_gemv_lut2(w_use, xm, ym, n->N, n->K);
            } else if (n->quant_type == ERHAI_QUANT_LUT4) {
                erhai_llm_ref_gemv_lut4(w_use, xm, ym, n->N, n->K);
            } else {
                const float *wf = (const float *)w_use;
                for (uint32_t r = 0; r < n->N; ++r) {
                    const float *wr = wf + (size_t)r * n->K;
                    float acc = 0.0f;
                    for (uint32_t k = 0; k < n->K; ++k) acc += xm[k] * wr[k];
                    ym[r] = acc;
                }
            }
            if (n->bias_len >= n->N * sizeof(float)) {
                const float *bp = (const float *)(w_base + n->bias_offset);
                for (uint32_t r = 0; r < n->N; ++r) ym[r] += bp[r];
            }
        }
        free(tmp_planar);
        return 0;
    }
    case ERHAI_MIL_OP_RMS_NORM: {
        const float *x = (const float *)in0_p;
        float *y = (float *)out_p;
        const float *gamma = (n->weights_len >= t0->numel * sizeof(float))
                                 ? (const float *)(w_base + n->weights_offset)
                                 : NULL;
        double ss = 0.0;
        for (size_t i = 0; i < t0->numel; ++i) ss += (double)x[i] * (double)x[i];
        float inv = 1.0f / sqrtf((float)(ss / (double)t0->numel) + n->eps);
        for (size_t i = 0; i < t0->numel; ++i) {
            y[i] = x[i] * inv * (gamma ? gamma[i] : 1.0f);
        }
        return 0;
    }
    case ERHAI_MIL_OP_LAYER_NORM: {
        const float *x = (const float *)in0_p;
        float *y = (float *)out_p;
        const float *gamma = (n->weights_len >= t0->numel * sizeof(float))
                                 ? (const float *)(w_base + n->weights_offset)
                                 : NULL;
        const float *beta = (n->bias_len >= t0->numel * sizeof(float))
                                ? (const float *)(w_base + n->bias_offset)
                                : NULL;
        double mean = 0.0;
        for (size_t i = 0; i < t0->numel; ++i) mean += (double)x[i];
        mean /= (double)t0->numel;
        double var = 0.0;
        for (size_t i = 0; i < t0->numel; ++i) {
            double d = (double)x[i] - mean;
            var += d * d;
        }
        float inv = 1.0f / sqrtf((float)(var / (double)t0->numel) + n->eps);
        for (size_t i = 0; i < t0->numel; ++i) {
            float v = (x[i] - (float)mean) * inv;
            if (gamma) v *= gamma[i];
            if (beta) v += beta[i];
            y[i] = v;
        }
        return 0;
    }
    case ERHAI_MIL_OP_SOFTMAX: {
        const float *x = (const float *)in0_p;
        float *y = (float *)out_p;
        float mx = x[0];
        for (size_t i = 1; i < t0->numel; ++i) if (x[i] > mx) mx = x[i];
        double sum = 0.0;
        for (size_t i = 0; i < t0->numel; ++i) {
            float e = expf(x[i] - mx);
            y[i] = e;
            sum += (double)e;
        }
        float inv = (sum > 0.0) ? (float)(1.0 / sum) : 0.0f;
        for (size_t i = 0; i < t0->numel; ++i) y[i] *= inv;
        return 0;
    }
    case ERHAI_MIL_OP_SILU: {
        const float *x = (const float *)in0_p;
        float *y = (float *)out_p;
        for (size_t i = 0; i < t0->numel; ++i) {
            y[i] = x[i] / (1.0f + expf(-x[i]));
        }
        return 0;
    }
    case ERHAI_MIL_OP_GELU: {
        const float *x = (const float *)in0_p;
        float *y = (float *)out_p;
        const float k = 0.7978845608f; /* sqrt(2/pi) */
        for (size_t i = 0; i < t0->numel; ++i) {
            float v = x[i];
            y[i] = 0.5f * v * (1.0f + tanhf(k * (v + 0.044715f * v * v * v)));
        }
        return 0;
    }
    case ERHAI_MIL_OP_RELU: {
        if (t0->dtype == ERHAI_MIL_DTYPE_F32) {
            const float *x = (const float *)in0_p;
            float *y = (float *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) y[i] = x[i] > 0.0f ? x[i] : 0.0f;
        } else if (t0->dtype == ERHAI_MIL_DTYPE_I8) {
            const int8_t *x = (const int8_t *)in0_p;
            int8_t *y = (int8_t *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) y[i] = x[i] > 0 ? x[i] : 0;
        } else if (t0->dtype == ERHAI_MIL_DTYPE_I32) {
            const int32_t *x = (const int32_t *)in0_p;
            int32_t *y = (int32_t *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) y[i] = x[i] > 0 ? x[i] : 0;
        }
        return 0;
    }
    case ERHAI_MIL_OP_RELU6: {
        if (t0->dtype == ERHAI_MIL_DTYPE_F32) {
            const float *x = (const float *)in0_p;
            float *y = (float *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) {
                float v = x[i];
                if (v < 0.0f) v = 0.0f;
                else if (v > 6.0f) v = 6.0f;
                y[i] = v;
            }
        } else if (t0->dtype == ERHAI_MIL_DTYPE_I8) {
            const int8_t *x = (const int8_t *)in0_p;
            int8_t *y = (int8_t *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) {
                int8_t v = x[i];
                if (v < 0) v = 0;
                y[i] = v;
            }
        }
        return 0;
    }
    case ERHAI_MIL_OP_ADD: {
        if (t0->dtype == ERHAI_MIL_DTYPE_F32) {
            const float *a = (const float *)in0_p;
            const float *b = (const float *)in1_p;
            float *y = (float *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) y[i] = a[i] + b[i];
        } else if (t0->dtype == ERHAI_MIL_DTYPE_I8) {
            const int8_t *a = (const int8_t *)in0_p;
            const int8_t *b = (const int8_t *)in1_p;
            int8_t *y = (int8_t *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) {
                int32_t s = (int32_t)a[i] + (int32_t)b[i];
                if (s > 127) s = 127;
                else if (s < -128) s = -128;
                y[i] = (int8_t)s;
            }
        } else if (t0->dtype == ERHAI_MIL_DTYPE_I32) {
            const int32_t *a = (const int32_t *)in0_p;
            const int32_t *b = (const int32_t *)in1_p;
            int32_t *y = (int32_t *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) y[i] = a[i] + b[i];
        }
        return 0;
    }
    case ERHAI_MIL_OP_MUL: {
        if (t0->dtype == ERHAI_MIL_DTYPE_F32) {
            const float *a = (const float *)in0_p;
            const float *b = (const float *)in1_p;
            float *y = (float *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) y[i] = a[i] * b[i];
        } else if (t0->dtype == ERHAI_MIL_DTYPE_I8) {
            const int8_t *a = (const int8_t *)in0_p;
            const int8_t *b = (const int8_t *)in1_p;
            int8_t *y = (int8_t *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) {
                int32_t s = ((int32_t)a[i] * (int32_t)b[i]) >> 7;
                if (s > 127) s = 127;
                else if (s < -128) s = -128;
                y[i] = (int8_t)s;
            }
        } else if (t0->dtype == ERHAI_MIL_DTYPE_I32) {
            const int32_t *a = (const int32_t *)in0_p;
            const int32_t *b = (const int32_t *)in1_p;
            int32_t *y = (int32_t *)out_p;
            for (size_t i = 0; i < t0->numel; ++i) y[i] = a[i] * b[i];
        }
        return 0;
    }
    case ERHAI_MIL_OP_UNSUPPORTED:
    default:
        /* Safe non-crashing CPU fallback for unrecognized custom ops */
        if (t0->nbytes == to->nbytes) {
            memcpy(out_p, in0_p, to->nbytes);
        } else {
            memset(out_p, 0, to->nbytes);
        }
        return 0;
    }
}

static int mil_has_nan_or_inf(const float *buf, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (!isfinite(buf[i])) return 1;
    }
    return 0;
}

static void mil_compare_outputs(uint32_t dtype, const void *got, const void *ref,
                                size_t numel, float *out_cos, float *out_max_abs) {
    double dot = 0.0, ng = 0.0, nr = 0.0;
    float max_e = 0.0f;
    for (size_t i = 0; i < numel; ++i) {
        double g = 0.0, r = 0.0;
        if (dtype == ERHAI_MIL_DTYPE_F32) {
            g = (double)((const float *)got)[i];
            r = (double)((const float *)ref)[i];
        } else if (dtype == ERHAI_MIL_DTYPE_I8) {
            g = (double)((const int8_t *)got)[i];
            r = (double)((const int8_t *)ref)[i];
        } else if (dtype == ERHAI_MIL_DTYPE_I32) {
            g = (double)((const int32_t *)got)[i];
            r = (double)((const int32_t *)ref)[i];
        }
        float e = (float)fabs(g - r);
        if (e > max_e) max_e = e;
        dot += g * r;
        ng += g * g;
        nr += r * r;
    }
    float cos_v = 1.0f;
    if (ng > 0.0 && nr > 0.0) {
        cos_v = (float)(dot / (sqrt(ng) * sqrt(nr)));
    } else if (max_e > 0.0f) {
        cos_v = 0.0f;
    }
    *out_cos = cos_v;
    *out_max_abs = max_e;
}

/* ============================================================================
 * 6. Public C API
 * ============================================================================ */

int erhai_mil_compile(const erhai_mil_compile_desc_t *desc,
                      erhai_mil_graph_t **out_graph,
                      erhai_mil_compile_report_t *out_report) {
    if (!desc || !out_graph || !desc->ir_data || desc->ir_len == 0u ||
        desc->ir_len > ERHAI_MIL_MAX_IR_BYTES) {
        return EINVAL;
    }
    if (desc->weights_len > 0u && !desc->weights_data) return EINVAL;

    erhai_mil_graph_t *g = (erhai_mil_graph_t *)calloc(1u, sizeof(*g));
    if (!g) return ENOMEM;

    g->gate = desc->gate;
    if (g->gate.min_cosine <= 0.0f || g->gate.min_cosine > 1.0f) g->gate.min_cosine = 0.999f;
    if (g->gate.max_abs_err <= 0.0f) g->gate.max_abs_err = 1e-2f;

    if (desc->weights_len > 0u) {
        g->weights_copy = (uint8_t *)malloc(desc->weights_len);
        if (!g->weights_copy) {
            free(g);
            return ENOMEM;
        }
        memcpy(g->weights_copy, desc->weights_data, desc->weights_len);
        g->weights_len = desc->weights_len;
    }

    uint32_t fmt = desc->ir_format;
    const uint8_t *raw = (const uint8_t *)desc->ir_data;
    if (fmt == ERHAI_MIL_FMT_AUTO) {
        if (desc->ir_len >= 4u) {
            uint32_t magic = 0u;
            memcpy(&magic, raw, 4u);
            if (magic == ERHAI_MIL_BIN_MAGIC) fmt = ERHAI_MIL_FMT_MIL_BIN;
        }
        if (fmt == ERHAI_MIL_FMT_AUTO) {
            size_t k = 0u;
            while (k < desc->ir_len && isspace((unsigned char)raw[k])) k++;
            fmt = (k < desc->ir_len && raw[k] == '{')
                      ? ERHAI_MIL_FMT_ESPRESSO_JSON
                      : ERHAI_MIL_FMT_MIL_TEXT;
        }
    }

    int rc = EINVAL;
    if (fmt == ERHAI_MIL_FMT_ESPRESSO_JSON) {
        rc = mil_parse_espresso_json(g, (const char *)raw, desc->ir_len);
    } else if (fmt == ERHAI_MIL_FMT_MIL_TEXT) {
        rc = mil_parse_text_ir(g, (const char *)raw, desc->ir_len);
    } else if (fmt == ERHAI_MIL_FMT_MIL_BIN) {
        rc = mil_parse_bin_ir(g, raw, desc->ir_len);
    }

    erhai_mil_compile_report_t rep;
    memset(&rep, 0, sizeof(rep));
    if (rc == 0) {
        rc = mil_validate_and_partition(g, &rep);
    }
    if (rc != 0) {
        erhai_mil_destroy(g);
        return rc;
    }

    *out_graph = g;
    if (out_report) *out_report = rep;
    return 0;
}

uint32_t erhai_mil_graph_num_tensors(const erhai_mil_graph_t *graph) {
    return graph ? graph->num_tensors : 0u;
}

size_t erhai_mil_graph_tensor_bytes(const erhai_mil_graph_t *graph, uint32_t tid) {
    if (!graph || tid >= graph->num_tensors) return 0u;
    return graph->tensors[tid].nbytes;
}

int erhai_mil_graph_is_io_tensor(const erhai_mil_graph_t *graph, uint32_t tid) {
    if (!graph || tid >= graph->num_tensors) return 0;
    return (graph->tensors[tid].is_input || graph->tensors[tid].is_output) ? 1 : 0;
}

int erhai_mil_eval(erhai_mil_graph_t *graph,
                   const erhai_mil_eval_desc_t *eval,
                   const erhai_mil_backend_t *backend,
                   erhai_mil_eval_stats_t *out_stats) {
    if (!graph || !eval) return EINVAL;
    if (eval->num_inputs != graph->num_inputs || eval->num_outputs != graph->num_outputs) {
        return EINVAL;
    }

    uint64_t t0 = mil_now_us();
    erhai_mil_eval_stats_t st;
    memset(&st, 0, sizeof(st));
    st.worst_cos = 1.0f;

    erhai_mil_tensor_view_t views[ERHAI_MIL_MAX_TENSORS];
    void *owned_bufs[ERHAI_MIL_MAX_TENSORS];
    memset(views, 0, sizeof(views));
    memset(owned_bufs, 0, sizeof(owned_bufs));

    int rc = 0;
    for (uint32_t i = 0; i < graph->num_inputs; ++i) {
        uint32_t tid = graph->input_ids[i];
        if (!eval->inputs[i].host_ptr || eval->inputs[i].len < graph->tensors[tid].nbytes) {
            rc = EINVAL;
            goto cleanup;
        }
        views[tid] = eval->inputs[i];
    }
    for (uint32_t i = 0; i < graph->num_outputs; ++i) {
        uint32_t tid = graph->output_ids[i];
        if (!eval->outputs[i].host_ptr || eval->outputs[i].len < graph->tensors[tid].nbytes) {
            rc = EINVAL;
            goto cleanup;
        }
        views[tid] = eval->outputs[i];
    }
    for (uint32_t tid = 0; tid < graph->num_tensors; ++tid) {
        if (views[tid].host_ptr) continue;
        if (eval->intermediate_views && tid < eval->num_intermediate_views &&
            eval->intermediate_views[tid].host_ptr &&
            eval->intermediate_views[tid].len >= graph->tensors[tid].nbytes) {
            views[tid] = eval->intermediate_views[tid];
        } else {
            owned_bufs[tid] = calloc(1u, graph->tensors[tid].nbytes);
            if (!owned_bufs[tid]) {
                rc = ENOMEM;
                goto cleanup;
            }
            views[tid].host_ptr = owned_bufs[tid];
            views[tid].len = graph->tensors[tid].nbytes;
        }
    }

    int force_cpu = (eval->flags & ERHAI_MIL_EVAL_FLAG_FORCE_CPU) != 0u;
    int do_verify = (!force_cpu) && graph->gate.enable_gate &&
                    ((eval->flags & ERHAI_MIL_EVAL_FLAG_VERIFY_ACCURACY) != 0u ||
                     (eval->flags & ERHAI_MIL_EVAL_FLAG_INJECT_ERR) != 0u ||
                     (graph->gate.verify_first_run && graph->eval_count == 0u));

    for (uint32_t ni = 0; ni < graph->num_nodes; ++ni) {
        const mil_node_t *n = &graph->nodes[ni];
        const erhai_mil_tensor_view_t *v_in0 = &views[n->in0];
        const erhai_mil_tensor_view_t *v_in1 = (n->in1 != UINT32_MAX) ? &views[n->in1] : NULL;
        const erhai_mil_tensor_view_t *v_out = &views[n->out];
        const mil_tensor_t *to = &graph->tensors[n->out];

        int ran_cdsp = 0;
        int backend_rc = 0;
        uint64_t node_dsp_us = 0u;

        if (!force_cpu && backend && n->target == ERHAI_MIL_TARGET_CDSP_ML && backend->run_ml_op) {
            if (n->op == ERHAI_MIL_OP_DEPTHWISE_CONV) {
                erhai_ml_conv_dw3x3_params_t p;
                memset(&p, 0, sizeof(p));
                p.H = n->H; p.W = n->W; p.C = n->Cin;
                p.mult = n->mult; p.shift = n->shift;
                p.out_min = n->out_min; p.out_max = n->out_max;
                p.num_threads = 4u;
                backend_rc = backend->run_ml_op(backend->ctx, ERHAI_ML_METHOD_CONV2D_DW3X3_I8,
                                                &p, sizeof(p), v_in0,
                                                n->weights_offset, n->weights_len,
                                                n->bias_offset, n->bias_len,
                                                v_out, &node_dsp_us);
                ran_cdsp = 1;
            } else if (n->op == ERHAI_MIL_OP_CONV) {
                erhai_ml_conv_pw1x1_params_t p;
                memset(&p, 0, sizeof(p));
                p.H = n->H; p.W = n->W; p.Cin = n->Cin; p.Cout = n->Cout;
                p.mult = n->mult; p.shift = n->shift;
                p.out_min = n->has_relu6 ? (n->out_min < 0 ? 0 : n->out_min) : n->out_min;
                p.out_max = n->out_max;
                p.num_threads = 4u;
                backend_rc = backend->run_ml_op(backend->ctx, ERHAI_ML_METHOD_CONV2D_PW1X1_I8_RELU6,
                                                &p, sizeof(p), v_in0,
                                                n->weights_offset, n->weights_len,
                                                n->bias_offset, n->bias_len,
                                                v_out, &node_dsp_us);
                ran_cdsp = 1;
            } else if (n->op == ERHAI_MIL_OP_MATMUL || n->op == ERHAI_MIL_OP_LINEAR) {
                erhai_ml_gemm_params_t p;
                memset(&p, 0, sizeof(p));
                p.M = n->M; p.N = n->N; p.K = n->K;
                p.num_threads = 4u;
                uint32_t meth = (n->M == 1u) ? ERHAI_ML_METHOD_GEMV_I8_I32 : ERHAI_ML_METHOD_GEMM_I8_I32;
                backend_rc = backend->run_ml_op(backend->ctx, meth,
                                                &p, sizeof(p), v_in0,
                                                n->weights_offset, n->weights_len,
                                                0u, 0u, v_out, &node_dsp_us);
                ran_cdsp = 1;
            }
        } else if (!force_cpu && backend && n->target == ERHAI_MIL_TARGET_CDSP_LLM &&
                   ((v_in1 && backend->run_llm_lora_gemv) || (!v_in1 && backend->run_llm_gemv))) {
            if (v_in1 && backend->run_llm_lora_gemv) {
                erhai_llm_lora_gemv_cfg_t lcfg;
                memset(&lcfg, 0, sizeof(lcfg));
                lcfg.K = n->K;
                lcfg.N = n->N;
                lcfg.quant_type = n->quant_type;
                lcfg.weight_layout = n->weight_layout;
                lcfg.n_threads = 4u;
                lcfg.use_vtcm = 1u;
                lcfg.iters_inside_dsp = 1u;
                lcfg.enable_lora = 1u;
                backend_rc = backend->run_llm_lora_gemv(backend->ctx, &lcfg,
                                                        n->weights_offset, n->weights_len,
                                                        v_in0, v_in1, v_out, &node_dsp_us);
            } else {
                erhai_llm_gemv_cfg_t cfg;
                memset(&cfg, 0, sizeof(cfg));
                cfg.K = n->K;
                cfg.N = n->N;
                cfg.quant_type = n->quant_type;
                cfg.n_threads = 4u;
                cfg.use_vtcm = 1u;
                cfg.iters_inside_dsp = 1u;
                cfg.weight_layout = n->weight_layout;
                backend_rc = backend->run_llm_gemv(backend->ctx, &cfg,
                                                   n->weights_offset, n->weights_len,
                                                   v_in0, v_out, &node_dsp_us);
            }
            if (backend_rc == 0 && n->bias_len >= n->N * sizeof(float)) {
                float *y = (float *)v_out->host_ptr;
                const float *bp = (const float *)(graph->weights_copy + n->bias_offset);
                for (uint32_t r = 0; r < n->N; ++r) y[r] += bp[r];
            }
            ran_cdsp = 1;
        }

        if (ran_cdsp) {
            st.dsp_us += node_dsp_us;
            int need_fallback = 0;
            uint32_t fb_reason = ERHAI_MIL_FALLBACK_NONE;

            if (backend_rc != 0) {
                need_fallback = 1;
                fb_reason = ERHAI_MIL_FALLBACK_BACKEND_ERR;
                st.backend_fallbacks++;
            } else if (graph->gate.enable_gate) {
                /* Deterministic fault-injection hooks for accuracy-gate verification */
                if ((eval->flags & ERHAI_MIL_EVAL_FLAG_INJECT_NAN) &&
                    to->dtype == ERHAI_MIL_DTYPE_F32 && to->numel > 0u) {
                    ((float *)v_out->host_ptr)[0] = NAN;
                }
                if (eval->flags & ERHAI_MIL_EVAL_FLAG_INJECT_ERR) {
                    if (to->dtype == ERHAI_MIL_DTYPE_F32 && to->numel > 0u) {
                        ((float *)v_out->host_ptr)[0] += 5.0f;
                    } else if (to->dtype == ERHAI_MIL_DTYPE_I8 && to->numel > 0u) {
                        ((int8_t *)v_out->host_ptr)[0] ^= 0x3Fu;
                    } else if (to->dtype == ERHAI_MIL_DTYPE_I32 && to->numel > 0u) {
                        ((int32_t *)v_out->host_ptr)[0] += 999;
                    }
                }

                if (to->dtype == ERHAI_MIL_DTYPE_F32 &&
                    mil_has_nan_or_inf((const float *)v_out->host_ptr, to->numel)) {
                    need_fallback = 1;
                    fb_reason = ERHAI_MIL_FALLBACK_NAN_INF;
                    st.gate_fallbacks++;
                } else if (do_verify) {
                    void *ref_buf = malloc(to->nbytes);
                    if (ref_buf) {
                        if (mil_exec_node_cpu(graph, n, v_in0->host_ptr,
                                              v_in1 ? v_in1->host_ptr : NULL, ref_buf) == 0) {
                            float cos_v = 1.0f, max_e = 0.0f;
                            mil_compare_outputs(to->dtype, v_out->host_ptr, ref_buf,
                                                to->numel, &cos_v, &max_e);
                            if (cos_v < st.worst_cos) st.worst_cos = cos_v;
                            if (max_e > st.max_abs_err) st.max_abs_err = max_e;
                            int violated = 0;
                            if (to->dtype == ERHAI_MIL_DTYPE_F32) {
                                if (cos_v < graph->gate.min_cosine ||
                                    max_e > graph->gate.max_abs_err) {
                                    violated = 1;
                                }
                            } else {
                                if (max_e > (float)graph->gate.max_int_err) {
                                    violated = 1;
                                }
                            }
                            if (violated) {
                                memcpy(v_out->host_ptr, ref_buf, to->nbytes);
                                need_fallback = 2; /* already copied CPU ref */
                                fb_reason = ERHAI_MIL_FALLBACK_ACCURACY;
                                st.gate_fallbacks++;
                            }
                        }
                        free(ref_buf);
                    }
                }
            }

            if (need_fallback != 0) {
                if (need_fallback == 1) {
                    rc = mil_exec_node_cpu(graph, n, v_in0->host_ptr,
                                           v_in1 ? v_in1->host_ptr : NULL, v_out->host_ptr);
                    if (rc != 0) goto cleanup;
                }
                st.cpu_nodes_run++;
                st.last_fallback_reason = fb_reason;
            } else {
                st.cdsp_nodes_run++;
            }
        } else {
            rc = mil_exec_node_cpu(graph, n, v_in0->host_ptr,
                                   v_in1 ? v_in1->host_ptr : NULL, v_out->host_ptr);
            if (rc != 0) goto cleanup;
            st.cpu_nodes_run++;
            if (n->op == ERHAI_MIL_OP_UNSUPPORTED) {
                st.unsupported_fallbacks++;
                st.last_fallback_reason = ERHAI_MIL_FALLBACK_UNSUPPORTED;
            }
        }
    }

    graph->eval_count++;
    st.wall_us = mil_now_us() - t0;
    if (out_stats) *out_stats = st;

cleanup:
    for (uint32_t tid = 0; tid < graph->num_tensors; ++tid) {
        free(owned_bufs[tid]);
    }
    return rc;
}

void erhai_mil_destroy(erhai_mil_graph_t *graph) {
    if (!graph) return;
    free(graph->weights_copy);
    free(graph);
}

/* ============================================================================
 * Core ML MLProgram (model.mil + weights/weight.bin BLOBFILE) FP16 MLP Parser
 * ============================================================================ */

typedef struct {
    char     name[ERHAI_MIL_MAX_NAME];
    uint32_t ndims;
    uint32_t d0;
    uint32_t d1;
    uint64_t blob_offset;
} mil_blob_const_t;

static const char *mil_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static int mil_is_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.';
}

static int mil_parse_ident(const char **pp, char *out, size_t cap) {
    const char *p = mil_skip_ws(*pp);
    size_t n = 0;
    while (mil_is_ident_char(*p)) {
        if (n + 1u < cap) out[n++] = *p;
        p++;
    }
    if (n == 0) return -1;
    out[n] = '\0';
    *pp = p;
    return 0;
}

static int mil_parse_u64(const char **pp, uint64_t *out) {
    const char *p = mil_skip_ws(*pp);
    if (*p < '0' || *p > '9') return -1;
    uint64_t v = 0;
    while (*p >= '0' && *p <= '9') {
        uint64_t d = (uint64_t)(*p - '0');
        if (v > (UINT64_MAX - d) / 10u) return -1;
        v = v * 10u + d;
        p++;
    }
    *out = v;
    *pp = p;
    return 0;
}

/* Parse "tensor<fp16, [d0, d1?]>" or "tensor_buffer<fp16, shape=[d0, d1?], ...>" -> ndims (1 or 2), d0, d1 */
static int mil_parse_fp16_tensor_type(const char **pp, uint32_t *ndims, uint32_t *d0, uint32_t *d1) {
    const char *p = mil_skip_ws(*pp);
    int is_tb = 0;
    if (strncmp(p, "tensor_buffer<", 14) == 0) {
        is_tb = 1;
        p += 14;
    } else if (strncmp(p, "tensor<", 7) == 0) {
        p += 7;
    } else {
        return -1;
    }
    p = mil_skip_ws(p);
    if (strncmp(p, "fp16", 4) != 0) return -ENOTSUP;
    p += 4;
    p = mil_skip_ws(p);
    if (*p != ',') return -1;
    p = mil_skip_ws(p + 1);
    if (is_tb) {
        if (strncmp(p, "shape", 5) != 0) return -1;
        p = mil_skip_ws(p + 5);
        if (*p != '=') return -1;
        p = mil_skip_ws(p + 1);
    }
    if (*p != '[') return -1;
    p++;
    uint64_t v0 = 0, v1 = 0;
    if (mil_parse_u64(&p, &v0) != 0 || v0 == 0 || v0 > 65536u) return -1;
    p = mil_skip_ws(p);
    uint32_t nd = 1u;
    if (*p == ',') {
        p++;
        if (mil_parse_u64(&p, &v1) != 0 || v1 == 0 || v1 > 65536u) return -1;
        nd = 2u;
        p = mil_skip_ws(p);
    }
    if (*p != ']') return -1;
    p = mil_skip_ws(p + 1);
    if (is_tb) {
        const char *gt = strchr(p, '>');
        if (!gt) return -1;
        p = gt;
    }
    if (*p != '>') return -1;
    *ndims = nd;
    *d0 = (uint32_t)v0;
    *d1 = (uint32_t)v1;
    *pp = p + 1;
    return 0;
}

/* Find matching ')' for open_paren ('(') within [open_paren, limit). */
static const char *mil_find_matching_paren(const char *open_paren, const char *limit) {
    int depth = 0;
    for (const char *p = open_paren; p < limit; ++p) {
        if (*p == '(') depth++;
        else if (*p == ')') {
            depth--;
            if (depth == 0) return p;
        }
    }
    return NULL;
}

/* Find named argument "key = <value>" at depth 0 inside [args, args_end). */
static int mil_find_named_arg_slice(const char *args, const char *args_end,
                                    const char *key,
                                    const char **out_val, const char **out_val_end) {
    size_t klen = strlen(key);
    const char *p = args;
    while (p < args_end) {
        p = mil_skip_ws(p);
        if (p >= args_end) break;
        const char *seg_start = p;
        int depth = 0;
        const char *seg_end = p;
        while (seg_end < args_end) {
            char c = *seg_end;
            if (c == '(' || c == '[' || c == '<') depth++;
            else if (c == ')' || c == ']' || c == '>') { if (depth > 0) depth--; }
            else if (c == ',' && depth == 0) break;
            seg_end++;
        }
        if ((size_t)(seg_end - seg_start) > klen &&
            strncmp(seg_start, key, klen) == 0 &&
            !mil_is_ident_char(seg_start[klen])) {
            const char *q = mil_skip_ws(seg_start + klen);
            if (q < seg_end && *q == '=') {
                *out_val = mil_skip_ws(q + 1);
                *out_val_end = seg_end;
                return 0;
            }
        }
        p = (seg_end < args_end && *seg_end == ',') ? (seg_end + 1) : seg_end;
    }
    return -1;
}

/* Find named argument "key = <ident>" inside paren slice [args, args_end). */
static int mil_find_named_ident(const char *args, const char *args_end,
                                const char *key, char *out, size_t cap) {
    const char *v = NULL, *ve = NULL;
    if (mil_find_named_arg_slice(args, args_end, key, &v, &ve) != 0) return -1;
    const char *r = v;
    if (mil_parse_ident(&r, out, cap) != 0 || r > ve) return -1;
    r = mil_skip_ws(r);
    return (r == ve) ? 0 : -1;
}

/* Parse inline "tensor<fp16, [...]>(BLOBFILE(..., offset = [tensor<uint64, []>|uint64](OFF)))" */
static int mil_parse_inline_blob_arg(const char *val, const char *val_end,
                                     uint32_t *out_nd, uint32_t *out_d0, uint32_t *out_d1,
                                     uint64_t *out_off) {
    const char *p = val;
    int trc = mil_parse_fp16_tensor_type(&p, out_nd, out_d0, out_d1);
    if (trc != 0 || p >= val_end) return trc ? trc : -EINVAL;
    const char *bf = strstr(p, "BLOBFILE(");
    if (!bf || bf >= val_end) return -ENOTSUP;
    const char *off_kw = strstr(bf, "offset");
    if (!off_kw || off_kw >= val_end) return -EINVAL;
    const char *eq = strchr(off_kw, '=');
    if (!eq || eq >= val_end) return -EINVAL;
    const char *num_p = eq + 1;
    const char *t_open = strchr(num_p, '(');
    if (t_open && t_open < val_end) num_p = t_open + 1;
    uint64_t boff = 0;
    if (mil_parse_u64(&num_p, &boff) != 0) return -EINVAL;
    *out_off = boff;
    return 0;
}

static int mil_resolve_blobfile(const uint8_t *wbin, size_t wbin_len,
                                uint64_t meta_off, size_t expected_bytes,
                                const uint8_t **out_data) {
    if (!wbin || meta_off + 64u > wbin_len) return -EINVAL;
    uint32_t sentinel = 0;
    uint64_t size_in_bytes = 0;
    uint64_t data_off = 0;
    memcpy(&sentinel, wbin + meta_off, 4u);
    memcpy(&size_in_bytes, wbin + meta_off + 8u, 8u);
    memcpy(&data_off, wbin + meta_off + 16u, 8u);
    if (sentinel != 0xDEADBEEFu) return -EINVAL;
    if (size_in_bytes < expected_bytes) return -EINVAL;
    if (data_off == 0u) data_off = meta_off + 64u;
    if (data_off > wbin_len || expected_bytes > wbin_len - data_off) return -EINVAL;
    *out_data = wbin + data_off;
    return 0;
}

int erhai_mil_parse_mlprogram_mlp(const char *mil_text, size_t mil_len,
                                  const uint8_t *weight_bin, size_t weight_bin_len,
                                  erhai_ml_mlp_plan_t *out_plan,
                                  uint8_t **out_packed_wts,
                                  uint32_t *out_packed_wts_len,
                                  erhai_mil_mlprogram_info_t *out_info) {
    if (!mil_text || mil_len == 0u || mil_len > ERHAI_MIL_MAX_IR_BYTES) return -EINVAL;
    if (out_packed_wts) *out_packed_wts = NULL;
    if (out_packed_wts_len) *out_packed_wts_len = 0u;

    char *buf = (char *)malloc(mil_len + 1u);
    if (!buf) return -ENOMEM;
    memcpy(buf, mil_text, mil_len);
    buf[mil_len] = '\0';

    int rc = -EINVAL;
    uint8_t *packed = NULL;
    erhai_ml_mlp_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    erhai_mil_mlprogram_info_t info;
    memset(&info, 0, sizeof(info));

    if (!strstr(buf, "program(")) { rc = -ENOTSUP; goto done; }
    const char *fn = strstr(buf, "func main");
    if (!fn) { rc = -ENOTSUP; goto done; }
    const char *lp = strchr(fn, '(');
    if (!lp) goto done;
    const char *p = lp + 1;

    uint32_t in_nd = 0, batch_m = 0, in_k = 0;
    int trc = mil_parse_fp16_tensor_type(&p, &in_nd, &batch_m, &in_k);
    if (trc != 0 || in_nd != 2u) {
        rc = (trc == -ENOTSUP) ? -ENOTSUP : -EINVAL;
        goto done;
    }
    if (mil_parse_ident(&p, info.in_name, sizeof(info.in_name)) != 0) goto done;
    p = mil_skip_ws(p);
    if (*p != ')') { rc = -ENOTSUP; goto done; } /* multi-input not supported yet */
    const char *body_start = strchr(p, '{');
    if (!body_start) goto done;
    const char *body_end = strchr(body_start + 1, '}');
    if (!body_end) goto done;

    plan.M = batch_m;
    plan.max_dim = in_k;
    plan.num_threads = ERHAI_ML_MAX_THREADS;
    info.batch_m = batch_m;
    info.in_k = in_k;

    mil_blob_const_t consts[64];
    uint32_t num_consts = 0u;
    int layer_w_const[ERHAI_ML_MLP_MAX_LAYERS];
    int layer_b_const[ERHAI_ML_MLP_MAX_LAYERS];
    for (uint32_t i = 0; i < ERHAI_ML_MLP_MAX_LAYERS; ++i) {
        layer_w_const[i] = -1;
        layer_b_const[i] = -1;
    }

    char cur_var[ERHAI_MIL_MAX_NAME];
    snprintf(cur_var, sizeof(cur_var), "%s", info.in_name);
    uint32_t cur_dim = in_k;

    p = body_start + 1;
    while (p < body_end) {
        p = mil_skip_ws(p);
        if (p >= body_end) break;
        const char *semi = strchr(p, ';');
        if (!semi || semi > body_end) { rc = -EINVAL; goto done; }

        const char *q = p;
        uint32_t nd = 0, d0 = 0, d1 = 0;
        trc = mil_parse_fp16_tensor_type(&q, &nd, &d0, &d1);
        if (trc != 0) {
            rc = (trc == -ENOTSUP) ? -ENOTSUP : -EINVAL;
            goto done;
        }
        char dst_name[ERHAI_MIL_MAX_NAME];
        if (mil_parse_ident(&q, dst_name, sizeof(dst_name)) != 0) { rc = -EINVAL; goto done; }
        q = mil_skip_ws(q);
        if (*q != '=') { rc = -EINVAL; goto done; }
        q = mil_skip_ws(q + 1);
        char op_name[ERHAI_MIL_MAX_NAME];
        if (mil_parse_ident(&q, op_name, sizeof(op_name)) != 0) { rc = -EINVAL; goto done; }
        q = mil_skip_ws(q);
        if (*q == '<') {
            const char *gt = strchr(q + 1, '>');
            if (!gt || gt > semi) { rc = -EINVAL; goto done; }
            q = mil_skip_ws(gt + 1);
        }
        if (*q != '(') { rc = -EINVAL; goto done; }
        const char *args_start = q + 1;
        const char *args_end = mil_find_matching_paren(q, semi);
        if (!args_end || args_end > semi) { rc = -EINVAL; goto done; }

        if (strcmp(op_name, "const") == 0) {
            if (num_consts >= 64u) { rc = -ENOTSUP; goto done; }
            const char *bf = strstr(args_end, "BLOBFILE(");
            if (!bf || bf > semi) { rc = -ENOTSUP; goto done; }
            const char *off_kw = strstr(bf, "offset");
            if (!off_kw || off_kw > semi) { rc = -EINVAL; goto done; }
            /* Find last '(' before ')' inside offset = tensor<uint64, []>(OFF) */
            const char *eq = strchr(off_kw, '=');
            if (!eq || eq > semi) { rc = -EINVAL; goto done; }
            const char *num_p = eq + 1;
            const char *t_open = strchr(num_p, '(');
            if (t_open && t_open < semi) num_p = t_open + 1;
            uint64_t boff = 0;
            if (mil_parse_u64(&num_p, &boff) != 0) { rc = -EINVAL; goto done; }

            mil_blob_const_t *c = &consts[num_consts++];
            snprintf(c->name, sizeof(c->name), "%s", dst_name);
            c->ndims = nd;
            c->d0 = d0;
            c->d1 = d1;
            c->blob_offset = boff;
        } else if (strcmp(op_name, "tensor_buffer_to_tensor") == 0 ||
                   strcmp(op_name, "tensor_to_tensor_buffer") == 0) {
            if (nd != 2u || d0 != batch_m || d1 != cur_dim) {
                rc = -ENOTSUP;
                goto done;
            }
            char in_arg[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "input", in_arg, sizeof(in_arg)) != 0 ||
                strcmp(in_arg, cur_var) != 0) {
                rc = -ENOTSUP;
                goto done;
            }
            snprintf(cur_var, sizeof(cur_var), "%s", dst_name);
            info.num_total_ops++;
        } else if (strcmp(op_name, "linear") == 0) {
            if (plan.num_layers >= ERHAI_ML_MLP_MAX_LAYERS || nd != 2u || d0 != batch_m) {
                rc = -ENOTSUP;
                goto done;
            }
            char x_name[ERHAI_MIL_MAX_NAME], w_name[ERHAI_MIL_MAX_NAME], b_name[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", x_name, sizeof(x_name)) != 0) {
                rc = -EINVAL;
                goto done;
            }
            if (strcmp(x_name, cur_var) != 0) { rc = -ENOTSUP; goto done; }
            int wi = -1, bi = -1;
            const char *wv = NULL, *wve = NULL;
            if (mil_find_named_arg_slice(args_start, args_end, "weight", &wv, &wve) != 0) {
                rc = -EINVAL;
                goto done;
            }
            if (strncmp(wv, "tensor<", 7) == 0) {
                if (num_consts >= 64u) { rc = -ENOTSUP; goto done; }
                uint32_t wnd = 0, wd0 = 0, wd1 = 0;
                uint64_t woff = 0;
                int brc = mil_parse_inline_blob_arg(wv, wve, &wnd, &wd0, &wd1, &woff);
                if (brc != 0) { rc = brc; goto done; }
                wi = (int)num_consts;
                mil_blob_const_t *c = &consts[num_consts++];
                snprintf(c->name, sizeof(c->name), "__inline_w_%u", plan.num_layers);
                c->ndims = wnd;
                c->d0 = wd0;
                c->d1 = wd1;
                c->blob_offset = woff;
            } else {
                const char *r = wv;
                if (mil_parse_ident(&r, w_name, sizeof(w_name)) != 0) { rc = -EINVAL; goto done; }
                for (uint32_t ci = 0; ci < num_consts; ++ci) {
                    if (strcmp(consts[ci].name, w_name) == 0) { wi = (int)ci; break; }
                }
            }
            if (wi < 0 || consts[wi].ndims != 2u ||
                consts[wi].d0 != d1 || consts[wi].d1 != cur_dim) {
                rc = -ENOTSUP;
                goto done;
            }
            int has_bias = 0;
            const char *bv = NULL, *bve = NULL;
            if (mil_find_named_arg_slice(args_start, args_end, "bias", &bv, &bve) == 0) {
                if (strncmp(bv, "tensor<", 7) == 0) {
                    if (num_consts >= 64u) { rc = -ENOTSUP; goto done; }
                    uint32_t bnd = 0, bd0 = 0, bd1 = 0;
                    uint64_t boff = 0;
                    int brc = mil_parse_inline_blob_arg(bv, bve, &bnd, &bd0, &bd1, &boff);
                    if (brc != 0) { rc = brc; goto done; }
                    bi = (int)num_consts;
                    mil_blob_const_t *c = &consts[num_consts++];
                    snprintf(c->name, sizeof(c->name), "__inline_b_%u", plan.num_layers);
                    c->ndims = bnd;
                    c->d0 = bd0;
                    c->d1 = bd1;
                    c->blob_offset = boff;
                } else {
                    const char *r = bv;
                    if (mil_parse_ident(&r, b_name, sizeof(b_name)) != 0) { rc = -EINVAL; goto done; }
                    for (uint32_t ci = 0; ci < num_consts; ++ci) {
                        if (strcmp(consts[ci].name, b_name) == 0) { bi = (int)ci; break; }
                    }
                }
                if (bi < 0 || consts[bi].ndims != 1u || consts[bi].d0 != d1) {
                    rc = -ENOTSUP;
                    goto done;
                }
                has_bias = 1;
            }

            uint32_t li = plan.num_layers++;
            erhai_ml_mlp_layer_t *L = &plan.layers[li];
            L->K = cur_dim;
            L->N = d1;
            L->fused_relu = 0u;
            L->has_bias = (uint32_t)has_bias;
            layer_w_const[li] = wi;
            layer_b_const[li] = bi;
            if (d1 > plan.max_dim) plan.max_dim = d1;
            snprintf(cur_var, sizeof(cur_var), "%s", dst_name);
            cur_dim = d1;
            info.num_linear_ops++;
            info.num_total_ops++;
        } else if (strcmp(op_name, "relu") == 0) {
            if (plan.num_layers == 0u || nd != 2u || d0 != batch_m || d1 != cur_dim) {
                rc = -ENOTSUP;
                goto done;
            }
            char x_name[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", x_name, sizeof(x_name)) != 0 ||
                strcmp(x_name, cur_var) != 0) {
                rc = -ENOTSUP;
                goto done;
            }
            erhai_ml_mlp_layer_t *prev = &plan.layers[plan.num_layers - 1u];
            if (prev->fused_relu) { rc = -ENOTSUP; goto done; }
            prev->fused_relu = 1u;
            snprintf(cur_var, sizeof(cur_var), "%s", dst_name);
            info.num_relu_ops++;
            info.num_total_ops++;
        } else {
            /* Deterministic fail-closed for any unsupported MIL operator */
            rc = -ENOTSUP;
            goto done;
        }

        p = semi + 1;
    }

    if (plan.num_layers == 0u) { rc = -ENOTSUP; goto done; }

    /* Verify return output variable: "} -> (outName);" */
    const char *arrow = strstr(body_end, "->");
    if (arrow) {
        const char *op = strchr(arrow, '(');
        if (op) {
            const char *r = op + 1;
            if (mil_parse_ident(&r, info.out_name, sizeof(info.out_name)) != 0 ||
                strcmp(info.out_name, cur_var) != 0) {
                rc = -ENOTSUP;
                goto done;
            }
        }
    } else {
        snprintf(info.out_name, sizeof(info.out_name), "%s", cur_var);
    }
    info.out_n = cur_dim;

    /* If weights binary is supplied, extract BLOBFILE tensors and pack HMX tiles */
    if (weight_bin != NULL) {
        size_t total_packed = 64u; /* reserve offset 0 as "none" sentinel */
        for (uint32_t li = 0; li < plan.num_layers; ++li) {
            const erhai_ml_mlp_layer_t *L = &plan.layers[li];
            size_t w_raw = (size_t)L->N * (size_t)L->K * 2u;
            size_t w_hmx = (size_t)erhai_ml_linear_hmx_weight_bytes(L->K, L->N);
            total_packed = (total_packed + 63u) & ~63u;
            total_packed += w_raw;
            total_packed = (total_packed + 63u) & ~63u;
            total_packed += w_hmx;
            if (L->has_bias) {
                total_packed = (total_packed + 63u) & ~63u;
                total_packed += (size_t)L->N * 2u;
            }
        }
        if (total_packed > ERHAI_MIL_MAX_TENSOR_BYTES * 2u) { rc = -ENOMEM; goto done; }
        packed = (uint8_t *)calloc(1u, total_packed);
        if (!packed) { rc = -ENOMEM; goto done; }

        size_t off = 64u;
        for (uint32_t li = 0; li < plan.num_layers; ++li) {
            erhai_ml_mlp_layer_t *L = &plan.layers[li];
            const mil_blob_const_t *wc = &consts[layer_w_const[li]];
            size_t w_raw = (size_t)L->N * (size_t)L->K * 2u;
            const uint8_t *w_src = NULL;
            rc = mil_resolve_blobfile(weight_bin, weight_bin_len, wc->blob_offset, w_raw, &w_src);
            if (rc != 0) goto done;

            off = (off + 63u) & ~63u;
            L->w_off = (uint32_t)off;
            memcpy(packed + off, w_src, w_raw);
            off += w_raw;

            off = (off + 63u) & ~63u;
            L->w_hmx_off = (uint32_t)off;
            erhai_ml_pack_linear_hmx_weights((erhai_u16_t *)(packed + off),
                                             (const erhai_u16_t *)w_src, L->K, L->N);
            off += (size_t)erhai_ml_linear_hmx_weight_bytes(L->K, L->N);

            if (L->has_bias) {
                const mil_blob_const_t *bc = &consts[layer_b_const[li]];
                size_t b_raw = (size_t)L->N * 2u;
                const uint8_t *b_src = NULL;
                rc = mil_resolve_blobfile(weight_bin, weight_bin_len, bc->blob_offset, b_raw, &b_src);
                if (rc != 0) goto done;
                off = (off + 63u) & ~63u;
                L->b_off = (uint32_t)off;
                memcpy(packed + off, b_src, b_raw);
                off += b_raw;
            }
        }
        if (out_packed_wts) {
            *out_packed_wts = packed;
            packed = NULL;
        }
        if (out_packed_wts_len) *out_packed_wts_len = (uint32_t)off;
    }

    if (out_plan) *out_plan = plan;
    if (out_info) *out_info = info;
    rc = 0;

done:
    free(packed);
    free(buf);
    return rc;
}

/* ============================================================================
 * General Core ML MLProgram FP16 Vision DAG Parser (MobileNetV2, U-Net, CNNs)
 * ============================================================================ */

#define VIS_MAX_CONSTS 512u
#define VIS_MAX_VARS   384u
#define VIS_MAX_RAW_OPS 256u

enum {
    VIS_CTYPE_BLOB_F16 = 1u,
    VIS_CTYPE_INT_ARR  = 2u,
    VIS_CTYPE_FLOAT    = 3u,
    VIS_CTYPE_STR      = 4u,
    VIS_CTYPE_BOOL     = 5u,
};

typedef struct {
    char     name[ERHAI_MIL_MAX_NAME];
    uint32_t ctype;
    uint32_t ndims;
    uint32_t shape[4];
    uint64_t blob_offset;
    int32_t  ivals[8];
    uint32_t n_ivals;
    float    fval;
    int      bval;
    char     sval[32];
} vis_const_t;

typedef struct {
    char     name[ERHAI_MIL_MAX_NAME];
    uint32_t ndims;
    uint32_t shape[4]; /* canonical [N, C, H, W] for 4D or [M, K] for 2D */
    uint32_t H, W, C;
    int      alias_of; /* >= 0 if pure view alias (reshape/squeeze/flatten/cast/bn-folded) */
    int      producer_op; /* index into raw_ops, -1 for graph input */
    uint32_t refcount;
    int      slot;
} vis_var_t;

typedef struct {
    uint32_t op;         /* ERHAI_ML_VIS_OP_* or special (100=BN, 101=ALIAS) */
    int      dead;
    int      in0_var;
    int      in1_var;
    int      out_var;
    uint32_t in_H, in_W, in_C;
    uint32_t out_H, out_W, out_C;
    uint32_t kH, kW, stride_h, stride_w, pad_top, pad_left;
    uint32_t act;
    float    clip_min, clip_max;
    uint32_t aux;
    int      w_const;
    int      b_const;
    /* Optional compile-time folded BatchNorm */
    int      has_bn;
    int      bn_mean_c;
    int      bn_var_c;
    int      bn_gamma_c;
    int      bn_beta_c;
    float    bn_eps;
} vis_raw_op_t;

static uint16_t vis_f32_to_fp16(float x) {
    uint32_t u = 0;
    memcpy(&u, &x, 4u);
    uint32_t sign = (u >> 16) & 0x8000u;
    int32_t exp = (int32_t)((u >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = u & 0x7FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant = (mant | 0x800000u) >> (1 - exp);
        return (uint16_t)(sign | ((mant + 0x1000u) >> 13));
    }
    if (exp >= 31) return (uint16_t)(sign | 0x7BFFu);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | ((mant + 0x1000u) >> 13));
}

static float vis_fp16_to_f32(uint16_t h) {
    uint32_t sign = ((uint32_t)(h & 0x8000u)) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    uint32_t u;
    if (exp == 0u) {
        if (mant == 0u) u = sign;
        else {
            exp = 1u;
            while ((mant & 0x400u) == 0u) { mant <<= 1; exp--; }
            mant &= 0x3FFu;
            u = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
        }
    } else if (exp == 31u) {
        u = sign | 0x7F800000u | (mant << 13);
    } else {
        u = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
    }
    float f = 0.0f;
    memcpy(&f, &u, 4u);
    return f;
}

/* Parse general MIL tensor type: "tensor<dtype, [d0, d1, ...]>" or "tensor_buffer<dtype, shape=[...], ...>" */
static int vis_parse_tensor_type(const char **pp, char *dtype_out, size_t dtype_cap,
                                 uint32_t *out_nd, uint32_t out_shape[4]) {
    const char *p = mil_skip_ws(*pp);
    int is_tb = 0;
    if (strncmp(p, "tensor_buffer<", 14) == 0) { is_tb = 1; p += 14; }
    else if (strncmp(p, "tensor<", 7) == 0) { p += 7; }
    else return -1;

    p = mil_skip_ws(p);
    if (mil_parse_ident(&p, dtype_out, dtype_cap) != 0) return -1;
    p = mil_skip_ws(p);
    if (*p != ',') return -1;
    p = mil_skip_ws(p + 1);
    if (is_tb) {
        if (strncmp(p, "shape", 5) != 0) return -1;
        p = mil_skip_ws(p + 5);
        if (*p != '=') return -1;
        p = mil_skip_ws(p + 1);
    }
    if (*p != '[') return -1;
    p = mil_skip_ws(p + 1);
    uint32_t nd = 0u;
    for (uint32_t i = 0; i < 4u; ++i) out_shape[i] = 1u;
    if (*p != ']') {
        while (nd < 4u) {
            uint64_t v = 0;
            if (mil_parse_u64(&p, &v) != 0 || v > 65536u) return -1;
            out_shape[nd++] = (uint32_t)v;
            p = mil_skip_ws(p);
            if (*p == ',') { p = mil_skip_ws(p + 1); continue; }
            break;
        }
    }
    if (*p != ']') return -1;
    p = mil_skip_ws(p + 1);
    if (is_tb) {
        const char *gt = strchr(p, '>');
        if (!gt) return -1;
        p = gt;
    }
    if (*p != '>') return -1;
    *out_nd = nd;
    *pp = p + 1;
    return 0;
}

static int vis_find_const(const vis_const_t *consts, uint32_t n_consts, const char *name) {
    for (uint32_t i = 0; i < n_consts; ++i) {
        if (strcmp(consts[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static int vis_find_var(const vis_var_t *vars, uint32_t n_vars, const char *name) {
    for (uint32_t i = 0; i < n_vars; ++i) {
        if (strcmp(vars[i].name, name) == 0) {
            int cur = (int)i;
            while (vars[cur].alias_of >= 0) cur = vars[cur].alias_of;
            return cur;
        }
    }
    return -1;
}

/* Parse a const value slice (e.g. tensor<...>(...), BLOBFILE(...), [1, 2], "same", 6.0, true/false) */
static int vis_parse_const_val(const char *v, const char *ve, const char *dtype,
                               uint32_t nd, const uint32_t shape[4], vis_const_t *out) {
    out->ndims = nd;
    for (uint32_t i = 0; i < 4u; ++i) out->shape[i] = shape[i];

    const char *bf = strstr(v, "BLOBFILE(");
    if (bf && bf < ve) {
        if (strcmp(dtype, "fp16") != 0) return -ENOTSUP;
        const char *off_kw = strstr(bf, "offset");
        if (!off_kw || off_kw >= ve) return -EINVAL;
        const char *eq = strchr(off_kw, '=');
        if (!eq || eq >= ve) return -EINVAL;
        const char *np = eq + 1;
        const char *to = strchr(np, '(');
        if (to && to < ve) np = to + 1;
        uint64_t boff = 0;
        if (mil_parse_u64(&np, &boff) != 0) return -EINVAL;
        out->ctype = VIS_CTYPE_BLOB_F16;
        out->blob_offset = boff;
        return 0;
    }

    /* Strip leading "tensor<...>(" or scalar type wrapper "int32(" / "fp16(" / "string(" / "bool(" */
    const char *p = mil_skip_ws(v);
    if (strncmp(p, "tensor<", 7) == 0) {
        const char *gt = strchr(p, '>');
        if (!gt || gt >= ve) return -EINVAL;
        p = mil_skip_ws(gt + 1);
        if (p < ve && *p == '(') p = mil_skip_ws(p + 1);
    } else if (strncmp(p, "int32(", 6) == 0 || strncmp(p, "int64(", 6) == 0 ||
               strncmp(p, "uint32(", 7) == 0 || strncmp(p, "uint64(", 7) == 0 ||
               strncmp(p, "fp16(", 5) == 0 || strncmp(p, "fp32(", 5) == 0 ||
               strncmp(p, "bool(", 5) == 0 || strncmp(p, "string(", 7) == 0) {
        const char *lp = strchr(p, '(');
        if (!lp || lp >= ve) return -EINVAL;
        p = mil_skip_ws(lp + 1);
    }

    if (strcmp(dtype, "string") == 0 || *p == '"') {
        if (*p != '"') return -EINVAL;
        p++;
        size_t n = 0;
        while (p < ve && *p != '"' && n + 1u < sizeof(out->sval)) out->sval[n++] = *p++;
        out->sval[n] = '\0';
        out->ctype = VIS_CTYPE_STR;
        return 0;
    }
    if (strcmp(dtype, "bool") == 0) {
        out->ctype = VIS_CTYPE_BOOL;
        out->bval = (strncmp(p, "true", 4) == 0) ? 1 : 0;
        return 0;
    }
    if (strcmp(dtype, "int32") == 0 || strcmp(dtype, "uint32") == 0 ||
        strcmp(dtype, "int64") == 0 || strcmp(dtype, "uint64") == 0) {
        out->ctype = VIS_CTYPE_INT_ARR;
        out->n_ivals = 0u;
        if (*p == '[') p++;
        while (p < ve && out->n_ivals < 8u) {
            p = mil_skip_ws(p);
            if (p >= ve || *p == ']' || *p == ')') break;
            if (strncmp(p, "int32(", 6) == 0 || strncmp(p, "int64(", 6) == 0 ||
                strncmp(p, "uint32(", 7) == 0 || strncmp(p, "uint64(", 7) == 0) {
                p = strchr(p, '(') + 1;
                p = mil_skip_ws(p);
            }
            char *ep = NULL;
            long val = strtol(p, &ep, 10);
            if (ep == p) break;
            out->ivals[out->n_ivals++] = (int32_t)val;
            p = mil_skip_ws(ep);
            if (p < ve && *p == ')') p = mil_skip_ws(p + 1);
            if (p < ve && *p == ',') p++;
        }
        return (out->n_ivals > 0u) ? 0 : -EINVAL;
    }
    if (strcmp(dtype, "fp16") == 0 || strcmp(dtype, "fp32") == 0) {
        if (*p == '[') p++;
        p = mil_skip_ws(p);
        char *ep = NULL;
        float fv = strtof(p, &ep);
        if (ep == p) return -ENOTSUP;
        out->ctype = VIS_CTYPE_FLOAT;
        out->fval = fv;
        return 0;
    }
    return -ENOTSUP;
}

/* Resolve an argument as a const (either named const ref or inline literal/BLOBFILE) */
static int vis_resolve_arg_const(const char *args, const char *args_end, const char *key,
                                 vis_const_t *consts, uint32_t *n_consts, int *out_idx) {
    const char *v = NULL, *ve = NULL;
    if (mil_find_named_arg_slice(args, args_end, key, &v, &ve) != 0) return -1;
    v = mil_skip_ws(v);
    int is_scalar_wrap = (strncmp(v, "int32(", 6) == 0 || strncmp(v, "int64(", 6) == 0 ||
                          strncmp(v, "uint32(", 7) == 0 || strncmp(v, "uint64(", 7) == 0 ||
                          strncmp(v, "fp16(", 5) == 0 || strncmp(v, "fp32(", 5) == 0 ||
                          strncmp(v, "bool(", 5) == 0 || strncmp(v, "string(", 7) == 0);
    if (strncmp(v, "tensor<", 7) == 0 || is_scalar_wrap || *v == '"' || *v == '[' ||
        (*v >= '0' && *v <= '9') || *v == '-' || strncmp(v, "true", 4) == 0 || strncmp(v, "false", 5) == 0) {
        if (*n_consts >= VIS_MAX_CONSTS) return -ENOTSUP;
        vis_const_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        char dt[16] = "int32";
        uint32_t nd = 0u, sh[4] = {1u, 1u, 1u, 1u};
        const char *q = v;
        if (strncmp(v, "tensor<", 7) == 0) {
            if (vis_parse_tensor_type(&q, dt, sizeof(dt), &nd, sh) != 0) return -EINVAL;
        } else if (strncmp(v, "string(", 7) == 0 || *v == '"') {
            snprintf(dt, sizeof(dt), "string");
        } else if (strncmp(v, "bool(", 5) == 0 || strncmp(v, "true", 4) == 0 || strncmp(v, "false", 5) == 0) {
            snprintf(dt, sizeof(dt), "bool");
        } else if (strncmp(v, "fp16(", 5) == 0 || strncmp(v, "fp32(", 5) == 0 ||
                   (strchr(v, '.') && strchr(v, '.') < ve)) {
            snprintf(dt, sizeof(dt), "fp32");
        }
        int prc = vis_parse_const_val(v, ve, dt, nd, sh, &tmp);
        if (prc != 0) return prc;
        snprintf(tmp.name, sizeof(tmp.name), "__inl_%u", *n_consts);
        *out_idx = (int)(*n_consts);
        consts[(*n_consts)++] = tmp;
        return 0;
    }
    char nm[ERHAI_MIL_MAX_NAME];
    const char *r = v;
    if (mil_parse_ident(&r, nm, sizeof(nm)) != 0) return -EINVAL;
    int ci = vis_find_const(consts, *n_consts, nm);
    if (ci < 0) return -EINVAL;
    *out_idx = ci;
    return 0;
}

static void vis_shape_to_hwc(uint32_t nd, const uint32_t sh[4], uint32_t *H, uint32_t *W, uint32_t *C) {
    if (nd == 4u) {
        *C = sh[1]; *H = sh[2]; *W = sh[3];
    } else if (nd == 2u) {
        *H = sh[0]; *W = 1u; *C = sh[1];
    } else if (nd == 3u) {
        *H = sh[0]; *W = sh[1]; *C = sh[2];
    } else {
        *H = 1u; *W = 1u; *C = sh[0];
    }
}

int erhai_mil_parse_mlprogram_vision(const char *mil_text, size_t mil_len,
                                     const uint8_t *weight_bin, size_t weight_bin_len,
                                     erhai_ml_vis_plan_t *out_plan,
                                     uint8_t **out_packed_wts,
                                     uint32_t *out_packed_wts_len,
                                     erhai_mil_vision_info_t *out_info) {
    if (!mil_text || mil_len == 0u || mil_len > ERHAI_MIL_MAX_IR_BYTES) return -EINVAL;
    if (out_packed_wts) *out_packed_wts = NULL;
    if (out_packed_wts_len) *out_packed_wts_len = 0u;

    char *buf = (char *)malloc(mil_len + 1u);
    vis_const_t *consts = (vis_const_t *)calloc(VIS_MAX_CONSTS, sizeof(vis_const_t));
    vis_var_t   *vars   = (vis_var_t *)calloc(VIS_MAX_VARS, sizeof(vis_var_t));
    vis_raw_op_t *rops  = (vis_raw_op_t *)calloc(VIS_MAX_RAW_OPS, sizeof(vis_raw_op_t));
    uint8_t *packed = NULL;
    erhai_ml_vis_plan_t *plan = (erhai_ml_vis_plan_t *)calloc(1u, sizeof(erhai_ml_vis_plan_t));
    if (!buf || !consts || !vars || !rops || !plan) {
        free(buf); free(consts); free(vars); free(rops); free(plan);
        return -ENOMEM;
    }
    memcpy(buf, mil_text, mil_len);
    buf[mil_len] = '\0';

    int rc = -EINVAL;
    erhai_mil_vision_info_t info;
    memset(&info, 0, sizeof(info));
    uint32_t n_consts = 0u, n_vars = 0u, n_rops = 0u;

    if (!strstr(buf, "program(")) { rc = -ENOTSUP; goto done; }
    const char *fn = strstr(buf, "func main");
    if (!fn) { rc = -ENOTSUP; goto done; }
    const char *lp = strchr(fn, '(');
    if (!lp) goto done;
    const char *p = lp + 1;

    char in_dt[16];
    uint32_t in_nd = 0u, in_sh[4] = {1u, 1u, 1u, 1u};
    if (vis_parse_tensor_type(&p, in_dt, sizeof(in_dt), &in_nd, in_sh) != 0) { rc = -ENOTSUP; goto done; }
    if (strcmp(in_dt, "fp16") != 0 || (in_nd != 4u && in_nd != 2u)) { rc = -ENOTSUP; goto done; }
    if (in_nd == 4u && in_sh[0] != 1u) { rc = -ENOTSUP; goto done; }
    if (mil_parse_ident(&p, info.in_name, sizeof(info.in_name)) != 0) goto done;
    p = mil_skip_ws(p);
    if (*p != ')') { rc = -ENOTSUP; goto done; }

    const char *body_start = strchr(p, '{');
    if (!body_start) goto done;
    const char *body_end = strchr(body_start + 1, '}');
    if (!body_end) goto done;

    info.in_ndims = in_nd;
    for (uint32_t i = 0; i < 4u; ++i) info.in_shape[i] = in_sh[i];

    /* Register input var 0 */
    {
        vis_var_t *v0 = &vars[n_vars++];
        snprintf(v0->name, sizeof(v0->name), "%s", info.in_name);
        v0->ndims = in_nd;
        for (uint32_t i = 0; i < 4u; ++i) v0->shape[i] = in_sh[i];
        vis_shape_to_hwc(in_nd, in_sh, &v0->H, &v0->W, &v0->C);
        v0->alias_of = -1;
        v0->producer_op = -1;
        v0->slot = -1;
    }

    /* Pass 1: parse all statements */
    p = body_start + 1;
    while (p < body_end) {
        p = mil_skip_ws(p);
        if (p >= body_end) break;
        const char *semi = strchr(p, ';');
        if (!semi || semi > body_end) { rc = -EINVAL; goto done; }

        const char *q = p;
        char dt[16];
        uint32_t nd = 0u, sh[4] = {1u, 1u, 1u, 1u};
        if (vis_parse_tensor_type(&q, dt, sizeof(dt), &nd, sh) != 0) { rc = -ENOTSUP; goto done; }
        char dst_name[ERHAI_MIL_MAX_NAME];
        if (mil_parse_ident(&q, dst_name, sizeof(dst_name)) != 0) { rc = -EINVAL; goto done; }
        q = mil_skip_ws(q);
        if (*q != '=') { rc = -EINVAL; goto done; }
        q = mil_skip_ws(q + 1);
        char op_name[ERHAI_MIL_MAX_NAME];
        if (mil_parse_ident(&q, op_name, sizeof(op_name)) != 0) { rc = -EINVAL; goto done; }
        q = mil_skip_ws(q);
        if (*q == '<') {
            const char *gt = strchr(q + 1, '>');
            if (!gt || gt > semi) { rc = -EINVAL; goto done; }
            q = mil_skip_ws(gt + 1);
        }
        if (*q != '(') { rc = -EINVAL; goto done; }
        const char *args_start = q + 1;
        const char *args_end = mil_find_matching_paren(q, semi);
        if (!args_end || args_end > semi) { rc = -EINVAL; goto done; }

        if (strcmp(op_name, "const") == 0) {
            if (n_consts >= VIS_MAX_CONSTS) { rc = -ENOTSUP; goto done; }
            const char *attr_open = strchr(args_end, '[');
            const char *attr_close = NULL;
            if (attr_open && attr_open < semi) {
                for (const char *t = semi - 1; t > attr_open; --t) {
                    if (*t == ']') { attr_close = t; break; }
                }
            }
            if (!attr_open || !attr_close || attr_close > semi) { rc = -EINVAL; goto done; }
            const char *vv = NULL, *vve = NULL;
            if (mil_find_named_arg_slice(attr_open + 1, attr_close, "val", &vv, &vve) != 0) { rc = -EINVAL; goto done; }
            vis_const_t *c = &consts[n_consts];
            memset(c, 0, sizeof(*c));
            snprintf(c->name, sizeof(c->name), "%s", dst_name);
            int crc = vis_parse_const_val(vv, vve, dt, nd, sh, c);
            if (crc != 0) { rc = crc; goto done; }
            n_consts++;
            info.num_consts++;
            p = semi + 1;
            continue;
        }

        if (strcmp(dt, "fp16") != 0) { rc = -ENOTSUP; goto done; }
        if (n_vars >= VIS_MAX_VARS || n_rops >= VIS_MAX_RAW_OPS) { rc = -ENOTSUP; goto done; }

        int out_vi = (int)n_vars++;
        vis_var_t *ov = &vars[out_vi];
        memset(ov, 0, sizeof(*ov));
        snprintf(ov->name, sizeof(ov->name), "%s", dst_name);
        ov->ndims = nd;
        for (uint32_t i = 0; i < 4u; ++i) ov->shape[i] = sh[i];
        vis_shape_to_hwc(nd, sh, &ov->H, &ov->W, &ov->C);
        ov->alias_of = -1;
        ov->producer_op = -1;
        ov->slot = -1;
        info.num_total_ops++;

        /* Pure view/no-op aliases */
        if (strcmp(op_name, "reshape") == 0 || strcmp(op_name, "squeeze") == 0 ||
            strcmp(op_name, "flatten") == 0 || strcmp(op_name, "cast") == 0 ||
            strcmp(op_name, "tensor_buffer_to_tensor") == 0 || strcmp(op_name, "tensor_to_tensor_buffer") == 0) {
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0 &&
                mil_find_named_ident(args_start, args_end, "input", xn, sizeof(xn)) != 0) {
                rc = -ENOTSUP; goto done;
            }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0) { rc = -EINVAL; goto done; }
            /* Verify element count matches */
            uint64_t ne_in = (uint64_t)vars[xvi].H * vars[xvi].W * vars[xvi].C;
            uint64_t ne_out = (uint64_t)ov->H * ov->W * ov->C;
            if (ne_in != ne_out || vars[xvi].C != ov->C) { rc = -ENOTSUP; goto done; }
            ov->alias_of = xvi;
            p = semi + 1;
            continue;
        }

        /* BatchNorm: attempt compile-time folding into preceding conv */
        if (strcmp(op_name, "batch_norm") == 0) {
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0) { rc = -EINVAL; goto done; }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0 || vars[xvi].producer_op < 0) { rc = -ENOTSUP; goto done; }
            vis_raw_op_t *prod = &rops[vars[xvi].producer_op];
            if ((prod->op != ERHAI_ML_VIS_OP_CONV3X3 && prod->op != ERHAI_ML_VIS_OP_PW1X1 &&
                 prod->op != ERHAI_ML_VIS_OP_DW3X3) || prod->has_bn || prod->act != ERHAI_ML_VIS_ACT_NONE) {
                rc = -ENOTSUP; goto done;
            }
            int mc = -1, vc = -1, gc = -1, bc = -1, ec = -1;
            if (vis_resolve_arg_const(args_start, args_end, "mean", consts, &n_consts, &mc) != 0 ||
                vis_resolve_arg_const(args_start, args_end, "variance", consts, &n_consts, &vc) != 0) {
                rc = -ENOTSUP; goto done;
            }
            (void)vis_resolve_arg_const(args_start, args_end, "gamma", consts, &n_consts, &gc);
            (void)vis_resolve_arg_const(args_start, args_end, "beta", consts, &n_consts, &bc);
            float eps = 1e-5f;
            if (vis_resolve_arg_const(args_start, args_end, "epsilon", consts, &n_consts, &ec) == 0 &&
                consts[ec].ctype == VIS_CTYPE_FLOAT) {
                eps = consts[ec].fval;
            }
            prod->has_bn = 1;
            prod->bn_mean_c = mc;
            prod->bn_var_c = vc;
            prod->bn_gamma_c = gc;
            prod->bn_beta_c = bc;
            prod->bn_eps = eps;
            ov->alias_of = xvi;
            info.num_bn_folded++;
            p = semi + 1;
            continue;
        }

        vis_raw_op_t *ro = &rops[n_rops];
        memset(ro, 0, sizeof(*ro));
        ro->in0_var = -1; ro->in1_var = -1; ro->out_var = out_vi;
        ro->w_const = -1; ro->b_const = -1;
        ro->bn_mean_c = -1; ro->bn_var_c = -1; ro->bn_gamma_c = -1; ro->bn_beta_c = -1;

        if (strcmp(op_name, "conv") == 0) {
            if (nd != 4u || sh[0] != 1u) { rc = -ENOTSUP; goto done; }
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0) { rc = -EINVAL; goto done; }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0) { rc = -EINVAL; goto done; }
            int wc = -1, bc = -1, sc = -1, gc = -1, ptc = -1, pc = -1, dc = -1;
            if (vis_resolve_arg_const(args_start, args_end, "weight", consts, &n_consts, &wc) != 0 ||
                consts[wc].ctype != VIS_CTYPE_BLOB_F16 || consts[wc].ndims != 4u) {
                rc = -ENOTSUP; goto done;
            }
            (void)vis_resolve_arg_const(args_start, args_end, "bias", consts, &n_consts, &bc);
            if (bc >= 0 && consts[bc].ctype != VIS_CTYPE_BLOB_F16 && consts[bc].ctype != VIS_CTYPE_FLOAT) { rc = -ENOTSUP; goto done; }

            uint32_t sh_v = 1u, sw_v = 1u, groups = 1u;
            if (vis_resolve_arg_const(args_start, args_end, "strides", consts, &n_consts, &sc) == 0 &&
                consts[sc].ctype == VIS_CTYPE_INT_ARR && consts[sc].n_ivals >= 2u) {
                sh_v = (uint32_t)consts[sc].ivals[0];
                sw_v = (uint32_t)consts[sc].ivals[1];
            }
            if (vis_resolve_arg_const(args_start, args_end, "groups", consts, &n_consts, &gc) == 0 &&
                consts[gc].ctype == VIS_CTYPE_INT_ARR && consts[gc].n_ivals >= 1u) {
                groups = (uint32_t)consts[gc].ivals[0];
            }
            if (vis_resolve_arg_const(args_start, args_end, "dilations", consts, &n_consts, &dc) == 0 &&
                consts[dc].ctype == VIS_CTYPE_INT_ARR && consts[dc].n_ivals >= 2u) {
                if (consts[dc].ivals[0] != 1 || consts[dc].ivals[1] != 1) { rc = -ENOTSUP; goto done; }
            }

            uint32_t kH = consts[wc].shape[2], kW = consts[wc].shape[3];
            uint32_t iC = vars[xvi].C, oC = ov->C;
            if (kH == 1u && kW == 1u && groups == 1u && sh_v == 1u && sw_v == 1u) {
                ro->op = ERHAI_ML_VIS_OP_PW1X1;
                info.num_pw_ops++;
            } else if (kH == 3u && kW == 3u && groups == iC && oC == iC && (sh_v == 1u || sh_v == 2u) && sh_v == sw_v) {
                ro->op = ERHAI_ML_VIS_OP_DW3X3;
                info.num_dw_ops++;
            } else if (kH == 3u && kW == 3u && groups == 1u && (sh_v == 1u || sh_v == 2u) && sh_v == sw_v) {
                ro->op = ERHAI_ML_VIS_OP_CONV3X3;
                info.num_conv_ops++;
            } else {
                rc = -ENOTSUP; goto done;
            }

            uint32_t pt = 0u, pl = 0u;
            if (vis_resolve_arg_const(args_start, args_end, "pad_type", consts, &n_consts, &ptc) == 0 &&
                consts[ptc].ctype == VIS_CTYPE_STR) {
                if (strcmp(consts[ptc].sval, "same") == 0) {
                    int32_t pth = (int32_t)((ov->H - 1u) * sh_v + kH) - (int32_t)vars[xvi].H;
                    int32_t ptw = (int32_t)((ov->W - 1u) * sw_v + kW) - (int32_t)vars[xvi].W;
                    pt = (pth > 0) ? (uint32_t)(pth / 2) : 0u;
                    pl = (ptw > 0) ? (uint32_t)(ptw / 2) : 0u;
                } else if (strcmp(consts[ptc].sval, "custom") == 0) {
                    if (vis_resolve_arg_const(args_start, args_end, "pad", consts, &n_consts, &pc) == 0 &&
                        consts[pc].ctype == VIS_CTYPE_INT_ARR && consts[pc].n_ivals >= 4u) {
                        pt = (uint32_t)consts[pc].ivals[0];
                        pl = (uint32_t)consts[pc].ivals[2];
                    }
                }
            }
            ro->in0_var = xvi;
            ro->in_H = vars[xvi].H; ro->in_W = vars[xvi].W; ro->in_C = iC;
            ro->out_H = ov->H; ro->out_W = ov->W; ro->out_C = oC;
            ro->kH = kH; ro->kW = kW; ro->stride_h = sh_v; ro->stride_w = sw_v;
            ro->pad_top = pt; ro->pad_left = pl;
            ro->w_const = wc; ro->b_const = bc;
        } else if (strcmp(op_name, "relu") == 0 || strcmp(op_name, "relu6") == 0 ||
                   strcmp(op_name, "clip") == 0 || strcmp(op_name, "sigmoid") == 0 ||
                   strcmp(op_name, "silu") == 0 || strcmp(op_name, "hard_swish") == 0) {
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0) { rc = -EINVAL; goto done; }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0) { rc = -EINVAL; goto done; }
            ro->op = ERHAI_ML_VIS_OP_ACT;
            ro->in0_var = xvi;
            ro->in_H = vars[xvi].H; ro->in_W = vars[xvi].W; ro->in_C = vars[xvi].C;
            ro->out_H = ov->H; ro->out_W = ov->W; ro->out_C = ov->C;
            if (strcmp(op_name, "relu") == 0) ro->act = ERHAI_ML_VIS_ACT_RELU;
            else if (strcmp(op_name, "relu6") == 0) ro->act = ERHAI_ML_VIS_ACT_RELU6;
            else if (strcmp(op_name, "sigmoid") == 0) ro->act = ERHAI_ML_VIS_ACT_SIGMOID;
            else if (strcmp(op_name, "silu") == 0) ro->act = ERHAI_ML_VIS_ACT_SILU;
            else if (strcmp(op_name, "hard_swish") == 0) ro->act = ERHAI_ML_VIS_ACT_HARDSWISH;
            else {
                int ac = -1, bc = -1;
                float cmin = 0.0f, cmax = 6.0f;
                if (vis_resolve_arg_const(args_start, args_end, "alpha", consts, &n_consts, &ac) == 0 &&
                    consts[ac].ctype == VIS_CTYPE_FLOAT) cmin = consts[ac].fval;
                if (vis_resolve_arg_const(args_start, args_end, "beta", consts, &n_consts, &bc) == 0 &&
                    consts[bc].ctype == VIS_CTYPE_FLOAT) cmax = consts[bc].fval;
                if (cmin == 0.0f && cmax == 6.0f) ro->act = ERHAI_ML_VIS_ACT_RELU6;
                else { ro->act = ERHAI_ML_VIS_ACT_CLIP; ro->clip_min = cmin; ro->clip_max = cmax; }
            }
        } else if (strcmp(op_name, "add") == 0 || strcmp(op_name, "mul") == 0 || strcmp(op_name, "sub") == 0) {
            char xn[ERHAI_MIL_MAX_NAME], yn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0 ||
                mil_find_named_ident(args_start, args_end, "y", yn, sizeof(yn)) != 0) {
                rc = -ENOTSUP; goto done;
            }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            int yvi = vis_find_var(vars, n_vars - 1u, yn);
            if (xvi < 0 || yvi < 0) { rc = -ENOTSUP; goto done; }
            ro->op = (strcmp(op_name, "add") == 0) ? ERHAI_ML_VIS_OP_ADD
                   : (strcmp(op_name, "mul") == 0) ? ERHAI_ML_VIS_OP_MUL : ERHAI_ML_VIS_OP_SUB;
            ro->in0_var = xvi; ro->in1_var = yvi;
            ro->in_H = vars[xvi].H; ro->in_W = vars[xvi].W; ro->in_C = vars[xvi].C;
            ro->out_H = ov->H; ro->out_W = ov->W; ro->out_C = ov->C;
            if (vars[yvi].H == 1u && vars[yvi].W == 1u && (ov->H > 1u || ov->W > 1u)) ro->aux = 1u;
        } else if (strcmp(op_name, "reduce_mean") == 0) {
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0) { rc = -EINVAL; goto done; }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0) { rc = -EINVAL; goto done; }
            int axc = -1;
            if (vis_resolve_arg_const(args_start, args_end, "axes", consts, &n_consts, &axc) != 0 ||
                consts[axc].ctype != VIS_CTYPE_INT_ARR || consts[axc].n_ivals != 2u ||
                !((consts[axc].ivals[0] == 2 && consts[axc].ivals[1] == 3) ||
                  (consts[axc].ivals[0] == -2 && consts[axc].ivals[1] == -1))) {
                rc = -ENOTSUP; goto done;
            }
            ro->op = ERHAI_ML_VIS_OP_GAP;
            ro->in0_var = xvi;
            ro->in_H = vars[xvi].H; ro->in_W = vars[xvi].W; ro->in_C = vars[xvi].C;
            ro->out_H = 1u; ro->out_W = 1u; ro->out_C = vars[xvi].C;
            ov->H = 1u; ov->W = 1u; ov->C = vars[xvi].C;
        } else if (strcmp(op_name, "avg_pool") == 0 || strcmp(op_name, "max_pool") == 0) {
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0) { rc = -EINVAL; goto done; }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0) { rc = -EINVAL; goto done; }
            int ksc = -1, sc = -1;
            uint32_t kH = 2u, kW = 2u, sh_v = 2u, sw_v = 2u;
            if (vis_resolve_arg_const(args_start, args_end, "kernel_sizes", consts, &n_consts, &ksc) == 0 &&
                consts[ksc].ctype == VIS_CTYPE_INT_ARR && consts[ksc].n_ivals >= 2u) {
                kH = (uint32_t)consts[ksc].ivals[0]; kW = (uint32_t)consts[ksc].ivals[1];
            }
            if (vis_resolve_arg_const(args_start, args_end, "strides", consts, &n_consts, &sc) == 0 &&
                consts[sc].ctype == VIS_CTYPE_INT_ARR && consts[sc].n_ivals >= 2u) {
                sh_v = (uint32_t)consts[sc].ivals[0]; sw_v = (uint32_t)consts[sc].ivals[1];
            }
            if (strcmp(op_name, "avg_pool") == 0 && kH == vars[xvi].H && kW == vars[xvi].W && ov->H == 1u && ov->W == 1u) {
                ro->op = ERHAI_ML_VIS_OP_GAP;
            } else {
                ro->op = (strcmp(op_name, "max_pool") == 0) ? ERHAI_ML_VIS_OP_MAXPOOL : ERHAI_ML_VIS_OP_AVGPOOL;
            }
            ro->in0_var = xvi;
            ro->in_H = vars[xvi].H; ro->in_W = vars[xvi].W; ro->in_C = vars[xvi].C;
            ro->out_H = ov->H; ro->out_W = ov->W; ro->out_C = ov->C;
            ro->kH = kH; ro->kW = kW; ro->stride_h = sh_v; ro->stride_w = sw_v;
        } else if (strcmp(op_name, "linear") == 0) {
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0) { rc = -EINVAL; goto done; }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0) { rc = -EINVAL; goto done; }
            int wc = -1, bc = -1;
            if (vis_resolve_arg_const(args_start, args_end, "weight", consts, &n_consts, &wc) != 0 ||
                consts[wc].ctype != VIS_CTYPE_BLOB_F16 || consts[wc].ndims != 2u) {
                rc = -ENOTSUP; goto done;
            }
            (void)vis_resolve_arg_const(args_start, args_end, "bias", consts, &n_consts, &bc);
            if (bc >= 0 && consts[bc].ctype != VIS_CTYPE_BLOB_F16 && consts[bc].ctype != VIS_CTYPE_FLOAT) { rc = -ENOTSUP; goto done; }
            ro->op = ERHAI_ML_VIS_OP_LINEAR;
            ro->in0_var = xvi;
            ro->in_H = vars[xvi].H; ro->in_W = vars[xvi].W; ro->in_C = vars[xvi].C;
            ro->out_H = ov->H; ro->out_W = ov->W; ro->out_C = ov->C;
            ro->w_const = wc; ro->b_const = bc;
        } else if (strcmp(op_name, "softmax") == 0) {
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0) { rc = -EINVAL; goto done; }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0) { rc = -EINVAL; goto done; }
            ro->op = ERHAI_ML_VIS_OP_SOFTMAX;
            ro->in0_var = xvi;
            ro->in_H = vars[xvi].H; ro->in_W = vars[xvi].W; ro->in_C = vars[xvi].C;
            ro->out_H = ov->H; ro->out_W = ov->W; ro->out_C = ov->C;
        } else if (strcmp(op_name, "upsample_nearest_neighbor") == 0 || strcmp(op_name, "resize_bilinear") == 0) {
            char xn[ERHAI_MIL_MAX_NAME];
            if (mil_find_named_ident(args_start, args_end, "x", xn, sizeof(xn)) != 0) { rc = -EINVAL; goto done; }
            int xvi = vis_find_var(vars, n_vars - 1u, xn);
            if (xvi < 0) { rc = -EINVAL; goto done; }
            ro->op = (strcmp(op_name, "resize_bilinear") == 0)
                ? ERHAI_ML_VIS_OP_RESIZE_BILINEAR : ERHAI_ML_VIS_OP_UPSAMPLE_NEAREST;
            ro->in0_var = xvi;
            ro->in_H = vars[xvi].H; ro->in_W = vars[xvi].W; ro->in_C = vars[xvi].C;
            ro->out_H = ov->H; ro->out_W = ov->W; ro->out_C = ov->C;
            int smc = -1;
            if (vis_resolve_arg_const(args_start, args_end, "sampling_mode", consts, &n_consts, &smc) == 0 &&
                consts[smc].ctype == VIS_CTYPE_STR && strcmp(consts[smc].sval, "STRICT_ALIGN_CORNERS") == 0) {
                ro->aux = 1u;
            }
        } else if (strcmp(op_name, "concat") == 0) {
            /* concat(axis = 1, values = (a, b)) */
            const char *vv = NULL, *vve = NULL;
            if (mil_find_named_arg_slice(args_start, args_end, "values", &vv, &vve) != 0) { rc = -ENOTSUP; goto done; }
            vv = mil_skip_ws(vv);
            if (*vv != '(' && *vv != '[') { rc = -ENOTSUP; goto done; }
            const char *r = vv + 1;
            char a_nm[ERHAI_MIL_MAX_NAME], b_nm[ERHAI_MIL_MAX_NAME];
            if (mil_parse_ident(&r, a_nm, sizeof(a_nm)) != 0) { rc = -ENOTSUP; goto done; }
            r = mil_skip_ws(r);
            if (*r != ',') { rc = -ENOTSUP; goto done; }
            r++;
            if (mil_parse_ident(&r, b_nm, sizeof(b_nm)) != 0) { rc = -ENOTSUP; goto done; }
            int avi = vis_find_var(vars, n_vars - 1u, a_nm);
            int bvi = vis_find_var(vars, n_vars - 1u, b_nm);
            if (avi < 0 || bvi < 0 || vars[avi].H != vars[bvi].H || vars[avi].W != vars[bvi].W) {
                rc = -ENOTSUP; goto done;
            }
            ro->op = ERHAI_ML_VIS_OP_CONCAT_C;
            ro->in0_var = avi; ro->in1_var = bvi;
            ro->in_H = vars[avi].H; ro->in_W = vars[avi].W; ro->in_C = vars[avi].C;
            ro->out_H = ov->H; ro->out_W = ov->W; ro->out_C = ov->C;
            ro->aux = vars[bvi].C;
        } else {
            rc = -ENOTSUP; goto done;
        }

        ov->producer_op = (int)n_rops;
        n_rops++;
        p = semi + 1;
    }

    if (n_rops == 0u) { rc = -ENOTSUP; goto done; }

    /* Identify return variable */
    int out_var_idx = -1;
    const char *arrow = strstr(body_end, "->");
    if (arrow) {
        const char *op = strchr(arrow, '(');
        if (op) {
            const char *r = op + 1;
            if (mil_parse_ident(&r, info.out_name, sizeof(info.out_name)) != 0) { rc = -ENOTSUP; goto done; }
            out_var_idx = vis_find_var(vars, n_vars, info.out_name);
        }
    }
    if (out_var_idx < 0) { rc = -ENOTSUP; goto done; }
    /* Find the original un-aliased var for output shape metadata */
    for (uint32_t i = 0; i < n_vars; ++i) {
        if (strcmp(vars[i].name, info.out_name) == 0) {
            info.out_ndims = vars[i].ndims;
            for (uint32_t d = 0; d < 4u; ++d) info.out_shape[d] = vars[i].shape[d];
            break;
        }
    }

    /* Pass 2a: compute var refcounts and fuse single-consumer activations into preceding conv/add/linear */
    for (uint32_t i = 0; i < n_rops; ++i) {
        if (rops[i].in0_var >= 0) vars[rops[i].in0_var].refcount++;
        if (rops[i].in1_var >= 0) vars[rops[i].in1_var].refcount++;
    }
    vars[out_var_idx].refcount++;

    for (uint32_t i = 0; i < n_rops; ++i) {
        vis_raw_op_t *ro = &rops[i];
        if (ro->op != ERHAI_ML_VIS_OP_ACT || ro->dead) continue;
        int pv = ro->in0_var;
        if (pv < 0 || vars[pv].producer_op < 0 || vars[pv].refcount != 1u) continue;
        vis_raw_op_t *prod = &rops[vars[pv].producer_op];
        if ((prod->op == ERHAI_ML_VIS_OP_CONV3X3 || prod->op == ERHAI_ML_VIS_OP_PW1X1 ||
             prod->op == ERHAI_ML_VIS_OP_DW3X3 || prod->op == ERHAI_ML_VIS_OP_ADD ||
             prod->op == ERHAI_ML_VIS_OP_MUL || prod->op == ERHAI_ML_VIS_OP_SUB ||
             prod->op == ERHAI_ML_VIS_OP_LINEAR) && prod->act == ERHAI_ML_VIS_ACT_NONE) {
            prod->act = ro->act;
            prod->clip_min = ro->clip_min;
            prod->clip_max = ro->clip_max;
            ro->dead = 1;
            /* Redirect all references from ro->out_var to pv */
            int dead_v = ro->out_var;
            for (uint32_t j = i + 1u; j < n_rops; ++j) {
                if (rops[j].in0_var == dead_v) rops[j].in0_var = pv;
                if (rops[j].in1_var == dead_v) rops[j].in1_var = pv;
            }
            if (out_var_idx == dead_v) out_var_idx = pv;
        }
    }

    /* Count live ops */
    uint32_t live_ops = 0u;
    for (uint32_t i = 0; i < n_rops; ++i) {
        if (!rops[i].dead) live_ops++;
    }
    if (live_ops == 0u || live_ops > ERHAI_ML_VIS_MAX_OPS) { rc = -ENOTSUP; goto done; }

    /* Compact live op indices & compute last-use liveness for slot allocation */
    int live_map[VIS_MAX_RAW_OPS];
    uint32_t lo = 0u;
    for (uint32_t i = 0; i < n_rops; ++i) {
        if (!rops[i].dead) live_map[lo++] = (int)i;
    }

    int last_use[VIS_MAX_VARS];
    for (uint32_t v = 0; v < n_vars; ++v) last_use[v] = -1;
    for (uint32_t k = 0; k < live_ops; ++k) {
        vis_raw_op_t *ro = &rops[live_map[k]];
        if (ro->in0_var >= 0) last_use[ro->in0_var] = (int)k;
        if (ro->in1_var >= 0) last_use[ro->in1_var] = (int)k;
    }
    last_use[out_var_idx] = (int)live_ops;

    int slot_owner[ERHAI_ML_VIS_MAX_TENSORS];
    for (uint32_t s = 0; s < ERHAI_ML_VIS_MAX_TENSORS; ++s) slot_owner[s] = -1;
    vars[0].slot = 0;
    slot_owner[0] = 0;
    uint32_t max_slot_used = 1u;
    {
        uint32_t cp0 = (vars[0].C + 31u) & ~31u;
        plan->slot_elems[0] = vars[0].H * vars[0].W * cp0;
    }

    for (uint32_t k = 0; k < live_ops; ++k) {
        vis_raw_op_t *ro = &rops[live_map[k]];
        /* Free slots whose owner is dead BEFORE this op (not used by this op) */
        for (uint32_t s = 0; s < ERHAI_ML_VIS_MAX_TENSORS; ++s) {
            int ow = slot_owner[s];
            if (ow >= 0 && last_use[ow] < (int)k) slot_owner[s] = -1;
        }
        /* Pick a free slot distinct from in0/in1 */
        int in0_s = (ro->in0_var >= 0) ? vars[ro->in0_var].slot : -1;
        int in1_s = (ro->in1_var >= 0) ? vars[ro->in1_var].slot : -1;
        int chosen = -1;
        for (uint32_t s = 0; s < ERHAI_ML_VIS_MAX_TENSORS; ++s) {
            if (slot_owner[s] < 0 && (int)s != in0_s && (int)s != in1_s) {
                chosen = (int)s;
                break;
            }
        }
        if (chosen < 0) { rc = -ENOTSUP; goto done; }
        slot_owner[chosen] = ro->out_var;
        vars[ro->out_var].slot = chosen;
        if ((uint32_t)(chosen + 1) > max_slot_used) max_slot_used = (uint32_t)(chosen + 1);
        uint32_t cp = (ro->out_C + 31u) & ~31u;
        uint32_t elems = ro->out_H * ro->out_W * cp;
        if (elems > plan->slot_elems[chosen]) plan->slot_elems[chosen] = elems;
    }

    plan->num_ops = live_ops;
    plan->num_slots = max_slot_used;
    plan->in_slot = (uint32_t)vars[0].slot;
    plan->out_slot = (uint32_t)vars[out_var_idx].slot;
    plan->in_H = vars[0].H; plan->in_W = vars[0].W; plan->in_C = vars[0].C;
    plan->in_is_nchw = (in_nd == 4u) ? 1u : 0u;
    plan->out_H = vars[out_var_idx].H; plan->out_W = vars[out_var_idx].W; plan->out_C = vars[out_var_idx].C;
    plan->out_is_nchw = (info.out_ndims == 4u) ? 1u : 0u;
    plan->num_threads = ERHAI_ML_MAX_THREADS;

    info.num_slots = max_slot_used;
    for (uint32_t s = 0; s < max_slot_used; ++s) info.total_slot_bytes += (uint64_t)plan->slot_elems[s] * 2ull;

    for (uint32_t k = 0; k < live_ops; ++k) {
        const vis_raw_op_t *ro = &rops[live_map[k]];
        erhai_ml_vis_op_t *po = &plan->ops[k];
        po->op = ro->op;
        po->in0 = (uint32_t)vars[ro->in0_var].slot;
        po->in1 = (ro->in1_var >= 0) ? (uint32_t)vars[ro->in1_var].slot : ERHAI_ML_VIS_SLOT_NONE;
        po->out = (uint32_t)vars[ro->out_var].slot;
        po->in_H = ro->in_H; po->in_W = ro->in_W; po->in_C = ro->in_C;
        po->out_H = ro->out_H; po->out_W = ro->out_W; po->out_C = ro->out_C;
        po->kH = ro->kH; po->kW = ro->kW;
        po->stride_h = ro->stride_h; po->stride_w = ro->stride_w;
        po->pad_top = ro->pad_top; po->pad_left = ro->pad_left;
        po->act = ro->act;
        po->has_bias = (ro->b_const >= 0 || ro->has_bn) ? 1u : 0u;
        po->clip_min = ro->clip_min; po->clip_max = ro->clip_max;
        po->aux = ro->aux;
    }

    /* Pass 3: if weight_bin supplied, resolve BLOBFILEs, fold BatchNorm, and pack HMX/DW3x3 weights */
    if (weight_bin != NULL) {
        size_t total_packed = 64u;
        for (uint32_t k = 0; k < live_ops; ++k) {
            const vis_raw_op_t *ro = &rops[live_map[k]];
            const erhai_ml_vis_op_t *po = &plan->ops[k];
            if (ro->op == ERHAI_ML_VIS_OP_PW1X1) {
                total_packed = (total_packed + 63u) & ~63u;
                total_packed += (size_t)po->out_C * po->in_C * 2u;
                total_packed = (total_packed + 63u) & ~63u;
                total_packed += (size_t)erhai_ml_linear_hmx_weight_bytes(po->in_C, po->out_C);
            } else if (ro->op == ERHAI_ML_VIS_OP_CONV3X3) {
                total_packed = (total_packed + 63u) & ~63u;
                total_packed += (size_t)po->out_C * po->in_C * 18u;
                total_packed = (total_packed + 63u) & ~63u;
                total_packed += (size_t)erhai_ml_conv3x3_hmx_weight_bytes(po->in_C, po->out_C);
            } else if (ro->op == ERHAI_ML_VIS_OP_DW3X3) {
                total_packed = (total_packed + 63u) & ~63u;
                total_packed += (size_t)erhai_ml_dw3x3_packed_bytes(po->in_C);
            } else if (ro->op == ERHAI_ML_VIS_OP_LINEAR) {
                total_packed = (total_packed + 63u) & ~63u;
                total_packed += (size_t)po->out_C * po->in_C * 2u;
            }
            if (po->has_bias) {
                total_packed = (total_packed + 63u) & ~63u;
                total_packed += (size_t)((po->out_C + 63u) & ~63u) * 2u;
            }
        }
        if (total_packed > 128u * 1024u * 1024u) { rc = -ENOMEM; goto done; }
        packed = (uint8_t *)calloc(1u, total_packed);
        if (!packed) { rc = -ENOMEM; goto done; }

        size_t off = 64u;
        for (uint32_t k = 0; k < live_ops; ++k) {
            const vis_raw_op_t *ro = &rops[live_map[k]];
            erhai_ml_vis_op_t *po = &plan->ops[k];
            if (ro->w_const < 0) continue;

            const vis_const_t *wc = &consts[ro->w_const];
            size_t w_elems = 0u;
            if (ro->op == ERHAI_ML_VIS_OP_PW1X1 || ro->op == ERHAI_ML_VIS_OP_LINEAR) {
                w_elems = (size_t)po->out_C * po->in_C;
            } else if (ro->op == ERHAI_ML_VIS_OP_CONV3X3) {
                w_elems = (size_t)po->out_C * po->in_C * 9u;
            } else if (ro->op == ERHAI_ML_VIS_OP_DW3X3) {
                w_elems = (size_t)po->in_C * 9u;
            }
            const uint8_t *w_raw_ptr = NULL;
            rc = mil_resolve_blobfile(weight_bin, weight_bin_len, wc->blob_offset, w_elems * 2u, &w_raw_ptr);
            if (rc != 0) goto done;

            const uint8_t *b_raw_ptr = NULL;
            uint16_t *b_inline = NULL;
            if (ro->b_const >= 0) {
                if (consts[ro->b_const].ctype == VIS_CTYPE_BLOB_F16) {
                    rc = mil_resolve_blobfile(weight_bin, weight_bin_len, consts[ro->b_const].blob_offset,
                                              (size_t)po->out_C * 2u, &b_raw_ptr);
                    if (rc != 0) goto done;
                } else if (consts[ro->b_const].ctype == VIS_CTYPE_FLOAT) {
                    b_inline = (uint16_t *)malloc((size_t)po->out_C * 2u);
                    if (!b_inline) { rc = -ENOMEM; goto done; }
                    uint16_t bv16 = vis_f32_to_fp16(consts[ro->b_const].fval);
                    for (uint32_t co = 0u; co < po->out_C; ++co) b_inline[co] = bv16;
                    b_raw_ptr = (const uint8_t *)b_inline;
                } else {
                    rc = -ENOTSUP;
                    goto done;
                }
            }

            /* Temporary FP16 buffer if BatchNorm folding is active */
            uint16_t *w_folded = NULL;
            uint16_t *b_folded = NULL;
            const uint16_t *w_use = (const uint16_t *)w_raw_ptr;
            const uint16_t *b_use = (const uint16_t *)b_raw_ptr;

            if (ro->has_bn) {
                const uint8_t *m_ptr = NULL, *v_ptr = NULL, *g_ptr = NULL, *bt_ptr = NULL;
                rc = mil_resolve_blobfile(weight_bin, weight_bin_len, consts[ro->bn_mean_c].blob_offset, (size_t)po->out_C * 2u, &m_ptr);
                if (rc != 0) goto done;
                rc = mil_resolve_blobfile(weight_bin, weight_bin_len, consts[ro->bn_var_c].blob_offset, (size_t)po->out_C * 2u, &v_ptr);
                if (rc != 0) goto done;
                if (ro->bn_gamma_c >= 0) {
                    rc = mil_resolve_blobfile(weight_bin, weight_bin_len, consts[ro->bn_gamma_c].blob_offset, (size_t)po->out_C * 2u, &g_ptr);
                    if (rc != 0) goto done;
                }
                if (ro->bn_beta_c >= 0) {
                    rc = mil_resolve_blobfile(weight_bin, weight_bin_len, consts[ro->bn_beta_c].blob_offset, (size_t)po->out_C * 2u, &bt_ptr);
                    if (rc != 0) goto done;
                }
                w_folded = (uint16_t *)malloc(w_elems * 2u);
                b_folded = (uint16_t *)malloc((size_t)po->out_C * 2u);
                if (!w_folded || !b_folded) { free(w_folded); free(b_folded); rc = -ENOMEM; goto done; }
                size_t per_co = w_elems / po->out_C;
                for (uint32_t co = 0u; co < po->out_C; ++co) {
                    float mean  = vis_fp16_to_f32(((const uint16_t *)m_ptr)[co]);
                    float var   = vis_fp16_to_f32(((const uint16_t *)v_ptr)[co]);
                    float gamma = g_ptr ? vis_fp16_to_f32(((const uint16_t *)g_ptr)[co]) : 1.0f;
                    float beta  = bt_ptr ? vis_fp16_to_f32(((const uint16_t *)bt_ptr)[co]) : 0.0f;
                    float sc    = gamma / sqrtf(var + ro->bn_eps);
                    float b0    = b_use ? vis_fp16_to_f32(b_use[co]) : 0.0f;
                    b_folded[co] = vis_f32_to_fp16((b0 - mean) * sc + beta);
                    for (size_t j = 0; j < per_co; ++j) {
                        w_folded[(size_t)co * per_co + j] = vis_f32_to_fp16(vis_fp16_to_f32(w_use[(size_t)co * per_co + j]) * sc);
                    }
                }
                w_use = w_folded;
                b_use = b_folded;
            }

            if (ro->op == ERHAI_ML_VIS_OP_PW1X1) {
                off = (off + 63u) & ~63u;
                po->w_off = (uint32_t)off;
                memcpy(packed + off, w_use, w_elems * 2u);
                off += w_elems * 2u;

                off = (off + 63u) & ~63u;
                po->w_hmx_off = (uint32_t)off;
                erhai_ml_pack_linear_hmx_weights((erhai_u16_t *)(packed + off), w_use, po->in_C, po->out_C);
                off += (size_t)erhai_ml_linear_hmx_weight_bytes(po->in_C, po->out_C);
            } else if (ro->op == ERHAI_ML_VIS_OP_CONV3X3) {
                off = (off + 63u) & ~63u;
                po->w_off = (uint32_t)off;
                memcpy(packed + off, w_use, w_elems * 2u);
                off += w_elems * 2u;

                off = (off + 63u) & ~63u;
                po->w_hmx_off = (uint32_t)off;
                erhai_ml_pack_conv3x3_hmx_weights((erhai_u16_t *)(packed + off), w_use, po->in_C, po->out_C);
                off += (size_t)erhai_ml_conv3x3_hmx_weight_bytes(po->in_C, po->out_C);
            } else if (ro->op == ERHAI_ML_VIS_OP_DW3X3) {
                off = (off + 63u) & ~63u;
                po->w_off = (uint32_t)off;
                erhai_ml_pack_dw3x3_weights((erhai_u16_t *)(packed + off), w_use, po->in_C);
                off += (size_t)erhai_ml_dw3x3_packed_bytes(po->in_C);
            } else if (ro->op == ERHAI_ML_VIS_OP_LINEAR) {
                off = (off + 63u) & ~63u;
                po->w_off = (uint32_t)off;
                memcpy(packed + off, w_use, w_elems * 2u);
                off += w_elems * 2u;
            }

            if (po->has_bias && b_use) {
                off = (off + 63u) & ~63u;
                po->b_off = (uint32_t)off;
                memcpy(packed + off, b_use, (size_t)po->out_C * 2u);
                off += (size_t)((po->out_C + 63u) & ~63u) * 2u;
            }

            free(w_folded);
            free(b_folded);
            free(b_inline);
        }
        if (out_packed_wts) {
            *out_packed_wts = packed;
            packed = NULL;
        }
        if (out_packed_wts_len) *out_packed_wts_len = (uint32_t)off;
    }

    if (out_plan) *out_plan = *plan;
    if (out_info) *out_info = info;
    rc = 0;

done:
    free(packed);
    free(plan);
    free(rops);
    free(vars);
    free(consts);
    free(buf);
    return rc;
}
