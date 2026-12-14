/*
 * Remappr status LEDs — the pure level of one LED (see remappr/status_led.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <stddef.h>

#include <remappr/status_led.h>

/* Lit for the first half of each 2 * half_ms cycle; a 0 half-period is solid. */
static bool status_led_blink(uint16_t half_ms, uint32_t now_ms)
{
	if (half_ms == 0U) {
		return true;
	}
	return ((now_ms / half_ms) & 1U) == 0U;
}

/* Lit for flash_ms after an event at @p at_ms (wrap-safe u32 difference). */
static bool status_led_flash(uint16_t flash_ms, bool seen, uint32_t at_ms, uint32_t now_ms)
{
	if (!seen) {
		return false;
	}
	return (uint32_t)(now_ms - at_ms) < flash_ms;
}

bool remappr_status_led_level(enum remappr_status_led_fn fn,
			      const struct remappr_status_led_timing *timing,
			      const struct remappr_status_led_facts *facts, uint32_t now_ms)
{
	if (timing == NULL || facts == NULL) {
		return false;
	}

	switch (fn) {
	case REMAPPR_STATUS_LED_LINK:
		return facts->link_up || status_led_blink(timing->blink_ms, now_ms);
	case REMAPPR_STATUS_LED_PAIRING:
		return facts->pairing_open;
	case REMAPPR_STATUS_LED_BONDED:
		return status_led_flash(timing->flash_ms, facts->bonded_seen, facts->bonded_at_ms,
					now_ms);
	case REMAPPR_STATUS_LED_HEARTBEAT:
		return status_led_blink(timing->blink_ms, now_ms);
	case REMAPPR_STATUS_LED_ACTIVITY:
		return status_led_flash(timing->flash_ms, facts->activity_seen,
					facts->activity_at_ms, now_ms);
	case REMAPPR_STATUS_LED_BATTERY:
		return facts->battery_shown &&
		       (uint32_t)(now_ms - facts->battery_at_ms) < facts->battery_ms &&
		       (!facts->battery_low || status_led_blink(timing->blink_ms, now_ms));
	default:
		return false;
	}
}

bool remappr_status_led_animating(enum remappr_status_led_fn fn,
				  const struct remappr_status_led_timing *timing,
				  const struct remappr_status_led_facts *facts, uint32_t now_ms)
{
	if (timing == NULL || facts == NULL) {
		return false;
	}

	switch (fn) {
	case REMAPPR_STATUS_LED_LINK:
		return !facts->link_up && timing->blink_ms != 0U;
	case REMAPPR_STATUS_LED_BONDED:
		/* Still lit: it goes dark when the flash ends. */
		return status_led_flash(timing->flash_ms, facts->bonded_seen, facts->bonded_at_ms,
					now_ms);
	case REMAPPR_STATUS_LED_HEARTBEAT:
		return timing->blink_ms != 0U;
	case REMAPPR_STATUS_LED_ACTIVITY:
		return status_led_flash(timing->flash_ms, facts->activity_seen,
					facts->activity_at_ms, now_ms);
	case REMAPPR_STATUS_LED_BATTERY:
		/* Shown: it ends (and blinks while it lasts, when low). */
		return facts->battery_shown &&
		       (uint32_t)(now_ms - facts->battery_at_ms) < facts->battery_ms;
	default:
		return false; /* PAIRING follows its fact alone; unknown is off */
	}
}
