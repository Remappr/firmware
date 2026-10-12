/*
 * Remappr slider service (see remappr/slider.h).
 *
 * One entry per `remappr,slider` devicetree node: its ADC channel, the function
 * it controls, its deadband and poll period. remappr_slider_poll() reads each
 * slider when its period has elapsed, normalizes the sample to 0..255 through
 * the pure remappr_ui_slider_update() and applies a change to the function.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT remappr_slider

#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/slider.h>
#include <remappr/ui_input.h>

#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif

LOG_MODULE_REGISTER(remappr_slider, CONFIG_REMAPPR_SLIDER_SVC_LOG_LEVEL);

/* What a slider controls. Order matches the binding's `function` enum. */
enum slider_fn {
	SLIDER_FN_RGB_BRIGHTNESS = 0,
};

struct slider {
	struct adc_dt_spec adc;
	enum slider_fn fn;
	uint8_t deadband;
	uint16_t poll_ms;
	bool ready;
	uint32_t last_poll_ms;
	struct remappr_ui_slider state;
};

#define SLIDER_ENTRY(inst)                                                     \
	{                                                                      \
		.adc = ADC_DT_SPEC_INST_GET(inst),                             \
		.fn = (enum slider_fn)DT_INST_ENUM_IDX(inst, function),        \
		.deadband = DT_INST_PROP(inst, deadband),                      \
		.poll_ms = DT_INST_PROP(inst, poll_ms),                        \
	},

static struct slider sliders[] = {DT_INST_FOREACH_STATUS_OKAY(SLIDER_ENTRY)};

static void slider_apply(enum slider_fn fn, uint8_t val)
{
	switch (fn) {
	case SLIDER_FN_RGB_BRIGHTNESS: {
#if defined(CONFIG_REMAPPR_RGB_LED)
		struct remappr_rgb_sync s;

		if (remappr_rgb_led_current(&s)) {
			s.val = val;
			(void)remappr_rgb_led_set(&s);
		}
#endif
		LOG_DBG("brightness -> %u", val);
		return;
	}
	default:
		return;
	}
}

/* Read one sample: 16x hardware oversampling plus per-read calibration smooth
 * the jitter a wiper picks up. @return 0 and the raw count, or a negative errno. */
static int slider_read(const struct slider *sl, uint16_t *raw)
{
	struct adc_sequence seq = {
		.buffer = raw,
		.buffer_size = sizeof(*raw),
		.oversampling = 4U,
		.calibrate = true,
	};
	int err = adc_sequence_init_dt(&sl->adc, &seq);

	if (err) {
		return err;
	}
	return adc_read_dt(&sl->adc, &seq);
}

void remappr_slider_poll(void)
{
	uint32_t now_ms = k_uptime_get_32();

	for (size_t i = 0; i < ARRAY_SIZE(sliders); i++) {
		struct slider *sl = &sliders[i];
		uint16_t raw = 0U;
		uint8_t val;

		if (!sl->ready || (uint32_t)(now_ms - sl->last_poll_ms) < sl->poll_ms) {
			continue;
		}
		sl->last_poll_ms = now_ms;
		if (slider_read(sl, &raw) != 0) {
			continue;
		}
		if (remappr_ui_slider_update(&sl->state, raw, sl->adc.resolution, sl->deadband,
					     &val)) {
			slider_apply(sl->fn, val);
		}
	}
}

static int slider_init(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(sliders); i++) {
		struct slider *sl = &sliders[i];

		if (!adc_is_ready_dt(&sl->adc) || adc_channel_setup_dt(&sl->adc) != 0) {
			LOG_WRN("slider %u: ADC channel not ready", (unsigned int)i);
			continue;
		}
		remappr_ui_slider_reset(&sl->state);
		sl->ready = true;
	}
	return 0;
}

SYS_INIT(slider_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
