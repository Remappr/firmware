/*
 * Remappr semantic action namespace + pure resolver (§F, Phase F).
 *
 * Decouples INPUT from OUTPUT. The behavior engine (lib/behavior) decides WHAT a
 * key/encoder/pointer event means as a semantic ACTION ("press keyboard A",
 * "volume up", "left mouse button", "reboot"); the personality's output adapter
 * then asks remappr_action_resolve() HOW to emit it on THIS device (whose
 * struct remappr_action_caps say what it can carry out), getting back
 * a concrete output descriptor it routes to the transports. The stable action
 * namespace sits between the engine and the HID/mouse/connectivity sinks.
 *
 * This is the exact analogue of the pure resolver remappr_role_resolve()
 * (role_mgr.h): zero Zephyr dependency, no allocation, no side effects, no time
 * — so it is unit-tested on native_sim. The Zephyr glue that registers itself as
 * the engine callbacks and drives the real transports lives in
 * subsys/remappr/personality (CONFIG_REMAPPR_PERSONALITY_ADAPTER); lib/action is
 * pure.
 *
 * The action kinds MAP onto the existing frozen output models, never collapsing
 * them (the §29 invariant): keyboard usages 0x04..0xA7 + modifier byte
 * (hid_report.h), consumer/media (HID page 0x0C, 16-bit usage), pointer
 * (enum remappr_mouse_op + button/dir, fed to the lib/mouse accumulator with the
 * motion rate kept app-side), the device system verbs (every enum
 * remappr_system_action value up to REMAPPR_SYS_ACTION_LAST), the connectivity
 * verbs (enum remappr_output_action) and the lighting verbs (struct
 * remappr_lighting_event, lossless) and the gamepad report (a button, a hat
 * direction or an axis value; docs/plans/input-layout-joystick-plan.md §4). The rest
 * of the gamepad block and the audio kinds are RESERVED up front so a future
 * config can declare one without renumbering; the resolver returns UNSUPPORTED
 * for them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_ACTION_H_
#define REMAPPR_ACTION_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/behavior.h>  /* REMAPPR_MOD_*, enum remappr_system_action /    */
			       /* remappr_mouse_* / remappr_output_action /      */
			       /* remappr_lighting_*, struct remappr_lighting_event, */
			       /* REMAPPR_KBD_USAGE_MAX                           */
#include <remappr/role.h>      /* enum remappr_personality                       */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Semantic action kind. The low values (1..7) are the shipped output classes;
 * 8..15 are RESERVED for further shipped classes. 16..23 is the gamepad block
 * (16..18 shipped, 19..23 reserved) and 24..31 is RESERVED for audio (§H), so
 * a future config can declare one without renumbering (mirrors the personality
 * reserve in role.h). This is also the action_type byte of the
 * TBL_ACTION_BINDING blob record (§F) — once shipped these values are
 * wire-frozen; append only.
 */
enum remappr_action_kind {
	REMAPPR_ACT_NONE     = 0, /* transparent no-op (resolves OK, emits nothing) */
	REMAPPR_ACT_KEYBOARD = 1, /* HID keyboard usage 0x04..0xA7 or mod 0xE0..0xE7 */
	REMAPPR_ACT_CONSUMER = 2, /* HID consumer/media, page 0x0C, 16-bit usage     */
	REMAPPR_ACT_POINTER  = 3, /* pointer: enum remappr_mouse_op + button/dir      */
	REMAPPR_ACT_SYSTEM   = 4, /* device system verb (enum remappr_system_action)  */
	REMAPPR_ACT_OUTPUT   = 5, /* connectivity route (enum remappr_output_action)  */
	REMAPPR_ACT_LIGHTING = 6, /* lighting verb (struct remappr_lighting_event)    */
	REMAPPR_ACT_DEVICE   = 7, /* the device's own setting (enum remappr_device_action) */
	/* 8..15 reserved (shipped-class growth). */
	REMAPPR_ACT_GAMEPAD_BUTTON = 16, /* gamepad button 1..32               */
	REMAPPR_ACT_GAMEPAD_HAT    = 17, /* hat direction 0..7 (N, NE, .., NW) */
	REMAPPR_ACT_GAMEPAD_AXIS   = 18, /* axis 0..5 held at an i16 value     */
	/* 19..23 reserved (gamepad); 24..31 audio. */
};

/** Gamepad report limits (input-layout plan §4): 32 buttons, an 8-way hat and
 *  six axes (X, Y, Z, Rx, Ry, Rz). */
#define REMAPPR_GAMEPAD_BUTTONS  32U
#define REMAPPR_GAMEPAD_HAT_DIRS 8U
#define REMAPPR_GAMEPAD_AXES     6U

