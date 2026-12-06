// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "UfsModel.h"
#include "piano_s2idle_policy.h"
#include "../../drivers/common/ramblock/PowerHold.h"
#include "../../drivers/common/block-io/StoragePower.h"
#include "../../drivers/soc/ufs/StorageSleep.h"

struct Store {
    bool durable = false;
    bool sync() { return durable; }
    void veto(const char *) {}
};

struct Registration {
    int fail, step = 0, stops = 0;
    void PMinit() {}
    void PMstop() { ++stops; }
    int next() { return (++step == fail) ? -1 : 0; }
    int addPowerChild(Registration *) { return next(); }
    int registerPowerDriver(Registration *, int, unsigned) { return next(); }
    int changePowerStateTo(unsigned) { return next(); }
};

int main()
{
    for (int fail : {0, 1, 2, 3}) {
        reset();
        piano_cancel root{};
        StorageSleep storage;
        storage.managed = true;
        assert(storage.thawData() && storage.active([&] { return piano_cancel_hold(&root, true); }));
        auto release = [&] { assert(root.holds == 1); --root.holds; };
        Registration pm{fail};
        const bool joined = !joinStoragePower(&pm, &pm, 0, 2, 1);
        assert(joined == !fail && pm.stops == !!fail);
        DataPowerHold data;
        Store store;
        for (unsigned attempt : {1u, 2u, 3u}) {
            piano_cancel_open(&root, attempt, true);
            if (joined && attempt == 1) assert(!data.off(store, true)); // sync fails; no child callback again
            if (attempt != 2) assert(!storage.suspend(hostSuspend, release));
            assert(root.holds == 1 && !piano_cancel_platform_actions(&root) && piano_cancel_before_park(&root));
            assert(!gHostHeld && m.events.empty());
            piano_cancel_close(&root);
        }
        if (!joined) continue;
        store.durable = true;
        assert(data.off(store, true));
        storage.freezeData();
        int slot = ufs_test_slot_take();
        for (unsigned attempt : {4u, 5u}) {
            piano_cancel_open(&root, attempt, true);
            if (attempt == 4) assert(!storage.suspend(hostSuspend, release) && gPower.abortKind == UfsAbort::InFlight);
            assert(root.holds && !piano_cancel_platform_actions(&root) && piano_cancel_before_park(&root));
            piano_cancel_close(&root);
        }
        ufs_test_slot_give(unsigned(slot));
        piano_cancel_open(&root, 6, true);
        assert(storage.suspend(hostSuspend, release) && gHostHeld && !storage.thawData());
        assert(!root.holds && piano_cancel_platform_actions(&root) && !piano_cancel_shut(&root));
        piano_cancel_close(&root);
        assert(storage.active([&] { return piano_cancel_hold(&root, true); }) && hostResume());
        storage.resumed();
        assert(storage.thawData() && data.on() && root.holds);
    }
}
