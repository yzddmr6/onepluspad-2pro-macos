// SPDX-License-Identifier: APSL-2.0
// Drive the production DRV2 owner against a register bank and delayed completion IRQs.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "sm8750_bw_owner.h"

static uint32_t regs[PIANO_RPMH_DRV2_SIZE / 4], irq_pending;
static unsigned triggers, delay_trigger, inflight;
static bool defer_clear, fault_clear_read;
static uint32_t deferred_clear;
static uint32_t ignore_write = UINT32_MAX;
static uint32_t ignore_irq_enable_value = UINT32_MAX;
static const uint32_t addr[BW_COUNT] = { 0x50000, 0x50004, 0x50008, 0x5000c, 0x50010 };
static uint32_t active[BW_COUNT], raw_mm1;
#define MM1_ADDR 0x50014u
static bool irqs_enabled = true;
static union {
    uint32_t words[PIANO_CMD_DB_SIZE / 4];
    struct {
        struct piano_cmddb_header hdr;
        struct piano_cmddb_entry entry[BW_COUNT + 1];
        uint8_t aux[BW_COUNT + 1][8];
        struct piano_cmddb_entry arc[2];
    } db;
} cmddb;

static uint32_t *reg_at(uint32_t off)
{
    assert(!(off & 3u) && off < sizeof(regs));
    return &regs[off / 4];
}

static uint32_t piano_rsc_rd32(uint32_t off)
{
    if (off == PIANO_RPMH_TCS_OFFSET + PIANO_RSC_IRQ_STATUS) {
        if (deferred_clear && fault_clear_read)
            return UINT32_MAX;
        return irq_pending & *reg_at(PIANO_RPMH_TCS_OFFSET + PIANO_RSC_IRQ_ENABLE);
    }
    return *reg_at(off);
}

static void complete(unsigned t)
{
    assert(inflight & (1u << t));
    unsigned enabled = *reg_at(piano_rpmh_tcs_off(t, PIANO_RSC_TCS_CMD_ENABLE));
    for (unsigned c = 0; c < PIANO_RPMH_MAX_NCPT; ++c) {
        if (!(enabled & (1u << c)))
            continue;
        uint32_t a = *reg_at(piano_rpmh_tcs_cmd_off(t, c, PIANO_RSC_TCS_CMD_ADDR));
        uint32_t d = *reg_at(piano_rpmh_tcs_cmd_off(t, c, PIANO_RSC_TCS_CMD_DATA));
        if (a == MM1_ADDR)
            raw_mm1 = d & ~PIANO_BCM_COMMIT_BIT;
        for (unsigned r = 0; r < BW_COUNT; ++r)
            if (a == addr[r])
                active[r] = d & ~PIANO_BCM_COMMIT_BIT;
    }
    *reg_at(piano_rpmh_tcs_off(t, PIANO_RSC_TCS_STATUS)) = 1;
    irq_pending |= 1u << t;
    inflight &= ~(1u << t);
}

static void piano_rsc_wr32(uint32_t off, uint32_t value)
{
    assert(!irqs_enabled);
    if (off == ignore_write ||
        (off == PIANO_RPMH_TCS_OFFSET + PIANO_RSC_IRQ_ENABLE && value == ignore_irq_enable_value))
        return;
    *reg_at(off) = value;
    if (off == PIANO_RPMH_TCS_OFFSET + PIANO_RSC_IRQ_CLEAR) {
        if (defer_clear)
            deferred_clear |= value;
        else
            irq_pending &= ~value;
    }
    for (unsigned t = 0; t < PIANO_RPMH_ACTIVE_TCS_CNT; ++t) {
        if (off != piano_rpmh_tcs_off(t, PIANO_RSC_TCS_CONTROL) ||
            !(value & PIANO_RSC_TCS_AMC_TRIGGER))
            continue;
        assert(!(inflight & (1u << t))); // no reuse before hardware completion
        assert(*reg_at(piano_rpmh_tcs_off(t, PIANO_RSC_TCS_CMD_ENABLE)));
        inflight |= 1u << t;
        *reg_at(piano_rpmh_tcs_off(t, PIANO_RSC_TCS_STATUS)) = 0;
        if (++triggers != delay_trigger)
            complete(t);
    }
}

