/*
 * What a node with a keyboard has for the engine to bind (engine/node_engine.c
 * sizes its pools and positions by these), its other functions' positions included.
 *
 * A cluster coordinator's engine runs the whole cluster's keymap: positions,
 * encoders and sliders of its followers come after its own, at the places the
 * keyboard gives them before it calls the engine.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_COUNTS_H_
#define REMAPPR_NODE_COUNTS_H_

#include "kb_internal.h"

#define NODE_POSITIONS        KB_NUM_POSITIONS
#define NODE_POINTER_BASE     KB_DT_POSITIONS /* a pointer's button 0 */
#define NODE_GAMEPAD_BASE     KB_GAMEPAD_BASE /* a gamepad's first button */
#define NODE_ENGINE_POSITIONS KB_ENGINE_POSITIONS
#define NODE_LAYERS           KB_MAX_LAYERS
#define NODE_ENCODERS         KB_ENCODER_SPACE
#define NODE_SLIDERS          KB_SLIDER_SPACE

/* The input queue, and what one loop pass takes from it: the engine's own input
 * ring, so a long burst still pumps between batches. */
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
/* Room for the sensor's events next to the keys'. */
#define NODE_POINTER_DEPTH CONFIG_REMAPPR_MOUSE_EVENT_QUEUE_DEPTH
#else
#define NODE_POINTER_DEPTH 0
#endif
#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
/* And for the axes'. */
#define NODE_AXIS_DEPTH CONFIG_REMAPPR_JOYSTICK_EVENT_QUEUE_DEPTH
#else
#define NODE_AXIS_DEPTH 0
#endif
#define NODE_INPUT_DEPTH                                                                           \
	(CONFIG_REMAPPR_KB_EVENT_QUEUE_DEPTH + NODE_POINTER_DEPTH + NODE_AXIS_DEPTH)
#define NODE_INPUT_BATCH REMAPPR_BEHAVIOR_EVENT_QUEUE

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
#define NODE_CELLS KB_CFG_CELLS_CAP
/* At least one record per built-in cell: the seed encodes the built-in grid one
 * BEHAVIOR record per cell, and it must decode back on the next boot. */
#define NODE_BEHAVIORS MAX(KB_BUILTIN_CELLS, CONFIG_REMAPPR_NODE_ENGINE_CFG_BEHAVIORS)
#else
#define NODE_CELLS 0 /* no config store: only the built-in keymap runs */
#endif

#endif /* REMAPPR_NODE_COUNTS_H_ */
