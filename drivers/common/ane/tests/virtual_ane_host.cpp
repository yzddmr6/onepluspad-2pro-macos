// SPDX-License-Identifier: BSD-2-Clause-Patent
// ASan/UBSan host unit tests for clean-room VirtualAneState.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "VirtualAneState.h"

using ane::Status;
using State = ane::VirtualAneState<>;

static ErhaiAneCompileIn makeValidCompile(uint32_t irSurfId = 100u) {
    ErhaiAneCompileIn in{};
    in.ir_format = 1u;
    in.ir_surface_id = irSurfId;
    in.ir_len = 256u;
    in.weights_surface_id = 101u;
    in.weights_len = 4096u;
    in.enable_gate = 1u;
    in.verify_first_run = 1u;
    in.min_cosine_x1e6 = 999000u;
    in.max_abs_err_x1e6 = 10000u;
    in.timeout_ms = 5000u;
    return in;
}

static ErhaiAneEvalIn makeValidEval(uint32_t modelHandle) {
    ErhaiAneEvalIn in{};
    in.model_handle = modelHandle;
    in.num_inputs = 1u;
    in.num_outputs = 1u;
    in.in_surface_ids[0] = 200u;
    in.out_surface_ids[0] = 201u;
    in.in_lens[0] = 1024u;
    in.out_lens[0] = 1024u;
    in.timeout_ms = 5000u;
    return in;
}

static void testNoBrokerFailClosed() {
    State st;
    st.reset();

    uint32_t c1 = 0;
    assert(st.openClient(&c1) == Status::Ok);
    assert(c1 != 0u);

    uint32_t jobId = 0;
    ErhaiAneCompileIn cin = makeValidCompile();
    assert(st.submitCompile(c1, cin, &jobId) == Status::NoBroker);
    assert(st.activeJobCount() == 0u);

    ErhaiAneDeviceInfoOut info{};
    st.fillInfo(&info, 1u, 1u);
    assert(info.abi_version == ERHAI_ANE_ABI_VERSION);
    assert(info.num_anes == 1u);
    assert(info.num_cores == 16u);
    assert(info.broker_online == 0u);
    assert(info.active_clients == 1u);
    assert(info.active_models == 0u);

    st.closeClient(c1);
    assert(st.activeClientCount() == 0u);
}

