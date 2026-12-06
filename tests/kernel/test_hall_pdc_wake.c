/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit tests for SM8750 Hall GPIO -> PDC -> GIC s2idle wakeup (piano_pdc_wake.h). */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "piano_pm_policy.h"
#include "piano_pdc_wake.h"

enum op_kind {
	OP_PDC_W32,
	OP_SPICFG_W32,
	OP_GICD_W32,
	OP_GICD_W64,
};

struct reg_op {
	enum op_kind kind;
	uint32_t     off;
	uint64_t     val;
};

struct mock_hw {
	uint32_t pdc_version;
	uint32_t pdc_cfg[256];
	uint32_t spi_cfg[32];
	uint32_t gicd_en[32];
	uint32_t gicd_pend[32];
	uint32_t gicd_icfgr[64];
	uint32_t gicd_iprio[256];
	uint64_t gicd_irouter[1024];

	/* Sequence of hall TLMM IO readings returned on successive calls (clamped at last). */
	uint32_t hall_seq[8];
	unsigned hall_len;
	unsigned hall_idx;

	uint32_t delay_calls;
	uint32_t total_delay_us;

	struct reg_op ops[64];
	unsigned      op_count;
};

static void
record_op(struct mock_hw *m, enum op_kind kind, uint32_t off, uint64_t val)
{
	assert(m->op_count < sizeof(m->ops) / sizeof(m->ops[0]));
	m->ops[m->op_count++] = (struct reg_op){ .kind = kind, .off = off, .val = val };
}

static uint32_t
mock_pdc_r32(void *ctx, uint32_t off)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	if (off == PIANO_PDC_VERSION_REG) return m->pdc_version;
	assert(off >= PIANO_PDC_IRQ_CFG_BASE && ((off - PIANO_PDC_IRQ_CFG_BASE) & 3u) == 0u);
	uint32_t pin = (off - PIANO_PDC_IRQ_CFG_BASE) / 4u;
	assert(pin < 256u);
	return m->pdc_cfg[pin];
}

static void
mock_pdc_w32(void *ctx, uint32_t off, uint32_t val)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	assert(off >= PIANO_PDC_IRQ_CFG_BASE && ((off - PIANO_PDC_IRQ_CFG_BASE) & 3u) == 0u);
	uint32_t pin = (off - PIANO_PDC_IRQ_CFG_BASE) / 4u;
	assert(pin < 256u);
	m->pdc_cfg[pin] = val;
	record_op(m, OP_PDC_W32, off, val);
}

static uint32_t
mock_spicfg_r32(void *ctx, uint32_t off)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	assert(off >= PIANO_PDC_SPI_CFG_OFF && off < PIANO_PDC_SPI_CFG_OFF + PIANO_PDC_SPI_CFG_SIZE);
	return m->spi_cfg[(off - PIANO_PDC_SPI_CFG_OFF) / 4u];
}

static void
mock_spicfg_w32(void *ctx, uint32_t off, uint32_t val)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	assert(off >= PIANO_PDC_SPI_CFG_OFF && off < PIANO_PDC_SPI_CFG_OFF + PIANO_PDC_SPI_CFG_SIZE);
	m->spi_cfg[(off - PIANO_PDC_SPI_CFG_OFF) / 4u] = val;
	record_op(m, OP_SPICFG_W32, off, val);
}

static uint32_t
mock_gicd_r32(void *ctx, uint32_t off)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	if (off >= PIANO_GICD_ISENABLER && off < PIANO_GICD_ISENABLER + 128u)
		return m->gicd_en[(off - PIANO_GICD_ISENABLER) / 4u];
	if (off >= PIANO_GICD_ICFGR && off < PIANO_GICD_ICFGR + 256u)
		return m->gicd_icfgr[(off - PIANO_GICD_ICFGR) / 4u];
	if (off >= PIANO_GICD_IPRIORITYR && off < PIANO_GICD_IPRIORITYR + 1024u)
		return m->gicd_iprio[(off - PIANO_GICD_IPRIORITYR) / 4u];
	assert(0 && "unexpected gicd_r32 offset");
	return 0u;
}

