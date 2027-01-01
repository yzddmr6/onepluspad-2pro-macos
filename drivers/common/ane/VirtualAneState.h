// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room Virtual ANE state machine: multi-client isolation, bounded
// request queue, model handle lifecycle, broker handoff, timeout & clientDied
// zero-leak cleanup. Pure C++17 with zero IOKit dependencies for ASan/UBSan
// host verification.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "VirtualAneAbi.h"

namespace ane {

enum class Status : int32_t {
    Ok           = 0,
    InvalidArg   = 22,  /* EINVAL */
    NoBroker     = 19,  /* ENODEV / kIOReturnNotReady */
    BrokerBusy   = 16,  /* EBUSY */
    QueueFull    = 35,  /* EAGAIN */
    NotFound     = 2,   /* ENOENT */
    AccessDenied = 13,  /* EACCES */
    TimedOut     = 60,  /* ETIMEDOUT */
    ClientDead   = 32,  /* EPIPE */
    BrokerDied   = 54,  /* ECONNRESET */
    Unsupported  = 45,  /* ENOTSUP */
};

template <uint32_t kMaxClients = 16u,
          uint32_t kMaxModels = 64u,
          uint32_t kMaxModelsPerClient = 16u,
          uint32_t kMaxJobs = 32u>
class VirtualAneState {
public:
    struct Client {
        bool     active = false;
        uint32_t id = 0;
        uint32_t modelCount = 0;
    };

    struct Model {
        bool     active = false;
        bool     loaded = false;
        uint32_t handle = 0;
        uint32_t ownerClientId = 0;
        uint32_t brokerGraphId = 0;
    };

    enum class JobState : uint8_t {
        Free = 0,
        Queued = 1,
        InFlight = 2,
        Done = 3,
    };

    struct Job {
        JobState state = JobState::Free;
        bool     fireAndForget = false; /* true for async clientDied cleanup */
        uint32_t jobId = 0;
        uint32_t op = ErhaiAneOpNone;
        uint32_t clientId = 0;
        uint32_t modelHandle = 0;
        uint32_t brokerGraphId = 0;
        int32_t  resultStatus = 0;
        union {
            ErhaiAneCompileIn      compile;
            ErhaiAneEvalIn         eval;
            ErhaiAneModelOpIn      model;
            ErhaiAneVirtValidateIn virt_validate;
            ErhaiAneVirtDictIn     virt_dict;
            ErhaiAneVirtEvalIn     virt_eval;
        } req{};
        union {
            ErhaiAneCompileOut      compile;
            ErhaiAneEvalOut         eval;
            ErhaiAneModelOpOut      model;
            ErhaiAneVirtValidateOut virt_validate;
            ErhaiAneVirtDictOut     virt_dict;
            ErhaiAneVirtEvalOut     virt_eval;
        } resp{};
    };

    static void clearJob(Job &j) {
        j.state = JobState::Free;
        j.fireAndForget = false;
        j.jobId = 0;
        j.op = ErhaiAneOpNone;
        j.clientId = 0;
        j.modelHandle = 0;
        j.brokerGraphId = 0;
        j.resultStatus = 0;
        memset(&j.req, 0, sizeof(j.req));
        memset(&j.resp, 0, sizeof(j.resp));
    }

    void reset() {
        for (uint32_t i = 0; i < kMaxClients; ++i) clients_[i] = Client{};
        for (uint32_t i = 0; i < kMaxModels; ++i) models_[i] = Model{};
        for (uint32_t i = 0; i < kMaxJobs; ++i) clearJob(jobs_[i]);
        brokerActive_ = false;
        brokerId_ = 0;
        nextClientId_ = 1u;
        nextModelHandle_ = 1u;
        nextJobId_ = 1u;
        completedJobs_ = 0;
        failedJobs_ = 0;
        unsupportedCalls_ = 0;
    }

