/* SPDX-License-Identifier: APSL-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "sm8750_pm_policy.h"
#include "sm8750_s2idle_policy.h"

static void
test_pon_known_and_kbd_latch_wake(void)
{
	struct sm8750_pm_wake b;

	/* 1. Missing PON observer (pon_present=false): power and volume-down disarmed. */
	sm8750_pm_wake_arm(&b, SM8750_SRC_POWER | SM8750_SRC_VOLUME_DOWN, false, false, 0u,
	    true, 1u, true, 0u, false, 0u);
	assert(b.src == 0u);

	/* 2. Present PON with failed baseline read (pon_ok=false): stays armed, first good sample sets baseline without waking. */
	sm8750_pm_wake_arm(&b, SM8750_SRC_POWER | SM8750_SRC_VOLUME_DOWN, true, false, 0u,
	    true, 1u, true, 0u, false, 0u);
	assert(!b.pon_known && b.src == (SM8750_SRC_POWER | SM8750_SRC_VOLUME_DOWN));
	assert(sm8750_pm_wake_check(&b, false, 0xc0u, 0u, false, 0u) == 0 && !b.pon_known);
	assert(sm8750_pm_wake_check(&b, true, 0xc0u, 0u, false, 0u) == 0 && b.pon_known);
	assert(sm8750_pm_wake_check(&b, true, 0xc0u, 0u, false, 0u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, false, 0u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0x80u, 0u, false, 0u) == SM8750_PM_WAKE_POWER_KEY);

	/* 3. Charging report (0 us frame + ~11.1 ms post-TX standby edge): enters SETTLE (25 ms), absorbs the 11.1 ms edge,
	 * clears latch once into CONFIRM (120 ms), then times out back to IDLE without clearing the latch at the end (no TOCTOU). */
	const uint64_t settle = SM8750_KBD_SETTLE_US, confirm = SM8750_KBD_CONFIRM_US;
	bool clear_latch = false;
	sm8750_pm_wake_arm(&b, SM8750_SRC_KEYBOARD | SM8750_SRC_USB, true, true, 0u,
	    true, 1u, true, SM8750_TLMM_RAW_STATUS, true, 0u);
	assert((b.src & SM8750_SRC_KEYBOARD) != 0u && sm8750_pm_wake_key(&b, 1u));
	assert(sm8750_pm_wake_kbd_level(&b, 3) == 3);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 100u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_SETTLE && !clear_latch && sm8750_pm_wake_kbd_rem(&b, 100u) == settle);
	assert(sm8750_pm_wake_kbd_level(&b, 3) == 2 && sm8750_pm_wake_kbd_level(&b, 2) == 2 && sm8750_pm_wake_kbd_level(&b, 0) == 0);
	/* Post-TX standby falling edge at +11.15 ms while still in SETTLE is absorbed; USB check is never masked. */
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 11250u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_SETTLE && !clear_latch);
	assert(sm8750_pm_wake_check(&b, true, 0u, 1u, true, 0x29u) == SM8750_PM_WAKE_USB);
	/* kbd_rem clamps to 1 tick once deadline has passed. */
	assert(sm8750_pm_wake_kbd_rem(&b, 25100u) == 1u && sm8750_pm_wake_kbd_rem(&b, 26000u) == 1u);
	/* SETTLE expires at +25 ms -> CONFIRM and requests a single latch clear; quiet line (even statically low) stays in CONFIRM. */
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 25100u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_CONFIRM && clear_latch && sm8750_pm_wake_kbd_rem(&b, 25100u) == confirm);
	assert(sm8750_pm_wake_kbd_level(&b, 3) == 2);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, 25100u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_CONFIRM && !clear_latch);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, 80000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_CONFIRM && sm8750_pm_wake_kbd_rem(&b, 80000u) == 65100u);
	/* Quiet CONFIRM expiry at +145 ms returns to IDLE without clearing latch, restoring deep idle level. */
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, 145100u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE && !clear_latch && sm8750_pm_wake_kbd_rem(&b, 145100u) == 0u);
	assert(sm8750_pm_wake_kbd_level(&b, 3) == 3);

	/* 4. Fresh falling edge in CONFIRM: real key/touchpad retransmit (~53 ms) or cover re-attach sync (~85 ms) wakes. */
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 200000u, settle, confirm, &clear_latch));
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, 225000u, settle, confirm, &clear_latch) && clear_latch);
	assert(sm8750_pm_wake_kbd_step(&b, 1u, true, 253250u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE);
	/* Re-attach burst during SETTLE followed by sync/heartbeat edge at +85 ms wakes. */
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 300000u, settle, confirm, &clear_latch));
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 303300u, settle, confirm, &clear_latch) && !clear_latch);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 325000u, settle, confirm, &clear_latch) && clear_latch);
	assert(sm8750_pm_wake_kbd_step(&b, 1u, true, 385186u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE);
	/* Edge arriving at or after CONFIRM expiry (e.g. a later unrelated battery pulse) starts a fresh SETTLE, never wakes. */
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 400000u, settle, confirm, &clear_latch));
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, 425000u, settle, confirm, &clear_latch) && clear_latch);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 545000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_SETTLE && b.kbd_until == 570000u && !clear_latch);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, 570000u, settle, confirm, &clear_latch) && clear_latch);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, 690000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE);
	/* Counter wraparound across UINT64_MAX handles both SETTLE and CONFIRM deadlines safely. */
	const uint64_t near_max = UINT64_MAX - 10000u;
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, near_max, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_SETTLE && sm8750_pm_wake_kbd_rem(&b, near_max) == settle);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, near_max + 20000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_SETTLE && sm8750_pm_wake_kbd_rem(&b, near_max + 20000u) == 5000u);
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, near_max + settle, settle, confirm, &clear_latch) && clear_latch);
	assert(b.kbd_state == SM8750_KBD_CONFIRM && sm8750_pm_wake_kbd_rem(&b, near_max + settle) == confirm);
	assert(sm8750_pm_wake_kbd_step(&b, 1u, true, near_max + settle + 53000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE);

	/* 5. The cover closed during the sleep: cancels SETTLE or CONFIRM and blocks wake even if raw hall_io bounces high. */
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 700000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_SETTLE);
	assert(!sm8750_pm_wake_key(&b, 0u));
	assert(!sm8750_pm_wake_kbd_step(&b, 0u, true, 725000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE && !clear_latch);
	/* Cover closed during CONFIRM with an edge present must cancel without waking or clearing latch. */
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 730000u, settle, confirm, &clear_latch));
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, false, 755000u, settle, confirm, &clear_latch) && clear_latch);
	assert(b.kbd_state == SM8750_KBD_CONFIRM);
	assert(!sm8750_pm_wake_kbd_step(&b, 0u, true, 760000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE && !clear_latch);
	/* Once b.closed is recorded, keyboard wake stays blocked even if raw hall_io reads 1 on a sub-5 ms bounce. */
	b.closed = true;
	assert(!sm8750_pm_wake_key(&b, 1u));
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 770000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE && !clear_latch);
	b.closed = false;

	/* 6. The driver refused (no RAW_STATUS: no cover, or one that did not go to sleep): no source at all. */
	sm8750_pm_wake_arm(&b, SM8750_SRC_KEYBOARD, true, true, 0u, true, 1u, true, 0u, false, 0u);
	assert(b.src == 0u && !sm8750_pm_wake_key(&b, 1u));
	assert(!sm8750_pm_wake_kbd_step(&b, 1u, true, 800000u, settle, confirm, &clear_latch));
	assert(b.kbd_state == SM8750_KBD_IDLE);
}