// XNU kernel primitives. The owner, cache, lock, AMC and TCS flush come from piano_pm.c.
typedef int boolean_t;
typedef uintptr_t vm_offset_t;
#define FALSE 0
#define __unused __attribute__((unused))
#define os_atomic_load(p, order) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define os_atomic_store(p, v, order) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define os_atomic_cmpxchg(p, old, v, order) __atomic_compare_exchange_n((p), &(old), (v), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)
#define __builtin_arm_yield() ((void)0)
#define VM_WIMG_WCOMB 0
#define VM_PROT_READ 1
static void delay(unsigned us) { (void)us; }
static boolean_t ml_set_interrupts_enabled(boolean_t enabled)
{
    bool old = irqs_enabled;
    irqs_enabled = enabled;
    return old;
}
static uintptr_t ml_io_map(uint64_t pa, size_t size)
{
    (void)size;
    return pa == PIANO_RPMH_DRV2_PA ? (uintptr_t)regs : 0;
}
static uintptr_t io_map(uint64_t pa, size_t size, int mode, int prot, bool special)
{
    (void)mode; (void)prot; (void)special;
    assert(pa == PIANO_CMD_DB_PA && size == sizeof(cmddb));
    return (uintptr_t)&cmddb;
}
static void ml_io_unmap(vm_offset_t va, size_t size) { (void)va; (void)size; }
#include "rpmh_owner.inc"

static void boot(void)
{
    const uint8_t magic[] = { 0xdb, 0x30, 0x03, 0x0c };
    memcpy(cmddb.db.hdr.magic, magic, sizeof(magic));
    cmddb.db.hdr.header[0] = (struct piano_cmddb_rsc_hdr){
        .slv_id = PIANO_CMD_DB_SLV_BCM, .cnt = BW_COUNT + 1, .data_offset = sizeof(cmddb.db.entry)
    };
    const char *names[] = { "MM0", "SH1", "SH0", "MC0", "ACV", "MM1" };
    for (unsigned r = 0; r <= BW_COUNT; ++r) {
        strcpy((char *)cmddb.db.entry[r].id, names[r]);
        cmddb.db.entry[r].addr = r == BW_COUNT ? MM1_ADDR : addr[r];
        cmddb.db.entry[r].len = 8;
        cmddb.db.entry[r].offset = r * 8;
        cmddb.db.aux[r][6] = r == BW_COUNT ? BW_MM0 : r;
    }
    *reg_at(PIANO_RSC_DRV_PRNT_CHLD_CFG) = 16u << PIANO_RSC_NCPT_SHIFT;
    for (unsigned t = 0; t < PIANO_RPMH_ACTIVE_TCS_CNT; ++t)
        *reg_at(piano_rpmh_tcs_off(t, PIANO_RSC_TCS_STATUS)) = 1;
    // Firmware has a genuine SLEEP ACV vote and an unowned MM0 ACTIVE floor.
    unsigned t = PIANO_RPMH_SLEEP_TCS_BASE;
    *reg_at(piano_rpmh_tcs_cmd_off(t, 0, PIANO_RSC_TCS_CMD_ADDR)) = addr[BW_ACV];
    *reg_at(piano_rpmh_tcs_cmd_off(t, 0, PIANO_RSC_TCS_CMD_DATA)) = PIANO_BCM_TCS_CMD(1, 1, 0, 1);
    *reg_at(piano_rpmh_tcs_off(t, PIANO_RSC_TCS_CMD_ENABLE)) = 1;
    active[BW_MM0] = PIANO_BCM_TCS_CMD(0, 1, 5, 12);
}

static struct piano_bw_votes floors(unsigned level)
{
    struct piano_bw_votes votes = { 0 };
    votes.active[BW_SH0] = votes.active[BW_MC0] = (struct piano_bw_xy){ 0, level };
    votes.active[BW_ACV].y = 1;
    memcpy(votes.wake, votes.active, sizeof(votes.wake));
    return votes;
}

static const struct piano_rpmh_cache_entry *entry(unsigned r)
{
    for (unsigned i = 0; i < piano_rpmh_cache.count; ++i)
        if (piano_rpmh_cache.entries[i].addr == addr[r])
            return &piano_rpmh_cache.entries[i];
    return NULL;
}

static uint32_t ctrl_word(unsigned first_tcs, uint32_t addr_wanted)
{
    for (unsigned t = first_tcs; t < first_tcs + 2; ++t) {
        uint32_t mask = *reg_at(piano_rpmh_tcs_off(t, PIANO_RSC_TCS_CMD_ENABLE));
        for (unsigned c = 0; c < PIANO_RPMH_MAX_NCPT; ++c)
            if ((mask & (1u << c)) && *reg_at(piano_rpmh_tcs_cmd_off(t, c, PIANO_RSC_TCS_CMD_ADDR)) == addr_wanted)
                return *reg_at(piano_rpmh_tcs_cmd_off(t, c, PIANO_RSC_TCS_CMD_DATA)) & ~PIANO_BCM_COMMIT_BIT;
    }
    return UINT32_MAX;
}