/**
 * DEVICE action codes (docs/plans/input-layout-joystick-plan.md §3): settings of the
 * device itself, not tied to a personality. Wire-frozen once shipped; append
 * only. 0 is not an action.
 */
enum remappr_device_action {
	REMAPPR_DEV_DPI_CYCLE = 1, /* next DPI stage, wrapping                  */
	REMAPPR_DEV_DPI_UP    = 2, /* next DPI stage, stopping at the last       */
	REMAPPR_DEV_DPI_DOWN  = 3, /* previous DPI stage, stopping at the first  */
	REMAPPR_DEV_DPI_SET   = 4, /* arg0 = the DPI                             */
	REMAPPR_DEV_SNIPER    = 5, /* arg0 = the DPI while held                  */
};

/** Highest DEVICE action code this firmware knows. */
#define REMAPPR_DEV_ACTION_LAST REMAPPR_DEV_SNIPER

/** Highest kind of the shipped-class block (1..15) this firmware realizes. */
#define REMAPPR_ACT_MAX_KNOWN            REMAPPR_ACT_DEVICE
/** The gamepad action-kind block; kinds past GAMEPAD_LAST_KNOWN resolve
 *  UNSUPPORTED today. */
#define REMAPPR_ACT_RESERVED_GAMEPAD_BASE 16U
#define REMAPPR_ACT_RESERVED_GAMEPAD_LAST 23U
#define REMAPPR_ACT_GAMEPAD_LAST_KNOWN    REMAPPR_ACT_GAMEPAD_AXIS
/** Reserved audio action-kind block (§H) — resolves UNSUPPORTED today. */
#define REMAPPR_ACT_RESERVED_AUDIO_BASE   24U
#define REMAPPR_ACT_RESERVED_AUDIO_LAST   31U
/** Highest kind value the namespace reserves (fits a u8 with room to grow). */
#define REMAPPR_ACT_KIND_MAX              31U

/**
 * One semantic action. POD, fixed 8-byte layout = the TBL_ACTION_BINDING record
 * body (§F) so the blob decoder is a straight read. The meaning of code/arg0/arg1
 * is kind-dependent:
 *
 *   KEYBOARD : code = HID usage (0 or 0x04..0xA7, or a modifier 0xE0..0xE7);
 *              arg0 = extra REMAPPR_MOD_* mask asserted with it (low 8 bits)
 *   CONSUMER : code = 16-bit consumer usage (page 0x0C); 0 = release. arg0/arg1=0
 *   POINTER  : code = enum remappr_mouse_op (KEY/MOVE/SCROLL/DRAGSCROLL);
 *              arg0 = enum remappr_mouse_button (KEY) or remappr_mouse_dir (MOVE/
 *                     SCROLL); unused for DRAGSCROLL (a held mode);
 *              arg1 = motion-rate hint, 0 => the personality/app default (the
 *                     motion rate lives app-side, near the mouse driver)
 *   SYSTEM   : code = enum remappr_system_action (any value up to
 *              REMAPPR_SYS_ACTION_LAST: reset, bootloader, soft-off, ext-power,
 *              clear-storage, debug, nkro, swap-keys, unpair, ...)
 *   OUTPUT   : code = enum remappr_output_action;
 *              arg0 = BLE profile, or REMAPPR_OUTPUT_NO_PROFILE (0xFF)
 *   LIGHTING : the packed lossless mirror of struct remappr_lighting_event —
 *              code = lo8 action | hi8 target; arg0 = hue; arg1 = lo8 sat | hi8 val
 *              (use remappr_action_lighting() to encode it).
 *   DEVICE   : code = enum remappr_device_action; arg0 = the DPI for DPI_SET and
 *              SNIPER (non-zero), 0 otherwise.
 *   GAMEPAD_BUTTON : code = button 1..32.
 *   GAMEPAD_HAT    : code = direction 0..7 (0 = up, clockwise in 45° steps);
 *                    held directions of every source combine.
 *   GAMEPAD_AXIS   : code = axis 0..5 (X, Y, Z, Rx, Ry, Rz); arg0 = the i16
 *                    value the axis holds while the input is held (-32768
 *                    reads as -32767).
 *   reserved : opaque; the resolver returns REMAPPR_ACTION_UNSUPPORTED.
 */
struct remappr_action {
	uint8_t  kind;     /* enum remappr_action_kind                 */
	uint8_t  reserved; /* = 0; append-only padding for future flags */
	uint16_t code;     /* kind-dependent primary code (see above)  */
	uint16_t arg0;     /* kind-dependent                           */
	uint16_t arg1;     /* kind-dependent                           */
};

/** Where a resolved action wants to be emitted (bitmask). The pure resolver sets
 *  the personality-intended target set; the Zephyr adapter trims it to the live
 *  transports via remappr_output_filter_targets(). */
