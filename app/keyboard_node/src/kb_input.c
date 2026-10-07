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

/* Sized by Kconfig: a producer that finds it full drops the event, and a dropped
 * release is a stuck key (the run loop drains it whole each iteration). */
K_MSGQ_DEFINE(kb_msgq, sizeof(struct kb_event), CONFIG_REMAPPR_KB_EVENT_QUEUE_DEPTH, 4);

/* Stamp a local key event when it is captured, not when the run loop dequeues
 * it. The loop can sit blocked for several ms in a host-link submit (the split
 * tier's SPI bus, under relayed control traffic); every event queued meanwhile
 * then got the same late arrival time, so a release and the next press tied and
 * the release's §28 defer window ended after that press — a phantom two-key
 * report. 0 is kb_event's "unstamped" value, so an exact 0 is nudged to 1 µs
 * (as kb_modea_capture_us does for forwarded events). */
static uint32_t kb_capture_us(void)
{
#if defined(CONFIG_REMAPPR_BEHAVIOR)
	uint32_t t = now_us();

	return (t != 0U) ? t : 1U;
#else
	return 0U; /* no engine: nothing consumes the stamp */
#endif
}

int kb_encoder_index_for_code(uint16_t code)
{
	/* gpio-qdec reports one relative axis per node, so the axis identifies the
	 * encoder: WHEEL is the first, HWHEEL the second, MISC the third. An axis
	 * this board does not use is not an encoder we can name. */
	switch (code) {
	case INPUT_REL_WHEEL:
		return 0;
	case INPUT_REL_HWHEEL:
		return 1;
	case INPUT_REL_MISC:
		return 2;
	default:
		return -1;
	}
}

/* Queue one detent for the run loop, which fires the keymap's encoder binding
 * (and, on a mode-A follower, forwards it upstream). Direction rides value.
 * Unused in a BENCH_INPUTS build, where a detent drives a synthesized key tap. */
__maybe_unused static void kb_encoder_post(int index, bool cw, uint32_t steps)
{
	if (index < 0) {
		return;
	}
	for (uint32_t i = 0; i < steps; i++) {
		struct kb_event ev = {
			.code = (uint16_t)(REMAPPR_KB_ENCODER_BASE + (unsigned int)index),
			.value = cw ? REMAPPR_ENCODER_DIR_CW : REMAPPR_ENCODER_DIR_CCW,
		};

		if (k_msgq_put(&kb_msgq, &ev, K_NO_WAIT) != 0) {
			LOG_WRN("Input queue full, dropping encoder detent");
			return;
		}
	}
}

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

	struct remappr_ui_encoder enc = {0};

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

		if (raw.type == REMAPPR_UI_EV_REL) {
			struct remappr_ui_detents det;

			remappr_ui_encoder_feed(&enc, raw.value, 1, &det);
#if defined(BENCH_INPUTS)
			/* HIL bring-up: the bench overlay has no encoder table, so a
			 * detent drives a synthesized CW/CCW key tap on a keymap
			 * position instead of the §4a binding. */
			uint16_t code = (det.dir == REMAPPR_UI_CW) ? BENCH_ENC_CW_CODE
								   : BENCH_ENC_CCW_CODE;

			for (uint32_t i = 0; i < det.steps; i++) {
				struct kb_event press = {.code = code, .value = 1};
				struct kb_event release = {.code = code, .value = 0};

				if (k_msgq_put(&kb_msgq, &press, K_NO_WAIT) != 0 ||
				    k_msgq_put(&kb_msgq, &release, K_NO_WAIT) != 0) {
					LOG_WRN("Input queue full, dropping encoder step");
				}
			}
#else
			/* §4a: a detent fires the keymap's encoder binding (TBL_ENCODER)
			 * through the run loop — the live caller the engine's encoder
			 * entry point never had. */
			kb_encoder_post(kb_encoder_index_for_code(raw.code),
					det.dir == REMAPPR_UI_CW, det.steps);
#endif
			continue;
		}

		if (raw.type != REMAPPR_UI_EV_KEY) {
			continue;
		}

		struct kb_event kb_evt = {
			.code = raw.code,
			.value = raw.value,
			.time_us = kb_capture_us(),
		};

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

	if (evt->type == INPUT_EV_REL) {
		int32_t steps = (evt->value >= 0) ? evt->value : -evt->value;
#if defined(BENCH_INPUTS)
		/* Bridge the encoder's relative axis onto the position engine: emit one
		 * synthesized CW/CCW tap (press+release) per detent step so a rotation
		 * drives a key-position behavior like any switch. */
		uint16_t code = (evt->value >= 0) ? BENCH_ENC_CW_CODE
						  : BENCH_ENC_CCW_CODE;

		for (int32_t i = 0; i < steps; i++) {
			struct kb_event press = {.code = code, .value = 1};
			struct kb_event release = {.code = code, .value = 0};

			if (k_msgq_put(&kb_msgq, &press, K_NO_WAIT) != 0 ||
			    k_msgq_put(&kb_msgq, &release, K_NO_WAIT) != 0) {
				LOG_WRN("Input queue full, dropping encoder step");
			}
		}
#else
		/* §4a: fire the keymap's encoder binding for this detent. The driver
		 * already reports whole steps here, so no residual to carry. */
		kb_encoder_post(kb_encoder_index_for_code((uint16_t)evt->code),
				evt->value >= 0, (uint32_t)steps);
#endif
		return;
	}

	if (evt->type != INPUT_EV_KEY) {
		return;
	}

	struct kb_event kb_evt = {
		.code = evt->code,
		.value = evt->value,
		.time_us = kb_capture_us(),
	};

	if (k_msgq_put(&kb_msgq, &kb_evt, K_NO_WAIT) != 0) {
		LOG_WRN("Input queue full, dropping event");
	}
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

#endif /* CONFIG_REMAPPR_UI_INPUT_SVC */

#endif /* CONFIG_REMAPPR_HID */
