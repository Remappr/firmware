/*
 * Waking a device from power off (system off), universally (sleep-wake
 * design, phase 5).
 *
 * Two halves:
 *   - the plan (lib/power/off_wake_plan.c, pure, native_sim-tested): which
 *     inputs can wake the device from off, given what the chip's backend says
 *     about each of their pins, the lines a chip has, and the board's choices;
 *   - the backend (subsys/remappr/power/wake_*.c): one per chip family, chosen
 *     at build time from devicetree. It answers "can this pin wake from off,
 *     and on which wake line", holds an output level through off where the
 *     chip can, and arms a pin. A chip with no backend never powers off.
 *
 * Chips differ in two ways the plan covers: any-pin wake (nRF SENSE: every
 * GPIO can wake, no lines) versus dedicated wake lines (STM32 PWR WKUPx: only
 * the pins the chip maps to a line, one pin per line); and whether output
 * levels survive off (nRF yes, STM32 shutdown no), which a key matrix needs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_OFF_WAKE_H_
#define REMAPPR_OFF_WAKE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the plan (pure) --------------------------------------------------------------------- */

/** What the backend said about one wake pin. */
enum remappr_off_pin_kind {
	REMAPPR_OFF_PIN_CANNOT = 0, /* this pin cannot wake the chip from off        */
	REMAPPR_OFF_PIN_ANY,        /* wakes, no line to share (any-pin chips)       */
	REMAPPR_OFF_PIN_LINE,       /* wakes through wake line `line`, one pin each */
};

struct remappr_off_pin {
	uint8_t kind;      /* enum remappr_off_pin_kind */
	uint8_t line;      /* the wake line, when kind == LINE */
	bool preferred;    /* the board named it first for its line */
	uint16_t pin_key;  /* identifies the physical pin (same pin = same key) */
};

/** One input: a button, a part. Its wake pins are pins[first .. first+count). */
struct remappr_off_input {
	uint8_t first;
	uint8_t count;
	bool needs_hold;   /* it holds output levels through off (a matrix's drive lines) */
	bool dead;         /* it declares a wake input but cannot say which pins */
};

/** The board's choices (devicetree remappr,power-off). */
struct remappr_off_policy {
	bool partial;      /* power off even when some wake inputs cannot wake */
	bool can_hold;     /* the chip keeps output levels through off */
};

/**
 * Decide which inputs wake the device from off. A line goes to its board-
 * preferred pin, else to the first pin that asks for it (input order); a
 * second pin on a taken line cannot wake. An input wakes only when all its
 * pins can and, if it holds outputs, the chip keeps them.
 *
 * @param ok out, one per input: it wakes the device from off.
 * @return true when the device may power off: at least one input wakes it,
 *         and every input does unless the policy allows partial wake.
 */
bool remappr_off_wake_plan(const struct remappr_off_input *in, size_t n_in,
			   const struct remappr_off_pin *pins, size_t n_pins,
			   const struct remappr_off_policy *policy, bool *ok);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_OFF_WAKE_H_ */