enum remappr_output_target {
	REMAPPR_OUT_TGT_USB   = (1U << 0),
	REMAPPR_OUT_TGT_BLE   = (1U << 1),
	REMAPPR_OUT_TGT_RADIO = (1U << 2),
	REMAPPR_OUT_TGT_LOCAL = (1U << 3), /* on-device sink (system/lighting/output) */
};

/** HID output fans to every host transport. */
#define REMAPPR_OUT_TGT_HID \
	(REMAPPR_OUT_TGT_USB | REMAPPR_OUT_TGT_BLE | REMAPPR_OUT_TGT_RADIO)

/**
 * The concrete output descriptor the resolver fills. Tagged by @ref kind; the
 * per-kind payload maps onto a transport primitive without dropping any field.
 * The KEYBOARD payload is split into the modifier byte vs the NKRO usage exactly
 * as hid_report.h requires (modifier usages live in @ref kbd.mods, NOT the
 * bitmap). The LIGHTING payload is the full struct remappr_lighting_event so the
 * adapter can hand it straight to the RGB/backlight driver.
 */
struct remappr_output_descriptor {
	uint8_t kind;    /* enum remappr_action_kind, echoed for dispatch */
	uint8_t targets; /* enum remappr_output_target bitmask            */
	bool    pressed; /* press/release edge carried through            */
	union {
		/* KEYBOARD: usage 0 => modifier-only; mods asserted with it. */
		struct {
			uint8_t usage; /* HID usage 0 or 0x04..0xA7        */
			uint8_t mods;  /* REMAPPR_MOD_* asserted with usage */
		} kbd;
		/* CONSUMER: one 16-bit usage (page 0x0C); 0 = release. */
		struct {
			uint16_t usage;
		} consumer;
		/* POINTER: mirrors the remappr_mouse_cb(op, code, pressed)
		 * contract; @ref magnitude is a rate hint (0 = app default). */
		struct {
			uint8_t  op;        /* enum remappr_mouse_op            */
			uint8_t  code;      /* button (KEY) or dir (MOVE/SCROLL) */
			uint16_t magnitude; /* 0 => personality/app default      */
		} pointer;
		/* SYSTEM: device verb (reset/bootloader/soft-off). */
		struct {
			uint8_t action; /* enum remappr_system_action */
		} system;
		/* OUTPUT: connectivity route + BLE profile. */
		struct {
			uint8_t action;  /* enum remappr_output_action            */
			uint8_t profile; /* BLE profile or REMAPPR_OUTPUT_NO_PROFILE */
		} output;
		/* LIGHTING: lossless mirror of the decoded lighting verb. */
		struct remappr_lighting_event lighting;
		/* DEVICE: a setting of the device itself (DPI stages, sniper). */
		struct {
			uint8_t  action; /* enum remappr_device_action      */
			uint16_t value;  /* DPI for DPI_SET / SNIPER, else 0 */
		} device;
		/* GAMEPAD_*: a button (index 0..31), a hat direction (0..7) or an
		 * axis (0..5) with the value it holds. */
		struct {
			uint8_t index;
			int16_t value; /* GAMEPAD_AXIS only, -32767..32767 */
		} gamepad;
	} u;
};

/**
 * What this image can carry out, passed in by the app (lib/action reads no
 * Kconfig). List only what the node has a route for: an action it cannot do
 * resolves UNSUPPORTED, so the input keeps its native function.
 */
struct remappr_action_caps {
	uint32_t functions; /* REMAPPR_FN_* (function.h): the HID kinds           */
	uint32_t services;  /* 1 << kind for OUTPUT, LIGHTING and DEVICE          */
	uint32_t verbs;     /* 1 << enum remappr_system_action the node handles   */
};

/** Resolver result codes (negative = nothing to emit; @p out still fully written). */
enum remappr_action_result {
	REMAPPR_ACTION_OK          = 0,  /* descriptor filled, route it           */
	REMAPPR_ACTION_UNSUPPORTED = -1, /* this node cannot carry the action out */
	REMAPPR_ACTION_INVALID     = -2, /* malformed action (kind/code out of range) */
};

/**
 * Resolve @p act for a node of personality @p pers that can do @p caps into
 * @p out. @p out is ALWAYS fully written, even on a negative return (it holds a
 * zeroed REMAPPR_ACT_NONE descriptor with @ref pressed carried through), so a
 * minimal node can no-op instead of branching. The resolver only DESCRIBES the emission; the
 * adapter performs it (calls remappr_kbd_set_*, the mouse accumulator, etc.).
 *
 * @return REMAPPR_ACTION_OK, or a negative enum remappr_action_result.
 */
int remappr_action_resolve(enum remappr_personality pers,
			   const struct remappr_action_caps *caps,
			   const struct remappr_action *act, bool pressed,
			   struct remappr_output_descriptor *out);

