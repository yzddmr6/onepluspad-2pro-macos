/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

#define SM8750_FASTRPC_SERVICE_NAME "Sm8750FastRpc"
#define SM8750_FASTRPC_ABI_VERSION  1u
#define SM8750_FASTRPC_MAX_ARGS     16u
#define SM8750_FASTRPC_DSP_ARCH_V79 79u

enum {
    Sm8750FastRpcMethodGetDspInfo         = 0u,
    Sm8750FastRpcMethodInitAttach         = 1u,
    Sm8750FastRpcMethodInitCreateUnsigned = 2u,
    Sm8750FastRpcMethodMemMap             = 3u,
    Sm8750FastRpcMethodMemUnmap           = 4u,
    Sm8750FastRpcMethodInvoke             = 5u,
    Sm8750FastRpcMethodAsyncSubmit        = 6u,
    Sm8750FastRpcMethodAsyncPoll          = 7u,
    Sm8750FastRpcMethodAsyncCancel        = 8u,
    /* Linux drivers/misc/fastrpc.c FASTRPC_IOCTL_CONTROL */ 
    Sm8750FastRpcMethodControl            = 9u,
    Sm8750FastRpcMethodCount              = 10u,
};

enum {
    Sm8750FastRpcDomainCompute = 3u,
};

#define SM8750_FASTRPC_ATTR_UNSIGNED_MODULE (1u << 3)
#define SM8750_FASTRPC_ASYNC_MAX_BATCH      16u

enum Sm8750FastRpcAsyncStatus {
    Sm8750FastRpcAsyncOk           = 0u,
    Sm8750FastRpcAsyncTimeout      = 1u,
    Sm8750FastRpcAsyncDisconnected = 2u,
    Sm8750FastRpcAsyncCancelled    = 3u,
    Sm8750FastRpcAsyncSsrAborted   = 4u,
};

#define SM8750_FASTRPC_MAP_READ       (1u << 0)
#define SM8750_FASTRPC_MAP_WRITE      (1u << 1)
#define SM8750_FASTRPC_MAP_EXEC_SHELL (1u << 2)
#define SM8750_FASTRPC_MAP_VALID_MASK \
    (SM8750_FASTRPC_MAP_READ | SM8750_FASTRPC_MAP_WRITE | SM8750_FASTRPC_MAP_EXEC_SHELL)

struct Sm8750FastRpcDspInfo {
    uint32_t abiVersion;
    uint32_t cdspOnline;
    uint32_t computeCb;
    uint32_t dspArch;
    uint32_t hvxUnits;
    uint32_t hmxAvailable;
    uint32_t vtcmBytes;
    uint32_t maxMappings;
    uint32_t maxPending;
    uint32_t activeMappings;
    uint32_t activeInvokes;
    uint32_t quarantined;
    uint64_t mappedBytes;
};

struct Sm8750FastRpcInitAttachIn {
    uint32_t domain;
    uint32_t computeCb;
    uint32_t flags;
    uint32_t reserved;
};

struct Sm8750FastRpcInitAttachOut {
    uint32_t clientId;
    uint32_t computeCb;
    int32_t  dspRet;
    uint32_t reserved;
};

struct Sm8750FastRpcInitCreateUnsignedIn {
    uint32_t domain;
    uint32_t computeCb;
    uint32_t shellMapId;
    uint32_t shellBytes;
    uint32_t initMemBytes;
    uint32_t attrs;
};

struct Sm8750FastRpcInitCreateUnsignedOut {
    uint32_t clientId;
    uint32_t computeCb;
    int32_t  dspRet;
    uint32_t reserved;
};

struct Sm8750FastRpcMemMapIn {
    uint64_t userVa;
    uint64_t length;
    uint32_t flags;
    uint32_t reserved;
};

struct Sm8750FastRpcMemMapOut {
    uint32_t mapId;
    uint32_t iova32;
    uint64_t dspAddr64;
    uint64_t alignedBytes;
};

struct Sm8750FastRpcMemUnmapIn {
    uint32_t mapId;
    uint32_t reserved;
};

struct Sm8750FastRpcInvokeArg {
    uint32_t mapId;
    uint32_t offset;
    uint32_t length;
    uint32_t flags;
};

