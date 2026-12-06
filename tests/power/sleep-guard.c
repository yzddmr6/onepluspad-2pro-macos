/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <string.h>
#include "piano_s2idle_policy.h"

int main(void)
{
	struct piano_pm_wake wake = { 0 };
	assert(piano_pm_lid_handoff(&wake, true, false, false));  /* published before the worker stopped */
	assert(piano_pm_lid_handoff(&wake, false, true, true));   /* reopened before kernel baseline */
	assert(!piano_pm_lid_handoff(&wake, false, false, true)); /* reopening after baseline */
	assert(!piano_pm_wake_check(&wake, false, 0, 1, 0, false, 0));
	assert(piano_pm_wake_check(&wake, false, 0, 1, 0, false, 0) == PIANO_PM_WAKE_LID);
	piano_pm_wake_arm(&wake, PIANO_SRC_LID, false, 0, true, 1, false, 0, 0, false, 0);
	assert(!(wake.src & PIANO_SRC_LID)); /* open-lid manual sleep */
	struct piano_cancel c = { 0 };
	assert(!piano_cancel_hold(&c, false));
	assert(piano_cancel_hold(&c, true) && piano_cancel_hold(&c, true));
	/* A power drop outside a system transition leaves the hold live. */
	assert(!piano_cancel_veto_held(&c, "test", "active"));
	piano_cancel_open(&c, 1, true);
	assert(!piano_cancel_hold(&c, true));
	assert(piano_cancel_veto_held(&c, "test", "active"));
	--c.holds; /* another child completed its teardown */
	piano_cancel_open(&c, 1, false);
	assert(!piano_cancel_platform_actions(&c));
	assert(!strcmp(c.who, "test") && !strcmp(c.why, "active"));
	assert(piano_cancel_shut(&c) && !piano_cancel_hold(&c, true));
	assert(piano_cancel_veto_held(&c, "test", "active"));
	piano_cancel_close(&c);
	/* Missing the next child callback cannot release shared supplies. */
	piano_cancel_open(&c, 2, true);
	assert(!piano_cancel_platform_actions(&c) && piano_cancel_shut(&c));
	assert(!strcmp(c.who, "device power guard") && c.total == 2);
	piano_cancel_close(&c);
	piano_cancel_open(&c, 3, true);
	--c.holds; /* last verified cold teardown */
	assert(piano_cancel_platform_actions(&c) && !piano_cancel_shut(&c));
	piano_cancel_close(&c);
	/* An empty early check leaves 0064 open through CPU parking. */
	piano_cancel_open(&c, 4, true);
	assert(piano_cancel_platform_actions(&c));
	assert(!piano_cancel_before_park(&c) && !piano_cancel_hold(&c, true));
	assert(piano_cancel_request(&c, true, "park", "late child") == PIANO_CANCEL_TAKEN);
	assert(piano_cancel_shut(&c) && c.total == 3);
	/* Even with zero holders and a missed kOff, admission waits for PostResume. */
	assert(!piano_cancel_hold(&c, true));
	piano_cancel_close(&c);
	assert(piano_cancel_hold(&c, true));
	/* An unsafe cover stays held on both stop failure and worker timeout.
	 * Repeat kOff or omit it in the next transaction: neither withdraws rails. */
	for (unsigned failure = 0; failure < 2; ++failure) {
		piano_cancel_open(&c, 5 + failure * 2, true);
		assert(piano_cancel_veto_held(&c, "ErhaiKeyboard", failure ? "timeout" : "DMA"));
		assert(!piano_cancel_platform_actions(&c) && piano_cancel_before_park(&c));
		piano_cancel_close(&c);
		piano_cancel_open(&c, 6 + failure * 2, true);
		assert(!piano_cancel_platform_actions(&c) && piano_cancel_before_park(&c));
		piano_cancel_close(&c);
		assert(c.holds == 1);
	}
	return 0;
}