static void
test_lid_reopen_cancel_and_consume(void)
{
	struct sm8750_cancel c;
	memset(&c, 0, sizeof(c));

	/* 1. Lid sleep reopened while window open cancels EVEN when optional driver veto is off. */
	sm8750_cancel_open(&c, 1u, true, true);
	sm8750_cancel_lid_opened(&c);
	assert(sm8750_cancel_pending(&c));
	assert(strcmp(c.who, "lid") == 0);
	assert(sm8750_cancel_consume(&c, false) && c.window == SM8750_WINDOW_SHUT && c.total == 1u);
	assert(!sm8750_cancel_consume(&c, true) && c.total == 1u);
	sm8750_cancel_close(&c);

	/* 2. Non-lid sleep is NOT cancelled by lid reopen. */
	sm8750_cancel_open(&c, 2u, true, false);
	sm8750_cancel_lid_opened(&c);
	assert(!sm8750_cancel_pending(&c));
	assert(!sm8750_cancel_consume(&c, false) && c.window == SM8750_WINDOW_OPEN);
	assert(!sm8750_cancel_consume(&c, true) && c.window == SM8750_WINDOW_SHUT && c.total == 1u);
	sm8750_cancel_close(&c);

	/* 3. Driver veto during park is consumed only at freeze boundary. */
	sm8750_cancel_open(&c, 3u, true, false);
	assert(!sm8750_cancel_consume(&c, false) && c.window == SM8750_WINDOW_OPEN);
	assert(sm8750_cancel_request(&c, true, "Sm8750Gpu", "busy") == SM8750_CANCEL_TAKEN);
	assert(sm8750_cancel_pending(&c));
	assert(sm8750_cancel_consume(&c, true) && c.window == SM8750_WINDOW_SHUT && c.total == 2u);
	assert(!sm8750_cancel_consume(&c, true) && c.total == 2u);
	sm8750_cancel_close(&c);
}

