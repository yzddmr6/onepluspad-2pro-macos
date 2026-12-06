/* SPDX-License-Identifier: APSL-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "piano_rtc_wake.h"

struct mock_hw {
	uint8_t rw[256];
	uint8_t alm[256];
	uint32_t arb[0x200 / 4];
	uint32_t pdc[0x400 / 4];
	uint32_t spicfg[0x200 / 4];
	uint32_t gicd32[0x1000 / 4];
	uint64_t gicd_irouter[1024];
	unsigned pmic_writes;
	bool saw_non_alarm_write;
	bool fail_read;
	uint8_t fail_write_reg;
	bool drop_alarm_write;
	bool drop_pdc_write;
	bool cleared_ctrl2;
	bool cleared_latched;
	bool cleared_arb_irq;
	bool cleared_gic_pend;
	bool disabled_gic_before_pmic;
};

static int m_pmic_read(void *c, uint8_t periph, uint8_t reg, uint8_t *v, unsigned n)
{
	struct mock_hw *m = (struct mock_hw *)c;
	if (m->fail_read) return -1;
	assert(n >= 1u && n <= 4u && (unsigned)reg + n <= 256u);
	const uint8_t *src = (periph == PIANO_RTC_PPID_RW) ? m->rw : (periph == PIANO_RTC_PPID_ALARM ? m->alm : NULL);
	assert(src != NULL);
	memcpy(v, src + reg, n);
	return 0;
}

static int m_pmic_write(void *c, uint8_t periph, uint8_t reg, const uint8_t *v, unsigned n)
{
	struct mock_hw *m = (struct mock_hw *)c;
	m->pmic_writes++;
	if (periph != PIANO_RTC_PPID_ALARM) { m->saw_non_alarm_write = true; return -1; }
	if (m->fail_write_reg != 0u && reg == m->fail_write_reg) return -1;
	assert(n >= 1u && n <= 4u && (unsigned)reg + n <= 256u);
	if (reg == PIANO_RTC_ALM_CTRL2 && (v[0] & PIANO_RTC_ALM_CLR)) m->cleared_ctrl2 = true;
	if (reg == PIANO_RTC_LAT_CLR && (v[0] & PIANO_RTC_IRQ_BIT)) {
		m->cleared_latched = true;
		m->alm[PIANO_RTC_LAT_STS] &= (uint8_t)~PIANO_RTC_IRQ_BIT;
		return 0;
	}
	if (reg == PIANO_RTC_EN_SET) { m->alm[PIANO_RTC_EN_SET] |= v[0]; return 0; }
	if (reg == PIANO_RTC_EN_CLR) { m->alm[PIANO_RTC_EN_SET] &= (uint8_t)~v[0]; return 0; }
	if (m->drop_alarm_write && reg == PIANO_RTC_ALM_RW) return 0;
	memcpy(m->alm + reg, v, n);
	return 0;
}

static uint32_t m_arb_rd(void *c, uint32_t o) { return ((struct mock_hw *)c)->arb[o >> 2]; }
static void m_arb_wr(void *c, uint32_t o, uint32_t v)
{
	struct mock_hw *m = (struct mock_hw *)c;
	if (o == PIANO_ARB_IRQ_CLR) {
		if (v & PIANO_RTC_IRQ_BIT) m->cleared_arb_irq = true;
		m->arb[PIANO_ARB_IRQ_ST >> 2] &= ~v;
		return;
	}
	m->arb[o >> 2] = v;
}
static uint32_t m_pdc_rd(void *c, uint32_t o) { return ((struct mock_hw *)c)->pdc[o >> 2]; }
static void m_pdc_wr(void *c, uint32_t o, uint32_t v)
{
	struct mock_hw *m = (struct mock_hw *)c;
	if (m->drop_pdc_write && o == PIANO_RTC_PDC_CFG) return;
	m->pdc[o >> 2] = v;
}
static uint32_t m_sc_rd(void *c, uint32_t o) { return ((struct mock_hw *)c)->spicfg[o >> 2]; }
static void m_sc_wr(void *c, uint32_t o, uint32_t v) { ((struct mock_hw *)c)->spicfg[o >> 2] = v; }
static uint32_t m_gic_rd32(void *c, uint32_t o) { return ((struct mock_hw *)c)->gicd32[o >> 2]; }
static void m_gic_wr32(void *c, uint32_t o, uint32_t v)
{
	struct mock_hw *m = (struct mock_hw *)c;
	const uint32_t gword = (PIANO_RTC_INTID / 32u) * 4u, gbit = 1u << (PIANO_RTC_INTID % 32u);
	if (o == PIANO_RTC_GICD_ISEN + gword) { m->gicd32[o >> 2] |= v; return; }
	if (o == PIANO_RTC_GICD_ICEN + gword) {
		m->gicd32[(PIANO_RTC_GICD_ISEN + gword) >> 2] &= ~v;
		if ((v & gbit) && !m->cleared_ctrl2) m->disabled_gic_before_pmic = true;
		return;
	}
	if (o == PIANO_RTC_GICD_ICPEND + gword) {
		if (v & gbit) m->cleared_gic_pend = true;
		return;
	}
	m->gicd32[o >> 2] = v;
}
static uint64_t m_gic_rd64(void *c, uint32_t o)
{
	assert(o >= PIANO_RTC_GICD_IROUTER && ((o - PIANO_RTC_GICD_IROUTER) % 8u) == 0u);
	return ((struct mock_hw *)c)->gicd_irouter[(o - PIANO_RTC_GICD_IROUTER) / 8u];
}
static void m_gic_wr64(void *c, uint32_t o, uint64_t v)
{
	assert(o >= PIANO_RTC_GICD_IROUTER && ((o - PIANO_RTC_GICD_IROUTER) % 8u) == 0u);
	((struct mock_hw *)c)->gicd_irouter[(o - PIANO_RTC_GICD_IROUTER) / 8u] = v;
}

static struct piano_rtc_io make_io(struct mock_hw *m)
{
	return (struct piano_rtc_io){
		.ctx = m, .pmic_read = m_pmic_read, .pmic_write = m_pmic_write,
		.arb_rd32 = m_arb_rd, .arb_wr32 = m_arb_wr, .pdc_rd32 = m_pdc_rd, .pdc_wr32 = m_pdc_wr,
		.spicfg_rd32 = m_sc_rd, .spicfg_wr32 = m_sc_wr,
		.gicd_rd32 = m_gic_rd32, .gicd_wr32 = m_gic_wr32, .gicd_rd64 = m_gic_rd64, .gicd_wr64 = m_gic_wr64,
	};
}

static void init_running_hw(struct mock_hw *m, uint32_t now_s, uint32_t old_alarm_s)
{
	memset(m, 0, sizeof(*m));
	m->rw[PIANO_RTC_RW_CTRL] = PIANO_RTC_RUNNING;
	piano_rtc_put_le32(now_s, m->rw + PIANO_RTC_RW_TIME);
	piano_rtc_put_le32(old_alarm_s, m->alm + PIANO_RTC_ALM_RW);
	m->alm[PIANO_RTC_ALM_CTRL] = 0x05u; /* alarm disabled, preserve lower bits */
	m->alm[PIANO_RTC_POL_LO] = PIANO_RTC_IRQ_BIT; /* wrong polarity initially */
	m->gicd32[(PIANO_RTC_GICD_ICFGR + (PIANO_RTC_INTID / 16u) * 4u) >> 2] = 0xFFFFFFFFu;
	m->gicd32[(PIANO_RTC_GICD_IPRIO + (PIANO_RTC_INTID / 4u) * 4u) >> 2] = 0x11223344u;
	m->gicd_irouter[PIANO_RTC_INTID] = 0x00000102ULL;
}

