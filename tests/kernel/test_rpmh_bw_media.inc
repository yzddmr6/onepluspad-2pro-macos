// SPDX-License-Identifier: APSL-2.0
#include "PianoMmVotes.h"

static uint32_t media_address(void *ctx, unsigned r)
{
    (void)ctx;
    assert(r == PIANO_MM_MM1);
    return MM1_ADDR;
}

static int media_level(void *ctx, unsigned r, uint32_t vlvl, uint32_t *hlvl)
{
    (void)ctx; (void)r; (void)vlvl; (void)hlvl;
    assert(0 && "MM1 does not translate rail levels");
    return -1;
}

static void media_sleep(void *ctx, uint32_t ms) { (void)ctx; (void)ms; }

static int media_send(void *ctx, const PianoMmCmd *cmds, unsigned count)
{
    (void)ctx;
    assert(count == 1 && cmds[0].addr == MM1_ADDR);
    struct piano_rpmh_cmd cmd = { cmds[0].addr, cmds[0].data, 1 };
    int kr = piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &cmd, 1);
    return kr == KERN_OPERATION_TIMED_OUT ? PianoMmUnconfirmed : kr;
}

static void camera_mm1_release(void)
{
    volatile uint32_t words[PIANO_MM_WORDS] = {0}, lock = 0;
    const PianoMmVotesOps ops = { NULL, media_address, media_level, media_send, media_sleep, NULL };
    PianoMmVotes camera = { .words = words, .lock = &lock, .tag = PianoMmTagCamera,
                            .client = PIANO_MM_CAMERA, .ops = &ops };
    uint32_t on[PIANO_MM_RESOURCES] = { [PIANO_MM_MM1] = PIANO_MM_BCM_ON };
    uint32_t off[PIANO_MM_RESOURCES] = {0};
    unsigned mm1 = 1u << PIANO_MM_MM1;
    struct piano_bw_votes gpu = floors(8);
    assert(piano_rpmh_set_bw(PIANO_BW_GPU_HOST, &gpu) == KERN_SUCCESS);
    unsigned before = triggers;
    // Pre-issue rejection does not adopt a firmware resource.
    assert(piano_mm_votes_update(&camera, mm1, off) == PianoMmOk && triggers == before);
    sm8750_rpmh_drv2_owner = 1;
    assert(piano_mm_votes_update(&camera, mm1, on) == PianoMmSend);
    sm8750_rpmh_drv2_owner = 0;
    assert(piano_mm_votes_update(&camera, mm1, off) == PianoMmOk && triggers == before);

    delay_trigger = before + 1;
    assert(piano_mm_votes_update(&camera, mm1, on) == PianoMmSend);
    assert(triggers == before + 1 && inflight == 1 && !raw_mm1 && !flush());
    assert(!piano_mm_holders(&camera, PIANO_MM_MM1));
    // Camera teardown tries off before the late on arrives. The idle worker retains it.
    assert(piano_mm_votes_update(&camera, mm1, off) == PianoMmSend);
    uint32_t pending = piano_mm_votes_retry_withdrawals(&camera, mm1);
    assert(pending == mm1 && triggers == before + 1);
    complete(0);
    assert(raw_mm1 == (PIANO_MM_BCM_ON & ~PIANO_MM_BCM_COMMIT) && !flush());
    // Also delay the first accepted off; the worker must keep the release until acknowledged.
    delay_trigger = before + 2;
    pending = piano_mm_votes_retry_withdrawals(&camera, pending);
    assert(pending == mm1);
    assert(triggers == before + 2 && inflight == 1 && !flush());
    complete(0);
    assert(!raw_mm1 && !flush());
    assert(!piano_mm_votes_retry_withdrawals(&camera, pending));
    assert(triggers == before + 3 && !raw_mm1 && !inflight && flush());
    before = triggers;
    assert(piano_mm_votes_update(&camera, mm1, off) == PianoMmOk && triggers == before);

    // The same worker withdraws only its client's need while another client holds MM1.
    PianoMmVotes video = { .words = words, .lock = &lock, .tag = PianoMmTagVideo,
                           .client = PIANO_MM_VIDEO, .ops = &ops };
    assert(piano_mm_votes_update(&video, mm1, on) == PianoMmOk);
    on[PIANO_MM_MM1] |= 1u << 14;
    delay_trigger = triggers + 1;
    assert(piano_mm_votes_update(&camera, mm1, on) == PianoMmSend);
    assert(piano_mm_votes_update(&camera, mm1, off) == PianoMmSend);
    complete(0);
    assert(!piano_mm_votes_retry_withdrawals(&camera, mm1));
    assert(raw_mm1 == (PIANO_MM_BCM_ON & ~PIANO_MM_BCM_COMMIT) && flush());
    assert(piano_mm_holders(&camera, PIANO_MM_MM1) == (1u << PIANO_MM_VIDEO));
}
