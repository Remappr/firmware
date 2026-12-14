/*
 * The node runtime (docs/plans/universal-device-model.md §3.1): every input device
 * image (keyboard, mouse, joystick) is one function of the node, picked by the
 * preset (REMAPPR_NODE_<FUNCTION>). The node owns main(): it boots through
 * remappr_boot_run() with the function's ops and runs the loop, feeding the
 * watchdog and calling the function's step once per pass.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_NODE_H_
#define REMAPPR_APP_NODE_H_

#include <remappr/boot.h>

struct node_function {
	/** Named in the boot log ("Remappr <name> boot"). */
	const char *name;
	/** The watchdog channel the loop feeds. */
	const char *loop_name;
	/** The function's boot steps; NULL on a board without its HID path (the
	 *  native_sim boot-log build), where the node only logs its boot. */
	const struct remappr_boot_ops *boot;
	/** Where the boot verdict goes (GET_DIAGNOSTICS), or NULL. */
	struct remappr_boot_state *boot_state;
	/** One loop pass: wait for work, do it, serve the control plane. */
	void (*step)(void);
};

/** Defined by the one function this image builds. */
extern const struct node_function node_function;

#endif /* REMAPPR_APP_NODE_H_ */
