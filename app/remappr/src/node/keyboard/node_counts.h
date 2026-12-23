/*
 * What a keyboard has for the engine to bind (engine/node_engine.c sizes its
 * pools and positions by these).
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
#define NODE_ENGINE_POSITIONS KB_ENGINE_POSITIONS
#define NODE_LAYERS           KB_MAX_LAYERS
#define NODE_ENCODERS         KB_ENCODER_SPACE
#define NODE_SLIDERS          KB_SLIDER_SPACE

/* The input queue, and what one loop pass takes from it: the engine's own input
 * ring, so a long burst still pumps between batches. */
#define NODE_INPUT_DEPTH CONFIG_REMAPPR_KB_EVENT_QUEUE_DEPTH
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