static void
mock_gicd_w32(void *ctx, uint32_t off, uint32_t val)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	if (off >= PIANO_GICD_ISENABLER && off < PIANO_GICD_ISENABLER + 128u) {
		m->gicd_en[(off - PIANO_GICD_ISENABLER) / 4u] |= val;
	} else if (off >= PIANO_GICD_ICENABLER && off < PIANO_GICD_ICENABLER + 128u) {
		m->gicd_en[(off - PIANO_GICD_ICENABLER) / 4u] &= ~val;
	} else if (off >= PIANO_GICD_ICPENDR && off < PIANO_GICD_ICPENDR + 128u) {
		m->gicd_pend[(off - PIANO_GICD_ICPENDR) / 4u] &= ~val;
	} else if (off >= PIANO_GICD_ICFGR && off < PIANO_GICD_ICFGR + 256u) {
		m->gicd_icfgr[(off - PIANO_GICD_ICFGR) / 4u] = val;
	} else if (off >= PIANO_GICD_IPRIORITYR && off < PIANO_GICD_IPRIORITYR + 1024u) {
		m->gicd_iprio[(off - PIANO_GICD_IPRIORITYR) / 4u] = val;
	} else {
		assert(0 && "unexpected gicd_w32 offset");
	}
	record_op(m, OP_GICD_W32, off, val);
}

static uint64_t
mock_gicd_r64(void *ctx, uint32_t off)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	assert(off >= PIANO_GICD_IROUTER && ((off - PIANO_GICD_IROUTER) & 7u) == 0u);
	return m->gicd_irouter[(off - PIANO_GICD_IROUTER) / 8u];
}

static void
mock_gicd_w64(void *ctx, uint32_t off, uint64_t val)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	assert(off >= PIANO_GICD_IROUTER && ((off - PIANO_GICD_IROUTER) & 7u) == 0u);
	m->gicd_irouter[(off - PIANO_GICD_IROUTER) / 8u] = val;
	record_op(m, OP_GICD_W64, off, val);
}

static uint32_t
mock_hall_r(void *ctx)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	assert(m->hall_len > 0u);
	unsigned idx = m->hall_idx < m->hall_len ? m->hall_idx : m->hall_len - 1u;
	m->hall_idx++;
	return m->hall_seq[idx];
}

static void
mock_delay(void *ctx, uint32_t us)
{
	struct mock_hw *m = (struct mock_hw *)ctx;
	m->delay_calls++;
	m->total_delay_us += us;
}

static void
mock_init(struct mock_hw *m, uint32_t hall_level)
{
	memset(m, 0, sizeof(*m));
	m->pdc_version = PIANO_PDC_VERSION_3_2;
	m->hall_seq[0] = hall_level;
	m->hall_len = 1u;
	/* Seed upper bit (0x100) + GPIO_STATUS (bit 5) + GPIO_MASK (bit 4) + LEVEL_HIGH (0x4), IRQ_ENABLE=0. */
	m->pdc_cfg[100] = 0x100u | PIANO_PDC_GPIO_STATUS | PIANO_PDC_GPIO_MASK | 0x4u;
	m->spi_cfg[611u / 32u] = 0xAAAAFFFFu; /* bit (611%32)=3 is initially 1 (level) */
	m->gicd_icfgr[643u / 16u] = 0x55555555u;
	m->gicd_iprio[643u / 4u] = 0xFF804020u;
	m->gicd_irouter[643u] = 0x0000000000000201ULL;
	m->gicd_pend[643u / 32u] = 1u << (643u % 32u);
}

static struct piano_pdc_io
mock_io(struct mock_hw *m)
{
	return (struct piano_pdc_io){
		.ctx = m,
		.pdc_read32 = mock_pdc_r32, .pdc_write32 = mock_pdc_w32,
		.spi_cfg_read32 = mock_spicfg_r32, .spi_cfg_write32 = mock_spicfg_w32,
		.gicd_read32 = mock_gicd_r32, .gicd_write32 = mock_gicd_w32,
		.gicd_read64 = mock_gicd_r64, .gicd_write64 = mock_gicd_w64,
		.hall_read_io = mock_hall_r, .delay_us = mock_delay,
	};
}

/* 1. Verify SM8750 GPIO -> PDC pin -> GIC SPI -> GIC INTID mapping table. */
static void
test_route_lookup(void)
{
	struct piano_pdc_route r;
	/* OPD2413 (Erhai): Hall GPIO 97 -> PDC pin 100 -> GIC SPI 611 -> INTID 643. */
	assert(piano_pdc_lookup_gpio(97u, &r));
	assert(r.valid && r.gpio == 97u && r.pdc_pin == 100u && r.gic_spi == 611u && r.gic_intid == 643u);

	/* Xiaomi Pad 8 Pro (Piano): Hall GPIO 80 -> PDC pin 122 -> GIC SPI 633 -> INTID 665. */
	assert(piano_pdc_lookup_gpio(80u, &r));
	assert(r.valid && r.gpio == 80u && r.pdc_pin == 122u && r.gic_spi == 633u && r.gic_intid == 665u);

	/* Erhai keyboard detect GPIO 96 -> PDC pin 129 -> GIC SPI 640 -> INTID 672. */
	assert(piano_pdc_lookup_gpio(96u, &r));
	assert(r.valid && r.pdc_pin == 129u && r.gic_spi == 640u && r.gic_intid == 672u);

	/* Non-PDC-capable GPIOs must fail cleanly. */
	assert(!piano_pdc_lookup_gpio(1u, &r) && !r.valid);
	assert(!piano_pdc_lookup_gpio(255u, &r) && !r.valid);
}

