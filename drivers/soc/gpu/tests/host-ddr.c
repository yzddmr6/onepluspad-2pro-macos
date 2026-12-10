/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "Sm8750Rpmh.h"
#include "erhai/ErhaiGpuInputs.h"
#include "sm8750_bw_owner.h"

volatile uint32_t sm8750_rpmh_drv2_owner;
static const uint32_t kbps[] = PIANO_GPU_DDR_KBPS;
static struct piano_rpmh_cmd legacy[3], actual[3];
static struct piano_bw_owner owner;
static struct piano_rpmh_cache cache, old_cache;
static unsigned raw_calls, shared_calls, sends;
static kern_return_t send_status;

static uint32_t no_read(void *ctx, uint32_t off) { (void)ctx; (void)off; assert(0); return 0; }
static void no_write(void *ctx, uint32_t off, uint32_t val) { (void)ctx; (void)off; (void)val; assert(0); }
static void no_delay(void *ctx, unsigned us) { (void)ctx; (void)us; assert(0); }

int piano_rpmh_write_batch(uint32_t set, const struct piano_rpmh_cmd *cmds, unsigned count)
{
    assert(set == PIANO_RPMH_STATE_ACTIVE && count == 3);
    memcpy(legacy, cmds, sizeof(legacy));
    for (unsigned i = 0; i < count; ++i)
        assert(piano_rpmh_cache_update(&old_cache, set, cmds[i].addr, cmds[i].data));
    raw_calls++;
    return KERN_SUCCESS;
}

static kern_return_t capture(void *ctx, const struct piano_rpmh_cmd *cmds, uint32_t count)
{
    (void)ctx;
    assert(count == 3);
    memcpy(actual, cmds, sizeof(actual));
    sends++;
    return send_status;
}

kern_return_t piano_rpmh_set_bw(enum piano_bw_client client, const struct piano_bw_votes *votes)
{
    assert(client == PIANO_BW_GPU_HOST);
    shared_calls++;
    for (unsigned r = 0; r < BW_COUNT; ++r) {
        assert(piano_bw_equal(votes->active[r], votes->wake[r]));
        assert(!votes->sleep[r].x && !votes->sleep[r].y);
    }
    return piano_bw_set_locked(&owner, &cache, client, votes, PIANO_RPMH_MAX_NCPT, capture, NULL);
}

