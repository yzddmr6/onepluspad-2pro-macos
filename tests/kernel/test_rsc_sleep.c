/* SPDX-License-Identifier: APSL-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "piano_rsc_sleep.h"

/* ---- Mock LLCC OR-broadcast TRP_ATTR window ---- */
struct mock_llcc {
	uint32_t regs[0x400 / 4];
	unsigned writes;
	uint32_t fail_write_off;
	bool saw_bad_off;
};

static uint32_t llcc_rd32(void *c, uint32_t off)
{
	struct mock_llcc *m = (struct mock_llcc *)c;
	assert((off & 3u) == 0u && off < sizeof(m->regs));
	return m->regs[off >> 2];
}

static void llcc_wr32(void *c, uint32_t off, uint32_t v)
{
	struct mock_llcc *m = (struct mock_llcc *)c;
	assert((off & 3u) == 0u && off < sizeof(m->regs));
	if (off != PIANO_LLCC_A0 && off != PIANO_LLCC_A1 && off != PIANO_LLCC_A2 && off != PIANO_LLCC_A3)
		m->saw_bad_off = true;
	m->writes++;
	if (m->fail_write_off != 0u && off == m->fail_write_off)
		return;
	m->regs[off >> 2] = v;
}

static void test_llcc_or_reservation(void)
{
	struct mock_llcc m = { 0 };
	m.regs[PIANO_LLCC_A0 >> 2] = 0u;
	m.regs[PIANO_LLCC_A1 >> 2] = 0x7FFFFFFFu;
	struct piano_rsc_io io = { .ctx = &m, .rd32 = llcc_rd32, .wr32 = llcc_wr32 };
	struct piano_llcc_res r;

	/* 1. Fresh unreserved slice -> programs all 4 attrs via OR broadcast only */
	assert(piano_llcc_island_reserve_or(&io, 0u, &r) == PIANO_LLCC_PROGRAMMED);
	assert(!m.saw_bad_off && m.writes == 4u && r.wrote2 && r.wrote3);
	assert(r.after[0] == PIANO_LLCC_RES_WANT && r.after[1] == 0u);
	assert(r.after[2] == PIANO_LLCC_A2_WANT && r.after[3] == PIANO_LLCC_A3_4BANK);

	/* 2. Already reserved -> idempotent, zero writes */
	m.writes = 0u;
	assert(piano_llcc_island_reserve_or(&io, 0u, &r) == PIANO_LLCC_ALREADY);
	assert(m.writes == 0u && r.after[0] == PIANO_LLCC_RES_WANT && r.after[1] == 0u);

	/* 3. Nonzero ATTR2/ATTR3 preserved (not overwritten) */
	memset(&m, 0, sizeof(m));
	m.regs[PIANO_LLCC_A1 >> 2] = 0x100u;
	m.regs[PIANO_LLCC_A2 >> 2] = 0x1234u;
	m.regs[PIANO_LLCC_A3 >> 2] = 0x5678u;
	assert(piano_llcc_island_reserve_or(&io, 0u, &r) == PIANO_LLCC_PROGRAMMED);
	assert(m.writes == 2u && !r.wrote2 && !r.wrote3);
	assert(r.after[2] == 0x1234u && r.after[3] == 0x5678u);

	/* 4. Active slice (TRP_STATUS bit 0 set) -> refused with zero writes */
	memset(&m, 0, sizeof(m));
	m.regs[PIANO_LLCC_A1 >> 2] = 0x7FFFFFFFu;
	assert(piano_llcc_island_reserve_or(&io, 1u, &r) == PIANO_LLCC_ACTIVE);
	assert(m.writes == 0u);

	/* 5. Readback mismatch -> rolls back ATTR3..ATTR0 to before values */
	memset(&m, 0, sizeof(m));
	m.regs[PIANO_LLCC_A0 >> 2] = 0x11u;
	m.regs[PIANO_LLCC_A1 >> 2] = 0x22u;
	m.fail_write_off = PIANO_LLCC_A3;
	assert(piano_llcc_island_reserve_or(&io, 0u, &r) == PIANO_LLCC_READBACK);
	assert(m.regs[PIANO_LLCC_A0 >> 2] == 0x11u && m.regs[PIANO_LLCC_A1 >> 2] == 0x22u);
	assert(m.regs[PIANO_LLCC_A2 >> 2] == 0u && m.regs[PIANO_LLCC_A3 >> 2] == 0u);
}

/* ---- Mock SM8750 cmd-db image (31 BCMs + ARCs) ---- */
struct mock_cmddb {
	uint8_t buf[0x2000];
	unsigned reads;
};

static uint32_t cmddb_rd32(void *c, uint32_t off)
{
	struct mock_cmddb *db = (struct mock_cmddb *)c;
	/* Enforce strict 4-byte alignment (ARM64 Device-nGnRnE requirement). */
	assert((off & 3u) == 0u && off + 4u <= sizeof(db->buf));
	db->reads++;
	uint32_t v;
	memcpy(&v, db->buf + off, sizeof(v));
	return v;
}

static void put32(uint8_t *buf, uint32_t off, uint32_t v) { memcpy(buf + off, &v, 4u); }
static void put16(uint8_t *buf, uint32_t off, uint16_t v) { memcpy(buf + off, &v, 2u); }