/* 2. Closed-cover arming programs PDC, spi_cfg, and GICD in order and disarm restores exact originals. */
static void
test_closed_arm_and_disarm_restore(void)
{
	struct mock_hw m;
	mock_init(&m, 0u /* closed */);
	const uint32_t orig_pdc = m.pdc_cfg[100];
	const uint32_t orig_spi = m.spi_cfg[611u / 32u];
	const uint32_t orig_icfgr = m.gicd_icfgr[643u / 16u];
	const uint32_t orig_iprio = m.gicd_iprio[643u / 4u];
	const uint64_t orig_irouter = m.gicd_irouter[643u];

	struct piano_pdc_route route;
	assert(piano_pdc_lookup_gpio(97u, &route));
	struct piano_pdc_io io = mock_io(&m);
	struct piano_pdc_armed st;

	/* Boot CPU MPIDR with reserved high bits and Aff2=0, Aff1=0, Aff0=0. */
	const uint64_t boot_mpidr = 0x80000000ULL | 0x000102ULL;
	assert(piano_pdc_hall_arm(&io, &route, true, boot_mpidr, &st) == PIANO_PDC_ARM_OK);
	assert(st.armed && !st.already_open && st.wrote_spi_cfg);

	/* PDC v3.2 pin 100: upper bits (0x100) kept, GPIO_MASK (bit 4) & GPIO_STATUS (bit 5) cleared, rising edge (0x6) + IRQ_ENABLE (bit 3) set. */
	assert(m.pdc_cfg[100] == (0x100u | PIANO_PDC_EDGE_RISING | PIANO_PDC_IRQ_ENABLE));
	/* spi_cfg bit (611%32=3) cleared to edge (0), sibling bits preserved. */
	assert(m.spi_cfg[611u / 32u] == (orig_spi & ~(1u << 3)));
	/* GICD_ICFGR for 643 (field 3, bits [7:6]) set to edge (0b10), siblings intact. */
	assert(((m.gicd_icfgr[643u / 16u] >> 6) & 3u) == 2u);
	assert((m.gicd_icfgr[643u / 16u] & ~(3u << 6)) == (orig_icfgr & ~(3u << 6)));
	/* GICD_IPRIORITYR byte 3 set to 0xA0, bytes 0..2 intact. */
	assert((m.gicd_iprio[643u / 4u] >> 24) == PIANO_GICD_WAKE_PRIO);
	assert((m.gicd_iprio[643u / 4u] & 0x00FFFFFFu) == (orig_iprio & 0x00FFFFFFu));
	/* GICD_IROUTER routed to boot CPU with IRM bit 31 cleared. */
	assert(m.gicd_irouter[643u] == 0x000102ULL);
	/* Phantom pending cleared and GIC INTID 643 enabled last. */
	assert((m.gicd_pend[643u / 32u] & (1u << (643u % 32u))) == 0u);
	assert((m.gicd_en[643u / 32u] & (1u << (643u % 32u))) != 0u);
	/* Verify GIC enable was the very last register write of arm(). */
	assert(m.op_count == 9u);
	assert(m.ops[0].kind == OP_PDC_W32 && (m.ops[0].val & PIANO_PDC_IRQ_ENABLE) == 0u);
	assert(m.ops[5].kind == OP_GICD_W32 && m.ops[5].off == PIANO_GICD_ICPENDR + (643u / 32u) * 4u);
	assert(m.ops[6].kind == OP_PDC_W32 && (m.ops[6].val & PIANO_PDC_IRQ_ENABLE) != 0u);
	assert(m.ops[8].kind == OP_GICD_W32 && m.ops[8].off == PIANO_GICD_ISENABLER + (643u / 32u) * 4u);

	/* Simulate pending interrupt and latched GPIO_STATUS during sleep, then disarm. */
	m.pdc_cfg[100] |= PIANO_PDC_GPIO_STATUS;
	m.gicd_pend[643u / 32u] |= 1u << (643u % 32u);
	m.op_count = 0u;
	piano_pdc_hall_disarm(&io, &st);
	assert(!st.armed);
	/* Original upper bits, GPIO_MASK, and type restored; GPIO_STATUS (bit 5) cleared. */
	assert(m.pdc_cfg[100] == (orig_pdc & ~PIANO_PDC_GPIO_STATUS));
	assert(m.spi_cfg[611u / 32u] == orig_spi);
	assert(m.gicd_icfgr[643u / 16u] == orig_icfgr);
	assert(m.gicd_iprio[643u / 4u] == orig_iprio);
	assert(m.gicd_irouter[643u] == orig_irouter);
	assert((m.gicd_en[643u / 32u] & (1u << (643u % 32u))) == 0u);
	assert((m.gicd_pend[643u / 32u] & (1u << (643u % 32u))) == 0u);
	/* First disarm write disables GIC; last clears pending. */
	assert(m.ops[0].off == PIANO_GICD_ICENABLER + (643u / 32u) * 4u);
	assert(m.ops[m.op_count - 1u].off == PIANO_GICD_ICPENDR + (643u / 32u) * 4u);

	/* Idempotent second disarm performs zero writes. */
	m.op_count = 0u;
	piano_pdc_hall_disarm(&io, &st);
	assert(m.op_count == 0u);
}

