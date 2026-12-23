/*
 * What a mouse has for the engine to bind (engine/node_engine.c sizes its pools
 * and positions by these).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
#include "../keyboard/node_counts.h" /* the whole node's */
#endif

#ifndef REMAPPR_NODE_COUNTS_H_
#define REMAPPR_NODE_COUNTS_H_

#include <zephyr/devicetree.h>

#include <remappr/mouse.h>

#define NODE_POSITIONS    REMAPPR_MOUSE_BUTTONS
#define NODE_POINTER_BASE 0 /* button 0 */
/* Every encoder and slider of the devicetree. Where a same-image split has some on
 * one side only (remappr,side-parts), a side may run fewer: an input's index is its
 * rank among the parts there are, so it never passes these, and a config fits
 * either side. */
#define NODE_ENCODERS DT_NUM_INST_STATUS_OKAY(gpio_qdec)
#define NODE_SLIDERS  DT_NUM_INST_STATUS_OKAY(remappr_slider)

/* The input queue; one loop pass takes all of it. */
#define NODE_INPUT_DEPTH CONFIG_REMAPPR_MOUSE_EVENT_QUEUE_DEPTH
#define NODE_INPUT_BATCH NODE_INPUT_DEPTH

#endif /* REMAPPR_NODE_COUNTS_H_ */