static void build_sm8750_cmddb(struct mock_cmddb *db)
{
	static const struct { const char *name; uint32_t addr; uint8_t vcd; } bcms[31] = {
		{"MC0", 0x50000, 0}, {"MC1", 0x50001*4u - 0xf0000u, 0}, /* placeholder overridden below */
		{"SH0", 0x50004, 1}, {"SH1", 0x50008, 1}, {"SN0", 0x50010, 3}, {"SN2", 0x50018, 3},
		{"SN4", 0x50020, 3}, {"MM0", 0x50028, 4}, {"CN0", 0x50030, 5}, {"QUP1", 0x50044, 8},
		{"ACV", 0x50068, 13}, {"MC2", 0x50070, 0}, {"MC3", 0x50074, 0}, {"MC4", 0x50078, 0},
		{"SH2", 0x5007c, 1}, {"SH3", 0x50080, 1}, {"SH4", 0x50084, 1}, {"SH5", 0x50088, 1},
		{"SN1", 0x5008c, 3}, {"SN3", 0x50090, 3}, {"SN5", 0x50094, 3}, {"MM1", 0x50098, 4},
		{"CN1", 0x5009c, 5}, {"CE0", 0x500a0, 6}, {"IP0", 0x500a4, 7}, {"QUP0", 0x500a8, 8},
		{"QUP2", 0x500ac, 8}, {"CO0", 0x500b0, 9}, {"LP0", 0x500b4, 10}, {"UBW0", 0x500b8, 11},
		{"ALC", 0x500bc, 12},
	};
	memset(db, 0, sizeof(*db));
	put32(db->buf, 0u, 1u);
	put32(db->buf, 4u, PIANO_CMDDB_MAGIC);

	/* rsc_hdr[0]: ARC (3 entries) at hoff=0 */
	put16(db->buf, 8u, PIANO_SLV_ARC);
	put16(db->buf, 10u, 0u);
	put16(db->buf, 12u, 0x400u);
	put16(db->buf, 14u, 3u);
	const char *arc_names[3] = { "cx.lvl", "mx.lvl", "lcx.lvl" };
	const uint32_t arc_addrs[3] = { 0x30000u, 0x30010u, 0x30030u };
	for (unsigned i = 0; i < 3u; i++) {
		uint32_t e = PIANO_CMDDB_DATA + i * 24u;
		memcpy(db->buf + e, arc_names[i], strlen(arc_names[i]));
		put32(db->buf, e + 16u, arc_addrs[i]);
	}

	/* rsc_hdr[1]: BCM (31 entries) at hoff=0x60, aux data at doff=0x500 */
	put16(db->buf, 24u, PIANO_SLV_BCM);
	put16(db->buf, 26u, 0x60u);
	put16(db->buf, 28u, 0x500u);
	put16(db->buf, 30u, 31u);
	for (unsigned i = 0; i < 31u; i++) {
		uint32_t e = PIANO_CMDDB_DATA + 0x60u + i * 24u;
		uint32_t addr = (i == 1u) ? 0x5006Cu : bcms[i].addr;
		memcpy(db->buf + e, bcms[i].name, strlen(bcms[i].name));
		put32(db->buf, e + 16u, addr);
		put16(db->buf, e + 20u, 8u);
		put16(db->buf, e + 22u, (uint16_t)(i * 8u));
		/* 8-byte aux: vcd at byte +6 */
		db->buf[PIANO_CMDDB_DATA + 0x500u + i * 8u + 6u] = bcms[i].vcd;
	}
}

static void test_cmddb_and_policy(void)
{
	struct mock_cmddb db;
	build_sm8750_cmddb(&db);
	struct piano_rsc_io io = { .ctx = &db, .rd32 = cmddb_rd32 };
	struct piano_cmd_db_info info;

	assert(piano_cmd_db_parse(&io, sizeof(db.buf), &info) == 0);
	assert(info.bcm_count == 31u);
	assert(info.cx_addr == 0x30000u && info.mx_addr == 0x30010u);
	assert(strcmp(info.bcm[0].name, "MC0") == 0 && info.bcm[0].vcd == 0u && info.bcm[0].has_aux == 1u);
	assert(strcmp(info.bcm[4].name, "SN0") == 0 && info.bcm[4].vcd == 3u);
	assert(strcmp(info.bcm[10].name, "ACV") == 0 && info.bcm[10].vcd == 13u);
	assert(strcmp(info.bcm[30].name, "ALC") == 0 && info.bcm[30].vcd == 12u);

	/* Corrupt magic / too small / unaligned hoff */
	put32(db.buf, 4u, 0xDEADBEEFu);
	assert(piano_cmd_db_parse(&io, sizeof(db.buf), &info) == -22);
	put32(db.buf, 4u, PIANO_CMDDB_MAGIC);
	assert(piano_cmd_db_parse(&io, 64u, &info) == -22);
	put16(db.buf, 26u, 0x62u);
	assert(piano_cmd_db_parse(&io, sizeof(db.buf), &info) == -22);

	/* Mask bits and mode safety policy */
	assert(piano_rsc_bcm_mask_bit("MC0") == (1u << 0));
	assert(piano_rsc_bcm_mask_bit("SH0") == (1u << 1));
	assert(piano_rsc_bcm_mask_bit("SH1") == (1u << 2));
	assert(piano_rsc_bcm_mask_bit("SN0") == (1u << 3));
	assert(piano_rsc_bcm_mask_bit("SN2") == (1u << 4));
	assert(piano_rsc_bcm_mask_bit("MM0") == (1u << 6));
	assert(piano_rsc_bcm_mask_bit("CN0") == (1u << 7));
	assert(piano_rsc_bcm_mask_bit("QUP1") == (1u << 8));
	assert(piano_rsc_bcm_mask_bit("ACV") == (1u << 9));
	assert(piano_rsc_bcm_mask_bit("CE0") == (1u << 10));

	/* 0x3c7 = MC0|SH0|SH1|MM0|CN0|QUP1 (excludes SN0|SN2) */
	assert((0x3c7u & piano_rsc_bcm_mask_bit("MC0")) != 0u);
	assert((0x3c7u & piano_rsc_bcm_mask_bit("SN0")) == 0u);
	assert((0x3c7u & piano_rsc_bcm_mask_bit("SN2")) == 0u);

	/* Mode gating: default 0 off; mode 2 clamps to 1 without LLCC; mode 3 promotes on run #2 */
	assert(piano_rsc_effective_mode(0u, 0u, true) == 0u);
	assert(piano_rsc_effective_mode(1u, 0u, false) == 1u);
	assert(piano_rsc_effective_mode(2u, 0u, false) == 1u);
	assert(piano_rsc_effective_mode(2u, 0u, true) == 2u);
	assert(piano_rsc_effective_mode(3u, 0u, true) == 1u);
	assert(piano_rsc_effective_mode(3u, 1u, false) == 1u);
	assert(piano_rsc_effective_mode(3u, 1u, true) == 2u);
}

/* ---- Mock APPS RSC DRV-2 v3.0 ---- */
struct mock_rsc {
	uint32_t regs[PIANO_RSC_DRV2_SIZE / 4];
	uint32_t votes_addr[40];
	uint32_t votes_val[40];
	unsigned nvotes;
	bool timeout_active;
	uint32_t timeout_addr;
	uint32_t fail_wr_reg;
	uint32_t sticky_tcs_en;
	unsigned polls;
};

static void rsc_init_v3(struct mock_rsc *m)
{
	memset(m, 0, sizeof(*m));
	m->regs[PIANO_RSC_ID >> 2] = (3u << 16);
	/* ntcs = 8, ncmd = 16 */
	m->regs[PIANO_RSC_CFG >> 2] = (8u << 12) | (16u << 27);
	for (uint32_t t = 0; t < 8u; t++)
		m->regs[piano_rsc_treg(t, PIANO_RSC_T_ST) >> 2] = 1u;
}

