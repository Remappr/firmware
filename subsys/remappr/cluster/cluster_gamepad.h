/*
 * The coordinator's gamepad (cluster_gamepad.c), for the rest of the cluster service.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef CLUSTER_GAMEPAD_H_
#define CLUSTER_GAMEPAD_H_

#include <stdint.h>

/** Take the members' gamepad reports from the node bus. */
void remappr_coord_gamepad_start(void);

/** Member @p short_id is gone: so is what it held. Any thread. */
void remappr_coord_gamepad_left(uint16_t short_id);

/** The role changed: every member is gone. Any thread. */
void remappr_coord_gamepad_role(void);

#endif /* CLUSTER_GAMEPAD_H_ */
