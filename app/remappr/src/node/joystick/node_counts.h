/*
 * What a joystick has for the engine to bind (engine/node_engine.c sizes its
 * pools and positions by these).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_COUNTS_H_
#define REMAPPR_NODE_COUNTS_H_

#include "joystick_app.h"

#define NODE_POSITIONS JOYSTICK_POSITIONS_MAX
/* A joystick routes no encoder and reads no slider. */
#define NODE_ENCODERS 0
#define NODE_SLIDERS  0

#endif /* REMAPPR_NODE_COUNTS_H_ */