static void testFullLifecycleAndMultiClientIsolation() {
    State st;
    st.reset();

    uint32_t broker = 0;
    assert(st.registerBroker(&broker) == Status::Ok);
    /* Second broker must be rejected */
    uint32_t broker2 = 0;
    assert(st.registerBroker(&broker2) == Status::BrokerBusy);

    uint32_t c1 = 0, c2 = 0;
    assert(st.openClient(&c1) == Status::Ok);
    assert(st.openClient(&c2) == Status::Ok);

    /* Client 1 compiles a model */
    uint32_t jCompile = 0;
    assert(st.submitCompile(c1, makeValidCompile(), &jCompile) == Status::Ok);

    ErhaiAneBrokerJobOut bjob{};
    assert(st.dequeueForBroker(broker, &bjob));
    assert(bjob.job_id == jCompile);
    assert(bjob.op == ErhaiAneOpCompile);
    assert(bjob.client_id == c1);

    /* Complete compile */
    ErhaiAneBrokerCompleteIn comp{};
    comp.job_id = jCompile;
    comp.status = 0;
    comp.broker_graph_id = 42u;
    comp.result.compile.num_tensors = 4u;
    comp.result.compile.num_nodes = 2u;
    comp.result.compile.cdsp_ml_nodes = 2u;
    comp.result.compile.num_inputs = 1u;
    comp.result.compile.num_outputs = 1u;
    bool wake = false;
    assert(st.completeFromBroker(broker, comp, &wake) == Status::Ok);
    assert(wake);
    assert(st.isJobDone(jCompile));

    ErhaiAneCompileOut cout{};
    assert(st.collectJob(jCompile, &cout, nullptr, nullptr) == Status::Ok);
    assert(cout.model_handle != 0u);
    assert(cout.cdsp_ml_nodes == 2u);
    assert(st.activeModelCount() == 1u);

    /* Client 2 MUST NOT be able to load, evaluate, or unload Client 1's model */
    ErhaiAneModelOpOut loadOut{};
    assert(st.loadModel(c2, cout.model_handle, &loadOut) == Status::AccessDenied);
    uint32_t jBadEval = 0;
    assert(st.submitEval(c2, makeValidEval(cout.model_handle), &jBadEval) == Status::AccessDenied);
    uint32_t jBadUnload = 0;
    assert(st.submitUnload(c2, cout.model_handle, &jBadUnload) == Status::AccessDenied);

    /* Client 1 loads and evaluates */
    assert(st.loadModel(c1, cout.model_handle, &loadOut) == Status::Ok);
    assert(loadOut.loaded == 1u);

    uint32_t jEval = 0;
    assert(st.submitEval(c1, makeValidEval(cout.model_handle), &jEval) == Status::Ok);
    assert(st.dequeueForBroker(broker, &bjob));
    assert(bjob.job_id == jEval);
    assert(bjob.op == ErhaiAneOpEvaluate);
    assert(bjob.broker_graph_id == 42u);

    ErhaiAneBrokerCompleteIn evalComp{};
    evalComp.job_id = jEval;
    evalComp.status = 0;
    evalComp.result.eval.cdsp_nodes_run = 2u;
    evalComp.result.eval.zero_copy_surfaces = 2u;
    evalComp.result.eval.worst_cos_x1e6 = 1000000u;
    assert(st.completeFromBroker(broker, evalComp, &wake) == Status::Ok);
    assert(wake);

    ErhaiAneEvalOut eout{};
    assert(st.collectJob(jEval, nullptr, &eout, nullptr) == Status::Ok);
    assert(eout.cdsp_nodes_run == 2u);
    assert(eout.worst_cos_x1e6 == 1000000u);

    /* Unload */
    uint32_t jUnload = 0;
    assert(st.submitUnload(c1, cout.model_handle, &jUnload) == Status::Ok);
    assert(st.activeModelCount() == 0u);
    assert(st.dequeueForBroker(broker, &bjob));
    assert(bjob.op == ErhaiAneOpUnload);
    assert(bjob.broker_graph_id == 42u);

    ErhaiAneBrokerCompleteIn unlComp{};
    unlComp.job_id = jUnload;
    unlComp.status = 0;
    assert(st.completeFromBroker(broker, unlComp, &wake) == Status::Ok);
    ErhaiAneModelOpOut uout{};
    assert(st.collectJob(jUnload, nullptr, nullptr, &uout) == Status::Ok);
    assert(st.activeJobCount() == 0u);

    st.closeClient(c1);
    st.closeClient(c2);
    st.unregisterBroker(broker);
}

static void testClientDiedReclaimAndBrokerCrash() {
    State st;
    st.reset();

    uint32_t broker = 0, c1 = 0, c2 = 0;
    assert(st.registerBroker(&broker) == Status::Ok);
    assert(st.openClient(&c1) == Status::Ok);
    assert(st.openClient(&c2) == Status::Ok);

    /* c1 compiles model -> graph_id 77 */
    uint32_t j1 = 0;
    assert(st.submitCompile(c1, makeValidCompile(), &j1) == Status::Ok);
    ErhaiAneBrokerJobOut bjob{};
    assert(st.dequeueForBroker(broker, &bjob));
    ErhaiAneBrokerCompleteIn comp{};
    comp.job_id = j1;
    comp.status = 0;
    comp.broker_graph_id = 77u;
    bool wake = false;
    assert(st.completeFromBroker(broker, comp, &wake) == Status::Ok);
    ErhaiAneCompileOut cout{};
    assert(st.collectJob(j1, &cout, nullptr, nullptr) == Status::Ok);
    assert(st.activeModelCount() == 1u);

    /* c1 gets SIGKILL -> closeClient must remove model & enqueue cleanup unload */
    uint32_t reclaimed = st.closeClient(c1);
    assert(reclaimed == 1u);
    assert(st.activeModelCount() == 0u);

    /* Broker dequeues the cleanup UNLOAD for graph 77 */
    assert(st.dequeueForBroker(broker, &bjob));
    assert(bjob.op == ErhaiAneOpUnload);
    assert(bjob.broker_graph_id == 77u);
    ErhaiAneBrokerCompleteIn cln{};
    cln.job_id = bjob.job_id;
    cln.status = 0;
    assert(st.completeFromBroker(broker, cln, &wake) == Status::Ok);
    assert(!wake); /* fire-and-forget cleanup does not wake a dead client */
    assert(st.activeJobCount() == 0u);

    /* c2 submits compile, then broker dies mid-flight -> c2 job aborted cleanly */
    uint32_t j2 = 0;
    assert(st.submitCompile(c2, makeValidCompile(), &j2) == Status::Ok);
    assert(st.dequeueForBroker(broker, &bjob));
    uint32_t aborted = st.unregisterBroker(broker);
    assert(aborted == 1u);
    assert(st.isJobDone(j2));
    assert(st.collectJob(j2, &cout, nullptr, nullptr) == Status::BrokerDied);
    assert(st.activeJobCount() == 0u);

    st.closeClient(c2);
}