static bool flush(void)
{
    boolean_t old = ml_set_interrupts_enabled(false);
    bool ok = piano_rpmh_suspend_begin();
    if (ok) {
        assert(sm8750_rpmh_drv2_owner);
        piano_rpmh_suspend_end();
    }
    assert(!sm8750_rpmh_drv2_owner && !irqs_enabled);
    ml_set_interrupts_enabled(old);
    return ok;
}

static void managed_and_raw_requests(void)
{
    struct piano_bw_votes gpu = floors(8);
    assert(piano_rpmh_set_bw(PIANO_BW_GPU_HOST, &gpu) == KERN_SUCCESS);
    assert(active[BW_MM0] == PIANO_BCM_TCS_CMD(0, 1, 5, 12));
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 8));
    assert(entry(BW_ACV)->sleep_val == PIANO_BCM_TCS_CMD(1, 1, 0, 1));
    assert(!entry(BW_MM0));
    assert(flush());
    assert(ctrl_word(PIANO_RPMH_SLEEP_TCS_BASE, addr[BW_ACV]) == PIANO_BCM_TCS_CMD(0, 1, 0, 1));
    assert(ctrl_word(PIANO_RPMH_WAKE_TCS_BASE, addr[BW_ACV]) == PIANO_BCM_TCS_CMD(0, 1, 0, 1));
    assert(ctrl_word(PIANO_RPMH_WAKE_TCS_BASE, addr[BW_MC0]) == active[BW_MC0]);
    assert(ctrl_word(PIANO_RPMH_SLEEP_TCS_BASE, addr[BW_MC0]) == 0);

    unsigned before = triggers;
    const struct piano_rpmh_cmd overlap[] = {
        { MM1_ADDR, 1, 1 }, { addr[BW_MC0], 0, 1 }
    };
    for (unsigned state = 0; state <= PIANO_RPMH_STATE_SLEEP; ++state)
        assert(piano_rpmh_write_batch(state, overlap, 2) == KERN_INVALID_ARGUMENT);
    assert(triggers == before);

    // Keep an unrelated raw MM1 transaction outstanding in MM0's VCD.
    const struct piano_rpmh_cmd mm1 = { MM1_ADDR, PIANO_BCM_TCS_CMD(1, 1, 0, 1), 1 };
    struct piano_bw_votes dpu = floors(15);
    dpu.active[BW_MM0].y = 10;
    dpu.active[BW_SH1].y = 1;
    dpu.wake[BW_SH0].y = 2;
    delay_trigger = triggers + 1;
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &mm1, 1) == KERN_OPERATION_TIMED_OUT);
    assert(!raw_mm1 && inflight == 1);
    struct piano_rpmh_cmd off = { MM1_ADDR, PIANO_BCM_TCS_CMD(1, 0, 0, 0), 1 };
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &off, 1) != KERN_SUCCESS);
    assert(!flush());
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &dpu) != KERN_SUCCESS);
    assert(triggers == before + 1);
    complete(0);
    // A late IRQ drains the physical TCS. The failed raw producer still owns its reassertion.
    assert(raw_mm1 == PIANO_BCM_TCS_CMD(0, 1, 0, 1));
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &dpu) != KERN_SUCCESS);
    assert(!flush());
    struct piano_rpmh_cmd incomplete = off;
    incomplete.data &= ~PIANO_BCM_COMMIT_BIT;
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &incomplete, 1) != KERN_SUCCESS);
    incomplete = off;
    incomplete.wait = 0;
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &incomplete, 1) != KERN_SUCCESS);
    assert(triggers == before + 1);
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &off, 1) == KERN_SUCCESS);
    assert(raw_mm1 == 0 && !irq_pending && !*reg_at(PIANO_RPMH_TCS_OFFSET + PIANO_RSC_IRQ_ENABLE));
    assert(triggers == before + 2);
    // An unchanged retransmission after a late completion also rebuilds MM1.
    delay_trigger = triggers + 1;
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &mm1, 1) == KERN_OPERATION_TIMED_OUT);
    complete(0);
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &mm1, 1) == KERN_SUCCESS);
    assert(raw_mm1 == PIANO_BCM_TCS_CMD(0, 1, 0, 1));
    // A failed first DPU takeover cannot discard firmware's inherited SLEEP vote.
    delay_trigger = triggers + 1;
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &dpu) == KERN_OPERATION_TIMED_OUT);
    assert(entry(BW_ACV)->sleep_val == PIANO_BCM_TCS_CMD(1, 1, 0, 1));
    complete(0);
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &dpu) == KERN_SUCCESS);
    assert(entry(BW_ACV)->sleep_val == 0);
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 15));
    assert(entry(BW_SH0)->wake_val == PIANO_BCM_TCS_CMD(0, 1, 0, 8));
    assert(!flush()); // WAKE cannot cover the active scanout until the client changes its vote.
    assert(entry(BW_MM0)->force_pair); // ACTIVE=10, WAKE=SLEEP=0
    memcpy(dpu.wake, dpu.active, sizeof(dpu.wake));
    dpu.wake[BW_SH0].y = 20;
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &dpu) == KERN_SUCCESS);
    assert(flush());

    // A held transfer may complete physically after the caller sees failure.
    // Compare both the live wire and the whole published W/S cache across that boundary.
    struct piano_rpmh_cache saved = piano_rpmh_cache;
    struct piano_bw_votes next = dpu;
    next.active[BW_SH0].y = 33;
    next.wake[BW_SH0].y = 40;
    delay_trigger = triggers + 1;
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &next) == KERN_OPERATION_TIMED_OUT);
    assert(!memcmp(&saved, &piano_rpmh_cache, sizeof(saved)));
    assert(!flush());
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 15));
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &next) != KERN_SUCCESS);
    complete(0);
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 33));
    assert(!flush());
    // A different valid request reconciles physical state to the published DPU floor.
    assert(piano_rpmh_set_bw(PIANO_BW_GPU_HOST, &gpu) == KERN_SUCCESS);
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 15));
    assert(entry(BW_SH0)->wake_val == PIANO_BCM_TCS_CMD(0, 1, 0, 20));
    assert(flush());

    // Reject a paired SLEEP/WAKE image that cannot fit before touching the hardware.
    piano_rpmh_ncpt = 1;
    before = triggers;
    saved = piano_rpmh_cache;
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &next) == KERN_RESOURCE_SHORTAGE);
    assert(triggers == before && !memcmp(&saved, &piano_rpmh_cache, sizeof(saved)));
    piano_rpmh_ncpt = 16;
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &next) == KERN_SUCCESS);
    // Lose a write to a nonempty hardware mask. A failed flush must permit
    // a clean retry and keep the published cache marked dirty in between.
    ignore_write = piano_rpmh_tcs_off(PIANO_RPMH_WAKE_TCS_BASE, PIANO_RSC_TCS_CMD_ENABLE);
    assert(*reg_at(ignore_write));
    assert(!flush() && piano_rpmh_cache.dirty);
    ignore_write = UINT32_MAX;
    assert(flush() && !piano_rpmh_cache.dirty);
    assert(ctrl_word(PIANO_RPMH_WAKE_TCS_BASE, addr[BW_SH0]) == PIANO_BCM_TCS_CMD(0, 1, 0, 40));

    // Firmware consumes the WAKE commands. Reassert the distinct ACTIVE floor on resume.
    boolean_t old = ml_set_interrupts_enabled(false);
    assert(piano_rpmh_suspend_begin());
    assert(!piano_rpmh_suspend_begin()); // another owner cannot join the frozen interval
    before = triggers;
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &next) == KERN_OPERATION_TIMED_OUT);
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, &mm1, 1) == KERN_RESOURCE_SHORTAGE);
    assert(triggers == before && !irqs_enabled);
    active[BW_SH0] = ctrl_word(PIANO_RPMH_WAKE_TCS_BASE, addr[BW_SH0]);
    piano_rpmh_suspend_end();
    ml_set_interrupts_enabled(old);
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 33));
    assert(irqs_enabled && !sm8750_rpmh_drv2_owner);

    // A timeout on resume releases the owner while holding off any further collapse.
    old = ml_set_interrupts_enabled(false);
    assert(piano_rpmh_suspend_begin());
    active[BW_SH0] = ctrl_word(PIANO_RPMH_WAKE_TCS_BASE, addr[BW_SH0]);
    delay_trigger = triggers + 1;
    piano_rpmh_suspend_end();
    ml_set_interrupts_enabled(old);
    assert(inflight && !sm8750_rpmh_drv2_owner);
    assert(!flush());
    complete(0);
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &next) == KERN_SUCCESS);
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 33));
    assert(flush());

    struct piano_bw_votes clear = { 0 };
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &clear) == KERN_SUCCESS);
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 8));
    assert(raw_mm1 == PIANO_BCM_TCS_CMD(0, 1, 0, 1));
}

