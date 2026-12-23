/*
 * The node runtime (docs/plans/universal-device-model.md §3.1): an input device
 * image (keyboard, mouse, joystick) is the functions it links, each one an entry
 * of a link-time list. The node owns main(): it boots through
 * remappr_boot_run() and runs the loop (main.c), feeding the watchdog and
 * calling the function's step once per pass. A function never blocks and owns no loop. One that is not built leaves
 * nothing behind.
 *
 * An image has one function today (Kconfig REMAPPR_NODE_FUNCTION), and it gives
 * the boot steps.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_NODE_H_
#define REMAPPR_APP_NODE_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/sys/iterable_sections.h>

#include <remappr/boot.h>

/** One function of the node. Hooks run on the loop thread, but for position. */
struct remappr_node_fn {
	/** Named in the boot log ("Remappr <name> boot"). */
	const char *name;
	/** The watchdog channel the loop feeds. */
	const char *loop_name;
	/** The boot steps; NULL on a board without the function's HID path (the
	 *  native_sim boot-log build), where the node only logs its boot. */
	const struct remappr_boot_ops *boot;
	/** Where the boot verdict goes (GET_DIAGNOSTICS), or NULL. */
	struct remappr_boot_state *boot_state;

	/* ---- input (node_input.c) ---- */

	/** The position of key code @p code, or -1. Runs in the reporting
	 *  driver's context, possibly an ISR. */
	int (*position)(uint16_t code);
	/** Position @p pos went down or up at @p time_us (0 = now): run its direct
	 *  action. @return false to leave the edge to the keymap, else to the
	 *  position's native control. */
	bool (*edge)(uint16_t pos, bool pressed, uint32_t time_us);
	/** The position's native control; may be NULL when edge() takes all. */
	void (*native)(uint16_t pos, bool pressed);
	/** Encoder @p index turned one detent (@p dir: enum remappr_encoder_dir).
	 *  @return false to leave it to the pointer stream, on a node that has
	 *  one. Only with CONFIG_REMAPPR_NODE_INPUT_ENCODER. */
	bool (*encoder)(uint8_t index, int32_t dir);

	/** One loop pass: wait for work, do it, serve the control plane. */
	void (*step)(void);
};

#define REMAPPR_NODE_FN_DEFINE(_name, ...)                                                         \
	static const STRUCT_SECTION_ITERABLE(remappr_node_fn, _name) = {__VA_ARGS__}

#endif /* REMAPPR_APP_NODE_H_ */
