/*
 * Holds on one output from more than one owner (behavior-editing plan §1
 * button contract 4): a native press, a direct action and the engine may all
 * hold the same mouse or joystick button, so one owner's release must not
 * cancel another's hold. The output follows the count.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_HOLD_H_
#define REMAPPR_NODE_HOLD_H_

#include <stdbool.h>
#include <stdint.h>

/** Count one owner's edge on an output held @p *count times. @return true when
 *  the output itself changes (the first press, the last release). A release
 *  with nothing held changes nothing. */
static inline bool node_hold_edge(uint8_t *count, bool pressed)
{
	if (pressed) {
		if (*count == UINT8_MAX) {
			return false; /* saturated: still held */
		}
		return (*count)++ == 0U;
	}
	if (*count == 0U) {
		return false;
	}
	return --(*count) == 0U;
}

#endif /* REMAPPR_NODE_HOLD_H_ */
