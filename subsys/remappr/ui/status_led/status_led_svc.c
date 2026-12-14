/*
 * Remappr status LED service (see remappr/status_led.h).
 *
 * Builds one entry per `remappr,status-led` devicetree node, configures each
 * LED's GPIO at boot and, on a work-queue tick, sets every LED to the level the
 * pure lib computes from its function, its timing and the facts the image last
 * reported. The facts are atomics, so any thread may report them; GPIO writes
 * happen only on the work queue (thread context, so an LED on an I2C/SPI
 * expander works too). The tick runs only while an LED blinks or flashes; when
 * every level holds (solid, dark) it stops, and reporting a fact starts it
 * again.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT remappr_status_led

#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <remappr/status_led.h>
#if defined(CONFIG_REMAPPR_BATTERY_SVC)
#include <remappr/battery_svc.h>
#endif

LOG_MODULE_REGISTER(remappr_status_led, CONFIG_REMAPPR_STATUS_LED_SVC_LOG_LEVEL);

struct status_led {
	struct gpio_dt_spec gpio;
	enum remappr_status_led_fn fn;
	struct remappr_status_led_timing timing;
	bool ready;
	bool lit;
};

#define STATUS_LED_ENTRY(inst)                                                     \
	{                                                                          \
		.gpio = GPIO_DT_SPEC_GET(DT_INST_PHANDLE(inst, led), gpios),       \
		.fn = (enum remappr_status_led_fn)DT_INST_ENUM_IDX(inst, function), \
		.timing = {                                                        \
			.blink_ms = DT_INST_PROP(inst, blink_ms),                  \
			.flash_ms = DT_INST_PROP(inst, flash_ms),                  \
		},                                                                 \
	},

static struct status_led leds[] = {DT_INST_FOREACH_STATUS_OKAY(STATUS_LED_ENTRY)};

static atomic_t fact_link_up;
static atomic_t fact_pairing_open;
static atomic_t fact_bonded_seen;
static atomic_t fact_bonded_at_ms;
static atomic_t fact_activity_seen;
static atomic_t fact_activity_at_ms;
static atomic_t fact_battery_shown;
static atomic_t fact_battery_at_ms;
static atomic_t fact_battery_ms;
static atomic_t fact_battery_low;
/* LEDs held dark (remappr_status_led_hold_dark), bit i = leds[i]. */
static atomic_t hold_dark;

/* Set once an LED is ready: before that there is nothing to wake. */
static atomic_t started;

