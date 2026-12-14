// Pattern check: Dispatch Map (Tier 0) — applied — a LEVEL target (TBL_SLIDER arg, or the devicetree `function` as its fallback) picks the apply hook from a table.
/*
 * Remappr slider service (see remappr/slider.h) — applies each slider's
 * position.
 *
 * Each `remappr,slider` node is an input device (drivers/input/slider/remappr_slider.c)
 * that reports its position 0..255. The input callback only latches the newest
 * position; remappr_slider_poll() applies it from the thread that owns the
 * state a slider changes (the keyboard run loop), so a slider never races that
 * thread. The meaning is the config's TBL_SLIDER through the image's binding
 * hook; a slider no entry names falls back to its devicetree `function`. A
 * cluster coordinator also takes its mode-A followers' slider moves
 * (remappr_slider_remote), placed above its own sliders.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT remappr_slider

#include <zephyr/devicetree.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <dt-bindings/remappr/sensor.h>
#include <remappr/app_loop.h>
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#endif
#include <remappr/slider.h>
#include <remappr/slider_input.h>

#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif
#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
#include <remappr/config_blob.h>
#include <remappr/config_consumer.h>
#endif

LOG_MODULE_REGISTER(remappr_slider_svc, CONFIG_REMAPPR_SLIDER_SVC_LOG_LEVEL);

#define NO_POS -1

#if defined(CONFIG_REMAPPR_RGB_LED)
static void rgb_update(void (*edit)(struct remappr_rgb_sync *s, uint8_t v), uint8_t v)
{
	struct remappr_rgb_sync s;

	if (remappr_rgb_led_current(&s)) {
		edit(&s, v);
		(void)remappr_rgb_led_set(&s);
	}
}

static void set_val(struct remappr_rgb_sync *s, uint8_t v)
{
	s->val = v;
}

static void set_hue(struct remappr_rgb_sync *s, uint8_t v)
{
	s->hue = v;
}
#endif

static void apply_rgb_brightness(uint8_t v)
{
#if defined(CONFIG_REMAPPR_RGB_LED)
	rgb_update(set_val, v);
#endif
	LOG_DBG("brightness -> %u", v);
}

static void apply_rgb_hue(uint8_t v)
{
#if defined(CONFIG_REMAPPR_RGB_LED)
	rgb_update(set_hue, v);
#endif
	LOG_DBG("hue -> %u", v);
}

/* What a LEVEL slider sets, by target (enum remappr_slider_target). */
static void (*const level_fns[REMAPPR_SLIDER_TARGET_COUNT])(uint8_t v) = {
	[REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS] = apply_rgb_brightness,
	[REMAPPR_SLIDER_TARGET_RGB_HUE] = apply_rgb_hue,
};

static void apply_level(const struct remappr_slider_level *l)
{
	if (l->target < ARRAY_SIZE(level_fns) && level_fns[l->target] != NULL) {
		level_fns[l->target](l->value);
	}
}

#define SLIDER_N DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT)

/* The devicetree `function` as a LEVEL target: its enum index 0
 * ("rgb-brightness") is target 1; 0 = no function. */
#if SLIDER_N > 0
#define SLIDER_FALLBACK(n) [n] = DT_INST_ENUM_IDX_OR(n, function, -1) + 1,

static const uint8_t fallback_of[SLIDER_N] = {DT_INST_FOREACH_STATUS_OKAY(SLIDER_FALLBACK)};

BUILD_ASSERT(SLIDER_N <= 32, "the pending mask is 32 bits");

static atomic_t slider_pending;
static atomic_t slider_pos[SLIDER_N];
static int16_t slider_last[SLIDER_N] = {[0 ... SLIDER_N - 1] = NO_POS};

static void slider_input(struct input_event *evt, void *user)
{
	const uintptr_t i = (uintptr_t)user;

	if (evt->type != INPUT_EV_ABS || evt->code != REMAPPR_SLIDER_ABS_CODE) {
		return;
	}
	atomic_set(&slider_pos[i], evt->value);
	atomic_set_bit(&slider_pending, i);
	remappr_app_loop_wake(); /* remappr_slider_poll() runs on the run loop */
}

#define SLIDER_CB(n) INPUT_CALLBACK_DEFINE(DEVICE_DT_INST_GET(n), slider_input, (void *)(n));

DT_INST_FOREACH_STATUS_OKAY(SLIDER_CB)

#define SLIDER_DEV(n) [n] = DEVICE_DT_INST_GET(n),