static void rsc_set_vote(struct mock_rsc *m, uint32_t addr, uint32_t val)
{
	assert(m->nvotes < 40u);
	m->votes_addr[m->nvotes] = addr;
	m->votes_val[m->nvotes] = val;
	m->nvotes++;
}

static uint32_t rsc_rd32(void *c, uint32_t off)
{
	struct mock_rsc *m = (struct mock_rsc *)c;
	assert((off & 3u) == 0u && off < PIANO_RSC_DRV2_SIZE);
	return m->regs[off >> 2];
}

static void rsc_wr32(void *c, uint32_t off, uint32_t v)
{
	struct mock_rsc *m = (struct mock_rsc *)c;
	assert((off & 3u) == 0u && off < PIANO_RSC_DRV2_SIZE);
	if (m->fail_wr_reg != 0u && off == m->fail_wr_reg)
		return;
	if (off == PIANO_RSC_IRQ_CLR) {
		m->regs[PIANO_RSC_IRQ_ST >> 2] &= ~v;
		return;
	}
	if (m->sticky_tcs_en != 0u && off == m->sticky_tcs_en && v == 0u)
		return;
	m->regs[off >> 2] = v;

	/* Detect AMC trigger on active TCS 0..2 */
	for (uint32_t t = 0; t < 3u; t++) {
		if (off == piano_rsc_treg(t, PIANO_RSC_T_CTL) && (v & PIANO_RSC_AMC_TRIG)) {
			assert((m->regs[PIANO_RSC_IRQ_EN >> 2] & (1u << t)) != 0u);
			assert(m->regs[piano_rsc_creg(t, PIANO_RSC_C_MSG, 0u) >> 2] == PIANO_RSC_MSG_RD);
			uint32_t addr = m->regs[piano_rsc_creg(t, PIANO_RSC_C_ADDR, 0u) >> 2];
			if (m->timeout_active || (m->timeout_addr != 0u && addr == m->timeout_addr))
				return;
			uint32_t reply = 0u;
			for (unsigned i = 0; i < m->nvotes; i++)
				if (m->votes_addr[i] == addr) { reply = m->votes_val[i]; break; }
			m->regs[piano_rsc_creg(t, PIANO_RSC_C_RESP, 0u) >> 2] = reply;
			m->regs[PIANO_RSC_IRQ_ST >> 2] |= (1u << t);
		}
	}
}

static void rsc_delay(void *c, uint32_t us)
{
	struct mock_rsc *m = (struct mock_rsc *)c;
	assert(us == PIANO_RSC_POLL_US);
	m->polls++;
}