/* 3. Open cover at suspend entry must NEVER arm PDC (prevents CX-collapse false edge). */
static void
test_open_cover_refuses_arm(void)
{
	struct mock_hw m;
	mock_init(&m, 1u /* open */);
	struct piano_pdc_route route;
	assert(piano_pdc_lookup_gpio(97u, &route));
	struct piano_pdc_io io = mock_io(&m);
	struct piano_pdc_armed st;

	assert(piano_pdc_hall_arm(&io, &route, false, 0u, &st) == PIANO_PDC_ARM_LID_OPEN);
	assert(!st.armed && !st.already_open && m.op_count == 0u);
}

/* 4. Cover opening before arm or during arm setup is caught without losing the wake edge. */
static void
test_open_race_before_and_during_arm(void)
{
	struct mock_hw m;
	struct piano_pdc_route route;
	assert(piano_pdc_lookup_gpio(97u, &route));
	struct piano_pdc_io io = mock_io(&m);
	struct piano_pdc_armed st;

	/* Already open before first write -> zero writes, immediate wake. */
	mock_init(&m, 1u);
	assert(piano_pdc_hall_arm(&io, &route, true, 0u, &st) == PIANO_PDC_ARM_ALREADY_OPEN);
	assert(!st.armed && st.already_open && m.op_count == 0u);

	/* Closed on entry, opened during arm -> automatically disarmed and restored, immediate wake. */
	mock_init(&m, 0u);
	const uint32_t orig_pdc = m.pdc_cfg[100];
	m.hall_seq[0] = 0u;
	m.hall_seq[1] = 1u;
	m.hall_len = 2u;
	assert(piano_pdc_hall_arm(&io, &route, true, 0u, &st) == PIANO_PDC_ARM_ALREADY_OPEN);
	assert(!st.armed && st.already_open);
	assert(m.pdc_cfg[100] == (orig_pdc & ~PIANO_PDC_GPIO_STATUS));
	assert((m.gicd_en[643u / 32u] & (1u << (643u % 32u))) == 0u);
}

/* 5. Unsupported PDC hardware versions and busy GIC lines are rejected with zero writes. */
static void
test_version_and_gic_busy_guards(void)
{
	struct mock_hw m;
	struct piano_pdc_route route;
	assert(piano_pdc_lookup_gpio(97u, &route));
	struct piano_pdc_io io = mock_io(&m);
	struct piano_pdc_armed st;

	mock_init(&m, 0u);
	m.pdc_version = 0x00030000u; /* PDC v3.0: incompatible IRQ_CFG bit layout */
	assert(piano_pdc_hall_arm(&io, &route, true, 0u, &st) == PIANO_PDC_ARM_BAD_VERSION);
	assert(!st.armed && m.op_count == 0u);

	mock_init(&m, 0u);
	m.pdc_version = 0xFFFFFFFFu;
	assert(piano_pdc_hall_arm(&io, &route, true, 0u, &st) == PIANO_PDC_ARM_BAD_VERSION);
	assert(!st.armed && m.op_count == 0u);

	mock_init(&m, 0u);
	m.gicd_en[643u / 32u] |= 1u << (643u % 32u); /* already owned by another driver */
	assert(piano_pdc_hall_arm(&io, &route, true, 0u, &st) == PIANO_PDC_ARM_GIC_BUSY);
	assert(!st.armed && m.op_count == 0u);

	struct piano_pdc_route bad = { 0 };
	mock_init(&m, 0u);
	assert(piano_pdc_hall_arm(&io, &bad, true, 0u, &st) == PIANO_PDC_ARM_NO_ROUTE);
	assert(!st.armed && m.op_count == 0u);
}

