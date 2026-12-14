/*
 * Part subsystem settle retries: a part that is not ready is tried quickly at
 * first, then less and less often up to the longest period, and after the last
 * try no more (it costs no wakeups). A new config starts the tries over; once
 * the part is ready it settles and is not tried again.
 *
 * prj.conf sets fast 10 ms x 2, slow from 20 ms doubling to 80 ms, 8 tries.
 * The cases run in name order over one fake part.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases plus a fake part adapter, no abstraction

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/part_registry.h>

#define TRIES_MAX CONFIG_REMAPPR_PART_SETTLE_TRIES_MAX
#define SLACK_MS  2

static struct {
	bool ready;
	int calls;
	int64_t at[64];
} fp;

static bool f_ready(const struct device *dev)
{
	ARG_UNUSED(dev);
	if (fp.calls < (int)ARRAY_SIZE(fp.at)) {
		fp.at[fp.calls] = k_uptime_get();
	}
	fp.calls++;
	return fp.ready;
}

static int f_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	ARG_UNUSED(id);
	*value = 0;
	return 0;
}

static int f_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
		 int32_t *applied)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ch);
	ARG_UNUSED(id);
	*applied = value;
	return 0;
}

static const struct remappr_part_api fake_api = {
	.ready = f_ready,
	.get = f_get,
	.set = f_set,
};

static const struct remappr_part_setting fake_settings[] = {
	{.id = REMAPPR_SENSOR_ANGLE_TUNE, .type = REMAPPR_PART_TYPE_INT, .min = -30,
	 .max = 30, .step = 1, .name = "Tune"},
};

static const struct remappr_part_desc fake_desc = {
	.name = "SLOW", .cls = REMAPPR_SENSOR_CLASS_POINTER, .model_id = 0x0001,
	.settings = fake_settings, .setting_count = ARRAY_SIZE(fake_settings),
};

static const struct device fake_dev = {.name = "slow"};

REMAPPR_PART_DEFINE(slow_part_0, .desc = &fake_desc, .dev = &fake_dev, .api = &fake_api);

ZTEST_SUITE(part_settle, NULL, NULL, NULL, NULL, NULL);

ZTEST(part_settle, test_1_backs_off_then_stops)
{
	/* Waits after each try: quick twice, then doubling up to the cap. */
	static const int64_t gaps[TRIES_MAX - 1] = {10, 10, 20, 40, 80, 80, 80};

	zassert_ok(remappr_part_start());
	k_msleep(1000);
	zassert_equal(fp.calls, TRIES_MAX, "tried %d times", fp.calls);
	for (int i = 1; i < TRIES_MAX; i++) {
		const int64_t gap = fp.at[i] - fp.at[i - 1];

		zassert_true(gap >= gaps[i - 1] && gap <= gaps[i - 1] + SLACK_MS,
			     "wait %d: %lld ms, expected %lld", i, gap, gaps[i - 1]);
	}

	k_msleep(2000);
	zassert_equal(fp.calls, TRIES_MAX, "no more tries once they are spent");
}

ZTEST(part_settle, test_2_new_config_tries_again_until_settled)
{
	const int before = fp.calls;

	zassert_equal(remappr_part_config_apply(NULL, 0), 0);
	k_msleep(25);
	zassert_equal(fp.calls - before, 3, "quick tries again (0, 10, 20 ms)");

	fp.ready = true;
	k_msleep(100);

	const int settled_at = fp.calls;

	k_msleep(500);
	zassert_equal(fp.calls, settled_at, "a settled part is not tried again");
}
