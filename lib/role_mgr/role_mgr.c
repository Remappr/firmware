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

#include <remappr/radio_proto.h>   /* enum remappr_radio_device_type (wire)   */

/*
 * Mirror of the enum remappr_node_role bits this resolver seeds. node_election.h
 * is the source of truth, but it cannot be included here: its node_proto.h
 * dependency defines an enum remappr_node_cap that reuses the REMAPPR_CAP_*
 * identifiers capabilities.h owns, so the two headers cannot share a translation
 * unit. The bitmask is a documented-stable contract; tests/role_mgr asserts (in
 * a separate TU that includes node_election.h alone) that these values still
 * match, so any drift breaks the build rather than silently mis-seeding a role.
 */
#define NODE_ROLE_IDLE            0U
#define NODE_ROLE_STANDALONE_MAIN (1U << 0)
#define NODE_ROLE_USB_OUTPUT      (1U << 4)
#define NODE_ROLE_RADIO_OUTPUT    (1U << 5)

/* ---- pure bridges to the FROZEN enums ------------------------------------ */

enum remappr_personality remappr_personality_from_device_type(uint8_t device_type)
{
	switch (device_type) {
	case REMAPPR_RADIO_DEV_KEYBOARD:
		return REMAPPR_PERSONALITY_KEYBOARD_NODE;
	case REMAPPR_RADIO_DEV_MOUSE:
		return REMAPPR_PERSONALITY_MOUSE_NODE;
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
		return NODE_ROLE_STANDALONE_MAIN | NODE_ROLE_USB_OUTPUT;
	case REMAPPR_ROLE_DONGLE:
	case REMAPPR_ROLE_BRIDGE:
		return NODE_ROLE_USB_OUTPUT;
	case REMAPPR_ROLE_RADIO_COPROCESSOR:
		return NODE_ROLE_RADIO_OUTPUT;
	case REMAPPR_ROLE_DEVKIT:
		return NODE_ROLE_STANDALONE_MAIN;
	default:
		return NODE_ROLE_IDLE;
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
	case REMAPPR_PERSONALITY_KEYBOARD_NODE:
	default:
		return 0U;
	}
}

uint32_t remappr_personality_default_modules(enum remappr_personality p)
{
	switch (p) {
	case REMAPPR_PERSONALITY_KEYBOARD_NODE:
		return REMAPPR_CAP_RGB | REMAPPR_CAP_LEDS | REMAPPR_CAP_DISPLAY |
		       REMAPPR_CAP_HAPTIC;
	case REMAPPR_PERSONALITY_MOUSE_NODE:
		return REMAPPR_CAP_RGB | REMAPPR_CAP_LEDS;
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
	if (in == NULL || out == NULL) {
		return REMAPPR_ROLE_ERR_PERSONALITY;
	}

	if (!remappr_personality_is_known(in->declared)) {
		fill_safe_default(out);
		return REMAPPR_ROLE_ERR_PERSONALITY;
	}

	uint32_t required = personality_required_caps(in->declared);

	if ((required & ~in->board.bits) != 0U) {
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
