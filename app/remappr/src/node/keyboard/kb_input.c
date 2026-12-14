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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#include <remappr/device_runtime.h>

#if defined(CONFIG_REMAPPR_HID)

#include <zephyr/input/input.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h> /* each encoder is an ENCODER part */
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* Sized by Kconfig: a producer that finds it full drops the event, and a dropped
 * release is a stuck key (the run loop drains it whole each iteration). */
K_MSGQ_DEFINE(kb_msgq, sizeof(struct kb_event), CONFIG_REMAPPR_KB_EVENT_QUEUE_DEPTH, 4);

/* Positions whose release found kb_msgq full, one bit per local position. */
static ATOMIC_DEFINE(kb_lost_release, KB_NUM_POSITIONS);

/* The queue as the producers on this node's own inputs see it (never-blocking
 * put, owed releases): the shared device runtime's input side. */
struct remappr_device_runtime_input kb_input = {
	.msgq = &kb_msgq,
	.lost = kb_lost_release,
};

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

/* Queue one key edge from an input device. Codes the keymap does not map (the
 * matrix's own BTN_TOUCH next to the key code the input-keymap derives from it)
 * are not queued: they took a slot each and halved the queue. A release that
 * finds the queue full is not lost: its position is marked for the run loop,
 * which releases it on its next pass (a dropped release is a stuck key), unless
 * the key is pressed again first. */
static __maybe_unused void kb_queue_key(uint16_t code, int32_t value)
{
	const int pos = code_to_position(code);

	if (pos < 0) {
		return;
	}

	struct kb_event kb_evt = {
		.code = code,
		.value = value,
		.time_us = kb_capture_us(),
	};

	(void)remappr_device_runtime_input_put(&kb_input, &kb_evt,
					       (pos < KB_NUM_POSITIONS) ? pos : -1, value != 0);
}

uint8_t kb_num_encoders(void)
{
#if defined(CONFIG_REMAPPR_PART)
	return remappr_part_class_count(REMAPPR_SENSOR_CLASS_ENCODER);
#else
	return 0U; /* no part registry: no encoder adapter, so no encoder */
#endif
}

int kb_encoder_index(const void *src)
{
#if defined(CONFIG_REMAPPR_PART)
	const int rank = remappr_part_class_rank(src, REMAPPR_SENSOR_CLASS_ENCODER);

	return (rank >= 0) ? rank : -1;
#else
	ARG_UNUSED(src);
	return -1; /* no part registry: no encoder adapter, so no encoder */
#endif
}

/* Queue one detent for the run loop, which fires the keymap's encoder binding
 * (and, on a mode-A follower, forwards it upstream). Direction rides value. */
static __maybe_unused void kb_encoder_post(int index, bool cw, uint32_t steps)
{
	if (index < 0) {
		return;
	}
	for (uint32_t i = 0; i < steps; i++) {
		struct kb_event ev = {
			.code = (uint16_t)(REMAPPR_KB_ENCODER_BASE + (unsigned int)index),
			.value = cw ? REMAPPR_ENCODER_DIR_CW : REMAPPR_ENCODER_DIR_CCW,
		};

		if (!remappr_device_runtime_input_put(&kb_input, &ev, -1, false)) {
			return; /* a detent carries no held state: dropped */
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

/* One relative-axis report: a detent of one of the board's encoders (its
 * devicetree gpio-qdec nodes), or a relative axis that is no encoder of ours. */
static void kb_encoder_feed(const struct remappr_ui_raw *raw)
{
#if KB_DT_ENCODERS > 0
	/* One detent accumulator per encoder: a part-turn on one must not
	 * complete a detent on another. */
	static struct remappr_ui_encoder enc[KB_DT_ENCODERS];
	const int index = kb_encoder_index(raw->src);
	struct remappr_ui_detents det;

	if (index < 0 || index >= KB_DT_ENCODERS) {
		return;
	}
	remappr_ui_encoder_feed(&enc[index], raw->value, 1, &det);
	/* §4a: a detent fires the keymap's encoder binding (TBL_ENCODER)
	 * through the run loop — the live caller the engine's encoder entry
	 * point never had. */
	kb_encoder_post(index, det.dir == REMAPPR_UI_CW, det.steps);
#else
	ARG_UNUSED(raw);
#endif
}

static void kb_input_pump(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		struct remappr_ui_raw raw;

		if (remappr_ui_input_get(&raw, K_FOREVER) != 0) {
			continue;
		}

		if (raw.type == REMAPPR_UI_EV_REL) {
			kb_encoder_feed(&raw);
			continue;
		}

		if (raw.type != REMAPPR_UI_EV_KEY) {
			continue;
		}

		kb_queue_key(raw.code, raw.value);
	}
}

K_THREAD_DEFINE(kb_input_pump_tid, 768, kb_input_pump, NULL, NULL, NULL,
		K_PRIO_PREEMPT(7), 0, 0);

#else /* legacy hand-rolled input callback (default) */

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type == INPUT_EV_REL) {
		int32_t steps = (evt->value >= 0) ? evt->value : -evt->value;
		/* §4a: fire the keymap's encoder binding for this detent. The driver
		 * already reports whole steps here, so no residual to carry. */
		kb_encoder_post(kb_encoder_index(evt->dev), evt->value >= 0, (uint32_t)steps);
		return;
	}

	if (evt->type != INPUT_EV_KEY) {
		return;
	}

	kb_queue_key(evt->code, evt->value);
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

#endif /* CONFIG_REMAPPR_UI_INPUT_SVC */

#endif /* CONFIG_REMAPPR_HID */
