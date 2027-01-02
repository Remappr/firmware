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

#include <remappr/boot.h>

struct node_engine_desc;

/** Register every USB HID interface this image builds, then enable the USB
 *  device, once. A failed control interface is only logged.
 *  @return 0, or the first error of the function's own interfaces or the
 *  device: whether that is fatal is the caller's to say. */
int node_usb_start(void);

/** The hal_init of a node whose USB is up before its config, and must be (a
 *  keyboard starts its USB with the other links and types on without it):
 *  the engine on @p engine first, since the store gate checks a stored keymap
 *  against the engine's positions and pools and drops a config it cannot place,
 *  then node_usb_start(). Without CONFIG_REMAPPR_NODE_ENGINE @p engine is unused. */
int node_boot_hal(const struct node_engine_desc *engine);

/** The board_caps of a node with nothing to add to the devicetree's. */
const struct remappr_capabilities *node_boot_caps(void);

/** Register the host-link sinks and start the links: BLE with its profile verbs,
 *  the radio, the idle clock, the node bus and, where the image has it, the
 *  coordinator service. A link that fails is logged and the node runs on without it.
 *  @p bus_start is remappr_node_bus_init, or NULL for a function that stays off the
 *  bus (a joystick whose gamepad the cluster link does not carry). */
void node_links_start(int (*bus_start)(void));

#endif /* REMAPPR_APP_NODE_BRINGUP_H_ */