/* The suspend's RTC alarm: the 10 s feed while the watchdog is on, the final wake of sm8750-sleep-max first if sooner. */
static void
test_rtc_feed_and_final_wake(void)
{
	/* sm8750-sleep-max=60 from second 1000, the watchdog on: feeds at 1010..1050, then the final wake at 1060. */
	assert(sm8750_s2idle_rtc_target(1000u, 1060u, true, 10u) == 1010u);
	assert(sm8750_s2idle_rtc_target(1055u, 1060u, true, 10u) == 1060u);
	assert(sm8750_s2idle_rtc_is_feed(1010u, 1060u, true));
	assert(!sm8750_s2idle_rtc_is_feed(1060u, 1060u, true));
	assert(!sm8750_s2idle_rtc_is_feed(1061u, 1060u, true));
	/* No sm8750-sleep-max (the installed system): feeds only, never a final wake. */
	assert(sm8750_s2idle_rtc_target(1000u, 0u, true, 10u) == 1010u);
	assert(sm8750_s2idle_rtc_is_feed(5000u, 0u, true));
	/* The watchdog off: the final wake only, or nothing to arm. */
	assert(sm8750_s2idle_rtc_target(1000u, 1060u, false, 10u) == 1060u);
	assert(sm8750_s2idle_rtc_target(1000u, 0u, false, 10u) == 0u);
	assert(!sm8750_s2idle_rtc_is_feed(1010u, 1060u, false));
}