static void test_policy_selection(void)
{
	assert(piano_rtc_select_secs(0u, 30u, 3) == 0u);
	assert(piano_rtc_select_secs(1u, 0u, 3) == 0u);
	assert(piano_rtc_select_secs(1u, 30u, 2) == 0u);
	assert(piano_rtc_select_secs(1u, 30u, 3) == 30u);
	assert(piano_rtc_select_secs(1u, 1u, 3) == PIANO_RTC_MIN_S);
	assert(piano_rtc_select_secs(1u, 999999u, 3) == PIANO_RTC_MAX_S);
	assert(piano_rtc_select_secs(12u, 0u, 2) == 12u);
	assert(piano_rtc_select_secs(999999u, 0u, 1) == PIANO_RTC_MAX_S);
}

static void test_arm_fire_and_restore(void)
{
	struct mock_hw m;
	init_running_hw(&m, 1000u, 0x12345678u);
	struct piano_rtc_io io = make_io(&m);
	struct piano_rtc_state st;

	assert(piano_rtc_arm(&io, 30u, 0x8000000000000100ULL, &st) == 0);
	assert(st.armed && st.target == 1030u && !m.saw_non_alarm_write);
	assert(piano_rtc_le32(m.alm + PIANO_RTC_ALM_RW) == 1030u);
	assert(m.alm[PIANO_RTC_ALM_CTRL] == (0x05u | PIANO_RTC_ALM_EN));
	assert((m.alm[PIANO_RTC_SET_TYPE] & PIANO_RTC_IRQ_BIT) != 0u);
	assert((m.alm[PIANO_RTC_POL_HI] & PIANO_RTC_IRQ_BIT) != 0u);
	assert((m.alm[PIANO_RTC_POL_LO] & PIANO_RTC_IRQ_BIT) == 0u);
	assert((m.alm[PIANO_RTC_EN_SET] & PIANO_RTC_IRQ_BIT) != 0u);
	assert(m.arb[PIANO_ARB_ACC_EN >> 2] == 1u);
	assert(m.pdc[PIANO_RTC_PDC_CFG >> 2] == (PIANO_RTC_PDC_LVL_HI | PIANO_RTC_PDC_EN));
	assert((m.spicfg[(PIANO_RTC_PDC_SPI_OFF + (PIANO_RTC_SPI / 32u) * 4u) >> 2] & (1u << (PIANO_RTC_SPI % 32u))) != 0u);

	const uint32_t gword = (PIANO_RTC_INTID / 32u) * 4u, gbit = 1u << (PIANO_RTC_INTID % 32u);
	const uint32_t icfgr_off = PIANO_RTC_GICD_ICFGR + (PIANO_RTC_INTID / 16u) * 4u;
	const uint32_t icfgr_bit = 1u << ((PIANO_RTC_INTID % 16u) * 2u + 1u);
	const uint32_t prio_off = PIANO_RTC_GICD_IPRIO + (PIANO_RTC_INTID / 4u) * 4u, prio_sh = (PIANO_RTC_INTID % 4u) * 8u;
	assert((m.gicd32[(PIANO_RTC_GICD_ISEN + gword) >> 2] & gbit) != 0u);
	assert((m.gicd32[icfgr_off >> 2] & icfgr_bit) == 0u);
	assert(((m.gicd32[prio_off >> 2] >> prio_sh) & 0xFFu) == PIANO_RTC_GICD_PRIO);
	assert(m.gicd_irouter[PIANO_RTC_INTID] == 0x100ULL);

	/* Simulate hardware RTC alarm firing in CXSD/AOSD */
	m.arb[PIANO_ARB_IRQ_ST >> 2] |= PIANO_RTC_IRQ_BIT;
	m.alm[PIANO_RTC_LAT_STS] |= PIANO_RTC_IRQ_BIT;
	m.cleared_ctrl2 = m.cleared_latched = m.cleared_arb_irq = m.cleared_gic_pend = m.disabled_gic_before_pmic = false;

	assert(piano_rtc_disarm(&io, &st) == 0u);
	assert(!st.armed && st.fired && m.disabled_gic_before_pmic);
	assert(m.cleared_ctrl2 && m.cleared_latched && m.cleared_arb_irq && m.cleared_gic_pend);
	/* Everything restored to exact before state (Android alarm untouched) */
	assert(piano_rtc_le32(m.alm + PIANO_RTC_ALM_RW) == 0x12345678u);
	assert(m.alm[PIANO_RTC_ALM_CTRL] == 0x05u);
	assert((m.alm[PIANO_RTC_EN_SET] & PIANO_RTC_IRQ_BIT) == 0u);
	assert(m.alm[PIANO_RTC_POL_LO] == PIANO_RTC_IRQ_BIT);
	assert(m.arb[PIANO_ARB_ACC_EN >> 2] == 0u && m.arb[PIANO_ARB_IRQ_ST >> 2] == 0u);
	assert(m.pdc[PIANO_RTC_PDC_CFG >> 2] == 0u);
	assert(m.spicfg[(PIANO_RTC_PDC_SPI_OFF + (PIANO_RTC_SPI / 32u) * 4u) >> 2] == 0u);
	assert((m.gicd32[(PIANO_RTC_GICD_ISEN + gword) >> 2] & gbit) == 0u);
	assert(m.gicd32[icfgr_off >> 2] == 0xFFFFFFFFu);
	assert(m.gicd32[prio_off >> 2] == 0x11223344u);
	assert(m.gicd_irouter[PIANO_RTC_INTID] == 0x102ULL);
}

