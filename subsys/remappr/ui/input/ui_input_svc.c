/*
 * Remappr shared UI/sensor input service — Zephyr glue over lib/ui/input.
 *
 * One INPUT_CALLBACK_DEFINE wrapper feeds a neutral struct remappr_ui_raw queue
 * that the app's engine thread drains; an optional, DT-gated ADC poller samples
 * a slider through the pure normalizer. See include/remappr/ui_input_svc.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>

#include <remappr/ui_input_svc.h>

LOG_MODULE_REGISTER(remappr_ui_input_svc, CONFIG_REMAPPR_UI_INPUT_SVC_LOG_LEVEL);

/* ==========================================================================
 * Shared input ingress — personality-agnostic: copy four scalars, enqueue.
 * ========================================================================== */

K_MSGQ_DEFINE(ui_input_msgq, sizeof(struct remappr_ui_raw),
	      CONFIG_REMAPPR_UI_INPUT_SVC_QUEUE_DEPTH, 4);

static void ui_input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	/* Forward only the classes the normalizer handles; other event types
	 * are dropped here exactly as both apps do today. The callback runs in
	 * the input subsystem context, so it ONLY enqueues — no engine post. */
	if (evt->type != INPUT_EV_KEY && evt->type != INPUT_EV_REL) {
		return;
	}

	struct remappr_ui_raw raw = {
		.type = (uint8_t)evt->type,
		.code = evt->code,
		.value = evt->value,
		.sync = (bool)evt->sync,
	};

	if (k_msgq_put(&ui_input_msgq, &raw, K_NO_WAIT) != 0) {
		LOG_WRN("UI input queue full, dropping event");
	}
}

INPUT_CALLBACK_DEFINE(NULL, ui_input_cb, NULL);

int remappr_ui_input_svc_init(void)
{
	/* The callback is registered at boot via INPUT_CALLBACK_DEFINE; just
	 * drop anything queued before the app was ready. Idempotent. */
	k_msgq_purge(&ui_input_msgq);
	return 0;
}

int remappr_ui_input_get(struct remappr_ui_raw *out, k_timeout_t timeout)
{
	if (out == NULL) {
		return -EINVAL;
	}
	return (k_msgq_get(&ui_input_msgq, out, timeout) == 0) ? 0 : -EAGAIN;
}

/* ==========================================================================
 * Optional ADC slider poller — bench fader path lifted out of keyboard_node.
 * Compiled only when a `zephyr,user` io-channel exists and the sub-option is
 * enabled; otherwise the entry point reports -ENOTSUP.
 * ========================================================================== */

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC_ADC) && \
	DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)

#include <zephyr/drivers/adc.h>

static const struct adc_dt_spec ui_slider_adc =
	ADC_DT_SPEC_GET(DT_PATH(zephyr_user));

static struct remappr_ui_slider ui_slider_state;
static remappr_ui_slider_sink_t ui_slider_sink;
static void *ui_slider_user;
static struct k_work_delayable ui_slider_work;

static void ui_slider_poll(struct k_work *work)
{
	ARG_UNUSED(work);

	uint16_t raw = 0;
	struct adc_sequence seq = {
		.buffer = &raw,
		.buffer_size = sizeof(raw),
		/* 2^4 = 16x hardware oversampling + per-read self-calibration,
		 * smoothing the analog jitter a breadboarded wiper picks up. */
		.oversampling = 4U,
		.calibrate = true,
	};
	uint8_t val;

	(void)adc_sequence_init_dt(&ui_slider_adc, &seq);
	if (adc_read_dt(&ui_slider_adc, &seq) == 0 &&
	    remappr_ui_slider_update(&ui_slider_state, raw,
				     ui_slider_adc.resolution,
				     CONFIG_REMAPPR_UI_INPUT_SVC_ADC_DEADBAND,
				     &val) &&
	    ui_slider_sink != NULL) {
		ui_slider_sink(val, ui_slider_user);
	}

	(void)k_work_reschedule(&ui_slider_work,
				K_MSEC(CONFIG_REMAPPR_UI_INPUT_SVC_ADC_POLL_MS));
}

int remappr_ui_input_adc_start(remappr_ui_slider_sink_t sink, void *user)
{
	static bool started;

	if (sink == NULL) {
		return -EINVAL;
	}
	if (!adc_is_ready_dt(&ui_slider_adc)) {
		LOG_ERR("UI slider ADC channel not ready");
		return -ENODEV;
	}

	ui_slider_sink = sink;
	ui_slider_user = user;

	if (!started) {
		int err = adc_channel_setup_dt(&ui_slider_adc);

		if (err) {
			LOG_ERR("UI slider ADC setup failed (%d)", err);
			return err;
		}
		remappr_ui_slider_reset(&ui_slider_state);
		k_work_init_delayable(&ui_slider_work, ui_slider_poll);
		started = true;
	}

	(void)k_work_reschedule(&ui_slider_work, K_NO_WAIT);
	return 0;
}

#else /* no zephyr,user ADC channel / poller disabled */

int remappr_ui_input_adc_start(remappr_ui_slider_sink_t sink, void *user)
{
	ARG_UNUSED(sink);
	ARG_UNUSED(user);
	return -ENOTSUP;
}

#endif
