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
 * arbiter so the report follows the same USB/dongle/BLE election as keys. In a node
 * with a pointer (a trackball) that accumulator is the pointer's (mouse_pointer.h).
 *
 * On a FOLLOWER the same edge is forwarded upstream instead (mode A or B — a
 * pointer action resolves identically on either, so it needs no position
 * semantics); the coordinator applies it here as if it were local.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID_MOUSE) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/config_blob.h>
#include <remappr/host_link.h>
#include <remappr/mouse.h>

#include "engine/node_engine.h"
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
#include "mouse/mouse_config.h"
#include "mouse/mouse_pointer.h"
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
#include <remappr/cluster_coord.h>
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* Motion applied per tick (CONFIG_REMAPPR_KB_TICK_MS) while a move/scroll key is
 * held — the BASE rate, before the §15 acceleration curve. A binding may
 * override it (the action's magnitude); 0 means "use this". Deliberately modest
 * — one step per tick period, so this is a rate, not a jump. */
#define KB_PTR_MOVE_STEP   8
#define KB_PTR_SCROLL_STEP 1
/* Scroll is far coarser than motion: only every Nth tick emits a wheel click. */
#define KB_PTR_SCROLL_TICKS 4
/* The directions in a held mask, one bit per enum remappr_mouse_dir. */
#define KB_PTR_MOVES(held)   (((held) >> 8) & 0x0FU)
#define KB_PTR_SCROLLS(held) ((held) >> 12)

/* Held buttons and directions, by REMAPPR_MOUSE_HELD_BIT(), so several held keys
 * compose (up+left = diagonal). What this node's bindings hold and what the cluster's
 * members do are kept apart (D5 §9.2): a release clears only its own. */
static uint16_t kb_ptr_own;
#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
static uint16_t kb_ptr_members;
#else
#define kb_ptr_members 0U
#endif
/* The own binding's rate; 0 = the config's step, also for a member's (its edge
 * carries none). */
static uint16_t kb_ptr_move_rate;

/* The config's mouse-key steps (TBL_LAYER tail v4), else the built-in ones. */
static uint16_t kb_ptr_move_step(void)
{
	const struct remappr_keymap *km = node_engine_get()->km;

	return (km != NULL && km->mouse_move_step != 0U) ? km->mouse_move_step : KB_PTR_MOVE_STEP;
}

static uint16_t kb_ptr_scroll_step(void)
{
	const struct remappr_keymap *km = node_engine_get()->km;

	return (km != NULL && km->mouse_scroll_step != 0U) ? km->mouse_scroll_step
							   : KB_PTR_SCROLL_STEP;
}
static uint8_t kb_ptr_scroll_div;
/* Uptime of the last motion step. The run loop calls kb_pointer_tick() on every
 * iteration — after each queued event as well as on the tick timeout — so the
 * step is gated on elapsed time; otherwise held motion (and the ticks-held
 * acceleration input) would speed up whenever other keys are typed. */
static uint32_t kb_ptr_last_step_ms;
/* Consecutive ticks the current motion has been held — the "input speed" the
 * §15 acceleration curve is looked up by (see kb_ptr_accel_mult). Reset the
 * moment nothing is held, so each new flick starts from the bottom of the ramp. */
static uint16_t kb_ptr_held_ticks;

/* Multiplier (x100) the configured acceleration curve gives for the current
 * hold. TBL_MOUSE states the curve as (speed_in -> mult_x100) points; a pointing
 * device measures speed in counts per tick, and a KEY has no such measure, so
 * ticks-held stands in for it: hold longer, move faster. The last point whose
 * speed_in the hold has reached wins (the curve is authored in ascending order;
 * an out-of-order table just selects a different point, never an invalid one).
 * No table, or no points, means 1.0x — the built-in flat rate. */
static uint16_t kb_ptr_accel_mult(void)
{
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	const struct remappr_mouse_motion *mc = mouse_config_motion();
#else
	const struct remappr_mouse_config *mc = kb_mouse_config();

	if (mc == NULL) {
		return 100U;
	}
#endif
	return remappr_mouse_accel_mult(mc->accel, mc->accel_point_count,
					kb_ptr_held_ticks);
}

/* Owned by the run-loop thread: kb_pointer_action runs from the engine / §F
 * adapter callbacks, and a follower's forwarded edge is marshalled through the
 * input queue (REMAPPR_KB_POINTER_CODE) by the coordinator, so every
 * caller reaches here on that one thread — no lock. */
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
#define kb_ptr_acc mouse_acc
#else
static struct remappr_mouse_acc kb_ptr_acc;
#endif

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
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	mouse_flush(); /* at the node's report rate */
#else
	struct remappr_radio_mouse report;

	if (!remappr_mouse_snapshot(&kb_ptr_acc, &report)) {
		return; /* nothing changed since the last report */
	}
	remappr_host_link_mouse(&report);
#endif
}

