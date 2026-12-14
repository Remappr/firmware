/*
 * The cluster relay's CLUSTER.RELAY op, private to subsys/remappr/cluster.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip private one-function header

#ifndef REMAPPR_CLUSTER_RELAY_H_
#define REMAPPR_CLUSTER_RELAY_H_

#include <stddef.h>
#include <stdint.h>

/** remappr_control_cluster_ops.relay (cluster_ns.h). */
int remappr_cluster_relay_op(void *user, const uint8_t *frame, size_t len);

#endif /* REMAPPR_CLUSTER_RELAY_H_ */
