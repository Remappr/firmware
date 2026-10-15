/*
 * Remappr role manager — pure resolution logic (§5/§29, Phase D).
 *
 * Maps (board caps, declared personality, pairing/election hints) onto a
 * resolved {role, personality, enabled-module mask}. No allocation, no Zephyr
 * dependency; the only includes beyond the public API are the two FROZEN enum
 * headers this module bridges (radio_proto.h, node_election.h) — used for their
 * compile-time enum constants only, so there is no link dependency on those
 * libraries.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/role_mgr.h>

#include <remappr/node_election.h> /* enum remappr_node_role (bitmask)        */
#include <remappr/radio_proto.h>   /* enum remappr_radio_device_type (wire)   */

/* ---- pure bridges to the FROZEN enums ------------------------------------ */

enum remappr_personality remappr_personality_from_device_type(uint8_t device_type)
{
	switch (device_type) {
	case REMAPPR_RADIO_DEV_KEYBOARD:
		return REMAPPR_PERSONALITY_KEYBOARD_NODE;
	case REMAPPR_RADIO_DEV_MOUSE:
		return REMAPPR_PERSONALITY_MOUSE_NODE;
	case REMAPPR_RADIO_DEV_JOYSTICK:
		return REMAPPR_PERSONALITY_JOYSTICK_NODE;
	default: /* NONE, CONFIG_TOOL, or anything unknown */
		return REMAPPR_PERSONALITY_UNKNOWN;
	}
}

uint8_t remappr_personality_to_device_type(enum remappr_personality p)
{
	switch (p) {
	case REMAPPR_PERSONALITY_KEYBOARD_NODE:
		return REMAPPR_RADIO_DEV_KEYBOARD;
	case REMAPPR_PERSONALITY_MOUSE_NODE:
		return REMAPPR_RADIO_DEV_MOUSE;
	case REMAPPR_PERSONALITY_JOYSTICK_NODE:
		return REMAPPR_RADIO_DEV_JOYSTICK;
	default:
		return REMAPPR_RADIO_DEV_NONE;
	}
}

enum remappr_role remappr_role_for_personality(enum remappr_personality p)
{
	/* Every shipped input personality runs as a NODE; dongle/coprocessor/
	 * bridge/devkit roles are selected by the boot path, not by an input
	 * personality. */
	(void)p;
	return REMAPPR_ROLE_NODE;
}

uint32_t remappr_role_to_node_role_mask(enum remappr_role role)
{
	switch (role) {
	case REMAPPR_ROLE_NODE:
		/* A fresh node seeds as its own standalone main with USB output;
		 * the election FSM promotes/demotes it from there. */
		return (uint32_t)(REMAPPR_ROLE_STANDALONE_MAIN |
				  REMAPPR_ROLE_USB_OUTPUT);
	case REMAPPR_ROLE_DONGLE:
	case REMAPPR_ROLE_BRIDGE:
		return (uint32_t)REMAPPR_ROLE_USB_OUTPUT;
	case REMAPPR_ROLE_RADIO_COPROCESSOR:
		return (uint32_t)REMAPPR_ROLE_RADIO_OUTPUT;
	case REMAPPR_ROLE_DEVKIT:
		return (uint32_t)REMAPPR_ROLE_STANDALONE_MAIN;
	default:
		return (uint32_t)REMAPPR_ROLE_IDLE;
	}
}

/* ---- personality capability model --------------------------------------- */

/*
 * Hard requirements: caps WITHOUT which a personality is meaningless and the
 * resolver falls back to a safe default. Kept conservative — the shipped
 * personalities degrade gracefully across output transports, so only a motion
 * source is truly mandatory (a mouse with no pointer sensor cannot exist). A
 * keyboard has no single hard cap (matrix OR buttons OR a radio relay all work).
 */
static uint32_t personality_required_caps(enum remappr_personality p)
{
	switch (p) {
	case REMAPPR_PERSONALITY_MOUSE_NODE:
		return REMAPPR_CAP_POINTER;
	case REMAPPR_PERSONALITY_RECOVERY: /* board-agnostic: must run anywhere (§G) */
	case REMAPPR_PERSONALITY_KEYBOARD_NODE:
	default:
		return 0U;
	}
}

