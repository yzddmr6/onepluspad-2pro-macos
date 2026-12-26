/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "SpeakerAdsp.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

static unsigned gChecks;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expr); std::exit(1); } ++gChecks; } while (0)

int main()
{
    ErhaiSpeakerAdsp adsp;
    /* Default: off; the next open uses the default graph. */
    adsp.configure(0);
    CHECK(!adsp.experimental());
    CHECK(!adsp.wantsGraph() && !adsp.trying());
    CHECK(adsp.state() == kErhaiAdspOff);
    CHECK(std::strcmp(adsp.name(), "off") == 0);
    adsp.configure(5); /* only the exact value 1 opts in */
    CHECK(!adsp.experimental() && adsp.state() == kErhaiAdspOff && !adsp.wantsGraph());

    /* Enabled: the next speaker open tries the Awinic graph. */
    adsp.configure(1);
    CHECK(adsp.experimental() && adsp.wantsGraph() && adsp.state() == kErhaiAdspIdle);
    adsp.beginGraph();
    CHECK(adsp.trying() && !adsp.wantsGraph());
    CHECK(std::strcmp(adsp.name(), "experimental: opening Awinic graph") == 0);

    /* A started Awinic graph is active until its normal close; the next open tries it again. */
    adsp.graphStarted();
    CHECK(adsp.state() == kErhaiAdspActive && !adsp.trying());
    CHECK(std::strcmp(adsp.name(), "experimental: Awinic graph active, software tuning active") == 0);
    adsp.release();
    CHECK(adsp.state() == kErhaiAdspIdle && adsp.wantsGraph() && adsp.status() == 0);

    /* A failed Awinic graph is refused once and stays on the default graph. */
    adsp.beginGraph();
    adsp.graphFailed(0x5);
    CHECK(adsp.state() == kErhaiAdspRefused && adsp.status() == 0x5);
    CHECK(!adsp.wantsGraph() && !adsp.trying());
    CHECK(std::strcmp(adsp.name(), "experimental: unavailable, default graph and software tuning active") == 0);
    adsp.release();
    CHECK(adsp.state() == kErhaiAdspRefused);
    adsp.graphStarted();
    CHECK(adsp.state() == kErhaiAdspRefused);

    /* A DSP loss re-arms the attempt; switching off never tries again. */
    adsp.reset();
    CHECK(adsp.wantsGraph() && adsp.state() == kErhaiAdspIdle && adsp.status() == 0);
    adsp.beginGraph();
    adsp.release(); /* a normal close while still opening re-arms too */
    CHECK(adsp.wantsGraph() && adsp.state() == kErhaiAdspIdle);
    adsp.configure(0);
    CHECK(adsp.state() == kErhaiAdspOff && !adsp.wantsGraph());

    /* The public identifiers stay the aw882xx ones. */
    CHECK(kErhaiAdspAwCoppModule == 0x10013D02u && kErhaiAdspAwRxModule == 0x10013D01u);
    CHECK(kErhaiAdspAwCoppIid == 0x4433u && kErhaiAdspAwRxIid == 0x4023u);
    CHECK(kErhaiAdspAwDspEnableParam == 0x10013D14u && kErhaiAdspAwSktuneParam == 0x10013D12u);

    std::printf("speaker adsp host: %u checks (default off, Awinic graph state machine, fallback latch)\n", gChecks);
    return 0;
}
