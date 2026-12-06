// SPDX-License-Identifier: APSL-2.0
// Host test for unified SM8750 RPMh cmd-db parsing, sleep/wake cache, ADSP handover gating, and VCD TCS packing.

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "piano_rpmh.h"

struct synthetic_cmddb {
	struct piano_cmddb_header hdr;
	struct piano_cmddb_entry  arcs[8];
	struct piano_cmddb_entry  bcms[24];
	uint8_t                   aux[24 * 8];
};

static void
set_name8(uint8_t dst[8], const char *s)
{
	memset(dst, 0, 8);
	for (size_t i = 0; i < 8 && s[i] != '\0'; i++) {
		dst[i] = (uint8_t)s[i];
	}
}

static uint32_t
plan_count_addr(const struct piano_rpmh_tcs_batch batches[2], uint32_t addr, uint32_t *out_data, bool *out_resp)
{
	uint32_t hits = 0u;
	for (uint32_t b = 0; b < 2u; b++) {
		for (uint32_t c = 0; c < batches[b].count; c++) {
			if (batches[b].cmds[c].addr == addr) {
				if (out_data) *out_data = batches[b].cmds[c].data;
				if (out_resp) *out_resp = batches[b].resp_req[c];
				hits++;
			}
		}
	}
	return hits;
}

static void
test_cmddb_arc_keepalive_and_handover(void)
{
	struct synthetic_cmddb db;
	memset(&db, 0, sizeof(db));
	db.hdr.version = 1u;
	db.hdr.magic[0] = 0xdbu;
	db.hdr.magic[1] = 0x30u;
	db.hdr.magic[2] = 0x03u;
	db.hdr.magic[3] = 0x0cu;

	const char *arc_names[] = { "cx.lvl", "xo.lvl", "nsp2.lvl", "lcx.lvl", "lmx.lvl", "mxa.lvl" };
	db.hdr.header[0].slv_id = PIANO_CMD_DB_SLV_ARC;
	db.hdr.header[0].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, arcs) - sizeof(struct piano_cmddb_header));
	db.hdr.header[0].cnt = 6u;
	for (uint32_t i = 0; i < 6u; i++) {
		set_name8(db.arcs[i].id, arc_names[i]);
		db.arcs[i].addr = 0x30000u + i * 4u;
	}

	const char *bcm_names[] = { "CN0", "MC0", "QUP0", "QUP1", "QUP2", "SH0", "SN0", "SN2" };
	const uint8_t bcm_vcds[] = { 1u, 0u, 2u, 2u, 3u, 4u, 5u, 6u };
	db.hdr.header[1].slv_id = PIANO_CMD_DB_SLV_BCM;
	db.hdr.header[1].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, bcms) - sizeof(struct piano_cmddb_header));
	db.hdr.header[1].data_offset = (uint16_t)(offsetof(struct synthetic_cmddb, aux) - sizeof(struct piano_cmddb_header));
	db.hdr.header[1].cnt = 8u;
	for (uint32_t i = 0; i < 8u; i++) {
		set_name8(db.bcms[i].id, bcm_names[i]);
		db.bcms[i].addr = 0x50000u + i * 4u;
		db.bcms[i].len = 8u;
		db.bcms[i].offset = (uint16_t)(i * 8u);
		db.aux[i * 8u + 6u] = bcm_vcds[i];
	}

	struct piano_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	assert(piano_rpmh_seed_from_cmddb(&cache, &db, sizeof(db)));

	struct piano_rpmh_flush_plan plan;
	assert(piano_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);

	uint32_t data = 0u;
	bool resp = false;
	/* cx.lvl, xo.lvl, nsp2.lvl withdrawn to 0; lcx/lmx blocked before kHandover; mxa excluded. */
	assert(plan_count_addr(plan.sleep, 0x30000u, &data, &resp) == 1u && data == 0u && !resp);
	assert(plan_count_addr(plan.sleep, 0x30004u, &data, &resp) == 1u && data == 0u && !resp);
	assert(plan_count_addr(plan.sleep, 0x30008u, &data, &resp) == 1u && data == 0u && !resp);
	assert(plan_count_addr(plan.sleep, 0x3000Cu, NULL, NULL) == 0u); /* lcx */
	assert(plan_count_addr(plan.sleep, 0x30010u, NULL, NULL) == 0u); /* lmx */
	assert(plan_count_addr(plan.sleep, 0x30014u, NULL, NULL) == 0u); /* mxa excluded */

	/* Keepalive BCMs: SN0 (0x50018) sleep=0 valid=0, wake=1 valid=1; SN2 (0x5001C) not keepalive. */
	assert(plan_count_addr(plan.sleep, 0x50018u, &data, &resp) == 1u &&
	    (data & ~PIANO_BCM_COMMIT_BIT) == 0u && !resp);
	assert(plan_count_addr(plan.wake, 0x50018u, &data, &resp) == 1u &&
	    (data & PIANO_BCM_COMMIT_BIT) != 0u && (data & 0x3FFFu) == 1u && resp);
	assert(plan_count_addr(plan.sleep, 0x5001Cu, NULL, NULL) == 0u);

	/* After ADSP handover, lcx.lvl and lmx.lvl withdraw on sleep. */
	piano_rpmh_mark_adsp_handover(&cache);
	assert(piano_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(plan_count_addr(plan.sleep, 0x3000Cu, &data, NULL) == 1u && data == 0u);
	assert(plan_count_addr(plan.sleep, 0x30010u, &data, NULL) == 1u && data == 0u);
	assert(plan_count_addr(plan.sleep, 0x30014u, NULL, NULL) == 0u);
}