#if !defined(CONFIG_REMAPPR_NODE_MOUSE) || defined(CONFIG_REMAPPR_CLUSTER_MOTION)
/* A button is down while a key here or a member holds it. */
static void kb_ptr_report_buttons(void)
{
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	mouse_members_hold((uint8_t)kb_ptr_members); /* this node's own are counted in mouse.c */
#else
	remappr_mouse_set_buttons(&kb_ptr_acc, (uint8_t)(kb_ptr_own | kb_ptr_members));
#endif
	kb_ptr_flush();
}
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
void remappr_coord_held(uint16_t held)
{
	kb_ptr_members = held;
	kb_ptr_report_buttons();
}

void remappr_coord_motion(int32_t dx, int32_t dy, int32_t wheel, int32_t hwheel)
{
	if (dx != 0 || dy != 0 || wheel != 0 || hwheel != 0) {
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
		node_engine_pointer_active(mouse_config_auto_layer_ms());
#else
		const struct remappr_mouse_config *mc = kb_mouse_config();

		node_engine_pointer_active(mc != NULL ? mc->auto_layer_timeout_ms : 0U);
#endif
	}
	remappr_mouse_move(&kb_ptr_acc, dx, dy);
	remappr_mouse_wheel(&kb_ptr_acc, wheel, hwheel);
	kb_ptr_flush();
}
#endif /* CONFIG_REMAPPR_CLUSTER_MOTION */

void kb_pointer_action(uint8_t op, uint8_t code, bool pressed, uint16_t magnitude)
{
	if (!REMAPPR_MOUSE_HOLDS(op, code)) {
		/* DRAGSCROLL needs a pointing device to redirect; no pointer does
		 * that yet, so it is not something this sink can honour. */
		LOG_DBG("pointer op %u unsupported on a keyboard node", op);
		return;
	}
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	if (op == REMAPPR_MOUSE_KEY) {
		mouse_binding_button(code, pressed);
		kb_ptr_flush();
		return;
	}
#endif
	WRITE_BIT(kb_ptr_own, REMAPPR_MOUSE_HELD_BIT(op, code), pressed);
	if (op == REMAPPR_MOUSE_MOVE && (pressed || KB_PTR_MOVES(kb_ptr_own) == 0U)) {
		/* The latest press sets the rate, for as long as one is held. */
		kb_ptr_move_rate = pressed ? magnitude : 0U;
	}
#if !defined(CONFIG_REMAPPR_NODE_MOUSE)
	if (op == REMAPPR_MOUSE_KEY) {
		kb_ptr_report_buttons();
	}
#endif
}

bool kb_pointer_busy(void)
{
	return ((kb_ptr_own | kb_ptr_members) >> 8) != 0U;
}

void kb_pointer_tick(void)
{
	int32_t dx, dy;
	uint32_t now_ms = k_uptime_get_32();

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
	remappr_coord_tick(); /* the members' */
#endif
	const uint16_t held = kb_ptr_own | kb_ptr_members;

	if ((held >> 8) == 0U) {
		kb_ptr_scroll_div = 0U;
		kb_ptr_held_ticks = 0U;
		return;
	}
	/* One step per tick period (the first one right away: a stale stamp from
	 * the previous hold has long elapsed). */
	if (kb_ptr_held_ticks != 0U &&
	    (uint32_t)(now_ms - kb_ptr_last_step_ms) < CONFIG_REMAPPR_KB_TICK_MS) {
		return;
	}
	kb_ptr_last_step_ms = now_ms;
	if (kb_ptr_held_ticks < UINT16_MAX) {
		kb_ptr_held_ticks++;
	}

	if (KB_PTR_MOVES(held) != 0U) {
		/* Base rate scaled by the configured ramp (x100, 100 = 1.0). Widened
		 * for the multiply, then floored at 1 so a curve authored below 1.0x
		 * slows the pointer without ever freezing it. */
		const uint16_t step = (kb_ptr_move_rate != 0U) ? kb_ptr_move_rate
							       : kb_ptr_move_step();
		int32_t rate = ((int32_t)step * kb_ptr_accel_mult()) / 100;

		kb_ptr_dir_delta(KB_PTR_MOVES(held), rate > 0 ? rate : 1, &dx, &dy);
		remappr_mouse_move(&kb_ptr_acc, dx, dy);
	}
	if (KB_PTR_SCROLLS(held) != 0U) {
		if (++kb_ptr_scroll_div >= KB_PTR_SCROLL_TICKS) {
			kb_ptr_scroll_div = 0U;
			/* Wheel is +up / -down and pan is +right / -left, the opposite
			 * sense to pointer Y — a scroll-up key must not send -1. */
			kb_ptr_dir_delta(KB_PTR_SCROLLS(held), kb_ptr_scroll_step(),
					 &dx, &dy);
			remappr_mouse_wheel(&kb_ptr_acc, -dy, dx);
		}
	}
	kb_ptr_flush();
}

#endif /* CONFIG_REMAPPR_HID_MOUSE && CONFIG_REMAPPR_BEHAVIOR */