/* 6. Debounce rejects immediate false edges and transient pulses, confirms real cover open. */
static void
test_debounce_glitch_rejection(void)
{
	struct mock_hw m;
	struct piano_pdc_io io = mock_io(&m);
	struct piano_pdc_armed st = { 0 };

	/* False edge while armed: GPIO still low -> rejected immediately, clears PDC GPIO_STATUS (bit 5), no delay. */
	mock_init(&m, 0u);
	struct piano_pdc_route route;
	assert(piano_pdc_lookup_gpio(97u, &route));
	assert(piano_pdc_hall_arm(&io, &route, true, 0u, &st) == PIANO_PDC_ARM_OK);
	m.pdc_cfg[100] |= PIANO_PDC_GPIO_STATUS;
	assert(!piano_pdc_hall_confirm_wake(&io, &st));
	assert(st.glitches == 1u && m.delay_calls == 0u && (m.pdc_cfg[100] & PIANO_PDC_GPIO_STATUS) == 0u);

	/* Transient glitch: high then back to low after 5 ms -> rejected. */
	mock_init(&m, 0u);
	m.hall_seq[0] = 1u;
	m.hall_seq[1] = 0u;
	m.hall_len = 2u;
	assert(!piano_pdc_hall_confirm_wake(&io, &st));
	assert(st.glitches == 2u && m.delay_calls == 1u && m.total_delay_us == PIANO_HALL_DEBOUNCE_US);

	/* Real cover open: high before and after 5 ms debounce -> confirmed. */
	mock_init(&m, 1u);
	m.hall_seq[0] = 1u;
	m.hall_seq[1] = 1u;
	m.hall_len = 2u;
	assert(piano_pdc_hall_confirm_wake(&io, &st));
	assert(st.glitches == 2u && m.delay_calls == 1u && m.total_delay_us == PIANO_HALL_DEBOUNCE_US);
}

/* 7. End-to-end integration with piano_pm_policy.h wake baseline. */
static void
test_policy_integration(void)
{
	struct piano_pm_wake w;
	struct piano_pdc_route route;
	struct mock_hw m;
	struct piano_pdc_armed st;
	assert(piano_pdc_lookup_gpio(97u, &route));

	/* Closed cover: piano_pm_wake_arm enables PIANO_SRC_LID -> PDC arms. */
	piano_pm_wake_arm(&w, PIANO_SRC_POWER | PIANO_SRC_LID, true, 0u, true, 0u, false, 0u, 0u, false, 0u);
	assert((w.src & PIANO_SRC_LID) != 0u);
	mock_init(&m, 0u);
	struct piano_pdc_io io = mock_io(&m);
	assert(piano_pdc_hall_arm(&io, &route, (w.src & PIANO_SRC_LID) != 0u, 0u, &st) == PIANO_PDC_ARM_OK);
	assert(st.armed);
	piano_pdc_hall_disarm(&io, &st);

	/* Open cover: piano_pm_wake_arm clears PIANO_SRC_LID -> PDC stays disarmed. */
	piano_pm_wake_arm(&w, PIANO_SRC_POWER | PIANO_SRC_LID, true, 0u, true, 1u, false, 0u, 0u, false, 0u);
	assert((w.src & PIANO_SRC_LID) == 0u);
	mock_init(&m, 1u);
	assert(piano_pdc_hall_arm(&io, &route, (w.src & PIANO_SRC_LID) != 0u, 0u, &st) == PIANO_PDC_ARM_LID_OPEN);
	assert(!st.armed && m.op_count == 0u);
}

int
main(void)
{
	test_route_lookup();
	test_closed_arm_and_disarm_restore();
	test_open_cover_refuses_arm();
	test_open_race_before_and_during_arm();
	test_version_and_gic_busy_guards();
	test_debounce_glitch_rejection();
	test_policy_integration();
	printf("kernel-hall-pdc-wake: all 7 host test suites passed\n");
	return 0;
}
