// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise selector 3 and worker exit with the driver's wire format and ledger.
#include "vt/PianoVideoVTContract.h"
#include "VideoStreamState.h"
#include <cstdio>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <future>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

using namespace vtwire;
namespace contract = pianovideo::vtcontract;
namespace stream = pianovideo::stream;
using contract::MaxSurfaces;
constexpr uint64_t MaxSendBytes = contract::kMaxMessageBytes;
constexpr unsigned LogEntries = 32;
using IOReturn = int;
enum { kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNoMemory, kIOReturnNotPermitted };
constexpr int kDecodeError = -12911;

static std::mutex traceLock;
static auto *captureLock = &traceLock;
static void IOLockLock(std::mutex *m) { m->lock(); }
static void IOLockUnlock(std::mutex *m) { m->unlock(); }
static uint32_t droidvm_vtpv_messages, droidvm_vtpv_refused;
static void IOLog(const char *, ...) {}
static void *IOMalloc(size_t n) { return std::malloc(n); }
static void IOFree(void *p, size_t) { std::free(p); }
static auto big32 = be32;
static auto big64 = be64;
#include "vt-record.inc"
static droidvm_vtpv_record droidvm_vtpv_log[LogEntries];

struct Buffer {
    uint8_t bytes[HeaderBytes]{};
    const uint8_t *getBytesNoCopy() const { return bytes; }
};
struct AppleVideoToolboxParavirtualizationUserClient {
    Buffer *send;
    uint64_t capacity = HeaderBytes;
    uint8_t uuids[1][16]{};
    unsigned uuidCount = 0;
    int ownerPid;
    std::vector<uint32_t> *host;
    IOReturn message(uint64_t, const uint64_t *, unsigned, uint64_t *);
};
static std::promise<void> firstRecorded, wrapped;
static void captureMessage(const uint8_t *bytes, uint32_t, unsigned) {
    if (be64(bytes + 32) == 1) {
        firstRecorded.set_value();
        wrapped.get_future().wait();
    }
}
static int droidvm_vthost_message(std::vector<uint32_t> *out, const uint8_t *, uint32_t,
                                 const uint32_t *ids, unsigned count) {
    out->assign(ids, ids + count);
    return 0;
}
#include "vt-selector.inc"

static void clientIsolation() {
    Buffer first, other;
    std::vector<uint32_t> left, right;
    AppleVideoToolboxParavirtualizationUserClient a{&first, HeaderBytes, {}, 0, 1, &left};
    AppleVideoToolboxParavirtualizationUserClient b{&other, HeaderBytes, {}, 0, 2, &right};
    const uint64_t idsA[] = {11,12,13,14,15}, idsB[] = {21,22};
    uint64_t resultA = 1, resultB = 1;
    Writer w(first.bytes, sizeof first.bytes);
    w.header(cc("decs"), FlagRequest, a.uuids[0], 1);
    std::thread one([&]{ assert(a.message(w.size(), idsA, 5, &resultA) == kIOReturnSuccess); });
    firstRecorded.get_future().wait();
    for (unsigned i = 0; i < LogEntries; ++i) {
        Writer v(other.bytes, sizeof other.bytes);
        v.header(cc("decs"), FlagRequest, b.uuids[0], 2 + i);
        assert(b.message(v.size(), idsB, 2, &resultB) == kIOReturnSuccess);
        assert((right == std::vector<uint32_t>{21,22}));
    }
    wrapped.set_value();
    one.join();
    assert(!resultA && !resultB && (left == std::vector<uint32_t>{11,12,13,14,15}));
    assert(droidvm_vtpv_log[0].pid == 2 && droidvm_vtpv_log[0].surface_count == 2);
    const uint64_t wide[] = {UINT64_C(1) << 32};
    assert(b.message(HeaderBytes, wide, 1, &resultB) == kIOReturnBadArgument);
    assert(b.message(HeaderBytes, nullptr, 2, &resultB) == kIOReturnBadArgument);
    assert(b.message(HeaderBytes, idsB, MaxSurfaces + 1, &resultB) == kIOReturnBadArgument);
}

struct Reply { Header h{}; int32_t error{}, info{-1}; int64_t token{-1}; };
struct Client { std::vector<Reply> replies; std::promise<void> completed; };
struct Session {
    Client *client;
    std::mutex *lock;
    bool invalidating;
    uint8_t uuid[16]{};
    uint64_t nextRequest = 200;
    stream::Ledger frames{};
    struct { uint64_t reply{}, deadline{}; } inputs[stream::Credits]{};
    contract::RejectedFrames rejected{};
};
static bool send(Client *c, const Writer &w, const uint8_t *b) {
    Reply reply;
    assert(w.ok() && header(b, w.size(), reply.h));
    assert(paramS32(b, w.size(), cc(",err"), reply.error));
    paramS32(b, w.size(), cc(",inf"), reply.info);
    paramS64(b, w.size(), cc(",frm"), reply.token);
    c->replies.push_back(reply);
    const bool emitted = reply.h.type == cc("Demt") && reply.token == 91;
    const bool cancelled = reply.h.type == cc("dfrm") && reply.h.request == 7 && reply.error;
    if (emitted || cancelled) c->completed.set_value();
    return true;
}
#include "vt-status.inc"
static void settle(Session *s) {
    bool invalidated = s->invalidating;
    IOLockLock(s->lock);
#include "vt-worker-exit.inc"
}
static void deferredExit(bool invalidate) {
    Client client;
    std::mutex lock;
    Session s{&client, &lock, invalidate};
    auto *frame = s.frames.accept(91, 1, false);
    assert(frame && frame->phase == stream::Phase::Admitting);
    frame->completion.begin(1, 7, 0);
    s.inputs[frame - s.frames.frames].reply = 7;
    auto wait = client.completed.get_future();
    settle(&s);
    const auto &r = client.replies;
    assert(r.size() == (invalidate ? 1u : 2u));
    assert(r[0].h.type == cc("dfrm") && r[0].h.flags == FlagReply && r[0].h.request == 7);
    if (invalidate) {
        assert(r[0].error == kDecodeError && r[0].info == -1);
    } else {
        assert(!r[0].error && r[0].info == 1);
        assert(r[1].h.type == cc("Demt") && r[1].h.flags == FlagHostRequest);
        assert(r[1].error == kDecodeError && r[1].info == 3 && r[1].token == 91);
    }
    assert(wait.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
    wait.get();
    settle(&s);
    assert(r.size() == (invalidate ? 1u : 2u));
}
int main() {
    clientIsolation();
    deferredExit(false);
    deferredExit(true);
    std::puts("PASS selector request isolation, deferred worker error completion and explicit invalidation");
}
