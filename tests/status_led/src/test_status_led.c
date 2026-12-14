/*
 * Status LED level logic (lib/ui/feedback/status_led): each function's level
 * from its timing, the reported facts and the time, including the u32 wrap.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/status_led.h>
#include <zephyr/ztest.h>

static const struct remappr_status_led_timing t500 = {.blink_ms = 500, .flash_ms = 1500};

ZTEST(status_led, test_link_blinks_until_up)
{
	struct remappr_status_led_facts f = {0};

	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_LINK, &t500, &f, 0));
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_LINK, &t500, &f, 499));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_LINK, &t500, &f, 500));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_LINK, &t500, &f, 999));
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_LINK, &t500, &f, 1000));

	f.link_up = true;
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_LINK, &t500, &f, 700),
		     "solid once linked");
}

ZTEST(status_led, test_pairing_follows_window)
{
	struct remappr_status_led_facts f = {0};

	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_PAIRING, &t500, &f, 0));
	f.pairing_open = true;
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_PAIRING, &t500, &f, 600));
}

ZTEST(status_led, test_bonded_flashes_once)
{
	struct remappr_status_led_facts f = {0};

	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_BONDED, &t500, &f, 10),
		      "no bond yet");
	f.bonded_seen = true;
	f.bonded_at_ms = 2000;
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_BONDED, &t500, &f, 2000));
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_BONDED, &t500, &f, 3499));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_BONDED, &t500, &f, 3500));
}

ZTEST(status_led, test_bonded_flash_across_wrap)
{
	struct remappr_status_led_facts f = {.bonded_seen = true, .bonded_at_ms = 0xFFFFFF00U};

	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_BONDED, &t500, &f, 0x100U),
		     "512 ms after a bond just before the wrap is still lit");
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_BONDED, &t500, &f, 0x1000U));
}

ZTEST(status_led, test_activity_flashes_per_event)
{
	const struct remappr_status_led_timing t = {.blink_ms = 500, .flash_ms = 40};
	struct remappr_status_led_facts f = {0};

	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_ACTIVITY, &t, &f, 5));
	f.activity_seen = true;
	f.activity_at_ms = 100;
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_ACTIVITY, &t, &f, 120));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_ACTIVITY, &t, &f, 140));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_BONDED, &t, &f, 120),
		      "activity must not light a bonded LED");
}

ZTEST(status_led, test_heartbeat_and_solid)
{
	const struct remappr_status_led_timing solid = {.blink_ms = 0, .flash_ms = 0};
	struct remappr_status_led_facts f = {0};

	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_HEARTBEAT, &t500, &f, 100));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_HEARTBEAT, &t500, &f, 600));
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_HEARTBEAT, &solid, &f, 600),
		     "blink-ms 0 is solid on");
}

ZTEST(status_led, test_battery_shown_solid_or_blinking_when_low)
{
	const struct remappr_status_led_timing t = {.blink_ms = 100, .flash_ms = 0};
	struct remappr_status_led_facts f = {0};

	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_BATTERY, &t, &f, 50U),
		      "dark until the battery is shown");

	f.battery_shown = true;
	f.battery_at_ms = 1000U;
	f.battery_ms = 3000U;
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_BATTERY, &t, &f, 1150U), "solid");
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_BATTERY, &t, &f, 3999U));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_BATTERY, &t, &f, 4000U),
		      "dark after the show time");

	f.battery_low = true;
	zassert_true(remappr_status_led_level(REMAPPR_STATUS_LED_BATTERY, &t, &f, 1200U));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_BATTERY, &t, &f, 1100U),
		      "low: blinks");
}

ZTEST(status_led, test_unknown_function_and_null_are_off)
{
	struct remappr_status_led_facts f = {.link_up = true, .pairing_open = true};

	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_FN_COUNT, &t500, &f, 0));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_LINK, NULL, &f, 0));
	zassert_false(remappr_status_led_level(REMAPPR_STATUS_LED_LINK, &t500, NULL, 0));
}

/* What the service may stop sampling: a level that holds until a fact changes. */
ZTEST(status_led, test_animating_only_while_time_matters)
{
	const struct remappr_status_led_timing solid = {.blink_ms = 0, .flash_ms = 40};
	struct remappr_status_led_facts f = {0};

	zassert_true(remappr_status_led_animating(REMAPPR_STATUS_LED_LINK, &t500, &f, 0),
		     "link down blinks");
	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_LINK, &solid, &f, 0),
		      "link down with blink-ms 0 is solid");
	f.link_up = true;
	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_LINK, &t500, &f, 0),
		      "link up is solid");

	zassert_true(remappr_status_led_animating(REMAPPR_STATUS_LED_HEARTBEAT, &t500, &f, 0));
	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_HEARTBEAT, &solid, &f, 0));

	f.pairing_open = true;
	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_PAIRING, &t500, &f, 0),
		      "pairing follows its fact alone");

	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_ACTIVITY, &solid, &f, 0),
		      "no activity yet");
	f.activity_seen = true;
	f.activity_at_ms = 100;
	zassert_true(remappr_status_led_animating(REMAPPR_STATUS_LED_ACTIVITY, &solid, &f, 139),
		     "a flash still on ends by itself");
	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_ACTIVITY, &solid, &f, 140));

	f.bonded_seen = true;
	f.bonded_at_ms = 0xFFFFFFF0U;
	zassert_true(remappr_status_led_animating(REMAPPR_STATUS_LED_BONDED, &solid, &f, 0x10U),
		     "across the wrap");
	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_BONDED, &solid, &f, 0x40U));

	f.battery_shown = true;
	f.battery_at_ms = 1000U;
	f.battery_ms = 3000U;
	zassert_true(remappr_status_led_animating(REMAPPR_STATUS_LED_BATTERY, &t500, &f, 3999U),
		     "a battery show ends by itself");
	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_BATTERY, &t500, &f, 4000U));

	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_FN_COUNT, &t500, &f, 0));
	zassert_false(remappr_status_led_animating(REMAPPR_STATUS_LED_LINK, NULL, &f, 0));
}

ZTEST_SUITE(status_led, NULL, NULL, NULL, NULL, NULL);