static void late_arc(void)
{
    const struct piano_rpmh_cmd lower[] = { { 0x30000, 1, 1 }, { 0x30004, 1, 1 } };
    const struct piano_rpmh_cmd restore[] = { { 0x30004, 5, 1 }, { 0x30000, 4, 1 } };
    uint32_t *enable = reg_at(PIANO_RPMH_TCS_OFFSET + PIANO_RSC_IRQ_ENABLE);
    *enable = 1u << 2;
    delay_trigger = 1;
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, lower, 2) == KERN_OPERATION_TIMED_OUT);
    assert(inflight == 1 && !flush());
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, restore, 2) == KERN_RESOURCE_SHORTAGE);
    assert(triggers == 1 && inflight == 1);
    assert(piano_rpmh_write(PIANO_RPMH_STATE_ACTIVE, 0x30008, 3) == KERN_SUCCESS);
    complete(0);

    // The ACK is consumed, but a failed mask restore still holds this physical slot.
    ignore_irq_enable_value = 1u << 2;
    assert(!flush() && !irq_pending && *enable == 5);
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, restore, 2) == KERN_RESOURCE_SHORTAGE);
    assert(triggers == 2);
    ignore_irq_enable_value = UINT32_MAX;
    assert(flush() && *enable == 4); // pure ARC needs no VCD reassertion to suspend
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, restore, 2) == KERN_SUCCESS);

    // W1C may become visible between retries after a stale or faulting first read.
    for (unsigned fault = 0; fault < 2; ++fault) {
        delay_trigger = triggers + 1;
        assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, lower, 2) == KERN_OPERATION_TIMED_OUT);
        complete(0);
        defer_clear = true;
        fault_clear_read = fault;
        assert(!flush() && deferred_clear == 1 && irq_pending == 1 && *enable == 4);
        assert(!flush() && piano_rpmh_tcs_stuck[0]); // masked status cannot prove W1C
        irq_pending &= ~deferred_clear;
        deferred_clear = 0;
        defer_clear = fault_clear_read = false;
        *enable |= 2; // an unrelated IRQ became enabled between retries
        ignore_irq_enable_value = 6;
        assert(!flush() && *enable == 7 && piano_rpmh_tcs_stuck[0]);
        ignore_irq_enable_value = UINT32_MAX;
        assert(flush() && *enable == 6 && !piano_rpmh_tcs_stuck[0]);
        *enable = 4;
    }

    // A subsequent raw request can also reclaim the late slot without a suspend.
    delay_trigger = triggers + 1;
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, lower, 2) == KERN_OPERATION_TIMED_OUT);
    complete(0);
    assert(piano_rpmh_write_batch(PIANO_RPMH_STATE_ACTIVE, restore, 2) == KERN_SUCCESS);
    assert(!irq_pending && *enable == 4 && !piano_rpmh_tcs_stuck[0]);
    assert(*reg_at(piano_rpmh_tcs_cmd_off(0, 0, PIANO_RSC_TCS_CMD_ADDR)) == restore[0].addr);
    assert(*reg_at(piano_rpmh_tcs_cmd_off(0, 1, PIANO_RSC_TCS_CMD_DATA)) == restore[1].data);
}

