// SPDX-License-Identifier: APSL-2.0
// Host test for unified SM8750 PDC v3.2, TLMM wakeup enable, PMK8550 RTC/PON, and SPMI APID dispatch.

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "sm8750_pdc.h"

static void
test_pdc_ranges_and_spicfg(void)
{
	assert(sm8750_tlmm_gpio_to_pdc_pin(97u) == 100u);
	assert(sm8750_tlmm_gpio_to_pdc_pin(96u) == 129u);
	assert(sm8750_pdc_pin_to_intid(1u) == 778u);
	assert(sm8750_pdc_pin_to_intid(100u) == 643u);
	assert(sm8750_pdc_pin_to_intid(129u) == 672u);
	assert(sm8750_pdc_pin_to_intid(999u) == 0u);

	uint32_t off = 0u, mask = 0u;
	assert(sm8750_pdc_spi_cfg_pos(778u, &off, &mask));
	assert(off == 0xF0u + 23u * 4u && mask == (1u << (746u % 32u)));
	assert(sm8750_pdc_spi_cfg_pos(643u, &off, &mask));
	assert(off == 0xF0u + 19u * 4u && mask == (1u << (611u % 32u)));
	assert(!sm8750_pdc_spi_cfg_pos(16u, &off, &mask));

	uint32_t arm_g = sm8750_pdc_irq_cfg_arm(SM8750_PDC_GPIO_MASK | SM8750_PDC_GPIO_STS, SM8750_PDC_EDGE_RISING, true);
	assert((arm_g & SM8750_PDC_TYPE_MASK) == SM8750_PDC_EDGE_RISING);
	assert((arm_g & SM8750_PDC_IRQ_ENABLE) != 0u);
	assert((arm_g & (SM8750_PDC_GPIO_MASK | SM8750_PDC_GPIO_STS)) == 0u);
	uint32_t dis_g = sm8750_pdc_irq_cfg_disarm(arm_g, true);
	assert((dis_g & SM8750_PDC_IRQ_ENABLE) == 0u && (dis_g & SM8750_PDC_GPIO_MASK) != 0u);
}

static void
test_tlmm_wakeup_present_gating(void)
{
	/* Bit 7 is set ONLY when intr_wakeup_present_bit (bit 6) is present. */
	uint32_t with_present = sm8750_tlmm_intr_cfg_arm(SM8750_TLMM_WAKEUP_PRESENT, true);
	assert((with_present & SM8750_TLMM_WAKEUP_ENABLE) != 0u);
	assert((with_present & SM8750_TLMM_INTR_DET_MASK) == SM8750_TLMM_INTR_DET_RISING);
	assert((with_present & SM8750_TLMM_INTR_POL_HIGH) != 0u);

	uint32_t without_present = sm8750_tlmm_intr_cfg_arm(0u, true);
	assert((without_present & SM8750_TLMM_WAKEUP_ENABLE) == 0u);
	assert((sm8750_tlmm_intr_cfg_disarm(with_present) & SM8750_TLMM_WAKEUP_ENABLE) == 0u);
}

static void
test_keyboard_line(void)
{
	assert(sm8750_pdc_pin_to_intid(sm8750_tlmm_gpio_to_pdc_pin(SM8750_PDC_KBD_GPIO)) == SM8750_PDC_KBD_INTID);

	/* qcom-pdc.c PDC_EDGE_FALLING 0b010; the pin's own trigger type survives the way in and out of a suspend. */
	const uint32_t idle = sm8750_pdc_irq_cfg_disarm(SM8750_PDC_EDGE_FALLING, true);
	const uint32_t armed = sm8750_pdc_irq_cfg_arm(idle, SM8750_PDC_EDGE_FALLING, true);
	assert(armed == (2u | SM8750_PDC_IRQ_ENABLE));
	assert(sm8750_pdc_irq_cfg_disarm(armed, true) == idle && (idle & SM8750_PDC_IRQ_ENABLE) == 0u);

	/* What the keyboard driver leaves (latching falling edges, not enabled): arming only opens the way to the PDC, so the latch
	 * keeps a key pressed before the freeze. */
	const uint32_t parked = SM8750_TLMM_WAKEUP_PRESENT | SM8750_TLMM_INTR_RAW_STS | SM8750_TLMM_INTR_DET_FALLING |
	    SM8750_TLMM_INTR_POL_HIGH | SM8750_TLMM_TARGET_KPSS;
	assert(sm8750_tlmm_intr_cfg_arm(parked, false) == (parked | SM8750_TLMM_WAKEUP_ENABLE));
	assert(sm8750_tlmm_intr_cfg_disarm(parked | SM8750_TLMM_WAKEUP_ENABLE) == parked);
}

static void
test_rtc_wraparound_and_spmi_dispatch(void)
{
	const uint8_t b1[4] = { 0xffu, 0x00u, 0x00u, 0x00u };
	assert(!sm8750_rtc_needs_retry(b1, 0xffu));
	assert(sm8750_rtc_needs_retry(b1, 0x00u));
	assert(sm8750_rtc_le32(b1) == 0xffu);

	uint32_t acc[4] = { 0u, 0u, 0u, 0u };
	bool rtc_hit = false, pon_hit = false, foreign = false;

	/* Foreign APID (99) must set foreign=true and never match RTC (10) or PON (20). */
	acc[99u / 32u] = 1u << (99u % 32u);
	sm8750_spmi_dispatch_owned(acc, 4u, 10, SM8750_RTC_ALARM_IRQ_BIT, 20, SM8750_PON_PWRKEY_IRQ_BIT,
	    &rtc_hit, &pon_hit, &foreign);
	assert(!rtc_hit && !pon_hit && foreign);

	/* Owned RTC + PON match strictly on their own APIDs and bits. */
	acc[0] = (1u << 10) | (1u << 20);
	acc[99u / 32u] = 0u;
	sm8750_spmi_dispatch_owned(acc, 4u, 10, SM8750_RTC_ALARM_IRQ_BIT, 20, 0u, &rtc_hit, &pon_hit, &foreign);
	assert(rtc_hit && !pon_hit && !foreign);

	sm8750_spmi_dispatch_owned(acc, 4u, 10, 0u, 20, SM8750_PON_PWRKEY_IRQ_BIT, &rtc_hit, &pon_hit, &foreign);
	assert(!rtc_hit && pon_hit && !foreign);
}

int
main(void)
{
	test_pdc_ranges_and_spicfg();
	test_tlmm_wakeup_present_gating();
	test_keyboard_line();
	test_rtc_wraparound_and_spmi_dispatch();
	puts("test_pdc_wake: OK");
	return 0;
}