static void test_plan_vcd_and_spillover(void)
{
	struct piano_rsc_inputs in = { .mode = 1u, .ncmd = 16u };
	const struct { uint32_t addr, vote; uint8_t vcd; } items[8] = {
		{0x50044u, 0x20004001u, 8u}, /* QUP1 */
		{0x50010u, 0x213c44f0u, 3u}, /* SN0 */
		{0x50000u, 0x2f22bc8au, 0u}, /* MC0 */
		{0x50004u, 0x2f22bc8au, 1u}, /* SH0 */
		{0x50018u, 0x213c44f0u, 3u}, /* SN2 */
		{0x50028u, 0x22e6109fu, 4u}, /* MM0 */
		{0x50008u, 0x20000001u, 1u}, /* SH1 */
		{0x50030u, 0x20000001u, 5u}, /* CN0 */
	};
	in.bcm_count = 8u;
	for (unsigned i = 0; i < 8u; i++) {
		in.bcm_addr[i] = items[i].addr;
		in.bcm_vote[i] = items[i].vote;
		in.bcm_vcd[i] = items[i].vcd;
	}
	struct piano_rsc_plan plan;
	assert(piano_rsc_plan_build(&in, &plan) == 0);
	assert(plan.wake.n == 8u && plan.sleep.n == 8u);

	/* Wake order: MC0(v0), SH1->SH0(v1), CN0(v5), SN2->SN0(v3), MM0(v4), QUP1(v8) */
	const uint32_t expect_wake[8] = { 0x50000u, 0x50008u, 0x50004u, 0x50030u, 0x50018u, 0x50010u, 0x50028u, 0x50044u };
	const bool expect_wake_commit[8] = { true, false, true, true, false, true, true, true };
	for (unsigned i = 0; i < 8u; i++) {
		assert(plan.wake.cmd[i].addr == expect_wake[i]);
		assert(((plan.wake.cmd[i].data & PIANO_RSC_COMMIT) != 0u) == expect_wake_commit[i]);
		assert(plan.wake.cmd[i].msgid == (expect_wake_commit[i] ? PIANO_RSC_MSG_WR_R : PIANO_RSC_MSG_WR));
	}

	/* Sleep order: reverse VCD groups: QUP1, MM0, SN2->SN0, CN0, SH1->SH0, MC0 */
	const uint32_t expect_sleep[8] = { 0x50044u, 0x50028u, 0x50018u, 0x50010u, 0x50030u, 0x50008u, 0x50004u, 0x50000u };
	const bool expect_sleep_commit[8] = { true, true, false, true, true, false, true, true };
	for (unsigned i = 0; i < 8u; i++) {
		assert(plan.sleep.cmd[i].addr == expect_sleep[i]);
		assert(plan.sleep.cmd[i].data == (expect_sleep_commit[i] ? PIANO_RSC_COMMIT : 0u));
		assert(plan.sleep.cmd[i].msgid == PIANO_RSC_MSG_WR);
	}

	/* Mode 2: sleep drops BCMs then cx->mx; wake MUST raise mx->cx (WAIT_FOR_CMPL) BEFORE restoring BCMs */
	in.mode = 2u; in.cx_addr = 0x30000u; in.mx_addr = 0x30010u; in.cx_lvl = 6u; in.mx_lvl = 5u;
	assert(piano_rsc_plan_build(&in, &plan) == 0);
	assert(plan.sleep.n == 10u && plan.wake.n == 10u);
	assert(plan.sleep.cmd[8].addr == 0x30000u && plan.sleep.cmd[8].data == 0u);
	assert(plan.sleep.cmd[9].addr == 0x30010u && plan.sleep.cmd[9].data == 0u);
	assert(plan.wake.cmd[0].addr == 0x30010u && plan.wake.cmd[0].data == 5u && plan.wake.cmd[0].msgid == PIANO_RSC_MSG_WR_R);
	assert(plan.wake.cmd[1].addr == 0x30000u && plan.wake.cmd[1].data == 6u && plan.wake.cmd[1].msgid == PIANO_RSC_MSG_WR_R);
	for (unsigned i = 0; i < 8u; i++) {
		assert(plan.wake.cmd[2u + i].addr == expect_wake[i]);
		assert(((plan.wake.cmd[2u + i].data & PIANO_RSC_COMMIT) != 0u) == expect_wake_commit[i]);
		assert(plan.wake.cmd[2u + i].msgid == (expect_wake_commit[i] ? PIANO_RSC_MSG_WR_R : PIANO_RSC_MSG_WR));
	}

	/* Mode 2 with pre-dropped ARC votes (cx=0, mx=0 as after PianoA830 PreSleep): skips ARC, emits all BCMs cleanly */
	in.cx_lvl = 0u; in.mx_lvl = 0u;
	assert(piano_rsc_plan_build(&in, &plan) == 0);
	assert(plan.sleep.n == 8u && plan.wake.n == 8u);
	assert(plan.wake.cmd[0].addr == expect_wake[0] && plan.sleep.cmd[0].addr == expect_sleep[0]);

	/* Mode 2 half-zero: only cx nonzero -> wake [cx -> BCMs], sleep [BCMs -> cx=0] */
	in.cx_lvl = 6u; in.mx_lvl = 0u;
	assert(piano_rsc_plan_build(&in, &plan) == 0);
	assert(plan.sleep.n == 9u && plan.wake.n == 9u);
	assert(plan.wake.cmd[0].addr == 0x30000u && plan.wake.cmd[0].data == 6u && plan.wake.cmd[1].addr == expect_wake[0]);
	assert(plan.sleep.cmd[8].addr == 0x30000u && plan.sleep.cmd[8].data == 0u);

	/* Mode 2 half-zero: only mx nonzero -> wake [mx -> BCMs], sleep [BCMs -> mx=0] */
	in.cx_lvl = 0u; in.mx_lvl = 5u;
	assert(piano_rsc_plan_build(&in, &plan) == 0);
	assert(plan.sleep.n == 9u && plan.wake.n == 9u);
	assert(plan.wake.cmd[0].addr == 0x30010u && plan.wake.cmd[0].data == 5u && plan.wake.cmd[1].addr == expect_wake[0]);
	assert(plan.sleep.cmd[8].addr == 0x30010u && plan.sleep.cmd[8].data == 0u);

	/* Invalid mode 2 ARC arguments still rejected (>0xFF, bad addr when nonzero, cx==mx when both nonzero) */
	in.cx_lvl = 0x100u; in.mx_lvl = 5u;
	assert(piano_rsc_plan_build(&in, &plan) == -22);
	in.cx_lvl = 6u; in.mx_lvl = 0u; in.cx_addr = 0x50000u;
	assert(piano_rsc_plan_build(&in, &plan) == -22);
	in.cx_addr = 0x30000u; in.mx_lvl = 5u; in.mx_addr = in.cx_addr;
	assert(piano_rsc_plan_build(&in, &plan) == -22);

	/* Multi-TCS spillover (> 16 commands across TCS3+4 and TCS5+6) */
	memset(&in, 0, sizeof(in));
	in.mode = 2u; in.ncmd = 16u; in.bcm_count = 20u;
	in.cx_addr = 0x30000u; in.mx_addr = 0x30010u; in.cx_lvl = 6u; in.mx_lvl = 6u;
	for (unsigned i = 0; i < 20u; i++) {
		in.bcm_addr[i] = 0x50000u + i * 4u;
		in.bcm_vote[i] = 0x20000001u;
		in.bcm_vcd[i] = 0u; /* all same VCD -> boundary commit at index 15 */
	}
	assert(piano_rsc_plan_build(&in, &plan) == 0);
	assert(plan.sleep.n == 22u && plan.wake.n == 22u);
	assert((plan.wake.cmd[15].data & PIANO_RSC_COMMIT) != 0u && plan.wake.cmd[15].msgid == PIANO_RSC_MSG_WR_R);
	assert((plan.sleep.cmd[15].data & PIANO_RSC_COMMIT) != 0u);
}

static void test_active_read_and_program_rollback(void)
{
	struct mock_rsc m;
	rsc_init_v3(&m);
	rsc_set_vote(&m, 0x50000u, 0x2f22bc8au);
	/* Keep another TCS's IRQ bit enabled to verify preservation */
	m.regs[PIANO_RSC_IRQ_EN >> 2] = (1u << 2);
	/* Mark TCS0 busy so TCS1 is picked */
	m.regs[piano_rsc_treg(0u, PIANO_RSC_T_EN) >> 2] = 1u;

	struct piano_rsc_io io = { .ctx = &m, .rd32 = rsc_rd32, .wr32 = rsc_wr32, .delay_us = rsc_delay };
	uint32_t v = 0u;
	assert(piano_rsc_read_active(&io, 0x50000u, &v) == 0 && v == 0x2f22bc8au);
	assert(m.regs[PIANO_RSC_IRQ_EN >> 2] == (1u << 2));
	assert(m.regs[piano_rsc_treg(1u, PIANO_RSC_T_EN) >> 2] == 0u);
	assert(m.regs[piano_rsc_treg(1u, PIANO_RSC_T_CTL) >> 2] == 0u);

	/* Timeout cleans up TCS1 (CTL/EN/WAIT=0, IRQ_CLR, IRQ_EN restored) so subsequent reads still succeed */
	m.timeout_active = true;
	assert(piano_rsc_read_active(&io, 0x50000u, &v) == -110);
	assert(m.regs[PIANO_RSC_IRQ_EN >> 2] == (1u << 2));
	assert(m.regs[piano_rsc_treg(1u, PIANO_RSC_T_CTL) >> 2] == 0u);
	assert(m.regs[piano_rsc_treg(1u, PIANO_RSC_T_EN) >> 2] == 0u);
	assert(m.regs[piano_rsc_treg(1u, PIANO_RSC_T_WAIT) >> 2] == 0u);
	m.timeout_active = false;
	assert(piano_rsc_read_active(&io, 0x50000u, &v) == 0 && v == 0x2f22bc8au);

	/* Program readback failure rolls back all TCS3-6 */
	rsc_init_v3(&m);
	struct piano_rsc_inputs in = { .mode = 1u, .ncmd = 16u, .bcm_count = 2u };
	in.bcm_addr[0] = 0x50000u; in.bcm_vote[0] = 0x20000001u; in.bcm_vcd[0] = 0u;
	in.bcm_addr[1] = 0x50004u; in.bcm_vote[1] = 0x20000001u; in.bcm_vcd[1] = 1u;
	struct piano_rsc_plan plan;
	assert(piano_rsc_plan_build(&in, &plan) == 0);
	m.fail_wr_reg = piano_rsc_treg(5u, PIANO_RSC_T_EN);
	assert(piano_rsc_program(&io, &plan) == -5);
	for (uint32_t t = 3u; t <= 6u; t++) {
		assert(m.regs[piano_rsc_treg(t, PIANO_RSC_T_EN) >> 2] == 0u);
		assert(m.regs[piano_rsc_treg(t, PIANO_RSC_T_WAIT) >> 2] == 0u);
	}

	/* Busy TCS3 refused without touching */
	m.fail_wr_reg = 0u;
	m.regs[piano_rsc_treg(3u, PIANO_RSC_T_EN) >> 2] = 0x1u;
	assert(piano_rsc_program(&io, &plan) == -16);
	assert(m.regs[piano_rsc_treg(3u, PIANO_RSC_T_EN) >> 2] == 0x1u);

	/* Bad DRV version refused */
	m.regs[piano_rsc_treg(3u, PIANO_RSC_T_EN) >> 2] = 0u;
	m.regs[PIANO_RSC_ID >> 2] = (2u << 16);
	assert(piano_rsc_program(&io, &plan) == -19);
}

