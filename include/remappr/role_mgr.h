/*
 * Remappr role manager — pure resolver from board reality + config intent to a
 * runtime {role, personality, enabled-module set} (§5/§29, Phase D).
 *
 * Input  : board capabilities, the personality declared by config (or pairing),
 *          plus optional pairing/election hints.
 * Output : the resolved role + personality + the capability-bit request mask to
 *          hand to remappr_module_mgr_run(); a "fallback" flag when a safe
 *          default had to be substituted because the board cannot honor the
 *          declared personality.
 *
 * Pure C, no allocation, no Zephyr dependency — unit-tested on native_sim. The
 * Zephyr glue that pulls real board caps and drives the module manager lives in
 * subsys/remappr/role_mgr; the unified boot path lives in subsys/remappr/boot.
 *
 * This header also exposes the pure bridges between the new role/personality
 * vocabulary (role.h) and the two FROZEN enums (enum remappr_radio_device_type,
 * enum remappr_node_role) — mapping them, never replacing them.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_ROLE_MGR_H_
#define REMAPPR_ROLE_MGR_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/capabilities.h>
#include <remappr/role.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Result codes (negative = the resolution fell back to a safe default). */
enum remappr_role_result {
	REMAPPR_ROLE_OK              = 0,
	REMAPPR_ROLE_ERR_PERSONALITY = -1, /* declared personality unknown        */
	REMAPPR_ROLE_ERR_CAPABILITY  = -2, /* board lacks the personality's needs  */
};

/**
 * What config/pairing asks for. @ref requested_modules is a capability-bit-space
 * mask (enum remappr_capability) of OPTIONAL modules the active config wants on;
 * 0 means "use the personality's default request set". @ref paired_device_type
 * and @ref node_role_hint are optional hints from the radio/election layers
 * (0 = none) — plain integers so this header keeps no dependency on the frozen
 * enum headers. They are RESERVED: accepted, but remappr_role_resolve() does not
 * consult them yet, and the svc glue leaves them 0.
 */
struct remappr_role_input {
	struct remappr_capabilities board;
	enum remappr_personality    declared;
	uint32_t                    requested_modules;
	uint8_t                     paired_device_type; /* enum remappr_radio_device_type, 0 = none */
	uint32_t                    node_role_hint;     /* enum remappr_node_role bitmask, 0 = none  */
};

/** The resolved runtime identity. */
struct remappr_role_output {
	enum remappr_role        role;
	enum remappr_personality personality;
	uint32_t                 enabled_modules; /* request mask for remappr_module_mgr_run() */
	uint32_t                 node_role_mask;  /* default enum remappr_node_role bits        */
	bool                     fallback;        /* true iff a safe default was substituted    */
};

/**
 * Resolve @p in into @p out. @p out is ALWAYS fully written, even on a negative
 * return: on an unknown or unsupportable personality the output holds a safe
 * default (role NODE, personality UNKNOWN, only always-on modules, fallback set)
 * so a caller can boot a minimal-but-alive image regardless. The capability mask
 * is trimmed to what the board actually provides.
 *
 * @return REMAPPR_ROLE_OK, or a negative remappr_role_result (out still valid).
 */
int remappr_role_resolve(const struct remappr_role_input *in,
			 struct remappr_role_output *out);

/* ---- pure bridges to the FROZEN enums (map, never replace) --------------- */

/**
 * Map a frozen enum remappr_radio_device_type value (radio_proto.h) to the
 * personality it represents. Unknown/NONE → REMAPPR_PERSONALITY_UNKNOWN.
 */
enum remappr_personality remappr_personality_from_device_type(uint8_t device_type);

/**
 * Map a personality to its frozen enum remappr_radio_device_type value
 * (radio_proto.h). Unknown → REMAPPR_RADIO_DEV_NONE (0).
 */
uint8_t remappr_personality_to_device_type(enum remappr_personality p);

/** The device role a personality runs as (KEYBOARD/MOUSE node → ROLE_NODE). */
enum remappr_role remappr_role_for_personality(enum remappr_personality p);

/**
 * The DEFAULT enum remappr_node_role (node_election.h) bitmask a role starts in.
 * The election FSM remains authoritative and may refine it; this is only the
 * pre-election seed (e.g. ROLE_NODE → STANDALONE_MAIN | USB_OUTPUT).
 */
uint32_t remappr_role_to_node_role_mask(enum remappr_role role);

/**
 * The default OPTIONAL-module request mask (capability-bit space) a personality
 * asks for when config does not override it (e.g. KEYBOARD_NODE → RGB | DISPLAY
 * | HAPTIC). Modules still only run if the board also provides their caps.
 */
uint32_t remappr_personality_default_modules(enum remappr_personality p);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_ROLE_MGR_H_ */
