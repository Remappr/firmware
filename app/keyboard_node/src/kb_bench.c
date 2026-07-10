/*
 * Remappr keyboard_node — Tier 1 HIL bench: ADC slide fader.
 *
 * Split from main.c (see kb_internal.h). A linear slide potentiometer on the
 * ADC drives the RGB master brightness, so an analog input is proven end-to-end
 * on real hardware (§44 sensor bring-up). Compiled only when a bench overlay
 * declares a `zephyr,user` io-channels phandle; a normal build declares none, so
 * this unit is inert. The legacy path reads the wiper inline (default); under
 * CONFIG_REMAPPR_UI_INPUT_SVC the shared subsys/remappr/ui ADC poller feeds the
 * brightness sink instead. The run loop ticks kb_bench_fader_poll() at ~20 Hz on
 * the engine thread, so the sink's RGB read-modify-write stays serialized with
 * engine lighting.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(KB_BENCH_FADER_POLL) || defined(KB_BENCH_FADER_INIT)

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC) && defined(CONFIG_REMAPPR_RGB_LED)

/* svc mode: the shared subsys/remappr/ui/input ADC poller reads the wiper
 * through the pure remappr_ui_slider normalizer; this sink applies each
 * published 0..255 value to the RGB master brightness (the read + deadband math
 * lifted into the shared service). */
#include <remappr/ui_input_svc.h>
#include <remappr/rgb_led.h>

static void kb_fader_sink(uint8_t val, void *user)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	if (remappr_rgb_led_current(&s)) {
		s.val = val;
		(void)remappr_rgb_led_set(&s);
	}
	LOG_INF("Fader -> brightness=%u", val);
}

#elif defined(KB_BENCH_ADC_FADER) /* legacy inline path (default; !UI_INPUT_SVC) */

#include <zephyr/drivers/adc.h>
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif

#define FADER_DEADBAND 4    /* ignore <4/255 jitter so the strip is steady */

static const struct adc_dt_spec fader_adc =
	ADC_DT_SPEC_GET(DT_PATH(zephyr_user));

void kb_bench_fader_init(void)
{
	if (!adc_is_ready_dt(&fader_adc)) {
		LOG_ERR("ADC fader channel not ready");
		return;
	}
	(void)adc_channel_setup_dt(&fader_adc);
}

/* Read the wiper, map full-scale -> 0..255, and push it to RGB brightness when
 * it moves past the deadband. */
static void fader_poll(void)
{
	static int last_val = -1;
	uint16_t raw = 0;
	struct adc_sequence seq = {
		.buffer = &raw,
		.buffer_size = sizeof(raw),
		/* 16x hardware oversampling + per-read self-calibration smooth the
		 * analog jitter a breadboarded wiper picks up (result is averaged
		 * back to `resolution` bits). */
		.oversampling = 4U,
		.calibrate = true,
	};
	int max, val, delta;

	(void)adc_sequence_init_dt(&fader_adc, &seq);
	if (adc_read_dt(&fader_adc, &seq) != 0) {
		return;
	}

	max = (1 << fader_adc.resolution) - 1;
	val = ((int)raw * 255) / (max > 0 ? max : 4095);
	delta = (val > last_val) ? (val - last_val) : (last_val - val);

	if (last_val >= 0 && delta < FADER_DEADBAND) {
		return;
	}
	last_val = val;
	LOG_INF("Fader raw=%u -> brightness=%d", raw, val);

#if defined(CONFIG_REMAPPR_RGB_LED)
	{
		struct remappr_rgb_sync s;

		if (remappr_rgb_led_current(&s)) {
			s.val = (uint8_t)val;
			(void)remappr_rgb_led_set(&s);
		}
	}
#endif
}
#endif /* fader path */

#if defined(KB_BENCH_FADER_POLL)
/* ~20 Hz: smooth without flooding the RGB set; matches the legacy cadence. */
#define KB_FADER_POLL_MS 50U

void kb_bench_fader_poll(void)
{
	static uint32_t last_poll_ms;
	uint32_t now_ms = k_uptime_get_32();

	if (now_ms - last_poll_ms < KB_FADER_POLL_MS) {
		return;
	}
	last_poll_ms = now_ms;

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	/* svc mode: poll the shared ADC normalizer; a no-op -ENOTSUP on a board
	 * without a fader channel. */
	(void)remappr_ui_input_adc_poll(kb_fader_sink, NULL);
#else
	fader_poll();
#endif
}
#endif /* KB_BENCH_FADER_POLL */

#endif /* KB_BENCH_FADER_POLL || KB_BENCH_FADER_INIT */
