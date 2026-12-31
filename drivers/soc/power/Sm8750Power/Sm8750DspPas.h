// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Sm8750Scm.h"

// Linux qcom_scm_pas_shutdown (qcom_scm.c:1038-1064) requires success
// from both the SMC transport and the PIL service in result[0].
static inline Sm8750ScmStatus sm8750_dsp_shutdown(Sm8750Scm *scm, uint32_t pas, Sm8750SmcResult *out)
{
    const uint64_t args[4] = {pas, 0, 0, 0};
    Sm8750ScmStatus status = Sm8750ScmCall(scm, SM8750_SCM_FID(0, Sm8750ScmSvcPil, 0x06),
                                          SM8750_SCM_ARGS(1, 0, 0, 0, 0), args, out);
    return status == Sm8750ScmOk && (uint32_t)out->x1 ? Sm8750ScmResultError : status;
}

// Linux drivers/firmware/qcom/qcom_scm.c QCOM_SCM_MP_ASSIGN (0x0c / 0x16)
// for qcom_q6v5_pas.c sm8650_cdsp_resource region_assign_shared (global-sync).
typedef struct {
    uint64_t mem_addr;
    uint64_t mem_size;
} Sm8750ScmMemMapInfo;

typedef struct {
    uint32_t vmid;
    uint32_t perm;
    uint64_t ctx;
    uint32_t ctx_size;
    uint32_t unused;
} Sm8750ScmPermInfo;

// Single 64-byte-aligned DMA page layout for a 1-region, 1-src -> 2-dest MP_ASSIGN call.
typedef struct {
    Sm8750ScmMemMapInfo region;
    uint8_t pad0[48];
    uint32_t src_vm;
    uint8_t pad1[60];
    Sm8750ScmPermInfo dest[2];
    uint8_t pad2[16];
    uint64_t extra[4];
} Sm8750DspAssignMemBuf;

// QCOM_SCM_ARGS(7, RO, VAL, RO, VAL, RO, VAL, VAL):
//   count=7, t0=RO(1), t1=VAL(0), t2=RO(1), t3=VAL(0), t4=RO(1), t5=VAL(0), t6=VAL(0).
#define SM8750_SCM_MP_ASSIGN_ARGINFO \
    (7u | (Sm8750ScmRo << 4) | (Sm8750ScmVal << 6) | (Sm8750ScmRo << 8) | \
     (Sm8750ScmVal << 10) | (Sm8750ScmRo << 12) | (Sm8750ScmVal << 14) | (Sm8750ScmVal << 16))

static inline void sm8750_dsp_prepare_assign_shared(Sm8750DspAssignMemBuf *buf, uint64_t buf_phys,
                                                    uint64_t base, uint64_t size,
                                                    uint32_t hlos_vmid, uint32_t remote_vmid, uint32_t perm)
{
    buf->region.mem_addr = base;
    buf->region.mem_size = size;
    buf->src_vm = hlos_vmid;
    buf->dest[0] = (Sm8750ScmPermInfo){hlos_vmid, perm, 0, 0, 0};
    buf->dest[1] = (Sm8750ScmPermInfo){remote_vmid, perm, 0, 0, 0};
    buf->extra[0] = sizeof(buf->src_vm);
    buf->extra[1] = buf_phys + __builtin_offsetof(Sm8750DspAssignMemBuf, dest);
    buf->extra[2] = sizeof(buf->dest);
    buf->extra[3] = 0;
}

static inline void sm8750_dsp_prepare_assign_single(Sm8750DspAssignMemBuf *buf, uint64_t buf_phys,
                                                    uint64_t base, uint64_t size,
                                                    uint32_t src_vmid, uint32_t dst_vmid, uint32_t perm)
{
    buf->region.mem_addr = base;
    buf->region.mem_size = size;
    buf->src_vm = src_vmid;
    buf->dest[0] = (Sm8750ScmPermInfo){dst_vmid, perm, 0, 0, 0};
    buf->dest[1] = (Sm8750ScmPermInfo){0, 0, 0, 0, 0};
    buf->extra[0] = sizeof(buf->src_vm);
    buf->extra[1] = buf_phys + __builtin_offsetof(Sm8750DspAssignMemBuf, dest);
    buf->extra[2] = sizeof(Sm8750ScmPermInfo);
    buf->extra[3] = 0;
}

static inline Sm8750ScmStatus sm8750_dsp_assign_shared(Sm8750Scm *scm, uint64_t buf_phys, Sm8750SmcResult *out)
{
    const uint64_t reg_args[4] = {
        buf_phys + __builtin_offsetof(Sm8750DspAssignMemBuf, region),
        sizeof(Sm8750ScmMemMapInfo),
        buf_phys + __builtin_offsetof(Sm8750DspAssignMemBuf, src_vm),
        buf_phys + __builtin_offsetof(Sm8750DspAssignMemBuf, extra),
    };
    Sm8750ScmStatus status = Sm8750ScmCallExt(scm, SM8750_SCM_MP_ASSIGN, SM8750_SCM_MP_ASSIGN_ARGINFO, reg_args, out);
    return status == Sm8750ScmOk && (uint32_t)out->x1 ? Sm8750ScmResultError : status;
}
