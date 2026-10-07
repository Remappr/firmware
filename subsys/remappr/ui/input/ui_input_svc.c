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
	/* A dropped press or motion sample is merely lost, but a dropped RELEASE
	 * leaves a key or button stuck on the host. So a release that finds the
	 * queue full waits (bounded) for the drain thread to make room — when the
	 * reporting context may block; an ISR reporter cannot. */
	k_timeout_t wait = K_NO_WAIT;

	if (evt->type == INPUT_EV_KEY && evt->value == 0 && !k_is_in_isr()) {
		wait = K_MSEC(CONFIG_REMAPPR_UI_INPUT_SVC_RELEASE_WAIT_MS);
	}
	if (k_msgq_put(&ui_input_msgq, &raw, wait) != 0) {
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
 * Optional ADC slider poll — bench fader path lifted out of keyboard_node.
 * CALLER-DRIVEN: the app calls remappr_ui_input_adc_poll() from its own
 * engine-owning thread at the desired cadence, so the read + sink run on that
 * thread (no work item, no cross-thread RGB/engine races) — exactly as the
 * legacy inline fader_poll did. Compiled only when a `zephyr,user` io-channel
 * exists and the sub-option is enabled; otherwise the entries report -ENOTSUP.
 * ========================================================================== */

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC_ADC) && \
	DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)

#include <zephyr/drivers/adc.h>

static const struct adc_dt_spec ui_slider_adc =
	ADC_DT_SPEC_GET(DT_PATH(zephyr_user));

static struct remappr_ui_slider ui_slider_state;
static bool ui_slider_inited;

int remappr_ui_input_adc_init(void)
{
	int err;

	if (ui_slider_inited) {
		return 0;
	}
	if (!adc_is_ready_dt(&ui_slider_adc)) {
		LOG_ERR("UI slider ADC channel not ready");
		return -ENODEV;
	}

	err = adc_channel_setup_dt(&ui_slider_adc);
	if (err) {
		LOG_ERR("UI slider ADC setup failed (%d)", err);
		return err;
	}

	remappr_ui_slider_reset(&ui_slider_state);
	ui_slider_inited = true;
	return 0;
}

int remappr_ui_input_adc_poll(remappr_ui_slider_sink_t sink, void *user)
{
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

	if (sink == NULL) {
		return -EINVAL;
	}
	if (!ui_slider_inited) {
		return -ENODEV;
	}

	(void)adc_sequence_init_dt(&ui_slider_adc, &seq);
	if (adc_read_dt(&ui_slider_adc, &seq) != 0) {
		return -EIO;
	}

	if (remappr_ui_slider_update(&ui_slider_state, raw,
				     ui_slider_adc.resolution,
				     CONFIG_REMAPPR_UI_INPUT_SVC_ADC_DEADBAND,
				     &val)) {
		sink(val, user);
		return 1;
	}
	return 0;
}

#else /* no zephyr,user ADC channel / poll disabled */

int remappr_ui_input_adc_init(void)
{
	return -ENOTSUP;
}

int remappr_ui_input_adc_poll(remappr_ui_slider_sink_t sink, void *user)
{
	ARG_UNUSED(sink);
	ARG_UNUSED(user);
	return -ENOTSUP;
}

#endif
