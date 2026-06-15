/*
 * Remappr dongle status LEDs (see led.h).
 *
 * Heartbeat runs off a k_timer so it keeps blinking regardless of what the
 * single-threaded receiver loop is doing — a frozen loop with a live blink
 * still tells you "powered, scheduler alive", which is exactly the bench
 * question. The RGB channels are driven directly by the loop's state changes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "led.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

/* LD1 = single green LED (heartbeat). LD2 = RGB; only the green (bonded flash)
 * and blue (pairing window) channels are used. Aliases come from the
 * nrf52840dongle board devicetree. */
#define HEARTBEAT_NODE  DT_ALIAS(led0)
#define RGB_GREEN_NODE  DT_ALIAS(led2)
#define RGB_BLUE_NODE   DT_ALIAS(led3)

static const struct gpio_dt_spec heartbeat =
	GPIO_DT_SPEC_GET_OR(HEARTBEAT_NODE, gpios, {0});
static const struct gpio_dt_spec rgb_green =
	GPIO_DT_SPEC_GET_OR(RGB_GREEN_NODE, gpios, {0});
static const struct gpio_dt_spec rgb_blue =
	GPIO_DT_SPEC_GET_OR(RGB_BLUE_NODE, gpios, {0});

#define HEARTBEAT_PERIOD_MS 500
#define BOND_FLASH_MS       1500

static void heartbeat_expiry(struct k_timer *t)
{
	ARG_UNUSED(t);

	if (heartbeat.port != NULL) {
		(void)gpio_pin_toggle_dt(&heartbeat);
	}
}

static void bond_flash_expiry(struct k_timer *t)
{
	ARG_UNUSED(t);

	if (rgb_green.port != NULL) {
		(void)gpio_pin_set_dt(&rgb_green, 0);
	}
}

K_TIMER_DEFINE(heartbeat_timer, heartbeat_expiry, NULL);
K_TIMER_DEFINE(bond_flash_timer, bond_flash_expiry, NULL);

static void configure(const struct gpio_dt_spec *led)
{
	if (led->port == NULL || !gpio_is_ready_dt(led)) {
		return;
	}
	(void)gpio_pin_configure_dt(led, GPIO_OUTPUT_INACTIVE);
}

void remappr_dongle_led_init(void)
{
	configure(&heartbeat);
	configure(&rgb_green);
	configure(&rgb_blue);

	if (heartbeat.port != NULL) {
		k_timer_start(&heartbeat_timer, K_MSEC(HEARTBEAT_PERIOD_MS),
			      K_MSEC(HEARTBEAT_PERIOD_MS));
	}
}

void remappr_dongle_led_pairing(bool open)
{
	if (rgb_blue.port != NULL) {
		(void)gpio_pin_set_dt(&rgb_blue, open ? 1 : 0);
	}
}

void remappr_dongle_led_bonded(void)
{
	if (rgb_green.port == NULL) {
		return;
	}
	(void)gpio_pin_set_dt(&rgb_green, 1);
	k_timer_start(&bond_flash_timer, K_MSEC(BOND_FLASH_MS), K_NO_WAIT);
}
