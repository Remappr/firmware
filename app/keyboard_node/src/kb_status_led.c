/*
 * Remappr keyboard node — onboard status LED.
 *
 * The link-status LED, mirroring the dongle (app/dongle/src/led.c): a k_timer
 * blinks LD1 (~1 Hz) while the radio link is down — which doubles as a "powered,
 * alive" sign — and holds it solid once the link is up. Guarded so boards without
 * the led0 alias (native_sim) still build (kb_status_leds_init() is then a no-op).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

#include <remappr/radio.h>

#include "kb_internal.h"

#if DT_NODE_EXISTS(DT_ALIAS(led0))
static const struct gpio_dt_spec status_led_link =
	GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#define HAVE_LINK_LED 1
#endif

#define LINK_BLINK_PERIOD_MS CONFIG_REMAPPR_KB_LINK_BLINK_MS

#ifdef HAVE_LINK_LED
/* Runs in the timer ISR; remappr_radio_ready() is a tearing-free read and nRF
 * GPIO writes are register-direct, so both are ISR-safe (as on the dongle). */
static void status_led_expiry(struct k_timer *t)
{
	ARG_UNUSED(t);

	bool linked = false;

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	linked = remappr_radio_ready();
#endif
	if (gpio_is_ready_dt(&status_led_link)) {
		if (linked) {
			(void)gpio_pin_set_dt(&status_led_link, 1); /* solid */
		} else {
			(void)gpio_pin_toggle_dt(&status_led_link); /* blink */
		}
	}
}

K_TIMER_DEFINE(status_led_timer, status_led_expiry, NULL);
#endif /* HAVE_LINK_LED */

void kb_status_leds_init(void)
{
#ifdef HAVE_LINK_LED
	if (gpio_is_ready_dt(&status_led_link)) {
		(void)gpio_pin_configure_dt(&status_led_link,
					    GPIO_OUTPUT_INACTIVE);
		k_timer_start(&status_led_timer, K_MSEC(LINK_BLINK_PERIOD_MS),
			      K_MSEC(LINK_BLINK_PERIOD_MS));
	}
#endif
}