    static bool validateCompileIn(const ErhaiAneCompileIn &in) {
        if (in.ir_len == 0u || in.ir_len > ERHAI_ANE_MAX_IR_BYTES) return false;
        if (in.ir_surface_id == 0u && in.ir_len > ERHAI_ANE_MAX_INLINE_IR) return false;
        if (in.weights_len > ERHAI_ANE_MAX_WEIGHTS_BYTES) return false;
        if (in.weights_len > 0u && in.weights_surface_id == 0u) return false;
        if (in.timeout_ms > ERHAI_ANE_MAX_TIMEOUT_MS) return false;
        if (in.ir_format > 3u) return false;
        return true;
    }

    static bool validateEvalIn(const ErhaiAneEvalIn &in) {
        if (in.model_handle == 0u) return false;
        if (in.num_inputs == 0u || in.num_inputs > ERHAI_ANE_MAX_IO) return false;
        if (in.num_outputs == 0u || in.num_outputs > ERHAI_ANE_MAX_IO) return false;
        if (in.timeout_ms > ERHAI_ANE_MAX_TIMEOUT_MS) return false;
        for (uint32_t i = 0; i < in.num_inputs; ++i) {
            if (in.in_surface_ids[i] == 0u || in.in_lens[i] == 0u) return false;
        }
        for (uint32_t i = 0; i < in.num_outputs; ++i) {
            if (in.out_surface_ids[i] == 0u || in.out_lens[i] == 0u) return false;
        }
        return true;
    }

    Status registerBroker(uint32_t *outBrokerId) {
        if (!outBrokerId) return Status::InvalidArg;
        if (brokerActive_) return Status::BrokerBusy;
        brokerActive_ = true;
        brokerId_ = nextClientId_++;
        if (brokerId_ == 0u) brokerId_ = nextClientId_++;
        *outBrokerId = brokerId_;
        return Status::Ok;
    }

    /* Fails all queued/inflight app jobs so no caller hangs when broker dies. */
    uint32_t unregisterBroker(uint32_t brokerId) {
        if (!brokerActive_ || brokerId != brokerId_) return 0u;
        brokerActive_ = false;
        brokerId_ = 0u;
        uint32_t aborted = 0u;
        for (uint32_t i = 0; i < kMaxJobs; ++i) {
            Job &j = jobs_[i];
            if (j.state == JobState::Queued || j.state == JobState::InFlight) {
                if (j.fireAndForget) {
                    clearJob(j);
                } else {
                    j.state = JobState::Done;
                    j.resultStatus = static_cast<int32_t>(Status::BrokerDied);
                    failedJobs_++;
                    aborted++;
                }
            }
        }
        return aborted;
    }

    bool brokerOnline() const { return brokerActive_; }

    Status openClient(uint32_t *outClientId) {
        if (!outClientId) return Status::InvalidArg;
        for (uint32_t i = 0; i < kMaxClients; ++i) {
            if (!clients_[i].active) {
                clients_[i].active = true;
                clients_[i].id = nextClientId_++;
                if (clients_[i].id == 0u) clients_[i].id = nextClientId_++;
                clients_[i].modelCount = 0u;
                *outClientId = clients_[i].id;
                return Status::Ok;
            }
        }
        return Status::QueueFull;
    }

    /*
     * Called on clientDied() or clientClose():
     * 1. Cancels any pending/inflight jobs owned by clientId.
     * 2. Removes all models owned by clientId and enqueues fire-and-forget
     *    UNLOAD cleanup jobs for the broker (if online) so CDSP DMA is freed.
     */
    uint32_t closeClient(uint32_t clientId) {
        Client *c = findClient(clientId);
        if (!c) return 0u;

        /* Cancel active jobs belonging to this client. */
        for (uint32_t i = 0; i < kMaxJobs; ++i) {
            Job &j = jobs_[i];
            if (j.state != JobState::Free && !j.fireAndForget && j.clientId == clientId) {
                if (j.state == JobState::Queued) {
                    clearJob(j);
                } else if (j.state == JobState::InFlight) {
                    /* Broker is working on it; convert to fire-and-forget so
                       completion will discard it (and unload if compile). */
                    j.fireAndForget = true;
                } else if (j.state == JobState::Done) {
                    clearJob(j);
                }
            }
        }

        /* Reclaim all owned models. */
        uint32_t reclaimed = 0u;
        for (uint32_t i = 0; i < kMaxModels; ++i) {
            if (models_[i].active && models_[i].ownerClientId == clientId) {
                uint32_t gid = models_[i].brokerGraphId;
                uint32_t mh = models_[i].handle;
                models_[i] = Model{};
                reclaimed++;
                if (brokerActive_ && gid != 0u) {
                    enqueueCleanupUnload(clientId, mh, gid);
                }
            }
        }

        *c = Client{};
        return reclaimed;
    }