static void
test_vcd_no_split_across_tcs(void)
{
	/* Place 14 VCD=1 BCMs and 4 VCD=2 BCMs -> total 18 > 16; VCD=2 must move intact to TCS 1. */
	struct synthetic_cmddb db;
	memset(&db, 0, sizeof(db));
	db.hdr.version = 1u;
	db.hdr.magic[0] = 0xdbu;
	db.hdr.magic[1] = 0x30u;
	db.hdr.magic[2] = 0x03u;
	db.hdr.magic[3] = 0x0cu;
	db.hdr.header[0].slv_id = PIANO_CMD_DB_SLV_BCM;
	db.hdr.header[0].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, bcms) - sizeof(struct piano_cmddb_header));
	db.hdr.header[0].data_offset = (uint16_t)(offsetof(struct synthetic_cmddb, aux) - sizeof(struct piano_cmddb_header));
	db.hdr.header[0].cnt = 18u;
	for (uint32_t i = 0; i < 18u; i++) {
		char name[8];
		snprintf(name, sizeof(name), "B%02u", i);
		set_name8(db.bcms[i].id, name);
		db.bcms[i].addr = 0x50100u + i * 4u;
		db.bcms[i].len = 8u;
		db.bcms[i].offset = (uint16_t)(i * 8u);
		db.aux[i * 8u + 6u] = (i < 14u) ? 1u : 2u;
	}

	struct piano_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	assert(piano_rpmh_seed_from_cmddb(&cache, &db, sizeof(db)));
	for (uint32_t i = 0; i < 18u; i++) {
		assert(piano_rpmh_cache_update(&cache, PIANO_RPMH_STATE_ACTIVE, 0x50100u + i * 4u,
		    PIANO_BCM_TCS_CMD(0u, 1u, 10u, 10u)));
		assert(piano_rpmh_cache_update(&cache, PIANO_RPMH_STATE_SLEEP, 0x50100u + i * 4u, 0u));
	}

	struct piano_rpmh_flush_plan plan;
	assert(piano_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(plan.sleep[0].count == 14u);
	assert(plan.sleep[1].count == 4u);
	assert((plan.sleep[0].cmds[13].data & PIANO_BCM_COMMIT_BIT) != 0u);
	assert((plan.sleep[1].cmds[3].data & PIANO_BCM_COMMIT_BIT) != 0u);
	assert((plan.sleep[1].cmds[0].data & PIANO_BCM_COMMIT_BIT) == 0u);
	assert(plan.wake[0].count == 14u);
	assert(plan.wake[1].count == 4u);
	assert(plan.wake[0].resp_req[0] && !plan.sleep[0].resp_req[0]);
}

int
main(void)
{
	test_cmddb_arc_keepalive_and_handover();
	test_vcd_no_split_across_tcs();
	puts("test_rpmh_cache: OK");
	return 0;
}
