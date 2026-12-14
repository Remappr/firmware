/*
 * Remappr host values service (display part design §4): the HOST namespace
 * over the store in <remappr/host_values.h>.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip one-function header mirroring remappr_part_control_wire

#ifndef REMAPPR_HOST_VALUES_SVC_H_
#define REMAPPR_HOST_VALUES_SVC_H_

struct remappr_control;

/** Serve the HOST namespace on @p c. */
void remappr_host_values_control_wire(struct remappr_control *c);

#endif /* REMAPPR_HOST_VALUES_SVC_H_ */
