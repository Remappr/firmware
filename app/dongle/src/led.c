/*
 * Remappr dongle status LEDs (see led.h).
 *
 * The link LED (LD1) runs off a k_timer so it keeps blinking regardless of what
 * the single-threaded receiver loop is doing. The receiver loop pushes the
 * current link state via remappr_dongle_led_link(): linked -> the timer forces
 * the LED solid ON, unlinked -> it toggles (~1 Hz blink), which also doubles as
 * a "powered, scheduler alive" sign. The RGB channels are driven directly by
 * the loop's pairing/bond state changes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "led.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

/* LD1 = single green LED (link status). LD2 = RGB; only the green (bonded
 * flash) and blue (pairing window) channels are used. Aliases come from the
 * nrf52840dongle board devicetree. */
#define LINK_NODE       DT_ALIAS(led0)
#define RGB_GREEN_NODE  DT_ALIAS(led2)
#define RGB_BLUE_NODE   DT_ALIAS(led3)

static const struct gpio_dt_spec link_led =
	GPIO_DT_SPEC_GET_OR(LINK_NODE, gpios, {0});
static const struct gpio_dt_spec rgb_green =
	GPIO_DT_SPEC_GET_OR(RGB_GREEN_NODE, gpios, {0});
static const struct gpio_dt_spec rgb_blue =
	GPIO_DT_SPEC_GET_OR(RGB_BLUE_NODE, gpios, {0});

#define LINK_BLINK_PERIOD_MS CONFIG_REMAPPR_DONGLE_LINK_BLINK_MS
#define BOND_FLASH_MS        CONFIG_REMAPPR_DONGLE_BOND_FLASH_MS

/* Set by the receiver loop, read by the timer ISR. Single aligned bool ->
 * tearing-free on this target. */
static volatile bool link_up;

static void link_blink_expiry(struct k_timer *t)
{
	ARG_UNUSED(t);

	if (link_led.port == NULL) {
		return;
	}
	if (link_up) {
		(void)gpio_pin_set_dt(&link_led, 1); /* linked -> solid ON */
	} else {
		(void)gpio_pin_toggle_dt(&link_led); /* searching -> blink */
	}
}

static void bond_flash_expiry(struct k_timer *t)
{
	ARG_UNUSED(t);

	if (rgb_green.port != NULL) {
		(void)gpio_pin_set_dt(&rgb_green, 0);
	}
}

K_TIMER_DEFINE(link_timer, link_blink_expiry, NULL);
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
	configure(&link_led);
	configure(&rgb_green);
	configure(&rgb_blue);

	if (link_led.port != NULL) {
		k_timer_start(&link_timer, K_MSEC(LINK_BLINK_PERIOD_MS),
			      K_MSEC(LINK_BLINK_PERIOD_MS));
	}
}

void remappr_dongle_led_link(bool linked)
{
	link_up = linked;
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
