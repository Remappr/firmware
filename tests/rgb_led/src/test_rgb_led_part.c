/*
 * The RGB LEDs as a part (sleep / wake phase 2): LED_STRIP class, the "In sleep"
 * settings (off by default / dim / on, dim percent), following the device
 * power level. No hardware is bound here, so this checks the part's contract;
 * the output itself is HW-checked on the rig.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/part_registry.h>

static const struct remappr_part *out_part(void)
{
	const int i = remappr_part_find(REMAPPR_SENSOR_CLASS_LED_STRIP, REMAPPR_SENSOR_SLEEP_MODE);

	zassert_true(i >= 0, "the RGB LEDs must be a part");
	return remappr_part_at((uint8_t)i);
}

ZTEST(rgb_led_part, test_descriptor_and_defaults)
{
	const struct remappr_part *p = out_part();
	const struct remappr_part_setting *mode =
		remappr_part_setting_find(p->desc, REMAPPR_SENSOR_SLEEP_MODE);
	const struct remappr_part_setting *dim =
		remappr_part_setting_find(p->desc, REMAPPR_SENSOR_SLEEP_DIM_PCT);
	int32_t v;

	zassert_str_equal(p->desc->name, "RGB");
	zassert_not_null(mode);
	zassert_equal(mode->option_count, 3U, "off / dim / on");
	zassert_not_null(dim);
	zassert_equal(dim->unit, REMAPPR_PART_UNIT_PERCENT);
	zassert_ok(p->api->get(p->dev, 0U, REMAPPR_SENSOR_SLEEP_MODE, &v));
	zassert_equal(v, REMAPPR_SENSOR_SLEEP_OFF, "dark in sleep unless the user picks otherwise");
	zassert_ok(p->api->get(p->dev, 0U, REMAPPR_SENSOR_SLEEP_DIM_PCT, &v));
	zassert_equal(v, 20);
}

ZTEST(rgb_led_part, test_set_and_follow_levels)
{
	const struct remappr_part *p = out_part();
	int32_t applied;

	zassert_ok(p->api->set(p->dev, 0U, REMAPPR_SENSOR_SLEEP_MODE, REMAPPR_SENSOR_SLEEP_DIM,
			       &applied));
	zassert_ok(p->api->set(p->dev, 0U, REMAPPR_SENSOR_SLEEP_DIM_PCT, 35, &applied));
	zassert_equal(applied, 35);
	zassert_equal(p->api->set(p->dev, 0U, REMAPPR_SENSOR_RESOLUTION, 1, &applied), -EINVAL);

	zassert_ok(remappr_part_power(REMAPPR_POWER_SLEEP));
	zassert_ok(remappr_part_power(REMAPPR_POWER_ACTIVE));
	zassert_ok(p->api->set(p->dev, 0U, REMAPPR_SENSOR_SLEEP_MODE, REMAPPR_SENSOR_SLEEP_OFF,
			       &applied));
	zassert_ok(remappr_part_power(REMAPPR_POWER_SLEEP));
	zassert_ok(remappr_part_power(REMAPPR_POWER_ACTIVE));
}

ZTEST_SUITE(rgb_led_part, NULL, NULL, NULL, NULL, NULL);