static void check_layout(bool board_units, uint8_t acv_vcd)
{
    Sm8750RpmhResources res = {
        .sh0 = {.addr = 0x50008, .unit = 1000000, .width = 32, .vcd = 1, .present = 1},
        .mc0 = {.addr = 0x50004, .unit = 1000000, .width = 4, .vcd = 0, .present = 1},
        .acv = {.addr = 0x50000, .vcd = acv_vcd, .present = 1},
    };
    if (board_units) { /* Erhai cmd-db, with A830 bus widths 16 (SH0) and 4 (MC0). */
        res.sh0 = (Sm8750RpmhBcm){.addr = 0x50004, .unit = 4800000, .width = 64, .vcd = 1, .present = 1};
        res.mc0 = (Sm8750RpmhBcm){.addr = 0x50000, .unit = 4800000, .width = 16, .vcd = 0, .present = 1};
        res.acv = (Sm8750RpmhBcm){.addr = 0x50068, .unit = 1, .vcd = acv_vcd, .present = 1};
    }
    owner = (struct piano_bw_owner){.metadata_ready = true};
    cache = (struct piano_rpmh_cache){0};
    owner.meta[BW_SH0] = (struct piano_rpmh_bcm_meta){res.sh0.addr, res.sh0.vcd, true};
    owner.meta[BW_MC0] = (struct piano_rpmh_bcm_meta){res.mc0.addr, res.mc0.vcd, true};
    owner.meta[BW_ACV] = (struct piano_rpmh_bcm_meta){res.acv.addr, res.acv.vcd, false};
    const Sm8750RpmhIo io = {NULL, no_read, no_write, no_delay};
    Sm8750RpmhHost host;
    Sm8750RpmhHostInit(&host, &io, &res);
    for (unsigned r = BW_SH0; r <= BW_ACV; ++r)
        cache.bcms[cache.bcm_count++] = owner.meta[r];
    for (unsigned r = BW_SH0; r <= BW_MC0; ++r) {
        /* cmd-db initializes both keepalive bucket pairs before firmware TCS import. */
        struct piano_rpmh_cache_entry *e = piano_rpmh_cache_get_or_add(&cache, owner.meta[r].addr, PIANO_CMD_DB_SLV_BCM);
        e->wake_val = PIANO_BCM_TCS_CMD(0, 1, 1, 1);
        e->sleep_val = 0;
    }
    piano_rpmh_seed_tcs_slot(&cache, PIANO_RPMH_STATE_SLEEP, res.acv.addr, PIANO_BCM_TCS_CMD(1, 1, 0, 1));
    old_cache = cache;
    const unsigned levels = sizeof(kbps) / sizeof(kbps[0]);
    for (unsigned step = 0; step < 2 * levels - 1; ++step) {
        unsigned index = step < levels ? step : 2 * levels - 2 - step;
        Sm8750RpmhRequest request;
        Sm8750RpmhResult result;
        unsigned before_raw = raw_calls, before_shared = shared_calls;
        assert(!Sm8750RpmhHostDdrRequest(&res, kbps[index], &request));
        assert(!Sm8750RpmhSend(&io, &request, &result));
        unsigned before_sends = sends;
        assert(!Sm8750RpmhHostDdr(&host, kbps[index]));
        assert(raw_calls == before_raw + 1 && shared_calls == before_shared + 1);
        assert(host.ddr_kbps == kbps[index] && (host.held & Sm8750RpmhHeldDdr));
        /* The synthetic 1 MHz fixture saturates both numeric BCMs at levels 10 and 11. */
        bool same_words = !board_units && (step == levels - 1 || step == levels);
        assert(sends == before_sends + !same_words);
        /* Ascending VCD moves MC0 first. The firmware tuple for every address is identical. */
        const unsigned sorted[] = {1, acv_vcd ? 0u : 2u, acv_vcd ? 2u : 0u};
        for (unsigned i = 0; i < 3; i++) {
            const struct piano_rpmh_cmd *old = &legacy[sorted[i]];
            assert(actual[i].addr == old->addr && actual[i].data == old->data && actual[i].wait == old->wait);
        }
        struct piano_rpmh_flush_plan old_plan = {0};
        assert(!piano_rpmh_plan_flush(&old_cache, PIANO_RPMH_MAX_NCPT, &old_plan));
        assert(cache.count == old_cache.count);
        for (unsigned b = 0; b < PIANO_RPMH_SLEEP_TCS_CNT; ++b) {
            assert(old_plan.sleep[b].count == owner.plan.sleep[b].count);
            assert(old_plan.wake[b].count == owner.plan.wake[b].count);
            assert(!memcmp(old_plan.sleep[b].cmds, owner.plan.sleep[b].cmds, old_plan.sleep[b].count * sizeof(*actual)));
            assert(!memcmp(old_plan.wake[b].cmds, owner.plan.wake[b].cmds, old_plan.wake[b].count * sizeof(*actual)));
        }
        if (acv_vcd && index == 8) {
            const uint32_t floor = PIANO_BCM_TCS_CMD(1, 1, 10374, 10374);
            assert(actual[0].data == floor && actual[1].data == floor);
            assert(actual[2].data == PIANO_BCM_TCS_CMD(1, 1, 0, 1));
        }
        unsigned before_sent = host.sent;
        assert(!Sm8750RpmhHostDdr(&host, kbps[index]));
        assert(host.sent == before_sent && shared_calls == before_shared + 1);
        if (!kbps[index]) {
            for (unsigned r = 0; r < BW_COUNT; ++r) {
                assert(!owner.state.slots[PIANO_BW_GPU_HOST].active[r].x && !owner.state.slots[PIANO_BW_GPU_HOST].active[r].y);
            }
        }
    }
    send_status = KERN_OPERATION_TIMED_OUT;
    assert(Sm8750RpmhHostDdr(&host, kbps[8]) == Sm8750RpmhTimeout && !host.ddr_kbps);
    send_status = KERN_SUCCESS;
    unsigned before = shared_calls;
    assert(!Sm8750RpmhHostDdr(&host, 0) && shared_calls == before + 1 && !owner.wire.uncertain);
}

int main(void)
{
    check_layout(true, 13); /* board SH0/MC0/ACV VCDs */
    check_layout(true, 0); /* same board units, shared MC0/ACV VCD */
    check_layout(false, 0);  /* pinned GPU fixture: MC0 and ACV share a VCD */
    puts("PASS: GPU host DDR, all Erhai DT levels up/down, VCD tails, zero withdrawal and same-floor recovery");
    return 0;
}
