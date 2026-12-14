/*
 * Status LEDs as a part (sleep / wake phase 2): one LED-class part with a
 * channel per `remappr,status-led` node, each with an "In sleep" off / on
 * setting (off by default). Asleep, the LEDs set to off go dark and the ones
 * set to on keep showing their function; awake, all follow their function.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/part_registry.h>
#include <remappr/status_led.h>

#define PIN_PAIR 1
#define PIN_BOND 2 /* active low */
#define CH_PAIR  1 /* devicetree order: link, pairing, bonded */

#define SETTLE_MS (CONFIG_REMAPPR_STATUS_LED_TICK_MS * 2 + 10)

static const struct device *const gpio = DEVICE_DT_GET(DT_NODELABEL(gpio0));

static const struct remappr_part *led_part(void)
{
	const int i = remappr_part_find(REMAPPR_SENSOR_CLASS_LED, REMAPPR_SENSOR_SLEEP_MODE);

	zassert_true(i >= 0, "the status LEDs must be a part");
	return remappr_part_at((uint8_t)i);
}

static void set_mode(uint8_t ch, int32_t mode)
{
	const struct remappr_part *p = led_part();
	int32_t applied;

	zassert_ok(p->api->set(p->dev, ch, REMAPPR_SENSOR_SLEEP_MODE, mode, &applied));
	zassert_equal(applied, mode);
}

static void after(void *f)
{
	ARG_UNUSED(f);
	for (uint8_t ch = 0; ch < 3U; ch++) {
		set_mode(ch, REMAPPR_SENSOR_SLEEP_OFF);
	}
	(void)remappr_part_power(REMAPPR_POWER_ACTIVE);
	remappr_status_led_pairing(false);
}

ZTEST(status_led_part, test_descriptor)
{
	const struct remappr_part *p = led_part();
	const struct remappr_part_setting *s =
		remappr_part_setting_find(p->desc, REMAPPR_SENSOR_SLEEP_MODE);
	int32_t v;

	zassert_equal(remappr_part_channels(p->desc), 3U, "a channel per status LED");
	zassert_not_null(s);
	zassert_true(remappr_part_per_channel(s));
	zassert_equal(s->option_count, 2U, "a GPIO LED is off or on, it cannot dim");
	zassert_is_null(remappr_part_setting_find(p->desc, REMAPPR_SENSOR_SLEEP_DIM_PCT));
	zassert_ok(p->api->get(p->dev, CH_PAIR, REMAPPR_SENSOR_SLEEP_MODE, &v));
	zassert_equal(v, REMAPPR_SENSOR_SLEEP_OFF, "dark in sleep by default");
}

ZTEST(status_led_part, test_sleep_darkens_unless_on)
{
	remappr_status_led_pairing(true);
	remappr_status_led_bonded();
	k_msleep(SETTLE_MS);
	zassert_equal(gpio_emul_output_get(gpio, PIN_PAIR), 1);
	zassert_equal(gpio_emul_output_get(gpio, PIN_BOND), 0, "bonded flash lit (active low)");

	zassert_ok(remappr_part_power(REMAPPR_POWER_SLEEP));
	k_msleep(SETTLE_MS);
	zassert_equal(gpio_emul_output_get(gpio, PIN_PAIR), 0, "off in sleep");
	zassert_equal(gpio_emul_output_get(gpio, PIN_BOND), 1, "off in sleep (active low)");

	set_mode(CH_PAIR, REMAPPR_SENSOR_SLEEP_ON);
	k_msleep(SETTLE_MS);
	zassert_equal(gpio_emul_output_get(gpio, PIN_PAIR), 1, "on in sleep shows its function");

	zassert_ok(remappr_part_power(REMAPPR_POWER_ACTIVE));
	remappr_status_led_pairing(false);
	k_msleep(SETTLE_MS);
	zassert_equal(gpio_emul_output_get(gpio, PIN_PAIR), 0, "awake: follows the function");
}

ZTEST(status_led_part, test_idle_leaves_leds_alone)
{
	remappr_status_led_pairing(true);
	zassert_ok(remappr_part_power(REMAPPR_POWER_IDLE));
	k_msleep(SETTLE_MS);
	zassert_equal(gpio_emul_output_get(gpio, PIN_PAIR), 1);
}

ZTEST_SUITE(status_led_part, NULL, NULL, NULL, after, NULL);