static void testMalformedInputsAndTimeoutAbort() {
    State st;
    st.reset();
    uint32_t broker = 0, c1 = 0;
    assert(st.registerBroker(&broker) == Status::Ok);
    assert(st.openClient(&c1) == Status::Ok);

    /* Zero ir_len */
    ErhaiAneCompileIn bad = makeValidCompile();
    bad.ir_len = 0u;
    uint32_t j = 0;
    assert(st.submitCompile(c1, bad, &j) == Status::InvalidArg);

    /* Inline IR too large without surface ID */
    bad = makeValidCompile(0u);
    bad.ir_len = ERHAI_ANE_MAX_INLINE_IR + 1u;
    assert(st.submitCompile(c1, bad, &j) == Status::InvalidArg);

    /* Valid inline IR */
    bad = makeValidCompile(0u);
    bad.ir_len = 128u;
    bad.weights_len = 0u;
    bad.weights_surface_id = 0u;
    assert(st.submitCompile(c1, bad, &j) == Status::Ok);

    /* Simulate timeout while in-flight, then broker finishes late -> auto-cleanup! */
    ErhaiAneBrokerJobOut bjob{};
    assert(st.dequeueForBroker(broker, &bjob));
    st.abortTimedOutJob(j);

    ErhaiAneBrokerCompleteIn late{};
    late.job_id = j;
    late.status = 0;
    late.broker_graph_id = 99u;
    bool wake = false;
    assert(st.completeFromBroker(broker, late, &wake) == Status::Ok);
    assert(!wake);
    /* Must have enqueued cleanup unload for orphan graph 99 */
    assert(st.dequeueForBroker(broker, &bjob));
    assert(bjob.op == ErhaiAneOpUnload);
    assert(bjob.broker_graph_id == 99u);
    ErhaiAneBrokerCompleteIn cln{};
    cln.job_id = bjob.job_id;
    cln.status = 0;
    assert(st.completeFromBroker(broker, cln, &wake) == Status::Ok);
    assert(st.activeJobCount() == 0u);
    assert(st.activeModelCount() == 0u);

    /* Unsupported selector counter */
    st.recordUnsupportedCall();
    ErhaiAneDeviceInfoOut info{};
    st.fillInfo(&info, 1u, 2u);
    assert(info.unsupported_calls == 1u);
    assert(info.ane_board_type == 0xd0u);
    assert(info.ane_subtype == 0xd0u);

    st.closeClient(c1);
    st.unregisterBroker(broker);
}

