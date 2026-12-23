/*
 * The node's input router (see node_input.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — a devicetree-built const table maps a source device to its route

#include <zephyr/devicetree.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <remappr/app_loop.h>
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
#include <remappr/behavior.h> /* enum remappr_encoder_dir */
#include <remappr/part_registry.h>
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
#include <remappr/slider.h>
#endif

#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#include "engine/node_engine.h"
#endif
#include "node.h"
#include "node_counts.h" /* what this node has */
#include "node_input.h"

LOG_MODULE_REGISTER(remappr_node_input, LOG_LEVEL_INF);

/* One owed release per position: one that finds the queue full is a stuck key
 * unless the loop pays it later. */
K_MSGQ_DEFINE(node_input_msgq, sizeof(struct node_input_event), NODE_INPUT_DEPTH, 4);
static ATOMIC_DEFINE(lost, NODE_POSITIONS);
struct remappr_device_runtime_input node_input = {
	.msgq = &node_input_msgq,
	.lost = lost,
};

#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER) || defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER) ||     \
	defined(CONFIG_REMAPPR_NODE_INPUT_AXIS)
#define HAS_SOURCES 1

#define ENCODER(node) {DEVICE_DT_GET(node), NODE_INPUT_ENCODER},
#define SLIDER(node)  {DEVICE_DT_GET(node), NODE_INPUT_SLIDER},
#define AXIS(node)    {DEVICE_DT_GET(node), NODE_INPUT_AXIS},

static const struct {
	const struct device *dev;
	uint8_t route;
} sources[] = {
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
	DT_FOREACH_STATUS_OKAY(gpio_qdec, ENCODER)
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
	DT_FOREACH_STATUS_OKAY(remappr_slider, SLIDER)
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_AXIS)
	DT_FOREACH_STATUS_OKAY(analog_axis, AXIS)
#endif
};

BUILD_ASSERT(ARRAY_SIZE(sources) <= UINT8_MAX, "node_input_event.source is a u8");
#endif

int node_input_position(uint16_t code)
{
	int pos = -1;

	STRUCT_SECTION_FOREACH(remappr_node_fn, fn) {
		pos = fn->position(code);
		if (pos >= 0) {
			break;
		}
	}
	return pos;
}

/* A key code no function maps takes no slot (a matrix reports its own BTN_TOUCH next
 * to every key). */
static void put_key(const struct input_event *evt)
{
	const int pos = node_input_position(evt->code);

	if (pos < 0 || pos >= NODE_POSITIONS) {
		return;
	}

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	const uint32_t now = (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks());
#endif
	const struct node_input_event ev = {
		.route = NODE_INPUT_POSITION,
		.code = (uint16_t)pos,
		.value = evt->value,
		.sync = evt->sync,
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
		.time_us = (now != 0U) ? now : 1U, /* 0 means unstamped */
#endif
	};

	(void)remappr_device_runtime_input_put(&node_input, &ev, pos, evt->value != 0);
}

#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER) || defined(CONFIG_REMAPPR_NODE_INPUT_POINTER) ||    \
	defined(CONFIG_REMAPPR_NODE_INPUT_AXIS)
/* A dropped sample is merely lost, or replaced by the next one. A detent
 * carries no held state either. */
static bool put_sample(const struct input_event *evt, enum node_input_route route, uint8_t source)
{
	const struct node_input_event ev = {
		.route = route,
		.source = source,
		.code = evt->code,
		.value = evt->value,
		.sync = evt->sync,
	};

	return remappr_device_runtime_input_put(&node_input, &ev, -1, false);
}
#endif

#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
/* Where it may scroll, whole, as any wheel's event: its steps make one report.
 * Elsewhere one event per detent, so that a pass of the loop sees each. */
static void put_encoder(const struct input_event *evt, uint8_t source)
{
#if defined(CONFIG_REMAPPR_NODE_INPUT_POINTER)
	(void)put_sample(evt, NODE_INPUT_ENCODER, source);
#else
	struct input_event detent = *evt;

	detent.value = (evt->value >= 0) ? 1 : -1;
	for (int32_t left = evt->value; left != 0; left -= detent.value) {
		if (!put_sample(&detent, NODE_INPUT_ENCODER, source)) {
			return;
		}
	}
#endif
}
#endif

/* Never blocks the reporting driver. */
static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type == INPUT_EV_KEY) {
		put_key(evt);
		return;
	}
