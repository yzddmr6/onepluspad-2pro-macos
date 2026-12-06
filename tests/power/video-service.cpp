// SPDX-License-Identifier: BSD-2-Clause-Patent
// Drive the production PM callouts, lease admission, publication, and VT
// client teardown. Host substitutes only model IOKit dispatch and hardware.
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <mutex>
#include "VideoStreamState.h"
#include "piano_s2idle_policy.h"
using namespace pianovideo;
using IOReturn = int;
using thread_call_param_t = void *;
using wait_result_t = int;
constexpr int THREAD_UNINT = 0, kErrNoMemory = -12, kErrStopped = -50, kErrSmmuBusy = -16;
constexpr int kSecondScale = 1000000000, kIOReturnSuccess = 0;
struct IOService { template<class... A> void setProperty(A...) {} };
struct Lock { std::mutex mutex; std::condition_variable changed; };
void IOLockLock(Lock *l) { l->mutex.lock(); }
void IOLockUnlock(Lock *l) { l->mutex.unlock(); }
void IOLockWakeup(Lock *l, void *, bool) { l->changed.notify_all(); }
void *observedEvent;
std::promise<void> *enteredSleep;
void IOLockSleep(Lock *l, void *event, int) {
    if (enteredSleep && event == observedEvent) { enteredSleep->set_value(); enteredSleep = nullptr; }
    std::unique_lock guard(l->mutex, std::adopt_lock);
    l->changed.wait(guard);
    guard.release();
}
void clock_interval_to_deadline(unsigned, unsigned, uint64_t *d) { *d = 1000; }
struct Call { void *token = nullptr; };
void thread_call_enter1(Call *c, void *token) { c->token = token; }
void thread_call_enter1_delayed(Call *c, void *token, uint64_t) { c->token = token; }
void thread_call_cancel(Call *c) { c->token = nullptr; }
void note(const char *, ...) {}
void IOLog(const char *, ...) {}
uint64_t nowUs() { return 123; }
piano_cancel txn{};
bool piano_s2idle_hold() { return piano_cancel_hold(&txn, true); }
void piano_s2idle_release() { assert(txn.holds); --txn.holds; }
uint32_t piano_s2idle_claim_veto(const char *w, const char *r) {
    return piano_cancel_veto_held(&txn, w, r) ? txn.attempt : 0;
}
unsigned retries;
void piano_s2idle_retry_lid() { if (txn.cancelled) ++retries; }
uint32_t piano_s2idle_veto_ticket(bool ended) {
    return txn.cancelled && (!ended || txn.window == PIANO_WINDOW_CLOSED) ? txn.attempt : 0;
}
void piano_s2idle_wait_veto(uint32_t ticket) {
    assert(ticket == txn.attempt && piano_cancel_before_park(&txn));
    piano_cancel_close(&txn); // root has finished the accepted abort
}
namespace pianopower {
enum { kOff, kOn, kAckNow = 0 };
int cancelSystemSleep(const char *w, const char *r) { return piano_cancel_request(&txn, true, w, r); }
}
namespace session { constexpr unsigned kAvcArenaBytes = 64; }
Lock nativeLock;
Lock *gNativeLock = &nativeLock;
stream::Owner gNativeState;
stream::Admission gAdmission;
bool gSleepManaged = true, gSleepHold;
struct Core {
    int quarantineReason = 0, teardownRc = 0;
    bool firstHfi = false, dmaHeld = true;
    struct { bool ccConfigured = true; } pst;
    struct { bool session; unsigned arenaBytes; } dma;
    struct {
        std::promise<void> started, done;
        int preflight() { started.set_value(); done.get_future().wait(); return 0; }
    } firmware;
    bool contended = false;
    unsigned teardowns = 0;
    int teardown() {
        ++teardowns;
        if (contended) { contended = false; return teardownRc = kErrSmmuBusy; }
        dmaHeld = firstHfi = false;
        return teardownRc = 0;
    }
} gBringup;
void irisIrqDisable(Core &core) { assert(!gNativeState.id && core.firstHfi); }
void irisWake() {}
std::condition_variable interruptWake;
void piano_video_native_wake() { interruptWake.notify_all(); }
struct {
    bool keepFirmware = false;
    void dmaFree(decltype(gBringup.dma) &) {}
    bool dmaAlloc(decltype(gBringup.dma) &) { return true; }
    void fwRelease() {}
} gHw;
struct PianoVideo : IOService {
    enum State { Preparing, ReadyToRegister, Published, Stopping, Failed } state = Preparing;
    bool preparing = true, pmAckPending = false, pmStopping = false, joined = true, retireWhenIdle = false;
    bool restoringPower = false, ackReady = false;
    uint32_t vetoTicket = 0;
    unsigned long pmOrdinal = 0;
    uintptr_t pmSequence = 0;
    Lock powerLock;
    Lock *pmLock = &powerLock;
    Call timer, work;
    Call *pmTimer = &timer, *pmWork = &work;
    unsigned acks = 0;
    bool rejectAck = false;
    int acknowledgeSetPowerState() {
        if (rejectAck) { rejectAck = false; return kErrNoMemory; }
        ++acks;
        return 0;
    }
    void setState(State s) { state = s; }
    void updateAvailability() {}
    void release() {}
    static void prepareVT(void *, int);
    IOReturn setPowerState(unsigned long, IOService *);
    static void powerDeadline(void *, void *);
    static void powerWork(void *, void *);
    void finishPower(uintptr_t, bool);
    void stopPower();
#include "video-lease.inc"
} service;
IOService *gVideoService = &service;
static uint32_t retainedLeaseTicket(bool &poweringOn, bool &completed) { return service.leaseTicket(poweringOn, completed); }
namespace native { struct Frame {}; }
unsigned polls = 0;
static int pollNativeFrame(native::Frame *) { ++polls; return 1; }
int piano_video_vt_attach(IOService *) { return 0; }
struct Session {
    Lock mutex;
    Lock *lock = &mutex;
    bool busy = false, stopping = false, invalidating = false, workerRunning = false, disposed = false;
    native::Frame frame;
    unsigned native = 0;
    int closeError = 0;
};
int piano_video_native_close(uint32_t sid) {
    assert(!gNativeState.closing(sid, false));
    gNativeState.closed(false);
    service.leaseClosed();
    return 0;
}
void closeSurface(Session *s) { s->disposed = true; }
#include "video-methods.inc"
void failure(Session *s, int, int rc) { s->closeError = rc; }
void pollWorker(Session *s, unsigned passes) {
    [[maybe_unused]] bool progress = false;
    while (passes--) {
#include "video-worker-poll.inc"
    }
}