static void test_preconfigured_and_wraparound(void)
{
	struct mock_hw m;
	init_running_hw(&m, 0xFFFFFFFAu, 0xABCDEF01u);
	const uint32_t gword = (PIANO_RTC_INTID / 32u) * 4u, gbit = 1u << (PIANO_RTC_INTID % 32u);
	m.alm[PIANO_RTC_SET_TYPE] = PIANO_RTC_IRQ_BIT;
	m.alm[PIANO_RTC_POL_HI] = PIANO_RTC_IRQ_BIT;
	m.alm[PIANO_RTC_POL_LO] = 0u;
	m.alm[PIANO_RTC_EN_SET] = PIANO_RTC_IRQ_BIT;
	m.arb[PIANO_ARB_ACC_EN >> 2] = 1u;
	m.pdc[PIANO_RTC_PDC_CFG >> 2] = 0xCu; /* already enabled */
	m.gicd32[(PIANO_RTC_GICD_ISEN + gword) >> 2] = gbit;

	struct piano_rtc_io io = make_io(&m);
	struct piano_rtc_state st;
	assert(piano_rtc_arm(&io, 10u, 0ULL, &st) == 0);
	assert(st.target == 4u && !st.w_type && !st.w_hi && !st.w_lo && !st.w_acc && !st.w_pdc);
	assert(piano_rtc_disarm(&io, &st) == 0u);
	assert(!st.fired);
	assert((m.alm[PIANO_RTC_EN_SET] & PIANO_RTC_IRQ_BIT) != 0u);
	assert((m.gicd32[(PIANO_RTC_GICD_ISEN + gword) >> 2] & gbit) != 0u);
	assert(piano_rtc_le32(m.alm + PIANO_RTC_ALM_RW) == 0xABCDEF01u);
}

