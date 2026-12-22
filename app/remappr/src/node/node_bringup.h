/*
 * Node bring-up: the boot steps every function of the node shares
 * (docs/plans/universal-device-model.md §3.1). A function calls them from its
 * boot ops, at its own place in the boot; what an image builds decides what
 * each one starts.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_NODE_BRINGUP_H_
#define REMAPPR_APP_NODE_BRINGUP_H_

/** Register every USB HID interface this image builds, then enable the USB
 *  device, once. A failed control interface is only logged.
 *  @return 0, or the first error of the function's own interfaces or the
 *  device: whether that is fatal is the caller's to say. */
int node_usb_start(void);

/** Register the host-link sinks and start the links: BLE with its profile verbs,
 *  the radio, the idle clock, the node bus. A link that fails is logged and the
 *  node runs on without it. @p bus_start starts the node bus the function's way;
 *  NULL when it is no cluster member. */
void node_links_start(int (*bus_start)(void));

#endif /* REMAPPR_APP_NODE_BRINGUP_H_ */