    Status submitCompile(uint32_t clientId, const ErhaiAneCompileIn &in, uint32_t *outJobId) {
        if (!outJobId) return Status::InvalidArg;
        if (!validateCompileIn(in)) return Status::InvalidArg;
        Client *c = findClient(clientId);
        if (!c) return Status::ClientDead;
        if (!brokerActive_) return Status::NoBroker;
        if (c->modelCount >= kMaxModelsPerClient || activeModelCount() >= kMaxModels) {
            return Status::QueueFull;
        }
        Job *j = allocJob();
        if (!j) return Status::QueueFull;

        j->state = JobState::Queued;
        j->fireAndForget = false;
        j->jobId = nextJobId_++;
        if (j->jobId == 0u) j->jobId = nextJobId_++;
        j->op = ErhaiAneOpCompile;
        j->clientId = clientId;
        j->modelHandle = 0u;
        j->brokerGraphId = 0u;
        j->req.compile = in;
        *outJobId = j->jobId;
        return Status::Ok;
    }

    Status loadModel(uint32_t clientId, uint32_t modelHandle, ErhaiAneModelOpOut *out) {
        if (!out || modelHandle == 0u) return Status::InvalidArg;
        Client *c = findClient(clientId);
        if (!c) return Status::ClientDead;
        Model *m = findModel(modelHandle);
        if (!m) return Status::NotFound;
        if (m->ownerClientId != clientId) return Status::AccessDenied;
        m->loaded = true;
        out->status = 0;
        out->model_handle = m->handle;
        out->loaded = 1u;
        out->reserved = 0u;
        return Status::Ok;
    }

    Status submitEval(uint32_t clientId, const ErhaiAneEvalIn &in, uint32_t *outJobId) {
        if (!outJobId) return Status::InvalidArg;
        if (!validateEvalIn(in)) return Status::InvalidArg;
        Client *c = findClient(clientId);
        if (!c) return Status::ClientDead;
        if (!brokerActive_) return Status::NoBroker;
        Model *m = findModel(in.model_handle);
        if (!m) return Status::NotFound;
        if (m->ownerClientId != clientId) return Status::AccessDenied;
        Job *j = allocJob();
        if (!j) return Status::QueueFull;

        j->state = JobState::Queued;
        j->fireAndForget = false;
        j->jobId = nextJobId_++;
        if (j->jobId == 0u) j->jobId = nextJobId_++;
        j->op = ErhaiAneOpEvaluate;
        j->clientId = clientId;
        j->modelHandle = m->handle;
        j->brokerGraphId = m->brokerGraphId;
        j->req.eval = in;
        *outJobId = j->jobId;
        return Status::Ok;
    }