/* The USB-C port's status byte: a PC or charger reads 0x29, a dock we supply 0x69, an empty port 0. */
static void
test_usb_power_wake(void)
{
	struct sm8750_pm_wake b;
	const uint32_t src = SM8750_SRC_USB;

	/* A charger comes to an empty port. */
	sm8750_pm_wake_arm(&b, src, true, true, 0u, true, 1u, true, 0u, true, 0u);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, false, 0x29u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0x29u) == SM8750_PM_WAKE_USB);
	/* It was there before: it leaves without a word, and comes back. */
	sm8750_pm_wake_arm(&b, src, true, true, 0u, true, 1u, true, 0u, true, 0x29u);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0x29u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0x29u) == SM8750_PM_WAKE_USB);
	/* A dock we supply: it is pulled, or a charger on it takes over. */
	sm8750_pm_wake_arm(&b, src, true, true, 0u, true, 1u, true, 0u, true, 0x69u);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0x69u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0x60u) == SM8750_PM_WAKE_USB);
	sm8750_pm_wake_arm(&b, src, true, true, 0u, true, 1u, true, 0u, true, 0x69u);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0x29u) == SM8750_PM_WAKE_USB);
	/* No reading before the suspend: not a source. */
	sm8750_pm_wake_arm(&b, src, true, true, 0u, true, 1u, true, 0u, false, 0u);
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0x29u) == 0);

	/* A port with nothing in it goes from one role to the other: that is no power. */
	static const uint8_t open_port[] = { 0x60u, 0x20u, 0x40u, 0x00u };
	sm8750_pm_wake_arm(&b, src, true, true, 0u, true, 0u, false, 0u, true, open_port[0]);
	for (unsigned i = 0; i < 8; i++) {
		assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, open_port[i % 4]) == 0);
	}
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, true, 0x29u) == SM8750_PM_WAKE_USB);
}

/* The hall line: 0 closed, 1 open. */
static void
test_cover_wake(void)
{
	struct sm8750_pm_wake b;

	/* Closed at the start: two open readings in a row. */
	sm8750_pm_wake_arm(&b, SM8750_SRC_LID, true, true, 0u, true, 0u, false, 0u, false, 0u);
	assert(sm8750_pm_wake_check(&b, true, 0u, 1u, false, 0u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 1u, false, 0u) == SM8750_PM_WAKE_LID);
	/* Open at the start: it stays asleep until the cover has closed and opens again. */
	sm8750_pm_wake_arm(&b, SM8750_SRC_LID, true, true, 0u, true, 1u, false, 0u, false, 0u);
	assert(b.src == SM8750_SRC_LID && !b.closed);
	for (int i = 0; i < 4; i++) {
		assert(sm8750_pm_wake_check(&b, true, 0u, 1u, false, 0u) == 0);
	}
	assert(sm8750_pm_wake_check(&b, true, 0u, 0u, false, 0u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 1u, false, 0u) == 0);
	assert(sm8750_pm_wake_check(&b, true, 0u, 1u, false, 0u) == SM8750_PM_WAKE_LID);
	/* With the interrupt armed: one that comes as it is armed wakes nothing, closing neither, opening does. */
	sm8750_pm_wake_arm(&b, SM8750_SRC_LID, true, true, 0u, true, 1u, false, 0u, false, 0u);
	assert(!sm8750_pm_wake_cover(&b, 1u));
	assert(!sm8750_pm_wake_cover(&b, 0u));
	assert(sm8750_pm_wake_check(&b, true, 0u, !b.closed, false, 0u) == 0);
	assert(sm8750_pm_wake_cover(&b, 1u));
	/* No hall line: not a source. */
	sm8750_pm_wake_arm(&b, SM8750_SRC_LID, true, true, 0u, false, 0u, false, 0u, false, 0u);
	assert(b.src == 0u);
}

/* A wake scheduled for second 1060 of the calendar, with and without sm8750-sleep-max. */
static void
test_scheduled_wake(void)
{
	assert(sm8750_pm_timer(0u, 1060u, 1000u) == 60u);
	assert(sm8750_pm_timer(30u, 1060u, 1000u) == 30u);
	assert(sm8750_pm_timer(90u, 1060u, 1000u) == 60u);
	/* It has rung, or there is none. */
	assert(sm8750_pm_timer(0u, 1060u, 1060u) == 0u);
	assert(sm8750_pm_timer(30u, 1060u, 2000u) == 30u);
	assert(sm8750_pm_timer(0u, 0u, 1000u) == 0u);
}

int
main(void)
{
	test_scheduled_wake();
	test_cover_wake();
	test_pon_known_and_kbd_latch_wake();
	test_usb_power_wake();
	test_lid_reopen_cancel_and_consume();
	test_rtc_feed_and_final_wake();
	puts("test_pm_wake_and_cancel: OK");
	return 0;
}
