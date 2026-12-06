// SPDX-License-Identifier: APSL-2.0
// Host test for unified SM8750 PDC v3.2, TLMM wakeup enable, PMK8550 RTC/PON, and SPMI APID dispatch.

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "piano_pdc.h"

static void
test_pdc_ranges_and_spicfg(void)
{
	assert(piano_tlmm_gpio_to_pdc_pin(97u) == 100u);
	assert(piano_tlmm_gpio_to_pdc_pin(96u) == 129u);
	assert(piano_pdc_pin_to_intid(1u) == 778u);
	assert(piano_pdc_pin_to_intid(100u) == 643u);
	assert(piano_pdc_pin_to_intid(129u) == 672u);
	assert(piano_pdc_pin_to_intid(999u) == 0u);

	uint32_t off = 0u, mask = 0u;
	assert(piano_pdc_spi_cfg_pos(778u, &off, &mask));
	assert(off == 0xF0u + 23u * 4u && mask == (1u << (746u % 32u)));
	assert(piano_pdc_spi_cfg_pos(643u, &off, &mask));
	assert(off == 0xF0u + 19u * 4u && mask == (1u << (611u % 32u)));
	assert(!piano_pdc_spi_cfg_pos(16u, &off, &mask));

	uint32_t arm_g = piano_pdc_irq_cfg_arm(PIANO_PDC_GPIO_MASK | PIANO_PDC_GPIO_STS, PIANO_PDC_EDGE_RISING, true);
	assert((arm_g & PIANO_PDC_TYPE_MASK) == PIANO_PDC_EDGE_RISING);
	assert((arm_g & PIANO_PDC_IRQ_ENABLE) != 0u);
	assert((arm_g & (PIANO_PDC_GPIO_MASK | PIANO_PDC_GPIO_STS)) == 0u);
	uint32_t dis_g = piano_pdc_irq_cfg_disarm(arm_g, true);
	assert((dis_g & PIANO_PDC_IRQ_ENABLE) == 0u && (dis_g & PIANO_PDC_GPIO_MASK) != 0u);
}

static void
test_tlmm_wakeup_present_gating(void)
{
	/* Bit 7 is set ONLY when intr_wakeup_present_bit (bit 6) is present. */
	uint32_t with_present = piano_tlmm_intr_cfg_arm(PIANO_TLMM_WAKEUP_PRESENT, true);
	assert((with_present & PIANO_TLMM_WAKEUP_ENABLE) != 0u);
	assert((with_present & PIANO_TLMM_INTR_DET_MASK) == PIANO_TLMM_INTR_DET_RISING);
	assert((with_present & PIANO_TLMM_INTR_POL_HIGH) != 0u);

	uint32_t without_present = piano_tlmm_intr_cfg_arm(0u, true);
	assert((without_present & PIANO_TLMM_WAKEUP_ENABLE) == 0u);
	assert((piano_tlmm_intr_cfg_disarm(with_present) & PIANO_TLMM_WAKEUP_ENABLE) == 0u);
}

static void
test_rtc_wraparound_and_spmi_dispatch(void)
{
	const uint8_t b1[4] = { 0xffu, 0x00u, 0x00u, 0x00u };
	assert(!piano_rtc_needs_retry(b1, 0xffu));
	assert(piano_rtc_needs_retry(b1, 0x00u));
	assert(piano_rtc_le32(b1) == 0xffu);

	uint32_t acc[4] = { 0u, 0u, 0u, 0u };
	bool rtc_hit = false, pon_hit = false, foreign = false;

	/* Foreign APID (99) must set foreign=true and never match RTC (10) or PON (20). */
	acc[99u / 32u] = 1u << (99u % 32u);
	piano_spmi_dispatch_owned(acc, 4u, 10, PIANO_RTC_ALARM_IRQ_BIT, 20, PIANO_PON_PWRKEY_IRQ_BIT,
	    &rtc_hit, &pon_hit, &foreign);
	assert(!rtc_hit && !pon_hit && foreign);

	/* Owned RTC + PON match strictly on their own APIDs and bits. */
	acc[0] = (1u << 10) | (1u << 20);
	acc[99u / 32u] = 0u;
	piano_spmi_dispatch_owned(acc, 4u, 10, PIANO_RTC_ALARM_IRQ_BIT, 20, 0u, &rtc_hit, &pon_hit, &foreign);
	assert(rtc_hit && !pon_hit && !foreign);

	piano_spmi_dispatch_owned(acc, 4u, 10, 0u, 20, PIANO_PON_PWRKEY_IRQ_BIT, &rtc_hit, &pon_hit, &foreign);
	assert(!rtc_hit && pon_hit && !foreign);
}

int
main(void)
{
	test_pdc_ranges_and_spicfg();
	test_tlmm_wakeup_present_gating();
	test_rtc_wraparound_and_spmi_dispatch();
	puts("test_pdc_wake: OK");
	return 0;
}
