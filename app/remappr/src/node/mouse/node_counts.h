/*
 * What a mouse has for the engine to bind (engine/node_engine.c sizes its pools
 * and positions by these).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_COUNTS_H_
#define REMAPPR_NODE_COUNTS_H_

#include <remappr/mouse.h>

#define NODE_POSITIONS REMAPPR_MOUSE_BUTTONS
/* An encoder on a mouse is its wheel, and no mouse reads a slider. */
#define NODE_ENCODERS 0
#define NODE_SLIDERS  0

#endif /* REMAPPR_NODE_COUNTS_H_ */
