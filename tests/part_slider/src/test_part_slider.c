/*
 * The analog slider as a SLIDER part (drivers/input/slider/remappr_slider.c +
 * remappr_slider_adapter.c): one remappr,slider node on the emulated ADC is
 * one input device reporting 0..255 and one part with its read period, invert
 * and deadband, a two-phase calibration (the travel's ends, then the rest's
 * jitter as a noise floor under the deadband; BEGIN, NEXT, UNDO, RESET) and
 * its readings. Asleep it stops reading. The slider service
 * hands every move to the image's binding hook by rank, and refuses a
 * TBL_SLIDER naming a slider the image does not have.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the slider driver and its part adapter, no abstraction

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/adc/adc_emul.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/config_consumer.h>
#include <remappr/part_registry.h>
#include <remappr/slider.h>
#include <remappr/slider_input.h>
#include <remappr/ui_input.h>

#include "blob_builder.h"

#define PROC   REMAPPR_SENSOR_PROC_AXIS_CALIBRATION
#define PERIOD 10 /* the overlay's poll-ms */

static const struct device *const adc = DEVICE_DT_GET(DT_NODELABEL(adc_emul));
static const struct device *const fader = DEVICE_DT_GET(DT_NODELABEL(fader));

static int32_t last_pos = -1;
static uint32_t reports;

static void on_input(struct input_event *evt, void *user)
{
	ARG_UNUSED(user);
	if (evt->type == INPUT_EV_ABS && evt->code == REMAPPR_SLIDER_ABS_CODE) {
		last_pos = evt->value;
		reports++;
	}
	remappr_slider_feed(evt->dev, evt->code, evt->value); /* as a node's router does */
}

INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(DT_NODELABEL(fader)), on_input, NULL);

/* Put the wiper at @p mv and let a few reads pass. */
static void wiper(uint32_t mv)
{
	zassert_ok(adc_emul_const_value_set(adc, 0, mv));
	k_msleep(PERIOD * 4);
}

static int32_t setting(uint8_t id)
{
	int32_t v = -1;

	zassert_ok(remappr_part_at(0)->api->get(fader, 0, id, &v));
	return v;
}

static int run(uint8_t step, struct remappr_part_status *st)
{
	return remappr_part_run(0, 0, PROC, step, st);
}

static void *suite_setup(void)
{
	zassert_ok(remappr_part_start());
	return NULL;
}

/* Every case starts on the full scale, not inverted, awake. */
static void before(void *f)
{
	struct remappr_part_status st;
	int32_t applied = 0;

	ARG_UNUSED(f);
	zassert_ok(run(REMAPPR_PART_STEP_RESET, &st));
	zassert_ok(remappr_part_set(0, REMAPPR_SENSOR_AXIS_INVERT, 0, &applied));
	zassert_ok(remappr_part_power(REMAPPR_POWER_ACTIVE));
}

ZTEST_SUITE(part_slider, NULL, suite_setup, before, NULL, NULL);

ZTEST(part_slider, test_1_one_slider_part)
{
	const struct remappr_part_desc *d = remappr_part_at(0)->desc;

	zassert_equal(remappr_part_count(), 1);
	zassert_equal(d->cls, REMAPPR_SENSOR_CLASS_SLIDER);
	zassert_equal(remappr_part_channels(d), 1);
	zassert_equal(d->io_count, 1);
	zassert_equal(d->io[0].kind, REMAPPR_PART_IO_ABS);
	zassert_equal(d->io[0].a, 8, "position is 8 bits");
	zassert_equal(d->setting_count, 3);
	zassert_equal(d->procedure_count, 1);
	zassert_equal(d->procedures[0].id, PROC);
	zassert_equal(d->procedures[0].phases, 2);
	zassert_equal(remappr_part_class_rank(fader, REMAPPR_SENSOR_CLASS_SLIDER), 0);
}

ZTEST(part_slider, test_2_defaults_from_the_board)
{
	zassert_equal(setting(REMAPPR_SENSOR_SCAN_PERIOD_MS), PERIOD, "poll-ms");
	zassert_equal(setting(REMAPPR_SENSOR_DEADBAND), 2, "remappr,setting-defaults");
	zassert_equal(setting(REMAPPR_SENSOR_AXIS_INVERT), 0);
}

ZTEST(part_slider, test_3_position_over_the_full_scale)
{
	wiper(0);
	zassert_equal(last_pos, 0);
	wiper(1650); /* raw 2047 */
	zassert_equal(last_pos, 127);
	wiper(3300);
	zassert_equal(last_pos, 255);
}