static void test_end_to_end_suspend_prepare(void)
{
	struct mock_cmddb db_mem;
	build_sm8750_cmddb(&db_mem);
	struct piano_rsc_io db_io = { .ctx = &db_mem, .rd32 = cmddb_rd32 };
	struct piano_cmd_db_info db;
	assert(piano_cmd_db_parse(&db_io, sizeof(db_mem.buf), &db) == 0);

	struct mock_rsc m;
	rsc_init_v3(&m);
	/* Exact 8 PreSleep held BCMs + cx/mx=0x6 from OPD2413 real-hardware capture */
	rsc_set_vote(&m, 0x50000u, 0x2f22bc8au); /* MC0 */
	rsc_set_vote(&m, 0x50004u, 0x2f22bc8au); /* SH0 */
	rsc_set_vote(&m, 0x50008u, 0x20000001u); /* SH1 */
	rsc_set_vote(&m, 0x50010u, 0x213c44f0u); /* SN0 */
	rsc_set_vote(&m, 0x50018u, 0x213c44f0u); /* SN2 */
	rsc_set_vote(&m, 0x50028u, 0x22e6109fu); /* MM0 */
	rsc_set_vote(&m, 0x50030u, 0x20000001u); /* CN0 */
	rsc_set_vote(&m, 0x50044u, 0x20004001u); /* QUP1 */
	rsc_set_vote(&m, 0x30000u, 0x6u);        /* cx.lvl */
	rsc_set_vote(&m, 0x30010u, 0x6u);        /* mx.lvl */
	struct piano_rsc_io io = { .ctx = &m, .rd32 = rsc_rd32, .wr32 = rsc_wr32, .delay_us = rsc_delay };
	struct piano_rsc_run run;

	/* Pass A: mask=0x3c7 (exclude SN0/SN2) -> matches rsct5d-silent TCS5 wait=0x3d */
	assert(piano_rsc_suspend_prepare(&io, &db, 0x3c7u, 1u, &run) == 0);
	assert(run.programmed && run.held == 8u && run.selected == 6u && run.sleep_n == 6u && run.wake_n == 6u);
	assert(m.regs[piano_rsc_treg(3u, PIANO_RSC_T_EN) >> 2] == 0x3fu);
	assert(m.regs[piano_rsc_treg(3u, PIANO_RSC_T_WAIT) >> 2] == 0u);
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_EN) >> 2] == 0x3fu);
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_WAIT) >> 2] == 0x3du);
	for (uint32_t t = 3u; t <= 6u; t++)
		assert(m.regs[piano_rsc_treg(t, PIANO_RSC_T_CTL) >> 2] == 0u);
	uint32_t en_before[4] = { 0 };
	assert(piano_rsc_invalidate(&io, en_before) == 0u);
	assert(en_before[0] == 0x3fu && en_before[1] == 0u && en_before[2] == 0x3fu && en_before[3] == 0u);

	/* Pass B: mask=0xffffffff, mode=1 (8/8 BCM incl. SN0/SN2) */
	assert(piano_rsc_suspend_prepare(&io, &db, 0xffffffffu, 1u, &run) == 0);
	assert(run.programmed && run.held == 8u && run.selected == 8u && run.sleep_n == 8u && run.wake_n == 8u);
	assert(m.regs[piano_rsc_treg(3u, PIANO_RSC_T_EN) >> 2] == 0xffu);
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_EN) >> 2] == 0xffu);
	/* Wake: MC0(0:W), SH1(1:-), SH0(2:W), CN0(3:W), SN2(4:-), SN0(5:W), MM0(6:W), QUP1(7:W) => 0xED */
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_WAIT) >> 2] == 0xedu);
	assert(piano_rsc_invalidate(&io, NULL) == 0u);

	/* Pass C: mask=0xffffffff, mode=2 (wake: mx->cx first, then 8/8 BCMs) */
	assert(piano_rsc_suspend_prepare(&io, &db, 0xffffffffu, 2u, &run) == 0);
	assert(run.programmed && run.cx_lvl == 6u && run.mx_lvl == 6u && run.sleep_n == 10u && run.wake_n == 10u);
	assert(m.regs[piano_rsc_treg(3u, PIANO_RSC_T_EN) >> 2] == 0x3ffu);
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_EN) >> 2] == 0x3ffu);
	assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, 0u) >> 2] == 0x30010u); /* mx.lvl first */
	assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, 1u) >> 2] == 0x30000u); /* cx.lvl second */
	/* Wake WAIT_FOR_CMPL: mx(0:W), cx(1:W), MC0(2:W), SH1(3:-), SH0(4:W), CN0(5:W), SN2(6:-), SN0(7:W), MM0(8:W), QUP1(9:W) => 0x3B7 */
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_WAIT) >> 2] == 0x3b7u);
	/* Sticky TCS5 enable reported by invalidate */
	m.sticky_tcs_en = piano_rsc_treg(5u, PIANO_RSC_T_EN);
	assert(piano_rsc_invalidate(&io, NULL) == 1u);
	m.sticky_tcs_en = 0u;
	assert(piano_rsc_invalidate(&io, NULL) == 0u);

	/* Pass C2: Wave 5D real scenario — PianoA830 already dropped cx/mx to 0 before Mode 2 runs */
	for (unsigned i = 0; i < m.nvotes; i++)
		if (m.votes_addr[i] == 0x30000u || m.votes_addr[i] == 0x30010u) m.votes_val[i] = 0u;
	assert(piano_rsc_suspend_prepare(&io, &db, 0x3c7u, 2u, &run) == 0);
	assert(run.programmed && run.cx_lvl == 0u && run.mx_lvl == 0u && run.held == 8u && run.selected == 6u && run.sleep_n == 6u && run.wake_n == 6u);
	assert(m.regs[piano_rsc_treg(3u, PIANO_RSC_T_EN) >> 2] == 0x3fu);
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_EN) >> 2] == 0x3fu);
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_WAIT) >> 2] == 0x3du);
	assert(piano_rsc_invalidate(&io, NULL) == 0u);

	/* Pass D: Active TCS timeout mid-probe aborts safely with TCS3-6 untouched */
	m.timeout_addr = 0x50010u;
	assert(piano_rsc_suspend_prepare(&io, &db, 0xffffffffu, 2u, &run) == -110);
	assert(!run.programmed && run.rc == -110);
	for (uint32_t t = 3u; t <= 6u; t++)
		assert(m.regs[piano_rsc_treg(t, PIANO_RSC_T_EN) >> 2] == 0u);
}

