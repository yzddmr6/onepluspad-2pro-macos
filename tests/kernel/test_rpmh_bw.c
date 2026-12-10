// SPDX-License-Identifier: APSL-2.0
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "sm8750_bw_plan.h"

static const struct piano_rpmh_bcm_meta board[BW_COUNT] = {
	[BW_MM0] = { .addr = 0x50028, .vcd = 4 }, [BW_SH1] = { .addr = 0x50008, .vcd = 1 },
	[BW_SH0] = { .addr = 0x50004, .vcd = 1 }, [BW_MC0] = { .addr = 0x50000, .vcd = 0 },
	[BW_ACV] = { .addr = 0x50068, .vcd = 13 }
};

struct capture {
	struct piano_rpmh_cmd cmd[32];
	unsigned count, batches, fail;
	kern_return_t error;
};

static kern_return_t
capture(void *ctx, const struct piano_rpmh_cmd *cmds, uint32_t count)
{
	struct capture *c = ctx;
	assert(c->count + count <= sizeof(c->cmd) / sizeof(c->cmd[0]));
	memcpy(&c->cmd[c->count], cmds, count * sizeof(*cmds));
	c->count += count;
	return ++c->batches == c->fail ? c->error : KERN_SUCCESS;
}

static struct piano_bw_votes
gpu_floor(unsigned xy)
{
	struct piano_bw_votes v = { 0 };
	v.active[BW_SH0] = v.active[BW_MC0] = (struct piano_bw_xy){ xy, xy };
	v.active[BW_ACV].y = xy != 0;
	memcpy(v.wake, v.active, sizeof(v.wake));
	return v;
}

static struct piano_bw_votes
scanout(void)
{
	struct piano_bw_votes v = { 0 };
	v.active[BW_MM0] = (struct piano_bw_xy){ 2209, 680 };
	v.active[BW_SH0] = v.active[BW_MC0] = (struct piano_bw_xy){ 1081, 666 };
	v.active[BW_SH1].y = v.active[BW_ACV].y = 1;
	memcpy(v.wake, v.active, sizeof(v.wake));
	v.wake[BW_MM0].y = 400;
	v.sleep[BW_MM0].y = 90;
	return v;
}

static void
expect(const struct piano_bw_xy v, unsigned x, unsigned y)
{
	assert(v.x == x && v.y == y);
}

static void
votes(void)
{
	struct piano_bw_state s = { 0 };
	struct piano_bw_target t;
	struct piano_bw_votes gpu = gpu_floor(900), dpu = scanout(), zero = { 0 };
	for (unsigned first = 0; first <= 1; ++first) {
		s = (struct piano_bw_state){ 0 };
		unsigned second = 1 - first;
		struct piano_bw_votes inputs[] = { gpu, dpu };
		s.slots[first] = inputs[first];
		s.ready = 1u << first;
		assert(piano_bw_prepare(&s, second, &inputs[second], &t) == KERN_SUCCESS);
		expect(t.votes.active[BW_SH0], 1081, 900);
		expect(t.votes.active[BW_MC0], 1081, 900);
		expect(t.votes.active[BW_ACV], 0, 1);
		expect(t.votes.wake[BW_MM0], 2209, 400);
		expect(t.votes.sleep[BW_MM0], 0, 90);
	}
	s.ready = (1u << PIANO_BW_GPU_HOST) | (1u << PIANO_BW_DPU);
	s.slots[PIANO_BW_GPU_HOST] = gpu;
	s.slots[PIANO_BW_DPU] = dpu;
	assert(piano_bw_prepare(&s, PIANO_BW_GPU_HOST, &zero, &t) == KERN_SUCCESS);
	assert(memcmp(&t.votes, &dpu, sizeof(dpu)) == 0);
	s.slots[PIANO_BW_GPU_HOST] = zero;
	dpu.active[BW_SH0].y = 1400;
	assert(piano_bw_prepare(&s, PIANO_BW_DPU, &dpu, &t) == KERN_SUCCESS);
	expect(t.votes.active[BW_SH0], 1081, 1400);
	assert(piano_bw_prepare(&s, PIANO_BW_DPU, &zero, &t) == KERN_SUCCESS);
	expect(t.votes.active[BW_SH0], 1, 1);
	expect(t.votes.wake[BW_MC0], 1, 1);
	expect(t.votes.sleep[BW_MC0], 0, 0);
	assert(!piano_bw_word(t.votes.active[BW_ACV]) && !piano_bw_word(t.votes.active[BW_MM0]));
	assert(piano_bw_prepare(&s, PIANO_BW_CAMERA, &gpu, &t) == KERN_SUCCESS);
	expect(t.votes.active[BW_MC0], 1081, 900);
}