ZTEST(part_slider, test_4_deadband_and_invert)
{
	int32_t applied = 0;

	wiper(1650);
	zassert_equal(last_pos, 127);

	const uint32_t before_n = reports;

	wiper(1660); /* +1 step: inside the deadband of 2 */
	zassert_equal(reports, before_n, "a jitter is not reported");

	/* Inverting reports the flipped position at once, without a move. */
	zassert_ok(remappr_part_set(0, REMAPPR_SENSOR_AXIS_INVERT, 1, &applied));
	k_msleep(PERIOD * 4);
	zassert_equal(last_pos, 127, "1660 mV reads 128, inverted 255 - 128");
	wiper(3300);
	zassert_equal(last_pos, 0);
}

ZTEST(part_slider, test_5_calibration_takes_the_travel)
{
	struct remappr_part_status st;
	uint8_t buf[8];

	wiper(1650); /* the sweep starts mid-travel */
	zassert_ok(run(REMAPPR_PART_STEP_BEGIN, &st));
	zassert_equal(st.state, REMAPPR_PART_STATE_RUNNING);
	zassert_equal(st.phase, 1);

	/* A sweep that did not travel 1/8 of the scale is refused, and keeps running. */
	wiper(1600);
	wiper(1700);
	zassert_equal(run(REMAPPR_PART_STEP_NEXT, &st), -EAGAIN);

	wiper(825);  /* raw 1023 */
	wiper(2475); /* raw 3071 */
	zassert_ok(run(REMAPPR_PART_STEP_NEXT, &st));
	zassert_equal(st.state, REMAPPR_PART_STATE_RUNNING);
	zassert_equal(st.phase, 2, "let go: the rest");

	/* The rest takes a second; the travel waits for it. */
	zassert_equal(run(REMAPPR_PART_STEP_NEXT, &st), -EAGAIN);
	k_msleep(1000);
	zassert_ok(run(REMAPPR_PART_STEP_NEXT, &st));
	zassert_equal(st.state, REMAPPR_PART_STATE_DONE);
	zassert_true(remappr_part_at(0)->api->has_result(fader, 0, PROC));

	uint16_t lo = 0;
	uint16_t hi = 0;

	remappr_slider_range(fader, &lo, &hi);
	zassert_equal(lo, 1023);
	zassert_equal(hi, 3071);

	/* The worn travel now reads the whole 0..255. */
	wiper(825);
	zassert_equal(last_pos, 0);
	wiper(1650);
	zassert_equal(last_pos, 127);
	wiper(3300);
	zassert_equal(last_pos, 255, "past the calibrated top clamps");

	/* The result is the two ends, little-endian, and the floor (a still
	 * emulated wiper: no jitter, one step). */
	zassert_equal(remappr_part_at(0)->api->result_export(fader, 0, PROC, buf, sizeof(buf)), 5);
	zassert_equal(buf[0] | (buf[1] << 8), 1023);
	zassert_equal(buf[2] | (buf[3] << 8), 3071);
	zassert_equal(buf[4], 1);

	int32_t m[4];

	zassert_ok(remappr_part_at(0)->api->metrics(fader, 0, m));
	zassert_equal(m[0], 4095, "raw");
	zassert_equal(m[1], 1023, "cal min");
	zassert_equal(m[2], 3071, "cal max");
	zassert_equal(m[3], 1, "noise floor");
}

/* The rest's jitter, in 0..255 steps of the new travel, plus one is the
 * noise floor: the slider gates with it when the deadband is smaller. A rest
 * that moved is measured again; RESET and UNDO carry the floor along. */
