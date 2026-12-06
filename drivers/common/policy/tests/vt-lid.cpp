// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Policy.h"
#include <cassert>
#include <initializer_list>

using namespace pianopolicy;

int main()
{
    Config config;
    config.act = config.lid = config.lidSleepAC = true;
    config.profile = false;
    for (Power power : {Power::external, Power::battery}) {
        Engine engine(config);
        Inputs in;
        in.attached = true;
        in.power = power;
        in.wakeMask = kWakePowerKey | kWakeLid;
        in.sleepOn = false;
        in.lid = Lid::open;
        Actions a = engine.step(in, 0);
        assert(a.n == 3 && a.a[0].value == kDisableClamshell && a.a[2].value == kClamshellOpened);
        in.lid = Lid::closed;
        a = engine.step(in, 1);
        assert(a.n == 1 && a.a[0].kind == Kind::root && a.a[0].value == kClamshellClosed);
        assert(engine.step(in, 2).n == 0);
        in.lid = Lid::open;
        a = engine.step(in, 3);
        assert(a.n == 2 && a.a[0].value == kClamshellOpened && a.a[1].kind == Kind::userActive);
        assert(engine.step(in, 4).n == 0);
    }
}
