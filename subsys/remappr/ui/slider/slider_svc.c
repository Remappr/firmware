// Pattern check: Dispatch Map (Tier 0) — applied — the devicetree `function` enum index picks the apply hook from a table; reading the wiper moved to the slider input driver.
/*
 * Remappr slider service (see remappr/slider.h) — the devicetree fallback
 * meaning of a slider.
 *
 * Each `remappr,slider` node is an input device (drivers/input/remappr_slider.c)
 * that reports its position 0..255. A node that names a `function` has its
 * position applied to it here: the input callback only latches the newest
 * position, and remappr_slider_poll() applies it from the thread that owns
 * the state the function changes (the keyboard run loop, for RGB brightness),
 * so a slider never races that thread.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT remappr_slider

#include <zephyr/devicetree.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <remappr/slider.h>
#include <remappr/slider_input.h>

#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif

LOG_MODULE_REGISTER(remappr_slider_svc, CONFIG_REMAPPR_SLIDER_SVC_LOG_LEVEL);

#define FN_NONE -1

static void apply_rgb_brightness(uint8_t val)
{
#if defined(CONFIG_REMAPPR_RGB_LED)
	struct remappr_rgb_sync s;

	if (remappr_rgb_led_current(&s)) {
		s.val = val;
		(void)remappr_rgb_led_set(&s);
	}
#endif
	LOG_DBG("brightness -> %u", val);
}

/* What a slider controls, by the binding's `function` enum index. */
static void (*const slider_fns[])(uint8_t val) = {
	apply_rgb_brightness, /* "rgb-brightness" */
};

#define SLIDER_N DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT)

/* By instance number (the callback's user data). */
#define SLIDER_FN(n) [n] = DT_INST_ENUM_IDX_OR(n, function, FN_NONE),

static const int8_t slider_fn_of[SLIDER_N] = {DT_INST_FOREACH_STATUS_OKAY(SLIDER_FN)};

BUILD_ASSERT(SLIDER_N <= 32, "the pending mask is 32 bits");

static atomic_t slider_pending;
static atomic_t slider_pos[SLIDER_N];

static void slider_input(struct input_event *evt, void *user)
{
	const uintptr_t i = (uintptr_t)user;

	if (evt->type != INPUT_EV_ABS || evt->code != REMAPPR_SLIDER_ABS_CODE ||
	    slider_fn_of[i] == FN_NONE) {
		return;
	}
	atomic_set(&slider_pos[i], evt->value);
	atomic_set_bit(&slider_pending, i);
}

#define SLIDER_CB(n) INPUT_CALLBACK_DEFINE(DEVICE_DT_INST_GET(n), slider_input, (void *)(n));

DT_INST_FOREACH_STATUS_OKAY(SLIDER_CB)

void remappr_slider_poll(void)
{
	const atomic_val_t due = atomic_clear(&slider_pending);

	for (size_t i = 0; i < SLIDER_N; i++) {
		const int8_t fn = slider_fn_of[i];

		if (!(due & BIT(i)) || fn < 0 || fn >= (int8_t)ARRAY_SIZE(slider_fns)) {
			continue;
		}
		slider_fns[fn]((uint8_t)atomic_get(&slider_pos[i]));
	}
}