ZTEST(part_slider, test_5b_rest_sets_the_noise_floor)
{
	struct remappr_part_status st;
	int32_t applied = 0;

	zassert_equal(remappr_slider_floor(fader), 0, "full scale: no floor");
	zassert_ok(remappr_part_set(0, REMAPPR_SENSOR_DEADBAND, 1, &applied));

	zassert_ok(run(REMAPPR_PART_STEP_BEGIN, &st));
	wiper(825);  /* raw 1023 */
	wiper(2475); /* raw 3071 */
	zassert_ok(run(REMAPPR_PART_STEP_NEXT, &st));

	/* Moved during the rest: refused, the rest starts again. */
	wiper(1000);
	wiper(2000);
	k_msleep(1000);
	zassert_equal(run(REMAPPR_PART_STEP_NEXT, &st), -EAGAIN);
	zassert_equal(st.phase, 2);

	/* A still rest that wanders a little. */
	wiper(1650);
	const uint16_t a = remappr_slider_raw(fader);

	zassert_ok(remappr_slider_rest_begin(fader)); /* from here only */
	wiper(1666);
	const uint16_t b = remappr_slider_raw(fader);

	wiper(1650);
	k_msleep(1000);
	zassert_ok(run(REMAPPR_PART_STEP_NEXT, &st));
	zassert_equal(st.state, REMAPPR_PART_STATE_DONE);

	const uint8_t floor = remappr_ui_slider_noise(b - a, 1023, 3071) + 1U;

	zassert_true(floor >= 2, "the fixture wanders at least a step");
	zassert_equal(remappr_slider_floor(fader), floor);
	zassert_equal(setting(REMAPPR_SENSOR_DEADBAND), 1, "the setting is left alone");

	/* The floor gates: wandering by the rest's jitter reports nothing (the
	 * new travel publishes once first). */
	wiper(1650);
	const int32_t at = last_pos;

	wiper(1666);
	zassert_equal(last_pos, at, "jitter stays inside the floor");

	/* RESET drops the floor; UNDO brings it back. */
	zassert_ok(run(REMAPPR_PART_STEP_RESET, &st));
	zassert_equal(remappr_slider_floor(fader), 0);
	zassert_ok(run(REMAPPR_PART_STEP_UNDO, &st));
	zassert_equal(remappr_slider_floor(fader), floor);

	/* A result from before the rest phase loads with no floor; a floor past
	 * the widest deadband is refused. */
	const struct remappr_part_api *api = remappr_part_at(0)->api;

	zassert_ok(api->result_import(fader, 0, PROC, (const uint8_t[4]){0x00, 0x02, 0x00, 0x0E}, 4));
	zassert_equal(remappr_slider_floor(fader), 0);
	zassert_ok(api->result_import(fader, 0, PROC,
				      (const uint8_t[5]){0x00, 0x02, 0x00, 0x0E, 3}, 5));
	zassert_equal(remappr_slider_floor(fader), 3);
	zassert_equal(api->result_import(fader, 0, PROC,
					 (const uint8_t[5]){0x00, 0x02, 0x00, 0x0E, 33}, 5),
		      -EINVAL);
	zassert_ok(remappr_part_set(0, REMAPPR_SENSOR_DEADBAND, 4, &applied));
}

ZTEST(part_slider, test_6_undo_reset_import)
{
	struct remappr_part_status st;
	const struct remappr_part_api *api = remappr_part_at(0)->api;
	const uint8_t blob[4] = {0x00, 0x02, 0x00, 0x0E}; /* 512 .. 3584 */
	uint16_t lo = 0;
	uint16_t hi = 0;

	zassert_ok(api->result_import(fader, 0, PROC, blob, sizeof(blob)));
	remappr_slider_range(fader, &lo, &hi);
	zassert_equal(lo, 512);
	zassert_equal(hi, 3584);
	zassert_true(api->has_result(fader, 0, PROC));

	/* RESET goes back to the full scale; UNDO brings the travel back. */
	zassert_ok(run(REMAPPR_PART_STEP_RESET, &st));
	remappr_slider_range(fader, &lo, &hi);
	zassert_equal(hi, 4095);
	zassert_false(api->has_result(fader, 0, PROC));

	zassert_ok(run(REMAPPR_PART_STEP_UNDO, &st));
	remappr_slider_range(fader, &lo, &hi);
	zassert_equal(lo, 512);
	zassert_equal(hi, 3584);
	zassert_true(api->has_result(fader, 0, PROC));

	/* A bad result is refused; none forgets it. */
	const uint8_t bad[4] = {0x00, 0x10, 0x00, 0x01}; /* lo > hi */

	zassert_equal(api->result_import(fader, 0, PROC, bad, sizeof(bad)), -EINVAL);
	zassert_ok(api->result_import(fader, 0, PROC, NULL, 0));
	zassert_false(api->has_result(fader, 0, PROC));
	zassert_equal(api->result_export(fader, 0, PROC, (uint8_t[4]){0}, 4), -ENOENT);
}

ZTEST(part_slider, test_7_asleep_it_stops_reading)
{
	/* From the far end: a move within the deadband of what the last test left
	 * reported (its re-publish lands one median read late) would not report. */
	wiper(3300);
	wiper(1650);
	zassert_equal(last_pos, 127);

	zassert_ok(remappr_part_power(REMAPPR_POWER_SLEEP));

	const uint32_t before_n = reports;

	wiper(3300);
	zassert_equal(reports, before_n, "no reads asleep");

	/* Awake, it reports where it is, once. */
	zassert_ok(remappr_part_power(REMAPPR_POWER_ACTIVE));
	k_msleep(PERIOD * 4);
	zassert_equal(last_pos, 255);
}

