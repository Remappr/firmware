/*
 * Remappr device role + personality descriptor (§5/§29, Phase D).
 *
 * A board's *role* is its place in the system (a single keyboard/mouse node, a
 * receiving dongle, a radio coprocessor, a wired bridge, a bench devkit). A
 * board's *personality* is the input/USB identity it presents (a keyboard, a
 * mouse, a joystick, …). Both are resolved at runtime from the board's capabilities and the
 * active config, replacing the old compile-time-implicit personality.
 *
 * This header is the PURE enum vocabulary only — zero dependencies, so it can be
 * pulled into the config_blob codec and unit-tested on native_sim. The decision
 * logic that maps (caps, declared personality, pairing/election hints) onto a
 * resolved {role, personality, enabled-module set} lives in <remappr/role_mgr.h>.
 *
 * Relationship to the two FROZEN enums (mapped here, never replaced):
 *
 *   enum remappr_node_role (node_election.h) — a *bitmask* of network/topology
 *       roles a node may simultaneously hold (CLUSTER_MAIN | USB_OUTPUT | …). It
 *       is owned by the election FSM and stays authoritative for topology. A
 *       remappr_role maps to a *default* node-role bitmask; the FSM refines it.
 *
 *   enum remappr_radio_device_type (radio_proto.h) — the *flat, wire-frozen*
 *       device class a radio peer advertises at pairing (KEYBOARD/MOUSE/…). A
 *       remappr_personality maps 1:1 onto it for the radio path.
 *
 * The bridge functions for both mappings are pure and live in role_mgr (so this
 * header keeps no dependency on the election/radio headers). NOTE the two "role"
 * enums share the REMAPPR_ROLE_ reading but are different types: remappr_role is
 * an *ordinal* device class, remappr_node_role is a *bitmask*. Never assign one
 * to the other directly — go through remappr_role_to_node_role_mask().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_ROLE_H_
#define REMAPPR_ROLE_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/radio_proto.h> /* enum remappr_radio_device_type (wire) */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Device role — where this board sits in the system (ordinal, not a bitmask).
 * Append-only; values are not a wire ABI (they are resolved locally), but keep
 * them stable for diagnostics readability.
 */
enum remappr_role {
	REMAPPR_ROLE_NODE             = 0, /* a standalone/cluster input node      */
	REMAPPR_ROLE_DONGLE           = 1, /* a 2.4 GHz receiving hub              */
	REMAPPR_ROLE_RADIO_COPROCESSOR = 2, /* a radio MCU behind an SPI link      */
	REMAPPR_ROLE_BRIDGE           = 3, /* a wired protocol bridge/gateway      */
	REMAPPR_ROLE_DEVKIT           = 4, /* a bench/devkit board (HIL bring-up)  */
};

/**
 * Personality — the input/USB identity a node presents. The low values are the
 * shipped personalities; the gap up to 15 is RESERVED for future input classes
 * (AUDIO_*, …) called out in the §29 roadmap, so a future config
 * can declare one without renumbering. UNKNOWN (0) is the safe default the role
 * manager falls back to when a declared personality cannot be honored.
 */
enum remappr_personality {
	REMAPPR_PERSONALITY_UNKNOWN       = 0, /* unset / safe default            */
	REMAPPR_PERSONALITY_KEYBOARD_NODE = 1, /* keyboard (matrix/buttons → HID) */
	REMAPPR_PERSONALITY_MOUSE_NODE    = 2, /* pointer (sensor → HID mouse)    */
	REMAPPR_PERSONALITY_RECOVERY      = 3, /* minimal re-flash personality (§G) */
	/* A dongle's config declares this so a node config is never applied to a
	 * dongle (and the reverse). Not a node personality: the role manager never
	 * realizes it, so remappr_personality_is_known() leaves it out. */
	REMAPPR_PERSONALITY_DONGLE        = 4,
	/* Gamepad / flight stick: analog axes, buttons and a hat → one HID
	 * gamepad or joystick report (docs/plans/input-layout-joystick-plan.md §4). */
	REMAPPR_PERSONALITY_JOYSTICK_NODE = 5,
	/* 6..15 reserved: AUDIO_IN, AUDIO_OUT, … (§29). */
};

/* ---- pure bridges to the FROZEN radio device types (map, never replace) -- */

/**
 * Map a frozen enum remappr_radio_device_type value (radio_proto.h) to the
 * personality it represents. Unknown/NONE/CONFIG_TOOL →
 * REMAPPR_PERSONALITY_UNKNOWN. The dongle's LIST_NODES / GET_NODE_INFO write
 * this, never the raw device type: JOYSTICK (4) is not DONGLE (4).
 */
static inline enum remappr_personality
remappr_personality_from_device_type(uint8_t device_type)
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

/**
 * Map a personality to its frozen enum remappr_radio_device_type value
 * (radio_proto.h). Unknown → REMAPPR_RADIO_DEV_NONE (0).
 */
static inline uint8_t remappr_personality_to_device_type(enum remappr_personality p)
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

/**
 * RECOVERY (§G, Phase G) is the boot-resilience personality the safe-mode path
 * selects when a config keeps the device from booting — distinct from UNKNOWN
 * (an *unresolved* config) so the boot path can tell "deliberately in recovery"
 * from "could not resolve". It runs as a NODE with only the always-on core
 * modules (control_usb + config_store) so a host can always re-flash, plus a
 * compiled-in minimal keymap (remappr_safe_blob, lib/config_blob/include/remappr/safe_blob.h).
 * It declares no hard capability requirement, so it resolves on any board.
 */

/** Highest personality value defined so far (for bounds-aware diagnostics). */
#define REMAPPR_PERSONALITY_MAX_KNOWN REMAPPR_PERSONALITY_JOYSTICK_NODE

/** True iff @p p names a personality this firmware knows how to realize. */
static inline bool remappr_personality_is_known(enum remappr_personality p)
{
	return p == REMAPPR_PERSONALITY_KEYBOARD_NODE ||
	       p == REMAPPR_PERSONALITY_MOUSE_NODE ||
	       p == REMAPPR_PERSONALITY_RECOVERY ||
	       p == REMAPPR_PERSONALITY_JOYSTICK_NODE;
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_ROLE_H_ */