static void
domain_and_capacity(void)
{
	struct piano_bw_state s = { 0 };
	struct piano_bw_target target;
	struct piano_bw_votes dpu = scanout();
	struct piano_bw_wire wire = { 0 };
	struct capture c = { 0 };
	assert(piano_bw_prepare(&s, PIANO_BW_DPU, &dpu, &target) == KERN_SUCCESS);
	assert(piano_bw_send(&wire, &target, board, 1, 0, capture, &c) == KERN_RESOURCE_SHORTAGE);
	assert(!c.count && !wire.known);
	c = (struct capture){ .fail = 1, .error = KERN_RESOURCE_SHORTAGE };
	assert(piano_bw_send(&wire, &target, board, 2, 0, capture, &c) == KERN_RESOURCE_SHORTAGE);
	assert(!wire.known && !wire.completed && !wire.uncertain);
	c = (struct capture){ 0 };
	assert(piano_bw_send(&wire, &target, board, 2, 0, capture, &c) == KERN_SUCCESS);
	assert(c.batches == 3 && c.count == 5);
	const unsigned order[] = { BW_MC0, BW_SH1, BW_SH0, BW_MM0, BW_ACV };
	const uint32_t words[] = { 0x610e429a, 0x20000001, 0x610e429a, 0x622842a8, 0x60000001 };
	for (unsigned i = 0; i < 5; ++i) {
		assert(c.cmd[i].addr == board[order[i]].addr && c.cmd[i].data == words[i]);
		assert(c.cmd[i].wait == (i != 1));
	}
	c = (struct capture){ 0 };
	assert(piano_bw_send(&wire, &target, board, 2, 0, capture, &c) == KERN_SUCCESS);
	assert(c.count == 0);
	target.votes.active[BW_SH1].y = 0;
	assert(piano_bw_send(&wire, &target, board, 2, 0, capture, &c) == KERN_SUCCESS);
	assert(c.count == 1 && c.cmd[0].data == PIANO_BCM_COMMIT_BIT && c.cmd[0].wait);
}

static void
interrupted_transition(void)
{
	struct piano_bw_state s = { 0 };
	struct piano_bw_votes old = gpu_floor(100);
	struct piano_bw_target base, next;
	struct piano_bw_wire wire = { 0 };
	struct capture c = { 0 };
	assert(piano_bw_prepare(&s, PIANO_BW_GPU_HOST, &old, &base) == KERN_SUCCESS);
	assert(piano_bw_send(&wire, &base, board, 3, 0, capture, &c) == KERN_SUCCESS);
	next = base;
	next.votes.active[BW_SH0] = (struct piano_bw_xy){ 180, 70 };
	next.votes.active[BW_MC0] = (struct piano_bw_xy){ 20, 20 };
	c = (struct capture){ .fail = 2, .error = KERN_OPERATION_TIMED_OUT };
	assert(piano_bw_send(&wire, &next, board, 1, 0, capture, &c) == KERN_OPERATION_TIMED_OUT);
	/* All increases finished first. The second command may have reached MC0. */
	assert(c.count == 2 && c.cmd[0].addr == board[BW_SH0].addr);
	assert(c.cmd[0].data == PIANO_BCM_TCS_CMD(1, 1, 180, 100));
	assert(c.cmd[1].addr == board[BW_MC0].addr);
	assert(wire.completed == (1u << BW_SH0) && wire.uncertain == (1u << BW_MC0));
	c = (struct capture){ 0 };
	assert(piano_bw_send(&wire, &base, board, 3, 0, capture, &c) == KERN_SUCCESS);
	assert(c.count == 2 && c.cmd[0].addr == board[BW_MC0].addr);
	assert(c.cmd[0].data == PIANO_BCM_TCS_CMD(1, 1, 100, 100));
	assert(!wire.uncertain && !memcmp(wire.active, base.votes.active, sizeof(wire.active)));
	assert(piano_bw_send(&wire, &next, board, 3, 0, capture, &c) == KERN_SUCCESS);
	assert(!memcmp(wire.active, next.votes.active, sizeof(wire.active)));
}

static void
invalid(void)
{
	struct piano_bw_state s = { 0 };
	struct piano_bw_votes v = { 0 };
	struct piano_bw_target t;
	struct piano_bw_wire w = { 0 };
	struct capture c = { 0 };
	assert(piano_bw_prepare(&s, -1, &v, &t) == KERN_INVALID_ARGUMENT);
	assert(piano_bw_prepare(&s, PIANO_BW_CLIENTS, &v, &t) == KERN_INVALID_ARGUMENT);
	assert(piano_bw_prepare(&s, PIANO_BW_GPU_HOST, NULL, &t) == KERN_INVALID_ARGUMENT);
	assert(!piano_bw_valid(PIANO_BW_DPU, BW_COUNT, (struct piano_bw_xy){ 0 }));
	v.wake[BW_MM0].x = 1;
	assert(piano_bw_prepare(&s, PIANO_BW_GPU_HOST, &v, &t) == KERN_INVALID_ARGUMENT);
	v.sleep[BW_ACV].y = 2;
	assert(piano_bw_prepare(&s, PIANO_BW_DPU, &v, &t) == KERN_INVALID_ARGUMENT);
	v.sleep[BW_ACV].y = 0;
	v.active[BW_MM0].y = UINT16_MAX;
	assert(piano_bw_prepare(&s, PIANO_BW_DPU, &v, &t) == KERN_INVALID_ARGUMENT);
	v.active[BW_MM0].y = 0x3fff;
	assert(piano_bw_prepare(&s, PIANO_BW_DPU, &v, &t) == KERN_SUCCESS);

	struct piano_rpmh_bcm_meta bad[BW_COUNT];
	memcpy(bad, board, sizeof(bad));
	bad[BW_SH1].addr = bad[BW_MM0].addr;
	assert(piano_bw_send(&w, &t, bad, 16, 0, capture, &c) == KERN_INVALID_ARGUMENT);
	bad[BW_SH1].addr = 0;
	assert(piano_bw_send(&w, &t, bad, 16, 0, capture, &c) == KERN_INVALID_ARGUMENT);
	assert(piano_bw_send(&w, &t, board, UINT32_MAX, 0, capture, &c) == KERN_INVALID_ARGUMENT);
	assert(!w.known && !c.count);
}

int main(void)
{
	votes();
	domain_and_capacity();
	interrupted_transition();
	invalid();
	puts("rpmh-bw: floor joins, VCD groups, capacity, partial AMC replay and invalid inputs passed");
	return 0;
}
