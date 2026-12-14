/*
 * Status LED service (subsys/remappr/ui/status_led) end to end on native_sim:
 * the LEDs come only from the `remappr,status-led` nodes in app.overlay, and the
 * test reads the emulated GPIO outputs after reporting facts.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/status_led.h>

#define GPIO_NODE DT_NODELABEL(gpio0)
#define PIN_LINK  0
#define PIN_PAIR  1
#define PIN_BOND  2 /* active low */

static const struct device *const gpio = DEVICE_DT_GET(GPIO_NODE);

/* Long enough for the service tick (50 ms) to apply the latest facts. */
#define SETTLE_MS (CONFIG_REMAPPR_STATUS_LED_TICK_MS * 2 + 10)

static int pin(gpio_pin_t p)
{
	return gpio_emul_output_get(gpio, p);
}

ZTEST(status_led_svc, test_service_enabled_by_devicetree)
{
	zassert_true(IS_ENABLED(CONFIG_REMAPPR_STATUS_LED_SVC),
		     "a remappr,status-led node must enable the service");
}

ZTEST(status_led_svc, test_link_blinks_then_holds)
{
	int seen[2] = {0, 0};

	remappr_status_led_link(false);
	for (int i = 0; i < 12; i++) {
		k_msleep(25);
		seen[pin(PIN_LINK) ? 1 : 0]++;
	}
	zassert_true(seen[0] > 0 && seen[1] > 0, "link LED must blink while down");

	remappr_status_led_link(true);
	k_msleep(SETTLE_MS);
	for (int i = 0; i < 6; i++) {
		zassert_equal(pin(PIN_LINK), 1, "link LED must be solid while up");
		k_msleep(40);
	}
}

ZTEST(status_led_svc, test_pairing_window)
{
	remappr_status_led_pairing(true);
	k_msleep(SETTLE_MS);
	zassert_equal(pin(PIN_PAIR), 1);

	remappr_status_led_pairing(false);
	k_msleep(SETTLE_MS);
	zassert_equal(pin(PIN_PAIR), 0);
}

ZTEST(status_led_svc, test_bonded_flash_respects_active_low)
{
	k_msleep(SETTLE_MS);
	zassert_equal(pin(PIN_BOND), 1, "active-low LED off = pin high");

	remappr_status_led_bonded();
	k_msleep(SETTLE_MS);
	zassert_equal(pin(PIN_BOND), 0, "lit = pin low");

	k_msleep(300);
	zassert_equal(pin(PIN_BOND), 1, "flash-ms 300 has passed");
}

ZTEST_SUITE(status_led_svc, NULL, NULL, NULL, NULL, NULL);
