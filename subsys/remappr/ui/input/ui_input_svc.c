/*
 * Remappr shared UI/sensor input service — Zephyr glue over lib/ui/input.
 *
 * One INPUT_CALLBACK_DEFINE wrapper feeds a neutral struct remappr_ui_raw queue
 * that the app's engine thread drains; an optional, DT-gated ADC poller samples
 * a slider through the pure normalizer. See subsys/remappr/ui/include/remappr/ui_input_svc.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>

#include <remappr/app_loop.h>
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
		.src = evt->dev,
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
		return;
	}
	remappr_app_loop_wake(); /* the app's loop drains this queue */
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