#if defined(HAS_SOURCES)
	for (size_t i = 0; i < ARRAY_SIZE(sources); i++) {
		if (sources[i].dev != evt->dev) {
			continue;
		}
		switch (sources[i].route) {
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
		case NODE_INPUT_ENCODER:
			put_encoder(evt, (uint8_t)i);
			break;
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
		case NODE_INPUT_SLIDER:
			remappr_slider_feed(evt->dev, evt->code, evt->value);
			break;
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_AXIS)
		case NODE_INPUT_AXIS:
			(void)put_sample(evt, NODE_INPUT_AXIS, (uint8_t)i);
			break;
#endif
		default:
			break;
		}
		return;
	}
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_POINTER)
	if (evt->type == INPUT_EV_REL) {
		(void)put_sample(evt, NODE_INPUT_POINTER, 0U);
	}
#endif
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
static bool encoder(uint8_t index, int32_t dir)
{
	STRUCT_SECTION_FOREACH(remappr_node_fn, fn) {
		if (fn->encoder(index, dir)) {
			return true;
		}
	}
	return false;
}

/* The encoder is its rank among the ENCODER parts, not its place in the table:
 * a part of the other side has none. */
static void deliver_encoder(const struct node_input_event *ev)
{
	const int index =
		remappr_part_class_rank(sources[ev->source].dev, REMAPPR_SENSOR_CLASS_ENCODER);
	const int32_t step = (ev->value >= 0) ? 1 : -1;
	const int32_t dir = (step > 0) ? REMAPPR_ENCODER_DIR_CW : REMAPPR_ENCODER_DIR_CCW;

	for (int32_t left = ev->value; left != 0; left -= step) {
		const bool taken = index >= 0 && encoder((uint8_t)index, dir);

#if defined(CONFIG_REMAPPR_NODE_INPUT_POINTER)
		if (!taken) {
			node_input_motion(ev->code, step);
		}
#else
		ARG_UNUSED(taken);
#endif
	}
}
#endif

#if defined(NODE_HAS_NATIVE)
void node_input_native(uint16_t pos, bool pressed)
{
	STRUCT_SECTION_FOREACH(remappr_node_fn, fn) {
		if (!IS_ENABLED(CONFIG_REMAPPR_NODE_KEYBOARD) || fn->native != NULL) {
			fn->native(pos, pressed);
		}
	}
}
#endif

/* A physical edge of position @p pos (engine/README.md, button contract): its
 * direct action, else the keymap when it binds the position, else its native
 * control. */
static void edge(uint16_t pos, bool pressed, uint32_t time_us)
{
	STRUCT_SECTION_FOREACH(remappr_node_fn, fn) {
		if (fn->edge(pos, pressed, time_us)) {
			return;
		}
	}
#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD) /* a keyboard took it (keyboard.c) */
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	if (node_engine_owns(pos)) {
		node_engine_edge(pos, pressed, time_us);
		return;
	}
#endif
	node_input_native(pos, pressed);
#endif
}

static void deliver(const struct node_input_event *ev)
{
	switch (ev->route) {
	case NODE_INPUT_POSITION:
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
		edge(ev->code, ev->value != 0, ev->time_us);
#else
		edge(ev->code, ev->value != 0, 0U);
#endif
		break;
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
	case NODE_INPUT_ENCODER:
		deliver_encoder(ev);
		break;
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_POINTER)
	case NODE_INPUT_POINTER:
		node_input_motion(ev->code, ev->value);
		break;
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_AXIS)
	case NODE_INPUT_AXIS:
		node_input_axis(sources[ev->source].dev, ev->code, ev->value);
		break;
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_REMOTE)
	case NODE_INPUT_REMOTE:
		node_input_remote(ev);
		break;
#endif
	default:
		break;
	}
#if defined(CONFIG_REMAPPR_NODE_INPUT_POINTER)
	if (ev->sync) {
		node_input_sync();
	}
#endif
}

bool node_input_run(uint32_t wait_us, uint32_t max)
{
	struct node_input_event ev;
	bool owed = false;
	int pos;

	remappr_app_loop_wait(&node_input_msgq, wait_us);
	for (uint32_t i = 0; i < max && k_msgq_get(&node_input_msgq, &ev, K_NO_WAIT) == 0; i++) {
		deliver(&ev);
	}
	while ((pos = remappr_device_runtime_input_take_lost(&node_input, NODE_POSITIONS)) >= 0) {
		LOG_WRN("Position %d: release recovered from a full queue", pos);
		edge((uint16_t)pos, false, 0U);
		owed = true;
	}
	return owed;
}
