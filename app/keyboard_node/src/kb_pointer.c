/*
 * Remappr keyboard_node — pointer output (§F REMAPPR_ACT_POINTER, plan §5.2).
 *
 * A keyboard can bind a key to a mouse button, a pointer move or a scroll. The
 * action resolver has always produced those, and the transports have always been
 * able to carry them (the USB and 2.4 GHz sinks expose `.mouse` whenever
 * CONFIG_REMAPPR_HID_MOUSE is on) — what was missing is this middle: the app
 * state that turns a key EDGE into pointer reports.
 *
 * Two things make that more than a passthrough:
 *   - a held move/scroll key must REPEAT, so motion is accumulated per run-loop
 *     tick while the key is down rather than once on press;
 *   - buttons are full-state, so a release must clear exactly its own bit.
 * Both live in one lib/mouse accumulator, submitted through the host-link
 * arbiter so the report follows the same USB/dongle/BLE election as keys.
 *
 * On a FOLLOWER the same edge is forwarded upstream instead (mode A or B — a
 * pointer action resolves identically on either, so it needs no position
 * semantics); the coordinator applies it here as if it were local.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID_MOUSE) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/host_link.h>
#include <remappr/mouse.h>

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* Motion applied per run-loop tick while a move/scroll key is held. A binding
 * may override it (the action's magnitude); 0 means "use these". Deliberately
 * modest — the tick is KB_TICK_MS, so this is a rate, not a jump. */
#define KB_PTR_MOVE_STEP   8
#define KB_PTR_SCROLL_STEP 1
/* Scroll is far coarser than motion: only every Nth tick emits a wheel click. */
#define KB_PTR_SCROLL_TICKS 4

/* Held move/scroll directions, one bit per enum remappr_mouse_dir, so several
 * held keys compose (up+left = diagonal) and a release clears only its own. */
static uint8_t kb_ptr_move_held;
static uint8_t kb_ptr_scroll_held;
static uint16_t kb_ptr_move_rate = KB_PTR_MOVE_STEP;
static uint8_t kb_ptr_scroll_div;

/* Owned by the run-loop thread: kb_pointer_action runs from the engine callback
 * and the node-bus RX marshals through kb_msgq, so both reach here on that one
 * thread — no lock. */
static struct remappr_mouse_acc kb_ptr_acc;

static void kb_ptr_dir_delta(uint8_t dirs, int32_t rate, int32_t *dx, int32_t *dy)
{
	*dx = 0;
	*dy = 0;
	if (dirs & BIT(REMAPPR_MDIR_LEFT)) {
		*dx -= rate;
	}
	if (dirs & BIT(REMAPPR_MDIR_RIGHT)) {
		*dx += rate;
	}
	if (dirs & BIT(REMAPPR_MDIR_UP)) {
		*dy -= rate;
	}
	if (dirs & BIT(REMAPPR_MDIR_DOWN)) {
		*dy += rate;
	}
}

/* Flush whatever the accumulator holds onto the active host link. */
static void kb_ptr_flush(void)
{
	struct remappr_radio_mouse report;

	if (!remappr_mouse_snapshot(&kb_ptr_acc, &report)) {
		return; /* nothing changed since the last report */
	}
	remappr_host_link_mouse(&report);
}

void kb_pointer_action(uint8_t op, uint8_t code, bool pressed, uint16_t magnitude)
{
	switch (op) {
	case REMAPPR_MOUSE_KEY:
		remappr_mouse_button(&kb_ptr_acc, code, pressed);
		kb_ptr_flush();
		break;
	case REMAPPR_MOUSE_MOVE:
		WRITE_BIT(kb_ptr_move_held, code, pressed);
		if (magnitude != 0U) {
			kb_ptr_move_rate = magnitude;
		}
		break;
	case REMAPPR_MOUSE_SCROLL:
		WRITE_BIT(kb_ptr_scroll_held, code, pressed);
		break;
	default:
		/* DRAGSCROLL needs a pointing device to redirect; a keyboard node
		 * has none, so it is not something this sink can honour. */
		LOG_DBG("pointer op %u unsupported on a keyboard node", op);
		break;
	}
}

void kb_pointer_tick(void)
{
	int32_t dx, dy;

	if (kb_ptr_move_held == 0U && kb_ptr_scroll_held == 0U) {
		kb_ptr_scroll_div = 0U;
		return;
	}

	if (kb_ptr_move_held != 0U) {
		kb_ptr_dir_delta(kb_ptr_move_held, kb_ptr_move_rate, &dx, &dy);
		remappr_mouse_move(&kb_ptr_acc, dx, dy);
	}
	if (kb_ptr_scroll_held != 0U) {
		if (++kb_ptr_scroll_div >= KB_PTR_SCROLL_TICKS) {
			kb_ptr_scroll_div = 0U;
			/* Wheel is +up / -down and pan is +right / -left, the opposite
			 * sense to pointer Y — a scroll-up key must not send -1. */
			kb_ptr_dir_delta(kb_ptr_scroll_held, KB_PTR_SCROLL_STEP,
					 &dx, &dy);
			remappr_mouse_wheel(&kb_ptr_acc, -dy, dx);
		}
	}
	kb_ptr_flush();
}

void kb_pointer_release_all(void)
{
	kb_ptr_move_held = 0U;
	kb_ptr_scroll_held = 0U;
	kb_ptr_scroll_div = 0U;
	remappr_mouse_set_buttons(&kb_ptr_acc, 0U);
	kb_ptr_flush();
}

#endif /* CONFIG_REMAPPR_HID_MOUSE && CONFIG_REMAPPR_BEHAVIOR */
