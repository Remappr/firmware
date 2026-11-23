/*
 * Remappr behavior package API: what a behaviors/<name>/<name>.c may use. The
 * engine includes each package into its own translation unit.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_BEHAVIOR_API_H_
#define REMAPPR_BEHAVIOR_API_H_

#include "behavior_internal.h"

/** The press being handled, for handlers that need its timing. */
struct eng_press {
	const struct remappr_key_event *ev;
	uint32_t prev_input; /* input time before this press */
	bool have_prev;      /* prev_input is valid */
};

#endif /* REMAPPR_BEHAVIOR_API_H_ */