/*
 * Caps of which a personality needs AT LEAST ONE (0 = no such gate). A joystick
 * is buttons, axes or both (input-layout plan §4): a board with neither cannot
 * be one.
 */
static uint32_t personality_required_any(enum remappr_personality p)
{
	if (p == REMAPPR_PERSONALITY_JOYSTICK_NODE) {
		return REMAPPR_CAP_BUTTONS | REMAPPR_CAP_ANALOG_AXES;
	}
	return 0U;
}

/* True iff @p board honors @p p's hard requirements: every cap of the all-of
 * set and, when there is one, a cap of the any-of set. */
static bool board_honors(enum remappr_personality p, uint32_t board)
{
	uint32_t all = personality_required_caps(p);
	uint32_t any = personality_required_any(p);

	if ((all & ~board) != 0U) {
		return false;
	}
	return any == 0U || (any & board) != 0U;
}

uint32_t remappr_personality_default_modules(enum remappr_personality p)
{
	switch (p) {
	case REMAPPR_PERSONALITY_KEYBOARD_NODE:
		return REMAPPR_CAP_RGB | REMAPPR_CAP_LEDS | REMAPPR_CAP_DISPLAY |
		       REMAPPR_CAP_HAPTIC;
	case REMAPPR_PERSONALITY_MOUSE_NODE:
	case REMAPPR_PERSONALITY_JOYSTICK_NODE:
		return REMAPPR_CAP_RGB | REMAPPR_CAP_LEDS;
	case REMAPPR_PERSONALITY_RECOVERY: /* only always-on core modules (§G) */
	default:
		return 0U;
	}
}

/* ---- resolution ---------------------------------------------------------- */

/* Fill @p out with the minimal-but-alive safe default: a standalone NODE with
 * no declared personality and only always-on modules. */
static void fill_safe_default(struct remappr_role_output *out)
{
	out->role            = REMAPPR_ROLE_NODE;
	out->personality     = REMAPPR_PERSONALITY_UNKNOWN;
	out->enabled_modules = 0U;
	out->node_role_mask  = remappr_role_to_node_role_mask(REMAPPR_ROLE_NODE);
	out->fallback        = true;
}

int remappr_role_resolve(const struct remappr_role_input *in,
			 struct remappr_role_output *out)
{
	if (out == NULL) {
		return REMAPPR_ROLE_ERR_PERSONALITY;
	}
	if (in == NULL) {
		/* Honor the contract: out is always written, even on error. */
		fill_safe_default(out);
		return REMAPPR_ROLE_ERR_PERSONALITY;
	}

	if (!remappr_personality_is_known(in->declared)) {
		fill_safe_default(out);
		return REMAPPR_ROLE_ERR_PERSONALITY;
	}

	if (in->declared == REMAPPR_PERSONALITY_RECOVERY) {
		/* Recovery is deliberate and board-agnostic (§G): a NODE running only
		 * the always-on core modules (control_usb + config_store) so a host can
		 * always re-flash. Ignore any requested modules — recovery never brings
		 * up optional hardware — and keep personality == RECOVERY (NOT a
		 * degraded fallback) so the boot path can distinguish a deliberate
		 * recovery boot from an unresolved config. */
		out->role            = REMAPPR_ROLE_NODE;
		out->personality     = REMAPPR_PERSONALITY_RECOVERY;
		out->enabled_modules = 0U;
		out->node_role_mask  = remappr_role_to_node_role_mask(REMAPPR_ROLE_NODE);
		out->fallback        = false;
		return REMAPPR_ROLE_OK;
	}

	if (!board_honors(in->declared, in->board.bits)) {
		/* Board cannot honor this personality's hard requirements. */
		fill_safe_default(out);
		return REMAPPR_ROLE_ERR_CAPABILITY;
	}

	enum remappr_role role = remappr_role_for_personality(in->declared);
	uint32_t wanted = (in->requested_modules != 0U)
				  ? in->requested_modules
				  : remappr_personality_default_modules(in->declared);

	out->role            = role;
	out->personality     = in->declared;
	out->enabled_modules = wanted & in->board.bits; /* trim to what exists */
	out->node_role_mask  = remappr_role_to_node_role_mask(role);
	out->fallback        = false;

	return REMAPPR_ROLE_OK;
}