static void adsp_capacity(void)
{
    cmddb.db.hdr.header[1] = (struct piano_cmddb_rsc_hdr){
        .slv_id = PIANO_CMD_DB_SLV_ARC, .cnt = 2,
        .header_offset = sizeof(cmddb.db.entry) + sizeof(cmddb.db.aux)
    };
    const uint32_t proxy[] = { 0x30010, 0x30014 };
    const char *names[] = { "lcx.lvl", "lmx.lvl" };
    for (unsigned i = 0; i < 2; ++i) {
        strcpy((char *)cmddb.db.arc[i].id, names[i]);
        cmddb.db.arc[i].addr = proxy[i];
    }
    *reg_at(PIANO_RSC_DRV_PRNT_CHLD_CFG) = 3u << PIANO_RSC_NCPT_SHIFT;
    struct piano_bw_votes gpu = floors(8);
    assert(piano_rpmh_set_bw(PIANO_BW_GPU_HOST, &gpu) == KERN_SUCCESS);
    assert(piano_rpmh_write(PIANO_RPMH_STATE_ACTIVE, MM1_ADDR, PIANO_BCM_TCS_CMD(1, 1, 0, 1)) == KERN_SUCCESS);
    assert(flush() && piano_rpmh_last_sleep_cmds == 4);
    assert(ctrl_word(PIANO_RPMH_SLEEP_TCS_BASE, proxy[0]) == UINT32_MAX);
    assert(ctrl_word(PIANO_RPMH_SLEEP_TCS_BASE, proxy[1]) == UINT32_MAX);

    // The two latent withdrawals exactly fill SLEEP. Both managed and raw admission
    // must preserve those slots before sending an AMC or publishing a new cache.
    unsigned before = triggers;
    struct piano_bw_votes dpu = gpu;
    dpu.active[BW_SH1].y = dpu.wake[BW_SH1].y = 1;
    struct piano_rpmh_cache saved = piano_rpmh_cache;
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &dpu) == KERN_RESOURCE_SHORTAGE);
    assert(!memcmp(&saved, &piano_rpmh_cache, sizeof(saved)));
    assert(piano_rpmh_write(PIANO_RPMH_STATE_SLEEP, 0x30018, 0) == KERN_SUCCESS);
    saved = piano_rpmh_cache;
    assert(piano_rpmh_write(PIANO_RPMH_STATE_ACTIVE, 0x30018, 1) == KERN_RESOURCE_SHORTAGE);
    assert(triggers == before && !memcmp(&saved, &piano_rpmh_cache, sizeof(saved)));
    piano_rpmh_adsp_handover();
    assert(flush() && piano_rpmh_last_sleep_cmds == 6 && piano_rpmh_last_wake_cmds == 4);
    assert(ctrl_word(PIANO_RPMH_SLEEP_TCS_BASE, proxy[0]) == 0);
    assert(ctrl_word(PIANO_RPMH_SLEEP_TCS_BASE, proxy[1]) == 0);
    assert(ctrl_word(PIANO_RPMH_WAKE_TCS_BASE, proxy[0]) == UINT32_MAX);
}

