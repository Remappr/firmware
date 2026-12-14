/*
 * RGB LED render loop against a test strip that counts the frames pushed to
 * it (render.overlay only): a static frame is pushed once and again only at
 * the static re-push interval; every setter that changes the frame wakes the
 * parked loop; an animated effect keeps its frame cadence; dark is one black
 * frame.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases plus a counting led-strip test driver

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/ztest.h>

#include <remappr/rgb.h>
#include <remappr/rgb_led.h>

#if DT_HAS_COMPAT_STATUS_OKAY(vnd_counting_strip)

#define STRIP DT_NODELABEL(count_strip)

static atomic_t pushes;
static struct led_rgb first_px;

static int cs_update(const struct device *dev, struct led_rgb *px, size_t n)
{
	ARG_UNUSED(dev);
	first_px = (n > 0U) ? px[0] : (struct led_rgb){0};
	atomic_inc(&pushes);
	return 0;
}

static size_t cs_length(const struct device *dev)
{
	ARG_UNUSED(dev);
	return DT_PROP(STRIP, chain_length);
}

static DEVICE_API(led_strip, cs_api) = {
	.update_rgb = cs_update,
	.length = cs_length,
};

DEVICE_DT_DEFINE(STRIP, NULL, NULL, NULL, NULL, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEVICE,
		 &cs_api);

static const struct remappr_rgb_sync solid = {.effect = REMAPPR_RGB_SOLID, .sat = 255, .val = 200};

/* Frames pushed during the next @p ms. */
static int pushes_over(int ms)
{
	const atomic_val_t before = atomic_get(&pushes);

	k_msleep(ms);
	return (int)(atomic_get(&pushes) - before);
}

static void *setup(void)
{
	zassert_ok(remappr_rgb_led_init());
	remappr_rgb_led_set_output_pct(100);
	return NULL;
}

/* Each case starts from a solid frame already shown and the loop parked. */
static void before(void *f)
{
	ARG_UNUSED(f);
	(void)remappr_rgb_led_set(&solid);
	k_msleep(30);
}

ZTEST(rgb_led_render, test_static_frame_is_pushed_once)
{
	struct remappr_rgb_sync dimmer = solid;

	dimmer.val = 100;
	(void)remappr_rgb_led_set(&dimmer);
	zassert_true(pushes_over(30) >= 1, "a new frame is pushed");
	zassert_equal(pushes_over(500), 0, "a static frame is not pushed again");
	zassert_equal(pushes_over(700), 1, "only at the static re-push interval");
}

ZTEST(rgb_led_render, test_setters_wake_the_parked_loop)
{
	struct remappr_rgb_sync blue = solid;

	blue.hue = 170;
	(void)remappr_rgb_led_set(&blue);
	zassert_equal(pushes_over(30), 1, "set");
	zassert_true(first_px.b > first_px.r, "the new colour is shown");

	remappr_rgb_led_set_brightness(128);
	zassert_equal(pushes_over(30), 1, "brightness");
	remappr_rgb_led_set_brightness(128);
	zassert_equal(pushes_over(30), 0, "the same brightness changes nothing");

	remappr_rgb_led_set_layer(1);
	zassert_equal(pushes_over(30), 1, "layer");
	remappr_rgb_led_set_layer(0);
	zassert_equal(pushes_over(30), 1, "layer back");
	remappr_rgb_led_set_brightness(255);
}

ZTEST(rgb_led_render, test_animation_keeps_its_cadence)
{
	const struct remappr_rgb_sync breathing = {
		.effect = REMAPPR_RGB_BREATHING, .sat = 255, .val = 200, .speed = 128,
	};
	const int frames = 200 / CONFIG_REMAPPR_RGB_LED_FRAME_MS;

	(void)remappr_rgb_led_set(&breathing);
	zassert_true(pushes_over(200) >= frames / 2, "an animation is pushed every frame");

	(void)remappr_rgb_led_set(&solid);
	k_msleep(30);
	zassert_equal(pushes_over(300), 0, "back to static: the loop parks");
}

ZTEST(rgb_led_render, test_dark_is_one_black_frame)
{
	remappr_rgb_led_set_output_pct(0);
	zassert_equal(pushes_over(30), 1, "one black frame");
	zassert_equal(first_px.r | first_px.g | first_px.b, 0);
	zassert_equal(pushes_over(1500), 0, "dark: nothing more, not even the re-push");

	remappr_rgb_led_set_output_pct(100);
	zassert_equal(pushes_over(30), 1, "lit again");
	zassert_true((first_px.r | first_px.g | first_px.b) != 0);
}

ZTEST_SUITE(rgb_led_render, NULL, setup, before, NULL, NULL);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(vnd_counting_strip) */
