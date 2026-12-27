/*
 * Between the coordinator's input sink (cluster_coord.c) and the members' places
 * (cluster_place.c). CONFIG_REMAPPR_NODE_BUS_POSITION_FWD.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CLUSTER_PLACE_H_
#define REMAPPR_CLUSTER_PLACE_H_

#include <stdbool.h>

struct remappr_input_event;

/** Declare this node's own inputs to its peers, and watch members leave. */
void remappr_coord_place_start(void);

/** Take a key, encoder or slider event of a member that sends raw positions (mode A):
 *  resolve it, or count it as dropped. On the node-bus thread. @return false when the
 *  member resolves its own input (mode B). */
bool remappr_coord_raw_input(const struct remappr_input_event *ev);

#endif /* REMAPPR_CLUSTER_PLACE_H_ */