static void test_refusals_and_rollback(void)
{
	struct mock_hw m;
	struct piano_rtc_io io = make_io(&m);
	struct piano_rtc_state st;

	/* Invalid seconds -> 0 writes */
	init_running_hw(&m, 500u, 999u);
	assert(piano_rtc_arm(&io, 1u, 0ULL, &st) == -22 && m.pmic_writes == 0u);
	assert(piano_rtc_arm(&io, 86401u, 0ULL, &st) == -22 && m.pmic_writes == 0u);

	/* Read failure -> -5, 0 writes */
	m.fail_read = true;
	assert(piano_rtc_arm(&io, 10u, 0ULL, &st) == -5 && m.pmic_writes == 0u);

	/* RTC stopped -> -19, 0 writes */
	init_running_hw(&m, 500u, 999u);
	m.rw[PIANO_RTC_RW_CTRL] = 0u;
	assert(piano_rtc_arm(&io, 10u, 0ULL, &st) == -19 && m.pmic_writes == 0u);

	/* Mid-arm PMIC write failure -> rolls back ALARM_RW/CTRL/polarity and returns -6 */
	init_running_hw(&m, 500u, 0xCAFEBABEu);
	m.fail_write_reg = PIANO_RTC_EN_SET;
	assert(piano_rtc_arm(&io, 15u, 0ULL, &st) == -6 && !st.armed);
	assert(piano_rtc_le32(m.alm + PIANO_RTC_ALM_RW) == 0xCAFEBABEu);
	assert(m.alm[PIANO_RTC_ALM_CTRL] == 0x05u);
	assert(m.alm[PIANO_RTC_POL_LO] == PIANO_RTC_IRQ_BIT);

	/* Readback verify mismatch on ALARM_RW -> rolls back PMIC/Arbiter/PDC, never enables GIC */
	init_running_hw(&m, 500u, 0x55667788u);
	m.drop_alarm_write = true;
	assert(piano_rtc_arm(&io, 20u, 0ULL, &st) == -71 && !st.armed);
	assert(m.arb[PIANO_ARB_ACC_EN >> 2] == 0u && m.pdc[PIANO_RTC_PDC_CFG >> 2] == 0u);
	const uint32_t gword = (PIANO_RTC_INTID / 32u) * 4u, gbit = 1u << (PIANO_RTC_INTID % 32u);
	assert((m.gicd32[(PIANO_RTC_GICD_ISEN + gword) >> 2] & gbit) == 0u);

	/* Readback verify mismatch on PDC_CFG -> rolls back PMIC + Arbiter */
	init_running_hw(&m, 500u, 0x55667788u);
	m.drop_pdc_write = true;
	assert(piano_rtc_arm(&io, 20u, 0ULL, &st) == -71 && !st.armed);
	assert(piano_rtc_le32(m.alm + PIANO_RTC_ALM_RW) == 0x55667788u);
	assert(m.arb[PIANO_ARB_ACC_EN >> 2] == 0u);
}

int main(void)
{
	test_policy_selection();
	test_arm_fire_and_restore();
	test_preconfigured_and_wraparound();
	test_refusals_and_rollback();
	printf("kernel-cxsd-timer-wake: all 4 host test suites passed\n");
	return 0;
}
