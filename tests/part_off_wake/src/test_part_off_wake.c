/*
 * Power off and the parts (sleep-wake design, phase 5): a part with an
 * arm_off_wake op counts as a wake source and is armed before the device
 * powers off; a part that declares a wake input (REMAPPR_PART_IO_F_WAKE) but
 * cannot wake the device from off keeps it out of power off (count -1), so its
 * input is never left dead; a part with no wake input changes nothing.
 *
 * Built twice: plain, and with OFF_WAKE_DEAD (adds the part whose wake input
 * cannot wake from off).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// pattern-check: skip ztest cases plus fake part adapters, no abstraction

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <remappr/part_registry.h>

static struct {
	int arms;
	int err;
} fake;

static bool f_ready(const struct device *dev)
{
	ARG_UNUSED(dev);
	return true;
}

static int f_arm(const struct device *dev)
{
	ARG_UNUSED(dev);
	fake.arms++;
	return fake.err;
}

static const struct remappr_part_api waker_api = {.ready = f_ready, .arm_off_wake = f_arm};
static const struct remappr_part_api plain_api = {.ready = f_ready};

static const struct remappr_part_io wake_io[] = {
	{.kind = REMAPPR_PART_IO_REL, .count = 2, .flags = REMAPPR_PART_IO_F_WAKE},
};
static const struct remappr_part_io out_io[] = {
	{.kind = REMAPPR_PART_IO_LEVEL, .count = 1},
};

static const struct remappr_part_desc waker_desc = {
	.name = "WAKER", .cls = REMAPPR_SENSOR_CLASS_POINTER, .io = wake_io, .io_count = 1,
};
static const struct remappr_part_desc output_desc = {
	.name = "OUTPUT", .cls = REMAPPR_SENSOR_CLASS_LED, .io = out_io, .io_count = 1,
};

static const struct device waker_dev = {.name = "waker"};
static const struct device output_dev = {.name = "output"};

REMAPPR_PART_DEFINE(part_a_waker, .desc = &waker_desc, .dev = &waker_dev, .api = &waker_api);
REMAPPR_PART_DEFINE(part_b_output, .desc = &output_desc, .dev = &output_dev, .api = &plain_api);

#if defined(OFF_WAKE_DEAD)
static const struct remappr_part_desc matrix_desc = {
	.name = "MATRIX", .cls = REMAPPR_SENSOR_CLASS_MATRIX, .io = wake_io, .io_count = 1,
};
static const struct device matrix_dev = {.name = "matrix"};

REMAPPR_PART_DEFINE(part_c_matrix, .desc = &matrix_desc, .dev = &matrix_dev, .api = &plain_api);
#endif

static void reset(void *f)
{
	ARG_UNUSED(f);
	fake.arms = 0;
	fake.err = 0;
}

ZTEST(part_off_wake, test_count)
{
#if defined(OFF_WAKE_DEAD)
	zassert_equal(remappr_part_off_wake_count(), -1, "a wake input that off would kill");
#else
	zassert_equal(remappr_part_off_wake_count(), 1, "the waker; the output does not count");
#endif
}

ZTEST(part_off_wake, test_arm)
{
	zassert_ok(remappr_part_arm_off_wake());
	zassert_equal(fake.arms, 1);
}

ZTEST(part_off_wake, test_arm_refused_while_active)
{
	fake.err = -EBUSY;
	zassert_equal(remappr_part_arm_off_wake(), -EBUSY);
}

ZTEST_SUITE(part_off_wake, NULL, NULL, reset, NULL, NULL);
