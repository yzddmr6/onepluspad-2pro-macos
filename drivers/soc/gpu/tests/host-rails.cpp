/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <arm64/sm8750_bw.h>
#include "A830Suspend.h"
#include "Sm8750Rpmh.h"

volatile uint32_t sm8750_rpmh_drv2_owner;
struct piano_rpmh_cmd { uint32_t addr, data, wait; };
constexpr uint32_t mx = 0x30004, cx = 0x30008;
static piano_rpmh_cmd last[2], late[2];
static unsigned calls;
static uint32_t wire_mx, wire_cx;
static bool timeout, pending;

static void apply(const piano_rpmh_cmd *cmd)
{
    for (unsigned i = 0; i < 2; ++i) {
        assert(cmd[i].wait == 1);
        if (cmd[i].addr == mx) wire_mx = cmd[i].data;
        else { assert(cmd[i].addr == cx); wire_cx = cmd[i].data; }
        assert(wire_mx >= wire_cx);
    }
}

extern "C" int piano_rpmh_write_batch(uint32_t set, const piano_rpmh_cmd *cmds, unsigned count)
{
    assert(set == 0 && count == 2);
    ++calls;
    last[0] = cmds[0];
    last[1] = cmds[1];
    if (pending) return KERN_RESOURCE_SHORTAGE;
    if (timeout) {
        late[0] = cmds[0];
        late[1] = cmds[1];
        pending = true;
        return KERN_OPERATION_TIMED_OUT;
    }
    apply(cmds);
    return KERN_SUCCESS;
}

extern "C" int piano_rpmh_set_bw(piano_bw_client, const piano_bw_votes *) { std::abort(); }

static void complete_late()
{
    assert(pending);
    apply(late);
    pending = false;
    timeout = false;
}

int main()
{
    Sm8750RpmhResources res{};
    res.mx = {mx, {0, 0x40, 0x140}, 3, 1, 0};
    res.cx = {cx, {0, 0x40, 0x140}, 3, 1, 0};
    const Sm8750RpmhIo io = {nullptr,
        [](void *, uint32_t) -> uint32_t { std::abort(); },
        [](void *, uint32_t, uint32_t) { std::abort(); },
        [](void *, unsigned) { std::abort(); }};
    Sm8750RpmhHost h;
    Sm8750RpmhHostInit(&h, &io, &res);
    assert(!Sm8750RpmhHostRails(&h, 1) && wire_mx == 2 && wire_cx == 2);
    const uint32_t saved_mx = h.mx_hlvl, saved_cx = h.cx_hlvl;
    A830SuspendMachine suspend{};
    suspend.sleepDone(A830SuspendOk);
    timeout = true;
    assert(Sm8750RpmhHostRailsSet(&h, 0, 0) == Sm8750RpmhTimeout && last[0].addr == cx);
    assert(h.mx_hlvl == saved_mx && h.cx_hlvl == saved_cx);
    const int rollback = Sm8750RpmhHostRailsSet(&h, saved_mx, saved_cx);
    assert(rollback == Sm8750RpmhBusy && calls == 3 && last[0].addr == mx);
    suspend.votesDownDone(false, rollback != Sm8750RpmhOk);
    assert(suspend.votesUpWanted() && !suspend.wakeWanted());
    complete_late();
    assert(wire_mx == 0 && wire_cx == 0);
    timeout = true;
    int rc = Sm8750RpmhHostRailsSet(&h, saved_mx, saved_cx);
    suspend.votesUpDone(rc == Sm8750RpmhOk);
    assert(rc == Sm8750RpmhTimeout && !suspend.wakeWanted());
    complete_late();
    rc = Sm8750RpmhHostRailsSet(&h, saved_mx, saved_cx);
    suspend.votesUpDone(rc == Sm8750RpmhOk);
    assert(!rc && calls == 5 && last[0].addr == mx && last[1].addr == cx);
    assert(wire_mx == saved_mx && wire_cx == saved_cx && suspend.wakeWanted());
    assert(!Sm8750RpmhHostRails(&h, 1) && calls == 5);

    /* Idle lowers through a different entry point and restores through the S1 rails helper. */
    timeout = true;
    assert(Sm8750RpmhHostRailsIdle(&h, 0x40) == Sm8750RpmhTimeout && last[0].addr == cx);
    assert(Sm8750RpmhHostRails(&h, 1) == Sm8750RpmhBusy);
    complete_late();
    assert(!Sm8750RpmhHostRails(&h, 1) && wire_mx == saved_mx && wire_cx == saved_cx);

    assert(A830SuspendDdrKbps(6671875, A830ScanoutRunning, 0) == 6671875);
    assert(A830SuspendDdrKbps(6671875, A830ScanoutUnknown, 0) == 6671875);
    assert(A830SuspendDdrKbps(6671875, A830ScanoutStopped, 0) == 0);
    std::puts("PASS: GPU rail timeout, late down, ordered restore before wake and scanout DDR floor");
}