static void testVirtAneSel16Sel17Sel19Passthrough() {
    State st;
    st.reset();
    uint32_t broker = 0, c1 = 0;
    assert(st.registerBroker(&broker) == Status::Ok);
    assert(st.openClient(&c1) == Status::Ok);

    /* SEL17 validate roundtrip */
    ErhaiAneVirtValidateIn vin{};
    vin.data_len = ERHAI_ANE_VIRT_VALIDATE_LEN;
    vin.timeout_ms = 2000u;
    vin.data[0] = 0x42u;
    uint32_t j17 = 0;
    assert(st.submitVirtValidate(c1, vin, &j17) == Status::Ok);

    ErhaiAneBrokerJobOut bjob{};
    assert(st.dequeueForBroker(broker, &bjob));
    assert(bjob.job_id == j17);
    assert(bjob.op == ErhaiAneOpVirtValidate);
    assert(bjob.payload.virt_validate.data_len == ERHAI_ANE_VIRT_VALIDATE_LEN);
    assert(bjob.payload.virt_validate.data[0] == 0x42u);

    ErhaiAneBrokerCompleteIn comp{};
    comp.job_id = j17;
    comp.status = 0;
    comp.result.virt_validate.written_len = 256u;
    bool wake = false;
    assert(st.completeFromBroker(broker, comp, &wake) == Status::Ok);
    assert(wake);

    ErhaiAneVirtValidateOut vout{};
    assert(st.collectJob(j17, nullptr, nullptr, nullptr, &vout, nullptr, nullptr) == Status::Ok);
    assert(vout.written_len == 256u);

    /* SEL16 model command roundtrip */
    ErhaiAneVirtDictIn din{};
    din.data_len = 128u;
    din.timeout_ms = 2000u;
    din.data[0] = 'I';
    uint32_t j16 = 0;
    assert(st.submitVirtModelCmd(c1, din, &j16) == Status::Ok);
    assert(st.dequeueForBroker(broker, &bjob));
    assert(bjob.op == ErhaiAneOpVirtModelCmd);
    assert(bjob.payload.virt_dict.data_len == 128u);

    memset(&comp, 0, sizeof(comp));
    comp.job_id = j16;
    comp.status = 0;
    comp.result.virt_dict.data_len = 64u;
    comp.result.virt_dict.data[0] = 'O';
    assert(st.completeFromBroker(broker, comp, &wake) == Status::Ok);
    ErhaiAneVirtDictOut dout{};
    assert(st.collectJob(j16, nullptr, nullptr, nullptr, nullptr, &dout, nullptr) == Status::Ok);
    assert(dout.data_len == 64u && dout.data[0] == 'O');

    /* SEL19 eval roundtrip */
    ErhaiAneVirtEvalIn ein{};
    ein.program_handle = 0x10001ULL;
    ein.in_surface_id = 11u;
    ein.out_surface_id = 22u;
    ein.timeout_ms = 2000u;
    uint32_t j19 = 0;
    assert(st.submitVirtEval(c1, ein, &j19) == Status::Ok);
    assert(st.dequeueForBroker(broker, &bjob));
    assert(bjob.op == ErhaiAneOpVirtEval);
    assert(bjob.payload.virt_eval.program_handle == 0x10001ULL);
    assert(bjob.payload.virt_eval.in_surface_id == 11u);
    assert(bjob.payload.virt_eval.out_surface_id == 22u);

    memset(&comp, 0, sizeof(comp));
    comp.job_id = j19;
    comp.status = 0;
    comp.result.virt_eval.hw_exec_ns = 120000ULL;
    assert(st.completeFromBroker(broker, comp, &wake) == Status::Ok);
    ErhaiAneVirtEvalOut eout{};
    assert(st.collectJob(j19, nullptr, nullptr, nullptr, nullptr, nullptr, &eout) == Status::Ok);
    assert(eout.hw_exec_ns == 120000ULL);
    assert(st.activeJobCount() == 0u);

    /* Ensure struct sizes stay strictly below 4096 B for XNU inline externalMethod */
    static_assert(sizeof(ErhaiAneBrokerJobOut) < 4096u, "BrokerJobOut must stay < 4096 B");
    static_assert(sizeof(ErhaiAneBrokerCompleteIn) < 4096u, "BrokerCompleteIn must stay < 4096 B");

    st.closeClient(c1);
    st.unregisterBroker(broker);
}

int main(void) {
    testNoBrokerFailClosed();
    testFullLifecycleAndMultiClientIsolation();
    testClientDiedReclaimAndBrokerCrash();
    testMalformedInputsAndTimeoutAbort();
    testVirtAneSel16Sel17Sel19Passthrough();
    printf("virtual_ane_host: ALL PASS\n");
    return 0;
}