static void first_adoption(void)
{
    struct piano_bw_votes gpu = floors(8);
    struct piano_bw_votes dpu = floors(30);
    // The 3-resource takeover spans two physical TCS triggers. SH0 and MC0
    // commit before ACV times out; the incomplete logical slot stays unpublished.
    *reg_at(PIANO_RSC_DRV_PRNT_CHLD_CFG) = 2u << PIANO_RSC_NCPT_SHIFT;
    delay_trigger = 2;
    assert(piano_rpmh_set_bw(PIANO_BW_GPU_HOST, &gpu) == KERN_OPERATION_TIMED_OUT);
    assert(triggers == 2 && !piano_bw.state.ready && !flush());
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 8));
    assert(active[BW_MC0] == PIANO_BCM_TCS_CMD(0, 1, 0, 8));
    assert(!active[BW_ACV] && entry(BW_SH0)->wake_val == PIANO_BCM_TCS_CMD(0, 1, 1, 1));
    complete(0);
    unsigned before = triggers;
    assert(piano_rpmh_set_bw(PIANO_BW_DPU, &dpu) != KERN_SUCCESS);
    assert(triggers == before && !entry(BW_MM0));
    assert(piano_rpmh_set_bw(PIANO_BW_GPU_HOST, &gpu) == KERN_SUCCESS);
    assert(active[BW_SH0] == PIANO_BCM_TCS_CMD(0, 1, 0, 8));
    assert(active[BW_MM0] == PIANO_BCM_TCS_CMD(0, 1, 5, 12));
    assert(flush());
}

#ifdef PIANO_RPMH_MM_VOTES
#include "test_rpmh_bw_media.inc"
#endif

int main(int argc, char **argv)
{
    boot();
#ifdef PIANO_RPMH_MM_VOTES
    if (argc == 2 && !strcmp(argv[1], "camera-mm1-release")) {
        camera_mm1_release();
        puts("Camera MM1 producer and DRV2 owner integration passed");
        return 0;
    }
#endif
    if (argc == 2 && !strcmp(argv[1], "late-arc"))
        late_arc();
    else if (argc == 2 && !strcmp(argv[1], "adsp-capacity"))
        adsp_capacity();
    else if (argc == 2 && !strcmp(argv[1], "first-adoption"))
        first_adoption();
    else
        managed_and_raw_requests();
    puts("RPMh bandwidth owner integration passed");
    return 0;
}