static void status_led_tick(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(status_led_work, status_led_tick);

/* A fact changed: tick now if the tick is parked. k_work_schedule, so a tick
 * already due is not moved and a burst of activity costs one tick, not one per
 * report. */
static void status_led_wake(void)
{
	if (atomic_get(&started) != 0) {
		(void)k_work_schedule(&status_led_work, K_NO_WAIT);
	}
}

void remappr_status_led_link(bool up)
{
	if (atomic_set(&fact_link_up, up ? 1 : 0) != (up ? 1 : 0)) {
		status_led_wake();
	}
}

void remappr_status_led_pairing(bool open)
{
	if (atomic_set(&fact_pairing_open, open ? 1 : 0) != (open ? 1 : 0)) {
		status_led_wake();
	}
}

void remappr_status_led_bonded(void)
{
	atomic_set(&fact_bonded_at_ms, (atomic_val_t)k_uptime_get_32());
	atomic_set(&fact_bonded_seen, 1);
	status_led_wake();
}

void remappr_status_led_activity(void)
{
	atomic_set(&fact_activity_at_ms, (atomic_val_t)k_uptime_get_32());
	atomic_set(&fact_activity_seen, 1);
	status_led_wake();
}

void remappr_status_led_battery(bool low, uint32_t ms)
{
	atomic_set(&fact_battery_low, low ? 1 : 0);
	atomic_set(&fact_battery_ms, (atomic_val_t)ms);
	atomic_set(&fact_battery_at_ms, (atomic_val_t)k_uptime_get_32());
	atomic_set(&fact_battery_shown, 1);
	status_led_wake();
}

uint8_t remappr_status_led_count(void)
{
	return (uint8_t)ARRAY_SIZE(leds);
}

void remappr_status_led_hold_dark(uint32_t mask)
{
	if ((uint32_t)atomic_set(&hold_dark, (atomic_val_t)mask) != mask) {
		(void)k_work_reschedule(&status_led_work, K_NO_WAIT);
	}
}

/* Drive @p led to @p lit if it is not there yet. @return false when the write
 * failed (the next tick tries again). */
static bool status_led_write(struct status_led *led, bool lit)
{
	if (lit == led->lit) {
		return true;
	}
	if (gpio_pin_set_dt(&led->gpio, lit ? 1 : 0) != 0) {
		return false;
	}
	led->lit = lit;
	return true;
}

/* Set @p led to its level now. @return true while it needs the next tick: its
 * level can still change with time, or the write failed. */
static bool status_led_show(struct status_led *led, bool dark,
			    const struct remappr_status_led_facts *facts, uint32_t now_ms)
{
	if (!led->ready) {
		return false;
	}
	if (dark) {
		return !status_led_write(led, false);
	}

	const bool lit = remappr_status_led_level(led->fn, &led->timing, facts, now_ms);

	return !status_led_write(led, lit) ||
	       remappr_status_led_animating(led->fn, &led->timing, facts, now_ms);
}

static void status_led_tick(struct k_work *work)
{
	const struct remappr_status_led_facts facts = {
		.link_up = atomic_get(&fact_link_up) != 0,
		.pairing_open = atomic_get(&fact_pairing_open) != 0,
		.bonded_seen = atomic_get(&fact_bonded_seen) != 0,
		.bonded_at_ms = (uint32_t)atomic_get(&fact_bonded_at_ms),
		.activity_seen = atomic_get(&fact_activity_seen) != 0,
		.activity_at_ms = (uint32_t)atomic_get(&fact_activity_at_ms),
		.battery_shown = atomic_get(&fact_battery_shown) != 0,
		.battery_at_ms = (uint32_t)atomic_get(&fact_battery_at_ms),
		.battery_ms = (uint32_t)atomic_get(&fact_battery_ms),
		.battery_low = atomic_get(&fact_battery_low) != 0,
	};
	const uint32_t held = (uint32_t)atomic_get(&hold_dark);
	uint32_t now_ms = k_uptime_get_32();
	bool animating = false;

	for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
		animating = status_led_show(&leds[i], (held & BIT(i)) != 0U, &facts, now_ms) ||
			    animating;
	}
	/* Every level holds (solid, dark, held dark): stop until a fact changes
	 * or an LED is released. */
	if (!animating) {
		return;
	}
	(void)k_work_schedule(k_work_delayable_from_work(work),
			      K_MSEC(CONFIG_REMAPPR_STATUS_LED_TICK_MS));
}

static int status_led_init(void)
{
	size_t ready = 0;

	for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
		struct status_led *led = &leds[i];

		if (!gpio_is_ready_dt(&led->gpio) ||
		    gpio_pin_configure_dt(&led->gpio, GPIO_OUTPUT_INACTIVE) != 0) {
			LOG_WRN("status LED %u not ready", (unsigned int)i);
			continue;
		}
		led->ready = true;
		ready++;
	}
	if (ready > 0) {
		atomic_set(&started, 1);
		(void)k_work_schedule(&status_led_work, K_NO_WAIT);
	}
	return 0;
}

SYS_INIT(status_led_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#if defined(CONFIG_REMAPPR_BATTERY_SVC)
/* The BATTERY function shows the charge when the battery service asks. */
static void status_led_battery_show(const struct remappr_battery_reading *r, bool low,
				    uint32_t ms)
{
	ARG_UNUSED(r);
	remappr_status_led_battery(low, ms);
}

REMAPPR_BATTERY_LISTENER_DEFINE(status_led_battery, .show = status_led_battery_show);
#endif