    /*
     * Unloads model owned by clientId. Always frees kernel model slot immediately;
     * if broker is online, enqueues an unload job so erhai-npud frees CDSP graph.
     */
    Status submitUnload(uint32_t clientId, uint32_t modelHandle, uint32_t *outJobId) {
        if (!outJobId || modelHandle == 0u) return Status::InvalidArg;
        Client *c = findClient(clientId);
        if (!c) return Status::ClientDead;
        Model *m = findModel(modelHandle);
        if (!m) return Status::NotFound;
        if (m->ownerClientId != clientId) return Status::AccessDenied;

        uint32_t gid = m->brokerGraphId;
        *m = Model{};
        if (c->modelCount > 0u) c->modelCount--;

        if (!brokerActive_ || gid == 0u) {
            *outJobId = 0u;
            return Status::Ok;
        }
        Job *j = allocJob();
        if (!j) {
            /* Model already detached locally; best-effort unload skipped if queue full. */
            *outJobId = 0u;
            return Status::Ok;
        }
        j->state = JobState::Queued;
        j->fireAndForget = false;
        j->jobId = nextJobId_++;
        if (j->jobId == 0u) j->jobId = nextJobId_++;
        j->op = ErhaiAneOpUnload;
        j->clientId = clientId;
        j->modelHandle = modelHandle;
        j->brokerGraphId = gid;
        j->req.model.model_handle = modelHandle;
        j->req.model.flags = 0u;
        *outJobId = j->jobId;
        return Status::Ok;
    }

    Status submitVirtValidate(uint32_t clientId, const ErhaiAneVirtValidateIn &in, uint32_t *outJobId) {
        if (!outJobId || in.data_len == 0u || in.data_len > ERHAI_ANE_VIRT_VALIDATE_LEN) {
            return Status::InvalidArg;
        }
        if (in.timeout_ms > ERHAI_ANE_MAX_TIMEOUT_MS) return Status::InvalidArg;
        if (!findClient(clientId)) return Status::ClientDead;
        if (!brokerActive_) return Status::NoBroker;
        Job *j = allocJob();
        if (!j) return Status::QueueFull;

        j->state = JobState::Queued;
        j->fireAndForget = false;
        j->jobId = nextJobId_++;
        if (j->jobId == 0u) j->jobId = nextJobId_++;
        j->op = ErhaiAneOpVirtValidate;
        j->clientId = clientId;
        j->modelHandle = 0u;
        j->brokerGraphId = 0u;
        j->req.virt_validate = in;
        *outJobId = j->jobId;
        return Status::Ok;
    }

    Status submitVirtModelCmd(uint32_t clientId, const ErhaiAneVirtDictIn &in, uint32_t *outJobId) {
        if (!outJobId || in.data_len == 0u || in.data_len > ERHAI_ANE_MAX_VIRT_DICT) {
            return Status::InvalidArg;
        }
        if (in.timeout_ms > ERHAI_ANE_MAX_TIMEOUT_MS) return Status::InvalidArg;
        if (!findClient(clientId)) return Status::ClientDead;
        if (!brokerActive_) return Status::NoBroker;
        Job *j = allocJob();
        if (!j) return Status::QueueFull;

        j->state = JobState::Queued;
        j->fireAndForget = false;
        j->jobId = nextJobId_++;
        if (j->jobId == 0u) j->jobId = nextJobId_++;
        j->op = ErhaiAneOpVirtModelCmd;
        j->clientId = clientId;
        j->modelHandle = 0u;
        j->brokerGraphId = 0u;
        j->req.virt_dict = in;
        *outJobId = j->jobId;
        return Status::Ok;
    }

    Status submitVirtEval(uint32_t clientId, const ErhaiAneVirtEvalIn &in, uint32_t *outJobId) {
        if (!outJobId || in.program_handle == 0u || in.in_surface_id == 0u || in.out_surface_id == 0u) {
            return Status::InvalidArg;
        }
        if (in.timeout_ms > ERHAI_ANE_MAX_TIMEOUT_MS) return Status::InvalidArg;
        if (!findClient(clientId)) return Status::ClientDead;
        if (!brokerActive_) return Status::NoBroker;
        Job *j = allocJob();
        if (!j) return Status::QueueFull;

        j->state = JobState::Queued;
        j->fireAndForget = false;
        j->jobId = nextJobId_++;
        if (j->jobId == 0u) j->jobId = nextJobId_++;
        j->op = ErhaiAneOpVirtEval;
        j->clientId = clientId;
        j->modelHandle = 0u;
        j->brokerGraphId = 0u;
        j->req.virt_eval = in;
        *outJobId = j->jobId;
        return Status::Ok;
    }

