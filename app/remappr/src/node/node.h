/*
 * The node runtime (docs/plans/universal-device-model.md §3.1): an input device
 * image (keyboard, mouse, joystick) is the functions it links, each one an entry
 * of a link-time list. The node owns main(): it boots through
 * remappr_boot_run() and runs the one loop (main.c), which calls the hooks
 * below. A function never blocks and owns no loop. One that is not built leaves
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
#include <remappr/slider.h>

/** The function's parts of a loop pass, in their order (main.c). */
enum node_phase {
	/** An owed release or the engine ran: outputs may have changed. Up to
	 *  twice a pass, before the rest. */
	NODE_CHANGED,
	/** Only when the cluster uplink came or went: what is held moves to the
	 *  other link. */
	NODE_UPLINK_SWITCHED,
	/** Reports still owed to a host. */
	NODE_LINKS,
	/** Work of its own, before the control plane is served. */
	NODE_TICK,
	/** After it: follow what a request may have changed. */
	NODE_FOLLOW,
};

/** One function of the node. Hooks run on the loop thread, but for position(). */
struct remappr_node_fn {
	/** Named in the boot log ("Remappr <name> boot"). */
	const char *name;
	/** The boot steps; NULL on a board without the function's HID path (the
	 *  native_sim boot-log build), where the node only logs its boot. */
	const struct remappr_boot_ops *boot;
	/** Where the boot verdict goes (GET_DIAGNOSTICS), or NULL. */
	struct remappr_boot_state *boot_state;

	/** The position of key code @p code, or -1. Runs in the reporting
	 *  driver's context, possibly an ISR. */
	int (*position)(uint16_t code);
	/** Position @p pos went down or up at @p time_us (0 = now): run its direct
	 *  action. @return false to leave the edge to the keymap, else to the
	 *  position's native control. */
	bool (*edge)(uint16_t pos, bool pressed, uint32_t time_us);
#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD) /* a keyboard's edge() takes them all */
	/** The position's native control. */
	void (*native)(uint16_t pos, bool pressed);
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
	/** Encoder @p index turned one detent (@p dir: enum remappr_encoder_dir).
	 *  @return false to leave it to the pointer stream, on a node that has
	 *  one. */
	bool (*encoder)(uint8_t index, int32_t dir);
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
	/** Where the sliders' moves go; NULL when it polls them itself. */
	remappr_slider_bind_fn slider;
#endif
	/** @p limit, shortened to when the function next has work. */
	uint32_t (*wait_us)(uint32_t limit);
	/** Its part of the pass at @p phase. */
	void (*run)(enum node_phase phase);
};

#define REMAPPR_NODE_FN_DEFINE(_name, ...)                                                         \
	static const STRUCT_SECTION_ITERABLE(remappr_node_fn, _name) = {__VA_ARGS__}

#endif /* REMAPPR_APP_NODE_H_ */
