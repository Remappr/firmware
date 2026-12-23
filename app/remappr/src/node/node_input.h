/*
 * The node's input router (docs/plans/universal-device-model.md §3.1): the one input
 * callback, the one queue and the one drain of the node.
 *
 * An event is routed by the device it came from:
 *
 *   key matrix, direct button, encoder push   a position
 *   encoder turn (gpio-qdec)                  that encoder's binding, else the
 *                                             pointer stream: it is a wheel
 *   slider (remappr,slider)                   the slider service
 *   motion sensor, wheel                      the pointer stream
 *   analog axis (analog-axis)                 the axis stream
 *
 * Only encoders, sliders and analog axes need to be told apart by device; the
 * devicetree lists them. A key is a position on any device. A relative event
 * of any other device is pointer motion, so a new sensor driver needs no entry.
 * An encoder's steps are offered to the function one by one. With a pointer
 * stream the event stays whole in the queue, as any wheel's, and the steps the
 * function leaves are motion on the axis the encoder reports.
 *
 * Fallback: an event with no device (the input shell, a test) or from a device
 * the table does not name goes by its type: a key to its position, relative
 * motion to the pointer stream. An absolute one is dropped, since an axis or a
 * slider is known only by its device.
 *
 * What the node has no route for (REMAPPR_NODE_INPUT_*, Kconfig) is dropped in
 * the callback and builds nothing.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_NODE_INPUT_H_
#define REMAPPR_APP_NODE_INPUT_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include <remappr/device_runtime.h>

enum node_input_route {
	NODE_INPUT_POSITION, /* code: the position */
	NODE_INPUT_ENCODER,  /* code: the INPUT_REL_* it reports; value: its steps */
	NODE_INPUT_SLIDER,   /* never queued: its service keeps the newest position */
	NODE_INPUT_POINTER,  /* code: INPUT_REL_* */
	NODE_INPUT_AXIS,     /* code: INPUT_ABS_* */
	NODE_INPUT_REMOTE,   /* a cluster member's, queued by the function itself */
};

struct node_input_event {
	int32_t value;
	uint16_t code;
	uint8_t route : 7; /* enum node_input_route */
	uint8_t sync : 1;  /* ends an input report */
	uint8_t source;    /* NODE_INPUT_ENCODER, _AXIS: its row in the source table */
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	/* When the key moved (µs, now_us() domain), so the engine times it by that
	 * and not by when the loop got to it. 0 = unstamped: the arrival time. */
	uint32_t time_us;
#endif
};

/* The node's one input queue (node_counts.h: NODE_INPUT_DEPTH). */
extern struct k_msgq node_input_msgq;
extern struct remappr_device_runtime_input node_input;

/** Sleep until an event, a wake or @p wait_us, then hand the function at most
 *  @p max queued events and every owed release. Loop thread only.
 *  @return true when a release was owed. */
bool node_input_run(uint32_t wait_us, uint32_t max);

/** The position of key code @p code: the first function's that knows it, else -1. */
int node_input_position(uint16_t code);

/** Run position @p pos's native control; a position without one does nothing. For
 *  the router and for a keyboard, which takes its edges itself. */
void node_input_native(uint16_t pos, bool pressed);

/* ---- the streams: each one only where the node has the route --------------
 *
 * Keys and encoder detents go to the functions' hooks (node.h). Runs on the
 * loop thread. */

/** Relative motion, and the end of an input report. */
void node_input_motion(uint16_t code, int32_t value);
void node_input_sync(void);

/** A sample of axis @p code of @p dev. */
void node_input_axis(const struct device *dev, uint16_t code, int32_t value);

/** A cluster member's event, as the function queued it. */
void node_input_remote(const struct node_input_event *ev);

#endif /* REMAPPR_APP_NODE_INPUT_H_ */