    /* Broker claims the oldest Queued job (FIFO by jobId). */
    bool dequeueForBroker(uint32_t brokerId, ErhaiAneBrokerJobOut *outJob) {
        if (!brokerActive_ || brokerId != brokerId_ || !outJob) return false;
        Job *best = nullptr;
        for (uint32_t i = 0; i < kMaxJobs; ++i) {
            if (jobs_[i].state == JobState::Queued) {
                if (!best || jobs_[i].jobId < best->jobId) {
                    best = &jobs_[i];
                }
            }
        }
        if (!best) return false;
        best->state = JobState::InFlight;
        memset(outJob, 0, sizeof(*outJob));
        outJob->job_id = best->jobId;
        outJob->op = best->op;
        outJob->client_id = best->clientId;
        outJob->model_handle = best->modelHandle;
        outJob->broker_graph_id = best->brokerGraphId;
        if (best->op == ErhaiAneOpCompile) {
            outJob->payload.compile = best->req.compile;
        } else if (best->op == ErhaiAneOpEvaluate) {
            outJob->payload.eval = best->req.eval;
        } else if (best->op == ErhaiAneOpUnload) {
            outJob->payload.model = best->req.model;
        } else if (best->op == ErhaiAneOpVirtValidate) {
            outJob->payload.virt_validate = best->req.virt_validate;
        } else if (best->op == ErhaiAneOpVirtModelCmd) {
            outJob->payload.virt_dict = best->req.virt_dict;
        } else if (best->op == ErhaiAneOpVirtEval) {
            outJob->payload.virt_eval = best->req.virt_eval;
        }
        return true;
    }

    /* Broker completes an InFlight job. Returns true if a waiting client should be woken. */
    Status completeFromBroker(uint32_t brokerId, const ErhaiAneBrokerCompleteIn &in,
                              bool *outWakeClient) {
        if (outWakeClient) *outWakeClient = false;
        if (!brokerActive_ || brokerId != brokerId_) return Status::AccessDenied;
        Job *j = findJob(in.job_id);
        if (!j || j->state != JobState::InFlight) return Status::NotFound;

        if (j->fireAndForget) {
            /* Original client died while job was in flight. If it was a compile
               that succeeded, enqueue an unload so broker frees the orphan graph! */
            uint32_t cid = j->clientId;
            bool wasCompileOk = (j->op == ErhaiAneOpCompile && in.status == 0 && in.broker_graph_id != 0u);
            clearJob(*j);
            if (wasCompileOk) {
                enqueueCleanupUnload(cid, 0u, in.broker_graph_id);
            }
            return Status::Ok;
        }

        j->resultStatus = in.status;
        if (j->op == ErhaiAneOpCompile) {
            j->resp.compile = in.result.compile;
            if (in.status == 0 && in.broker_graph_id != 0u) {
                Client *c = findClient(j->clientId);
                Model *m = c ? allocModel() : nullptr;
                if (c && m) {
                    m->active = true;
                    m->loaded = true;
                    m->handle = nextModelHandle_++;
                    if (m->handle == 0u) m->handle = nextModelHandle_++;
                    m->ownerClientId = j->clientId;
                    m->brokerGraphId = in.broker_graph_id;
                    c->modelCount++;
                    j->modelHandle = m->handle;
                    j->resp.compile.model_handle = m->handle;
                    j->resp.compile.status = 0;
                    completedJobs_++;
                } else {
                    j->resultStatus = static_cast<int32_t>(Status::QueueFull);
                    j->resp.compile.status = j->resultStatus;
                    failedJobs_++;
                    enqueueCleanupUnload(j->clientId, 0u, in.broker_graph_id);
                }
            } else {
                j->resp.compile.status = (in.status != 0) ? in.status : static_cast<int32_t>(Status::InvalidArg);
                failedJobs_++;
            }
        } else if (j->op == ErhaiAneOpEvaluate) {
            j->resp.eval = in.result.eval;
            j->resp.eval.status = in.status;
            if (in.status == 0) completedJobs_++;
            else failedJobs_++;
        } else if (j->op == ErhaiAneOpUnload) {
            j->resp.model = in.result.model;
            j->resp.model.status = in.status;
            if (in.status == 0) completedJobs_++;
            else failedJobs_++;
        } else if (j->op == ErhaiAneOpVirtValidate) {
            j->resp.virt_validate = in.result.virt_validate;
            j->resp.virt_validate.status = in.status;
            if (in.status == 0) completedJobs_++;
            else failedJobs_++;
        } else if (j->op == ErhaiAneOpVirtModelCmd) {
            j->resp.virt_dict = in.result.virt_dict;
            j->resp.virt_dict.status = in.status;
            if (in.status == 0) completedJobs_++;
            else failedJobs_++;
        } else if (j->op == ErhaiAneOpVirtEval) {
            j->resp.virt_eval = in.result.virt_eval;
            j->resp.virt_eval.status = in.status;
            if (in.status == 0) completedJobs_++;
            else failedJobs_++;
        }

        j->state = JobState::Done;
        if (outWakeClient) *outWakeClient = true;
        return Status::Ok;
    }