static void test_all_arc_parse_and_power_order(void)
{
	/* Build cmd-db with 12 SM8750 *.lvl ARCs + 3 non-level entries (*.tmr / *.e) + 10 BCMs */
	struct mock_cmddb db_mem;
	memset(&db_mem, 0, sizeof(db_mem));
	put32(db_mem.buf, 0u, 1u);
	put32(db_mem.buf, 4u, PIANO_CMDDB_MAGIC);
	static const struct { const char *name; uint32_t addr; } arcs[15] = {
		{"cx.lvl", 0x30000u},   {"cx.tmr", 0x30004u},   {"mx.lvl", 0x30010u},
		{"ebi.lvl", 0x30020u},  {"ebi.tmr", 0x30024u},  {"lcx.lvl", 0x30030u},
		{"lmx.lvl", 0x30040u},  {"gfx.lvl", 0x30050u},  {"mmcx.lvl", 0x30060u},
		{"mss.lvl", 0x30070u},  {"gmxc.lvl", 0x30080u}, {"nsp.lvl", 0x30090u},
		{"mxc.lvl", 0x300a0u},  {"xo.lvl", 0x300b0u},   {"arc.e", 0x300b4u},
	};
	put16(db_mem.buf, 8u, PIANO_SLV_ARC);
	put16(db_mem.buf, 10u, 0u);
	put16(db_mem.buf, 12u, 0x800u);
	put16(db_mem.buf, 14u, 15u);
	for (unsigned i = 0; i < 15u; i++) {
		uint32_t e = PIANO_CMDDB_DATA + i * 24u;
		memcpy(db_mem.buf + e, arcs[i].name, strlen(arcs[i].name));
		put32(db_mem.buf, e + 16u, arcs[i].addr);
	}
	static const struct { const char *name; uint32_t addr; uint8_t vcd; } bcms[10] = {
		{"MC0", 0x50000u, 0u},  {"SH0", 0x50004u, 1u}, {"SH1", 0x50008u, 1u},
		{"SN0", 0x50010u, 3u},  {"SN2", 0x50018u, 3u}, {"MM0", 0x50028u, 4u},
		{"CN0", 0x50030u, 5u},  {"QUP1", 0x50044u, 8u}, {"QUP2", 0x50048u, 8u},
		{"ACV", 0x50068u, 13u},
	};
	put16(db_mem.buf, 24u, PIANO_SLV_BCM);
	put16(db_mem.buf, 26u, 0x200u);
	put16(db_mem.buf, 28u, 0x900u);
	put16(db_mem.buf, 30u, 10u);
	for (unsigned i = 0; i < 10u; i++) {
		uint32_t e = PIANO_CMDDB_DATA + 0x200u + i * 24u;
		memcpy(db_mem.buf + e, bcms[i].name, strlen(bcms[i].name));
		put32(db_mem.buf, e + 16u, bcms[i].addr);
		put16(db_mem.buf, e + 20u, 8u);
		put16(db_mem.buf, e + 22u, (uint16_t)(i * 8u));
		db_mem.buf[PIANO_CMDDB_DATA + 0x900u + i * 8u + 6u] = bcms[i].vcd;
	}
	struct piano_rsc_io db_io = { .ctx = &db_mem, .rd32 = cmddb_rd32 };
	struct piano_cmd_db_info db;
	assert(piano_cmd_db_parse(&db_io, sizeof(db_mem.buf), &db) == 0);
	/* Must capture all 12 *.lvl ARCs and filter out cx.tmr, ebi.tmr, arc.e */
	assert(db.arc_count == 12u && db.cx_addr == 0x30000u && db.mx_addr == 0x30010u && db.bcm_count == 10u);

	struct mock_rsc m;
	rsc_init_v3(&m);
	for (unsigned i = 0; i < 10u; i++) rsc_set_vote(&m, bcms[i].addr, 0x20004001u + i);
	/* 10 non-zero ARCs (cx/mx + mmcx/ebi/xo/mxc/lcx/lmx/gmxc/gfx) -> 10 ARCs + 10 BCMs = 20 cmds (> 16 spillover!) */
	rsc_set_vote(&m, 0x30000u, 0x6u); /* cx */
	rsc_set_vote(&m, 0x30010u, 0x6u); /* mx */
	rsc_set_vote(&m, 0x30020u, 0x3u); /* ebi */
	rsc_set_vote(&m, 0x30030u, 0x4u); /* lcx */
	rsc_set_vote(&m, 0x30040u, 0x5u); /* lmx */
	rsc_set_vote(&m, 0x30050u, 0x2u); /* gfx */
	rsc_set_vote(&m, 0x30060u, 0x7u); /* mmcx */
	rsc_set_vote(&m, 0x30080u, 0x4u); /* gmxc */
	rsc_set_vote(&m, 0x300a0u, 0x8u); /* mxc */
	rsc_set_vote(&m, 0x300b0u, 0x3u); /* xo */
	struct piano_rsc_io io = { .ctx = &m, .rd32 = rsc_rd32, .wr32 = rsc_wr32, .delay_us = rsc_delay };
	struct piano_rsc_run run;

	/* 1a. Explicit arc_mask=0: pure observation-only (scans all 10 held ARCs, withdraws 0 ARCs + 10 BCMs) */
	assert(piano_rsc_suspend_prepare_ex(&io, &db, 0xffffffffu, 0u, 2u, &run) == 0);
	assert(run.programmed && run.arc_held == 10u && run.arc_sel == 0u && run.sleep_n == 10u && run.wake_n == 10u);
	for (unsigned i = 0; i < 10u; i++) {
		assert((m.regs[piano_rsc_creg(3u, PIANO_RSC_C_ADDR, i) >> 2] >> 16) == PIANO_SLV_BCM);
		assert((m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, i) >> 2] >> 16) == PIANO_SLV_BCM);
	}
	assert(piano_rsc_invalidate(&io, NULL) == 0u);

	/* 1b. Default arc_mask=PIANO_RSC_ARC_DEFAULT_MASK (0x3): scans all 10 held ARCs, withdraws only cx+mx */
	assert(piano_rsc_suspend_prepare_ex(&io, &db, 0xffffffffu, PIANO_RSC_ARC_DEFAULT_MASK, 2u, &run) == 0);
	assert(run.programmed && run.arc_held == 10u && run.arc_sel == 2u && run.sleep_n == 12u && run.wake_n == 12u);
	assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, 0u) >> 2] == 0x30010u); /* mx */
	assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, 1u) >> 2] == 0x30000u); /* cx */
	assert(piano_rsc_invalidate(&io, NULL) == 0u);

	/* 2. Full arc_mask=0xffffffff: 20 commands across TCS3+4 (sleep) and TCS5+6 (wake) */
	assert(piano_rsc_suspend_prepare_ex(&io, &db, 0xffffffffu, 0xffffffffu, 2u, &run) == 0);
	assert(run.programmed && run.arc_held == 10u && run.arc_sel == 10u && run.sleep_n == 20u && run.wake_n == 20u);
	assert(m.regs[piano_rsc_treg(3u, PIANO_RSC_T_EN) >> 2] == 0xFFFFu);
	assert(m.regs[piano_rsc_treg(4u, PIANO_RSC_T_EN) >> 2] == 0x000Fu);
	assert(m.regs[piano_rsc_treg(5u, PIANO_RSC_T_EN) >> 2] == 0xFFFFu);
	assert(m.regs[piano_rsc_treg(6u, PIANO_RSC_T_EN) >> 2] == 0x000Fu);
	/* Verify exact WAKE power-rail order in TCS5 slots 0..9: xo -> mx,lmx,gmxc,mxc -> cx,lcx -> mmcx -> ebi -> gfx */
	static const uint32_t want_wake_arc[10] = {
		0x300b0u, /* xo (rank 0) */
		0x30010u, 0x30040u, 0x30080u, 0x300a0u, /* mx, lmx, gmxc, mxc (rank 1, addr order) */
		0x30000u, 0x30030u, /* cx, lcx (rank 2) */
		0x30060u, /* mmcx (rank 3) */
		0x30020u, /* ebi (rank 4) */
		0x30050u, /* gfx (rank 5) */
	};
	for (unsigned i = 0; i < 10u; i++) {
		assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, i) >> 2] == want_wake_arc[i]);
		assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_MSG, i) >> 2] == PIANO_RSC_MSG_WR_R);
	}
	/* Wake TCS5 slot 15 (spillover boundary) MUST have COMMIT + WAIT_FOR_CMPL */
	assert((m.regs[piano_rsc_creg(5u, PIANO_RSC_C_DATA, 15u) >> 2] & PIANO_RSC_COMMIT) != 0u);
	assert((m.regs[piano_rsc_treg(5u, PIANO_RSC_T_WAIT) >> 2] & (1u << 15)) != 0u);
	/* Verify exact SLEEP reverse power-rail order in TCS3 slots 10..15 + TCS4 slots 0..3: gfx -> ebi -> ... -> xo */
	for (unsigned i = 0; i < 10u; i++) {
		unsigned pos = 10u + i;
		uint32_t tcs = (pos < 16u) ? 3u : 4u, slot = pos % 16u;
		assert(m.regs[piano_rsc_creg(tcs, PIANO_RSC_C_ADDR, slot) >> 2] == want_wake_arc[9u - i]);
		assert(m.regs[piano_rsc_creg(tcs, PIANO_RSC_C_DATA, slot) >> 2] == 0u);
		assert(m.regs[piano_rsc_creg(tcs, PIANO_RSC_C_MSG, slot) >> 2] == PIANO_RSC_MSG_WR);
	}
	assert(piano_rsc_invalidate(&io, NULL) == 0u);

	/* 3. Selective arc_mask = mmcx|ebi|xo (bits 2,3,4 = 0x1c) -> only those 3 in xo->mmcx->ebi wake order */
	assert(piano_rsc_suspend_prepare_ex(&io, &db, 0xffffffffu, 0x1cu, 2u, &run) == 0);
	assert(run.programmed && run.arc_held == 10u && run.arc_sel == 3u && run.wake_n == 13u);
	assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, 0u) >> 2] == 0x300b0u); /* xo */
	assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, 1u) >> 2] == 0x30060u); /* mmcx */
	assert(m.regs[piano_rsc_creg(5u, PIANO_RSC_C_ADDR, 2u) >> 2] == 0x30020u); /* ebi */
	assert(m.regs[piano_rsc_creg(3u, PIANO_RSC_C_ADDR, 10u) >> 2] == 0x30020u); /* ebi first off */
	assert(m.regs[piano_rsc_creg(3u, PIANO_RSC_C_ADDR, 11u) >> 2] == 0x30060u); /* mmcx */
	assert(m.regs[piano_rsc_creg(3u, PIANO_RSC_C_ADDR, 12u) >> 2] == 0x300b0u); /* xo last off */
	assert(piano_rsc_invalidate(&io, NULL) == 0u);

	/* 4. Reject duplicate / invalid ARC entries */
	struct piano_rsc_inputs bad = { .mode = 2u, .ncmd = 16u, .arc_count = 2u,
		.arc_addr = { 0x30060u, 0x30060u }, .arc_lvl = { 1u, 2u }, .arc_rank = { 3u, 3u } };
	struct piano_rsc_plan plan;
	assert(piano_rsc_plan_build(&bad, &plan) == -22);
	bad.arc_addr[1] = 0x30061u;
	assert(piano_rsc_plan_build(&bad, &plan) == -22);
	bad.arc_addr[1] = 0x30020u; bad.arc_lvl[1] = 0x100u;
	assert(piano_rsc_plan_build(&bad, &plan) == -22);
}