/* ---- the slider service: TBL_SLIDER through the image's hook (§4b) ------------ */

static struct remappr_slider_move seen[8];
static size_t seen_n;
static enum remappr_slider_result bind_says;

static enum remappr_slider_result bind(const struct remappr_slider_move *mv,
				       struct remappr_slider_level *level)
{
	ARG_UNUSED(level);
	if (seen_n < ARRAY_SIZE(seen)) {
		seen[seen_n++] = *mv;
	}
	return bind_says;
}

ZTEST(part_slider, test_8_service_hands_moves_to_the_hook)
{
	wiper(0);
	remappr_slider_poll(NULL); /* settle: the service's last position = 0 */
	seen_n = 0;
	bind_says = REMAPPR_SLIDER_DONE;

	remappr_slider_poll(bind);
	zassert_equal(seen_n, 0, "nothing moved");

	wiper(3300);
	remappr_slider_poll(bind);
	zassert_equal(seen_n, 1);
	zassert_equal(seen[0].slider, 0, "rank among SLIDER parts");
	zassert_equal(seen[0].from, 0);
	zassert_equal(seen[0].to, 255);

	wiper(1650);
	remappr_slider_poll(bind);
	zassert_equal(seen_n, 2);
	zassert_equal(seen[1].from, 255, "from = the last position handed");
	zassert_equal(seen[1].to, 127);
}

/* TBL_SLIDER may name this image's sliders and the followers' it takes
 * (REMOTE_MAX 2 here: ranks 0..2), nothing past them. */
ZTEST(part_slider, test_9_config_names_existing_sliders_only)
{
	static const uint16_t binds[1] = {0};
	static const struct {
		uint8_t rank;
		int want;
	} cases[] = {
		{0, REMAPPR_CONFIG_OK},           /* our own fader */
		{2, REMAPPR_CONFIG_OK},           /* a follower's, the last we take */
		{3, REMAPPR_CONFIG_ERR_REFERENCE}, /* past them */
	};
	static struct bb b;

	zassert_equal(remappr_slider_local_count(), 1);
	zassert_equal(remappr_slider_cluster_max(), 3);
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		const uint8_t e[6] = {cases[i].rank, REMAPPR_SLIDER_ANY_LAYER,
				      REMAPPR_SLIDER_KIND_LEVEL,
				      REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, 0, 255};

		bb_init(&b);
		bb_layer(&b, 1, 1, 200, 0);
		bb_behaviors_begin(&b, 1);
		bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
		bb_behaviors_end(&b);
		bb_bindings(&b, binds, 1);
		bb_sliders_begin(&b, 1);
		bb_slider(&b, e, REMAPPR_SLIDER_BH_NONE, REMAPPR_SLIDER_BH_NONE);
		bb_sliders_end(&b);
		bb_finalize(&b, 2, 1, 1);
		zassert_equal(remappr_config_consumers_check(b.buf, b.len), cases[i].want,
			      "slider rank %u", cases[i].rank);
	}
}

/* A follower's slider (slider cluster proposal A1): handed to the hook with
 * its cluster index and a `from` the service keeps; one past what this image
 * takes, or one of our own index, is dropped. */
ZTEST(part_slider, test_10_followers_sliders_go_through_the_hook)
{
	seen_n = 0;
	bind_says = REMAPPR_SLIDER_DONE;

	remappr_slider_remote(1, 40, bind);
	zassert_equal(seen_n, 1);
	zassert_equal(seen[0].slider, 1);
	zassert_equal(seen[0].from, 40, "first move: from = where it is");
	zassert_equal(seen[0].to, 40);

	remappr_slider_remote(1, 200, bind);
	zassert_equal(seen_n, 2);
	zassert_equal(seen[1].from, 40);
	zassert_equal(seen[1].to, 200);

	remappr_slider_remote(2, 10, bind);
	zassert_equal(seen_n, 3);
	zassert_equal(seen[2].slider, 2);
	zassert_equal(seen[2].from, 10, "each follower slider keeps its own last");

	remappr_slider_remote(3, 10, bind); /* past REMOTE_MAX */
	remappr_slider_remote(0, 10, bind); /* ours: not a remote index */
	zassert_equal(seen_n, 3, "dropped");
}