    bool isJobDone(uint32_t jobId) const {
        const Job *j = findJobConst(jobId);
        return (!j || j->state == JobState::Done);
    }

    /* Collects a Done job's result and releases the job slot. */
    Status collectJob(uint32_t jobId, ErhaiAneCompileOut *compileOut,
                      ErhaiAneEvalOut *evalOut, ErhaiAneModelOpOut *modelOut,
                      ErhaiAneVirtValidateOut *virtValOut = nullptr,
                      ErhaiAneVirtDictOut *virtDictOut = nullptr,
                      ErhaiAneVirtEvalOut *virtEvalOut = nullptr) {
        Job *j = findJob(jobId);
        if (!j) return Status::NotFound;
        if (j->state != JobState::Done) return Status::TimedOut;
        int32_t st = j->resultStatus;
        if (compileOut && j->op == ErhaiAneOpCompile) *compileOut = j->resp.compile;
        if (evalOut && j->op == ErhaiAneOpEvaluate) *evalOut = j->resp.eval;
        if (modelOut && j->op == ErhaiAneOpUnload) *modelOut = j->resp.model;
        if (virtValOut && j->op == ErhaiAneOpVirtValidate) *virtValOut = j->resp.virt_validate;
        if (virtDictOut && j->op == ErhaiAneOpVirtModelCmd) *virtDictOut = j->resp.virt_dict;
        if (virtEvalOut && j->op == ErhaiAneOpVirtEval) *virtEvalOut = j->resp.virt_eval;
        clearJob(*j);
        return static_cast<Status>(st);
    }

    /* Aborts a timed-out job from the waiting app client side. */
    void abortTimedOutJob(uint32_t jobId) {
        Job *j = findJob(jobId);
        if (!j) return;
        failedJobs_++;
        if (j->state == JobState::Queued || j->state == JobState::Done) {
            clearJob(*j);
        } else if (j->state == JobState::InFlight) {
            j->fireAndForget = true;
        }
    }

    void recordUnsupportedCall() { unsupportedCalls_++; }

    void fillInfo(ErhaiAneDeviceInfoOut *out, uint32_t cdspOnline, uint64_t cdspGen) const {
        if (!out) return;
        memset(out, 0, sizeof(*out));
        out->abi_version = ERHAI_ANE_ABI_VERSION;
        out->num_anes = 1u;
        out->num_cores = 16u;
        out->ane_board_type = 0xd0u;
        out->ane_subtype = 0xd0u;
        out->broker_online = brokerActive_ ? 1u : 0u;
        out->active_clients = activeClientCount();
        out->active_models = activeModelCount();
        out->queued_jobs = countJobsInState(JobState::Queued);
        out->inflight_jobs = countJobsInState(JobState::InFlight);
        out->cdsp_online = cdspOnline;
        out->cdsp_generation = cdspGen;
        out->completed_jobs = completedJobs_;
        out->failed_jobs = failedJobs_;
        out->unsupported_calls = unsupportedCalls_;
        memcpy(out->ane_arch, "h16", 4);
        memcpy(out->backend_name, "SM8750-Hexagon-v79-CDSP", 24);
    }