int main()
{
    auto change = [](unsigned state) {
        assert(service.setPowerState(state, &service) == 30000000);
        return service.work.token;
    };
    auto work = [](void *token) { service.powerWork(&service, token); };
    work(change(pianopower::kOn));
    auto publisher = std::async(std::launch::async, [] { service.prepareVT(&service, 0); });
    gBringup.firmware.started.get_future().wait();
    piano_cancel_open(&txn, 1, true);
    work(change(pianopower::kOff));
    assert(piano_cancel_platform_actions(&txn) && !piano_cancel_shut(&txn));
    gBringup.firmware.done.set_value();
    piano_cancel_close(&txn);
    work(change(pianopower::kOn));
    publisher.get();
    uint32_t sid = 0;
    assert(service.state == PianoVideo::Published && !piano_video_native_open(&sid));
    assert(txn.holds == 1 && gNativeState.start(sid));
    gBringup.firstHfi = true;

    stream::Guest guest;
    piano_guest_clock clock{};
    constexpr uint32_t dbuf = 0x44627566, demt = 0x44656d74;
    assert(guest.begin(123, dbuf, 100));
    assert(gNativeState.closing(sid, true) != 0); // borrowed RAW keeps the lease
    piano_guest_pause(&clock, true, 101);
    uint64_t admissionDeadline = 100 + 900;
    assert(piano_guest_time(&clock, 30101) < admissionDeadline);
    assert(!guest.expired(piano_guest_time(&clock, 30101)));
    // The independent deadline can win while the native worker is still busy.
    // The root may finish the cancelled transaction before that worker resumes.
    piano_cancel_open(&txn, 2, true);
    auto delayed = change(pianopower::kOff);
    service.powerDeadline(&service, delayed);
    assert(!piano_cancel_platform_actions(&txn) && piano_cancel_before_park(&txn));
    piano_cancel_close(&txn);
    work(delayed);
    assert(admitNativeOperation(sid));
    Session polling;
    polling.native = sid;
    pollWorker(&polling, 2);
    assert(polls == 2);
    const auto lateOn = change(pianopower::kOn);
    std::promise<void> restoring;
    observedEvent = &gAdmission.awake;
    enteredSleep = &restoring;
    auto workerPoll = std::async(std::launch::async, [&] { pollWorker(&polling, 2); });
    restoring.get_future().wait();
    const auto localOff = change(pianopower::kOff);
    work(lateOn);
    work(localOff);
    workerPoll.get();
    assert(polls == 2 && polling.closeError < 0);
    assert(!admitNativeOperation(sid));
    work(change(pianopower::kOn));
    for (unsigned n : {3u, 4u}) {
        piano_cancel_open(&txn, n, true);
        auto token = change(pianopower::kOff);
        work(token);
        assert(!piano_video_native_ready());
        assert(!piano_cancel_platform_actions(&txn) && piano_cancel_before_park(&txn));
        piano_cancel_close(&txn);
        assert(admitNativeOperation(sid)); // no intervening kOn
    }
    piano_guest_pause(&clock, false, 30101);
    assert(piano_guest_time(&clock, 30102) == 102 && guest.reply(123, dbuf) && !guest.reply(123, dbuf));

    guest.clear();
    assert(guest.begin(124, demt, 102));
    piano_guest_pause(&clock, true, 30102);
    assert(!guest.expired(piano_guest_time(&clock, 60102)));
    assert(guest.reply(124, demt) && !guest.reply(124, demt));
    piano_guest_pause(&clock, false, 60102);
    Session client;
    client.native = sid;
    client.workerRunning = true;
    auto close = std::async(std::launch::async, [&] { teardown(&client); });
    IOLockLock(client.lock);
    {
        std::unique_lock guard(client.lock->mutex, std::adopt_lock);
        interruptWake.wait(guard, [&] { return client.invalidating; });
        guard.release();
    }
    assert(admitNativeOperation(sid)); // worker can finish and return its loan
    client.workerRunning = false;
    IOLockWakeup(client.lock, &client.workerRunning, false);
    IOLockUnlock(client.lock);
    close.get();
    assert(client.disposed && !gNativeState.id && service.retireWhenIdle && retries);
    const auto oldOff = service.work.token;
    const auto firstOn = change(pianopower::kOn);
    const unsigned beforeOn = service.acks;
    service.powerDeadline(&service, firstOn);
    assert(service.acks == beforeOn);
    work(oldOff);
    work(firstOn); // kOn superseded the close work, but retires the cold core
    assert(!txn.holds && !service.retireWhenIdle && gBringup.teardowns == 1 && gBringup.dmaHeld);
    assert(service.acks == beforeOn + 1);
    assert(!piano_video_native_open(&sid) && txn.holds);
    assert(!piano_video_native_close(sid));
    gBringup.firstHfi = true;
    gBringup.contended = true;

    piano_cancel_open(&txn, 5, true);
    auto token = change(pianopower::kOff);
    auto acks = service.acks;
    service.powerDeadline(&service, token); // SCM has not returned
    assert(txn.holds && !piano_cancel_platform_actions(&txn) && piano_cancel_before_park(&txn));
    assert(service.acks == acks + 1);
    service.work.token = nullptr;
    work(token); // first acquisition found the SMMU busy
    assert(txn.holds && service.work.token && service.retireWhenIdle);
    work(service.work.token); // guaranteed queued retry, no new PM notification
    assert(!txn.holds && !gBringup.dmaHeld && service.acks == acks + 1);
    piano_cancel_close(&txn);
    auto next = change(pianopower::kOn);
    service.powerDeadline(&service, token); // old completion cannot ACK kOn
    assert(service.acks == acks + 1);
    service.rejectAck = true;
    work(next);
    assert(service.pmAckPending && service.timer.token == next && service.acks == acks + 1);
    service.powerDeadline(&service, next); // retry completed kOn's refused ACK allocation
    assert(gBringup.dmaHeld && piano_video_native_ready() && service.acks == acks + 2);
    gAdmission.publish(false);
    assert(!admitNativeOperation(sid));
    piano_cancel_open(&txn, 6, true);
    const auto stoppingOff = change(pianopower::kOff);
    const auto beforeStop = service.acks;
    service.stopPower(); // before worker or timer dispatch
    assert(service.acks == beforeStop + 1 && !service.pmAckPending && txn.cancelled);
    service.powerDeadline(&service, stoppingOff);
    work(stoppingOff);
    assert(service.acks == beforeStop + 1);

    PianoVideo starting;
    assert(starting.setPowerState(pianopower::kOn, &starting) == 30000000);
    auto opening = starting.work.token;
    starting.powerDeadline(&starting, opening);
    assert(!starting.acks);
    starting.stopPower();
    starting.powerWork(&starting, opening);
    starting.powerDeadline(&starting, opening);
    assert(starting.acks == 1 && !starting.pmAckPending);
}