struct Sm8750FastRpcInvokeIn {
    uint32_t handle;
    uint32_t sc;
    uint32_t argCount;
    uint32_t timeoutMs;
    uint32_t ctrlMapId;
    uint32_t flags;
    struct Sm8750FastRpcInvokeArg args[SM8750_FASTRPC_MAX_ARGS];
};

struct Sm8750FastRpcInvokeOut {
    int32_t  dspRet;
    uint32_t reserved;
};

struct Sm8750FastRpcAsyncSubmitIn {
    uint64_t jobId;
    struct Sm8750FastRpcInvokeIn invoke;
};

struct Sm8750FastRpcAsyncSubmitOut {
    uint64_t ticket;
    uint32_t queuedDepth;
    uint32_t reserved;
};

struct Sm8750FastRpcAsyncEvent {
    uint64_t jobId;
    uint64_t ticket;
    int32_t  dspRet;
    uint32_t status;
    uint64_t latencyUs;
};

struct Sm8750FastRpcAsyncPollIn {
    uint32_t maxEvents;
    uint32_t timeoutMs;
};

struct Sm8750FastRpcAsyncPollOut {
    uint32_t count;
    uint32_t pendingRemaining;
    struct Sm8750FastRpcAsyncEvent events[SM8750_FASTRPC_ASYNC_MAX_BATCH];
};

struct Sm8750FastRpcAsyncCancelIn {
    uint64_t ticket;
    uint64_t jobId;
};

struct Sm8750FastRpcAsyncCancelOut {
    uint32_t cancelled;
    uint32_t reserved;
};

/* Linux drivers/misc/fastrpc.c FASTRPC_CONTROL_LATENCY / perf vote levels */
enum Sm8750FastRpcPerfLevel {
    Sm8750FastRpcPerfIdle    = 0u,
    Sm8750FastRpcPerfLow     = 1u,
    Sm8750FastRpcPerfNominal = 2u,
    Sm8750FastRpcPerfTurbo   = 3u,
};

enum Sm8750FastRpcControlReq {
    Sm8750FastRpcControlSetPerf       = 1u,
    Sm8750FastRpcControlQueryPerf     = 2u,
    Sm8750FastRpcControlReserveVtcm   = 3u,
    Sm8750FastRpcControlReleaseVtcm   = 4u,
    Sm8750FastRpcControlQueryVtcm     = 5u,
    Sm8750FastRpcControlPowerSelfTest = 6u,
    Sm8750FastRpcControlTriggerSsr    = 7u,
};

struct Sm8750FastRpcControlIn {
    uint32_t request;
    uint32_t perfLevel;
    uint32_t latencyUs;
    uint32_t reserved;
};

struct Sm8750FastRpcControlOut {
    uint32_t activePerfLevel;
    uint32_t dvfsVoteCount;
    uint32_t idleSuspended;
    uint32_t reserved;
};

#if defined(__cplusplus)
static_assert(sizeof(struct Sm8750FastRpcDspInfo) <= 4096u, "DspInfo exceeds inline IOKit limit");
static_assert(sizeof(struct Sm8750FastRpcInvokeIn) <= 4096u, "InvokeIn exceeds inline IOKit limit");
static_assert(sizeof(struct Sm8750FastRpcAsyncSubmitIn) <= 4096u, "AsyncSubmitIn exceeds inline IOKit limit");
static_assert(sizeof(struct Sm8750FastRpcAsyncPollOut) <= 4096u, "AsyncPollOut exceeds inline IOKit limit");
static_assert(sizeof(struct Sm8750FastRpcControlIn) <= 4096u, "ControlIn exceeds inline IOKit limit");
#else
_Static_assert(sizeof(struct Sm8750FastRpcDspInfo) <= 4096u, "DspInfo exceeds inline IOKit limit");
_Static_assert(sizeof(struct Sm8750FastRpcInvokeIn) <= 4096u, "InvokeIn exceeds inline IOKit limit");
_Static_assert(sizeof(struct Sm8750FastRpcAsyncSubmitIn) <= 4096u, "AsyncSubmitIn exceeds inline IOKit limit");
_Static_assert(sizeof(struct Sm8750FastRpcAsyncPollOut) <= 4096u, "AsyncPollOut exceeds inline IOKit limit");
_Static_assert(sizeof(struct Sm8750FastRpcControlIn) <= 4096u, "ControlIn exceeds inline IOKit limit");
#endif