/* ---- Mock 2 MiB SMEM for master sleep_stats (apss 631 uncached + adsp 606 cached) ---- */
static uint8_t g_mock_smem[PIANO_SMEM_SIZE];
static uint32_t smem_rd32(void *c, uint32_t off)
{
	const uint8_t *buf = (const uint8_t *)c;
	assert((off & 3u) == 0u && off + 4u <= PIANO_SMEM_SIZE);
	uint32_t v; memcpy(&v, buf + off, 4u); return v;
}

static void test_smem_master_stats(void)
{
	memset(g_mock_smem, 0, sizeof(g_mock_smem));
	/* TOC at 0x1FF000: magic, version=1, num_entries=2 */
	put32(g_mock_smem, PIANO_SMEM_TOC, PIANO_SMEM_TOC_MAGIC);
	put32(g_mock_smem, PIANO_SMEM_TOC + 4u, 1u);
	put32(g_mock_smem, PIANO_SMEM_TOC + 8u, 2u);

	/* Partition 0: global (0xFFFE, 0xFFFE) at 0x1000, size 0x1000, cacheline 64, uncached item 631 (apss) */
	put32(g_mock_smem, PIANO_SMEM_TOC + 32u + 0u, 0x1000u);
	put32(g_mock_smem, PIANO_SMEM_TOC + 32u + 4u, 0x1000u);
	put32(g_mock_smem, PIANO_SMEM_TOC + 32u + 12u, 0xFFFEFFFEu);
	put32(g_mock_smem, PIANO_SMEM_TOC + 32u + 16u, 64u);
	put32(g_mock_smem, 0x1000u, PIANO_SMEM_PRT_MAGIC);
	put32(g_mock_smem, 0x1004u, 0xFFFEFFFEu);
	put32(g_mock_smem, 0x1008u, 0x1000u);
	put32(g_mock_smem, 0x100Cu, 32u + 16u + 32u); /* free_uncached */
	put32(g_mock_smem, 0x1010u, 0x1000u);         /* free_cached */
	put32(g_mock_smem, 0x1020u, (631u << 16) | 0xA5A5u);
	put32(g_mock_smem, 0x1024u, 32u);
	put32(g_mock_smem, 0x1030u + 4u, 293u);       /* count = 293 */
	put32(g_mock_smem, 0x1030u + 8u, 1000u);      /* entered = 1000 */
	put32(g_mock_smem, 0x1030u + 16u, 2000u);     /* exited = 2000 (out) */
	put32(g_mock_smem, 0x1030u + 24u, 549128258u);

	/* Partition 1: APPS-ADSP (host0=2, host1=0 swapped) at 0x2000, size 0x1000, cacheline 64, cached item 606 */
	put32(g_mock_smem, PIANO_SMEM_TOC + 32u + 48u + 0u, 0x2000u);
	put32(g_mock_smem, PIANO_SMEM_TOC + 32u + 48u + 4u, 0x1000u);
	put32(g_mock_smem, PIANO_SMEM_TOC + 32u + 48u + 12u, (0u << 16) | 2u);
	put32(g_mock_smem, PIANO_SMEM_TOC + 32u + 48u + 16u, 64u);
	put32(g_mock_smem, 0x2000u, PIANO_SMEM_PRT_MAGIC);
	put32(g_mock_smem, 0x2004u, (0u << 16) | 2u);
	put32(g_mock_smem, 0x2008u, 0x1000u);
	put32(g_mock_smem, 0x200Cu, 32u);
	put32(g_mock_smem, 0x2010u, 0x1000u - 64u - 64u); /* free_cached below cached entry */
	/* Cached header at 0x2000 + (0x1000 - 64) = 0x2FC0, data size 64 at 0x2F80 */
	put32(g_mock_smem, 0x2FC0u, (606u << 16) | 0xA5A5u);
	put32(g_mock_smem, 0x2FC4u, 64u);
	put32(g_mock_smem, 0x2F80u + 4u, 470u);       /* count = 470 */
	put32(g_mock_smem, 0x2F80u + 8u, 5000u);      /* entered = 5000 (currently IN sleep!) */
	put32(g_mock_smem, 0x2F80u + 16u, 4000u);     /* exited = 4000 < entered */
	put32(g_mock_smem, 0x2F80u + 24u, 100000u);

	struct piano_rsc_io sio = { .ctx = g_mock_smem, .rd32 = smem_rd32 };
	uint32_t ap_off = piano_smem_find_item(&sio, PIANO_SMEM_SIZE, PIANO_SMEM_GLOBAL, PIANO_SMEM_GLOBAL, false, PIANO_SMEM_ITEM_APSS, 32u);
	uint32_t ad_off = piano_smem_find_item(&sio, PIANO_SMEM_SIZE, 0u, PIANO_SMEM_PID_ADSP, true, PIANO_SMEM_ITEM_ADSP, 32u);
	assert(ap_off == 0x1030u && ad_off == 0x2F80u);

	struct piano_smem_stat ap = piano_smem_read_stat(&sio, PIANO_SMEM_SIZE, ap_off, 9000u);
	struct piano_smem_stat ad = piano_smem_read_stat(&sio, PIANO_SMEM_SIZE, ad_off, 9000u);
	assert(ap.ok && ap.count == 293u && ap.acc == 549128258ULL);
	/* ad is currently IN sleep (ent=5000 > ext=4000), so now=9000 adds +4000 ticks */
	assert(ad.ok && ad.count == 470u && ad.acc == 104000ULL);

	/* Corrupt TOC magic / out-of-bounds offset / bad item magic fail safely */
	assert(!piano_smem_read_stat(&sio, PIANO_SMEM_SIZE, PIANO_SMEM_SIZE - 16u, 0u).ok);
	assert(!piano_smem_read_stat(&sio, PIANO_SMEM_SIZE, 0x1032u, 0u).ok);
	put32(g_mock_smem, PIANO_SMEM_TOC, 0xBAD00000u);
	assert(piano_smem_find_item(&sio, PIANO_SMEM_SIZE, PIANO_SMEM_GLOBAL, PIANO_SMEM_GLOBAL, false, PIANO_SMEM_ITEM_APSS, 32u) == 0u);
}

int main(void)
{
	test_llcc_or_reservation();
	test_cmddb_and_policy();
	test_plan_vcd_and_spillover();
	test_active_read_and_program_rollback();
	test_end_to_end_suspend_prepare();
	test_all_arc_parse_and_power_order();
	test_smem_master_stats();
	printf("kernel-rsc-sleep: all 7 host test suites passed\n");
	return 0;
}
