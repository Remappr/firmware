/*
 * Remappr keyboard_node — raw input ingress.
 *
 * Split from main.c (see kb_internal.h). Owns kb_msgq and the input source: by
 * default a Zephyr input callback (input_cb) posts physical key events into the
 * queue; under CONFIG_REMAPPR_UI_INPUT_SVC a pump thread instead drains the
 * shared subsys/remappr/ui ingress and refills the same queue, so the run loop
 * and the direct-M1 loop are unaffected. The HIL bench encoder axis is bridged
 * to synthetic CW/CCW key taps either way. The run loop drains kb_msgq.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID)

#include <zephyr/input/input.h>

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

K_MSGQ_DEFINE(kb_msgq, sizeof(struct kb_event), 8, 4);

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)

/* ---- shared UI input service (opt-in) -----------------------------------
 *
 * The shared subsys/remappr/ui/input ingress owns the INPUT_CALLBACK + queue.
 * This pump thread drains a neutral remappr_ui_raw and refills the existing
 * kb_msgq exactly as the legacy input_cb did, so kb_run_loop and the direct-M1
 * loop stay byte-identical. Encoder detents are decoded by the pure
 * lib/ui/input normalizer. Enabled with CONFIG_REMAPPR_UI_INPUT_SVC=y. */

#include <remappr/ui_input.h>
#include <remappr/ui_input_svc.h>

static void kb_input_pump(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

#if defined(BENCH_INPUTS)
	struct remappr_ui_encoder enc = {0};
#endif

	while (true) {
		struct remappr_ui_raw raw;

		if (remappr_ui_input_get(&raw, K_FOREVER) != 0) {
			continue;
		}

#if defined(BENCH_INPUTS)
		/* HIL bring-up: mirror the legacy per-raw serial trace so a
		 * turn/press is visible regardless of binding / enumeration. */
		LOG_INF("input: type=%u code=%u val=%d sync=%u", raw.type,
			raw.code, raw.value, raw.sync);
#endif

#if defined(BENCH_INPUTS)
		/* Encoder relative axis -> synthesized CW/CCW key taps, one
		 * press+release per detent (pure detent decode). */
		if (raw.type == REMAPPR_UI_EV_REL) {
			struct remappr_ui_detents det;
			uint16_t code;

			remappr_ui_encoder_feed(&enc, raw.value, 1, &det);
			code = (det.dir == REMAPPR_UI_CW) ? BENCH_ENC_CW_CODE
							  : BENCH_ENC_CCW_CODE;

			for (uint32_t i = 0; i < det.steps; i++) {
				struct kb_event press = {.code = code, .value = 1};
				struct kb_event release = {.code = code, .value = 0};

				if (k_msgq_put(&kb_msgq, &press, K_NO_WAIT) != 0 ||
				    k_msgq_put(&kb_msgq, &release, K_NO_WAIT) != 0) {
					LOG_WRN("Input queue full, dropping encoder step");
				}
			}
			continue;
		}
#endif

		if (raw.type != REMAPPR_UI_EV_KEY) {
			continue;
		}

		struct kb_event kb_evt = {.code = raw.code, .value = raw.value};

		if (k_msgq_put(&kb_msgq, &kb_evt, K_NO_WAIT) != 0) {
			LOG_WRN("Input queue full, dropping event");
		}
	}
}

K_THREAD_DEFINE(kb_input_pump_tid, 768, kb_input_pump, NULL, NULL, NULL,
		K_PRIO_PREEMPT(7), 0, 0);

#else /* legacy hand-rolled input callback (default) */

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

#if defined(BENCH_INPUTS)
	/* HIL bring-up: log every raw input so a turn/press is visible on serial
	 * regardless of binding or USB-HID enumeration. */
	LOG_INF("input: type=%u code=%u val=%d sync=%u", evt->type, evt->code,
		evt->value, evt->sync);
#endif

#if defined(BENCH_INPUTS)
	/* Bridge the encoder's relative axis onto the position engine: emit one
	 * synthesized CW/CCW tap (press+release) per detent step so a rotation
	 * drives a key-position behavior like any switch. */
	if (evt->type == INPUT_EV_REL) {
		uint16_t code = (evt->value >= 0) ? BENCH_ENC_CW_CODE
						  : BENCH_ENC_CCW_CODE;
		int32_t steps = (evt->value >= 0) ? evt->value : -evt->value;

		for (int32_t i = 0; i < steps; i++) {
			struct kb_event press = {.code = code, .value = 1};
			struct kb_event release = {.code = code, .value = 0};

			if (k_msgq_put(&kb_msgq, &press, K_NO_WAIT) != 0 ||
			    k_msgq_put(&kb_msgq, &release, K_NO_WAIT) != 0) {
				LOG_WRN("Input queue full, dropping encoder step");
			}
		}
		return;
	}
#endif

	if (evt->type != INPUT_EV_KEY) {
		return;
	}

	struct kb_event kb_evt = {.code = evt->code, .value = evt->value};

	if (k_msgq_put(&kb_msgq, &kb_evt, K_NO_WAIT) != 0) {
		LOG_WRN("Input queue full, dropping event");
	}
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

#endif /* CONFIG_REMAPPR_UI_INPUT_SVC */

#endif /* CONFIG_REMAPPR_HID */