static const struct device *const slider_dev[SLIDER_N] = {DT_INST_FOREACH_STATUS_OKAY(SLIDER_DEV)};

/* Slider instance @p i moved to @p pos: through the config, else its fallback. */
static void slider_apply(size_t i, uint8_t pos, remappr_slider_bind_fn bind)
{
	const int rank = remappr_part_class_rank(slider_dev[i], REMAPPR_SENSOR_CLASS_SLIDER);
	const struct remappr_slider_move mv = {
		.slider = (uint8_t)rank,
		.from = (slider_last[i] == NO_POS) ? pos : (uint8_t)slider_last[i],
		.to = pos,
	};
	struct remappr_slider_level level = {.target = fallback_of[i], .value = pos};
	enum remappr_slider_result r = REMAPPR_SLIDER_UNBOUND;

	slider_last[i] = pos;
	if (bind != NULL && rank >= 0) {
		r = bind(&mv, &level);
	}
	if (r != REMAPPR_SLIDER_DONE) {
		apply_level(&level); /* LEVEL, or the fallback when unbound */
	}
}

void remappr_slider_poll(remappr_slider_bind_fn bind)
{
	const atomic_val_t due = atomic_clear(&slider_pending);

	for (size_t i = 0; i < SLIDER_N; i++) {
		if (due & BIT(i)) {
			slider_apply(i, (uint8_t)atomic_get(&slider_pos[i]), bind);
		}
	}
}
#else
void remappr_slider_poll(remappr_slider_bind_fn bind)
{
	ARG_UNUSED(bind); /* this image has no slider of its own */
}
#endif /* SLIDER_N */

/* Sliders this image has: its SLIDER parts (their ranks are the bottom of the
 * slider space; a cluster's followers' sliders come after). */
static uint8_t local_sliders(void)
{
#if defined(CONFIG_REMAPPR_PART)
	return remappr_part_class_count(REMAPPR_SENSOR_CLASS_SLIDER);
#else
	return 0U;
#endif
}

uint8_t remappr_slider_local_count(void)
{
	return local_sliders();
}

uint8_t remappr_slider_cluster_max(void)
{
	return (uint8_t)MIN(local_sliders() + CONFIG_REMAPPR_SLIDER_REMOTE_MAX, UINT8_MAX);
}

#if CONFIG_REMAPPR_SLIDER_REMOTE_MAX > 0
/* The last position of each follower slider this coordinator took, by its
 * place above our own (slider cluster proposal A1: the wire carries only the
 * position, the move's `from` is ours to keep). */
static int16_t remote_last[CONFIG_REMAPPR_SLIDER_REMOTE_MAX] = {
	[0 ... CONFIG_REMAPPR_SLIDER_REMOTE_MAX - 1] = NO_POS};

void remappr_slider_remote(uint8_t slider, uint8_t pos, remappr_slider_bind_fn bind)
{
	const uint8_t local = local_sliders();

	if (bind == NULL || slider < local ||
	    slider - local >= CONFIG_REMAPPR_SLIDER_REMOTE_MAX) {
		return;
	}

	int16_t *last = &remote_last[slider - local];
	const struct remappr_slider_move mv = {
		.slider = slider,
		.from = (*last == NO_POS) ? pos : (uint8_t)*last,
		.to = pos,
	};
	/* No devicetree fallback here: that is the follower's own, applied
	 * there. Only a LEVEL the config names applies on this side. */
	struct remappr_slider_level level = {.target = 0U, .value = pos};

	*last = pos;
	if (bind(&mv, &level) == REMAPPR_SLIDER_LEVEL) {
		apply_level(&level);
	}
}
#else
void remappr_slider_remote(uint8_t slider, uint8_t pos, remappr_slider_bind_fn bind)
{
	ARG_UNUSED(slider);
	ARG_UNUSED(pos);
	ARG_UNUSED(bind);
}
#endif

#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
/* TBL_SLIDER names sliders by rank: each must be a SLIDER part this image has,
 * or one of the followers' sliders it can take. */
static int slider_check(const uint8_t *blob, size_t len)
{
	return remappr_config_sliders_check(blob, len, remappr_slider_cluster_max());
}

static void slider_apply_cfg(const uint8_t *blob, size_t len)
{
	/* Nothing to keep: the engine reads the decoded keymap's sliders. */
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
}

REMAPPR_CONFIG_CONSUMER_DEFINE(slider_tbl_slider, slider_check, slider_apply_cfg);
#endif