    uint32_t activeClientCount() const {
        uint32_t n = 0;
        for (uint32_t i = 0; i < kMaxClients; ++i) if (clients_[i].active) n++;
        return n;
    }

    uint32_t activeModelCount() const {
        uint32_t n = 0;
        for (uint32_t i = 0; i < kMaxModels; ++i) if (models_[i].active) n++;
        return n;
    }

    uint32_t activeJobCount() const {
        uint32_t n = 0;
        for (uint32_t i = 0; i < kMaxJobs; ++i) if (jobs_[i].state != JobState::Free) n++;
        return n;
    }

private:
    Client *findClient(uint32_t clientId) {
        if (clientId == 0u) return nullptr;
        for (uint32_t i = 0; i < kMaxClients; ++i) {
            if (clients_[i].active && clients_[i].id == clientId) return &clients_[i];
        }
        return nullptr;
    }

    Model *findModel(uint32_t handle) {
        if (handle == 0u) return nullptr;
        for (uint32_t i = 0; i < kMaxModels; ++i) {
            if (models_[i].active && models_[i].handle == handle) return &models_[i];
        }
        return nullptr;
    }

    Model *allocModel() {
        for (uint32_t i = 0; i < kMaxModels; ++i) {
            if (!models_[i].active) return &models_[i];
        }
        return nullptr;
    }

    Job *findJob(uint32_t jobId) {
        if (jobId == 0u) return nullptr;
        for (uint32_t i = 0; i < kMaxJobs; ++i) {
            if (jobs_[i].state != JobState::Free && jobs_[i].jobId == jobId) return &jobs_[i];
        }
        return nullptr;
    }

    const Job *findJobConst(uint32_t jobId) const {
        if (jobId == 0u) return nullptr;
        for (uint32_t i = 0; i < kMaxJobs; ++i) {
            if (jobs_[i].state != JobState::Free && jobs_[i].jobId == jobId) return &jobs_[i];
        }
        return nullptr;
    }

    Job *allocJob() {
        for (uint32_t i = 0; i < kMaxJobs; ++i) {
            if (jobs_[i].state == JobState::Free) return &jobs_[i];
        }
        return nullptr;
    }

    void enqueueCleanupUnload(uint32_t clientId, uint32_t modelHandle, uint32_t brokerGraphId) {
        Job *j = allocJob();
        if (!j) return;
        j->state = JobState::Queued;
        j->fireAndForget = true;
        j->jobId = nextJobId_++;
        if (j->jobId == 0u) j->jobId = nextJobId_++;
        j->op = ErhaiAneOpUnload;
        j->clientId = clientId;
        j->modelHandle = modelHandle;
        j->brokerGraphId = brokerGraphId;
        j->req.model.model_handle = modelHandle;
        j->req.model.flags = 1u; /* cleanup flag */
    }

    uint32_t countJobsInState(JobState s) const {
        uint32_t n = 0;
        for (uint32_t i = 0; i < kMaxJobs; ++i) if (jobs_[i].state == s) n++;
        return n;
    }

    Client   clients_[kMaxClients]{};
    Model    models_[kMaxModels]{};
    Job      jobs_[kMaxJobs]{};
    bool     brokerActive_ = false;
    uint32_t brokerId_ = 0u;
    uint32_t nextClientId_ = 1u;
    uint32_t nextModelHandle_ = 1u;
    uint32_t nextJobId_ = 1u;
    uint64_t completedJobs_ = 0u;
    uint64_t failedJobs_ = 0u;
    uint64_t unsupportedCalls_ = 0u;
};

} // namespace ane