/**
 * Pure predicate: can a node emit action kind @p kind? Lets a caller reject up
 * front, and is the single source of truth the resolver uses for its UNSUPPORTED
 * decision. @p caps decide, not the personality: a kind needs its function
 * (KEYBOARD, CONSUMER, POINTER, GAMEPAD_*), its service (OUTPUT, LIGHTING,
 * DEVICE) or any verb (SYSTEM). Two personalities still restrict: RECOVERY stays
 * a minimal keyboard (no DEVICE or GAMEPAD_*), and UNKNOWN emits nothing but the
 * transparent NONE. Reserved kinds are never emittable. Which system verbs:
 * remappr_personality_can_system().
 */
bool remappr_personality_can_emit(enum remappr_personality pers,
				  const struct remappr_action_caps *caps,
				  enum remappr_action_kind kind);

/**
 * Pure predicate: does a node handle system verb @p verb (enum
 * remappr_system_action)? Whatever @p caps list, on any known personality. The
 * resolver returns UNSUPPORTED for any other verb, so the button falls back to
 * its default instead of going dead.
 */
bool remappr_personality_can_system(enum remappr_personality pers,
				    const struct remappr_action_caps *caps,
				    uint16_t verb);

/**
 * Trim a resolved descriptor's target set to those the caller permits. Pure
 * boundary the Zephyr adapter uses to AND the personality-intended targets with
 * the transports that are actually live (USB enumerated, BLE connected, radio
 * paired). @return d->targets & @p allowed_targets.
 */
uint8_t remappr_output_filter_targets(const struct remappr_output_descriptor *d,
				      uint8_t allowed_targets);

/* ---- inline action constructors (encoding helpers, shared by the adapter and
 * the blob decoder so the packing has one definition) --------------------- */

/** Build a KEYBOARD action: HID @p usage plus optional extra @p mods. */
static inline struct remappr_action
remappr_action_keyboard(uint16_t usage, uint8_t mods)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_KEYBOARD;
	a.code = usage;
	a.arg0 = mods;
	return a;
}

/** Build a CONSUMER/media action for 16-bit @p usage (page 0x0C). */
static inline struct remappr_action remappr_action_consumer(uint16_t usage)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_CONSUMER;
	a.code = usage;
	return a;
}

/** Build a POINTER action from an op + button/dir code + rate hint (0=default). */
static inline struct remappr_action
remappr_action_pointer(enum remappr_mouse_op op, uint8_t code, uint16_t magnitude)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_POINTER;
	a.code = (uint16_t)op;
	a.arg0 = code;
	a.arg1 = magnitude;
	return a;
}

/** Build a SYSTEM action for device verb @p action. */
static inline struct remappr_action
remappr_action_system(enum remappr_system_action action)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_SYSTEM;
	a.code = (uint16_t)action;
	return a;
}

/** Build an OUTPUT (connectivity) action for @p action + BLE @p profile. */
static inline struct remappr_action
remappr_action_output(enum remappr_output_action action, uint8_t profile)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_OUTPUT;
	a.code = (uint16_t)action;
	a.arg0 = profile;
	return a;
}

/** Pack a decoded lighting event into a LIGHTING action (lossless). */
static inline struct remappr_action
remappr_action_lighting(const struct remappr_lighting_event *ev)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_LIGHTING;
	a.code = (uint16_t)(ev->action | ((uint16_t)ev->target << 8));
	a.arg0 = ev->hue;
	a.arg1 = (uint16_t)(ev->sat | ((uint16_t)ev->val << 8));
	return a;
}

/** Build a DEVICE action: @p action plus its DPI @p value (DPI_SET / SNIPER). */
static inline struct remappr_action
remappr_action_device(enum remappr_device_action action, uint16_t value)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_DEVICE;
	a.code = (uint16_t)action;
	a.arg0 = value;
	return a;
}

/** Build a GAMEPAD_BUTTON action for button @p button (1..32). */
static inline struct remappr_action remappr_action_gamepad_button(uint8_t button)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_GAMEPAD_BUTTON;
	a.code = button;
	return a;
}

/** Build a GAMEPAD_HAT action for direction @p dir (0 = up, clockwise). */
static inline struct remappr_action remappr_action_gamepad_hat(uint8_t dir)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_GAMEPAD_HAT;
	a.code = dir;
	return a;
}

/** Build a GAMEPAD_AXIS action: axis @p axis (0..5) held at @p value. */
static inline struct remappr_action remappr_action_gamepad_axis(uint8_t axis,
								int16_t value)
{
	struct remappr_action a = {0};

	a.kind = REMAPPR_ACT_GAMEPAD_AXIS;
	a.code = axis;
	a.arg0 = (uint16_t)value;
	return a;
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_ACTION_H_ */
