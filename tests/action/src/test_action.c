/*
 * Semantic action resolver unit tests (§F, Phase F): the pure resolver maps a
 * (node capabilities, action) pair onto a concrete output descriptor, mapping
 * (never collapsing) the frozen HID/mouse/connectivity/lighting outputs, gating
 * on what the image has, and reserving the gamepad/audio kinds. Pure, native_sim-tested.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/action.h>
#include <remappr/function.h>
#include <zephyr/ztest.h>

#define KBD  REMAPPR_PERSONALITY_KEYBOARD_NODE
#define MOUSE REMAPPR_PERSONALITY_MOUSE_NODE
#define JOY  REMAPPR_PERSONALITY_JOYSTICK_NODE

#define ALL_VERBS   BIT_MASK(REMAPPR_SYS_ACTION_LAST + 1)
#define NODE_VERBS  (BIT(REMAPPR_SYS_BATTERY_SHOW) | BIT(REMAPPR_SYS_UNPAIR) |                    \
		     BIT(REMAPPR_SYS_PEER_PAIR) | BIT(REMAPPR_SYS_FACTORY_RESET))
#define KEYS        (REMAPPR_FN_KBD | REMAPPR_FN_CONSUMER | REMAPPR_FN_SYSCTRL)

/* A keyboard, a mouse and a joystick with their own function only. */
static const struct remappr_action_caps kbd_caps = {
	.functions = KEYS | REMAPPR_FN_POINTER,
	.services = BIT(REMAPPR_ACT_OUTPUT) | BIT(REMAPPR_ACT_LIGHTING),
	.verbs = ALL_VERBS,
};
static const struct remappr_action_caps mouse_caps = {
	.functions = REMAPPR_FN_POINTER,
	.services = BIT(REMAPPR_ACT_DEVICE),
	.verbs = NODE_VERBS,
};
static const struct remappr_action_caps joy_caps = {
	.functions = REMAPPR_FN_GAMEPAD,
	.verbs = NODE_VERBS,
};
static const struct remappr_action_caps all_caps = {
	.functions = KEYS | REMAPPR_FN_POINTER | REMAPPR_FN_GAMEPAD,
	.services = BIT(REMAPPR_ACT_OUTPUT) | BIT(REMAPPR_ACT_LIGHTING) |
		    BIT(REMAPPR_ACT_DEVICE),
	.verbs = ALL_VERBS,
};
static const struct remappr_action_caps no_caps;

/* ---- the action record is the 8-byte blob record (§F) ------------------- */

ZTEST(action, test_action_record_is_eight_bytes)
{
	/* Mirror of the _Static_assert in action.c — a runtime tripwire too. */
	zassert_equal(sizeof(struct remappr_action), 8U);
}

/* ---- KEYBOARD: usage vs modifier split (hid_report.h contract) ---------- */

ZTEST(action, test_keyboard_plain_usage)
{
	struct remappr_action a = remappr_action_keyboard(0x04, 0); /* 'a' */
	struct remappr_output_descriptor out;

	int rc = remappr_action_resolve(KBD, &kbd_caps, &a, true, &out);

	zassert_equal(rc, REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_KEYBOARD);
	zassert_true(out.pressed);
	zassert_equal(out.u.kbd.usage, 0x04);
	zassert_equal(out.u.kbd.mods, 0);
	zassert_equal(out.targets, REMAPPR_OUT_TGT_HID);
}

ZTEST(action, test_keyboard_usage_with_extra_mods)
{
	/* Ctrl+Shift+'c' as one action: usage 0x06 + LCTRL|LSHIFT. */
	struct remappr_action a =
		remappr_action_keyboard(0x06, REMAPPR_MOD_LCTRL | REMAPPR_MOD_LSHIFT);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.kbd.usage, 0x06);
	zassert_equal(out.u.kbd.mods, REMAPPR_MOD_LCTRL | REMAPPR_MOD_LSHIFT);
}

ZTEST(action, test_keyboard_modifier_usage_goes_to_mod_byte)
{
	/* 0xE0 (Left Ctrl) is a modifier usage: it must land in the modifier
	 * byte, NOT the NKRO bitmap (behavior_table.h gotcha). */
	struct remappr_action a = remappr_action_keyboard(0xE0, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.kbd.usage, 0, "modifier usage must not occupy a key slot");
	zassert_equal(out.u.kbd.mods, REMAPPR_MOD_LCTRL);
}

ZTEST(action, test_keyboard_modifier_usage_merges_extra_mods)
{
	/* 0xE7 (Right GUI) plus an extra LALT. */
	struct remappr_action a = remappr_action_keyboard(0xE7, REMAPPR_MOD_LALT);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.kbd.usage, 0);
	zassert_equal(out.u.kbd.mods, REMAPPR_MOD_RGUI | REMAPPR_MOD_LALT);
}

ZTEST(action, test_keyboard_mods_only_zero_usage_ok)
{
	struct remappr_action a = remappr_action_keyboard(0, REMAPPR_MOD_LGUI);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.kbd.usage, 0);
	zassert_equal(out.u.kbd.mods, REMAPPR_MOD_LGUI);
}

ZTEST(action, test_keyboard_reserved_usage_is_invalid)
{
	struct remappr_output_descriptor out;
	struct remappr_action a = remappr_action_keyboard(0x02, 0); /* ErrorRollOver */

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

ZTEST(action, test_keyboard_out_of_range_usage_is_invalid)
{
	struct remappr_output_descriptor out;
	struct remappr_action a = remappr_action_keyboard(0xA8, 0); /* > MAX (non-mod) */

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

/* ---- CONSUMER / media --------------------------------------------------- */

ZTEST(action, test_consumer_usage_passthrough)
{
	struct remappr_action a = remappr_action_consumer(0x00E9); /* Volume Up */
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_CONSUMER);
	zassert_equal(out.u.consumer.usage, 0x00E9);
	zassert_equal(out.targets, REMAPPR_OUT_TGT_HID);
}

ZTEST(action, test_consumer_release_edge)
{
	struct remappr_action a = remappr_action_consumer(0x00E9);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, false, &out),
		      REMAPPR_ACTION_OK);
	zassert_false(out.pressed);
}

/* ---- POINTER: maps onto enum remappr_mouse_op + button/dir -------------- */

ZTEST(action, test_pointer_button)
{
	struct remappr_action a =
		remappr_action_pointer(REMAPPR_MOUSE_KEY, REMAPPR_MBTN_LEFT, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_POINTER);
	zassert_equal(out.u.pointer.op, REMAPPR_MOUSE_KEY);
	zassert_equal(out.u.pointer.code, REMAPPR_MBTN_LEFT);
	zassert_equal(out.targets, REMAPPR_OUT_TGT_HID);
}

ZTEST(action, test_pointer_move_with_magnitude_hint)
{
	struct remappr_action a =
		remappr_action_pointer(REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_UP, 12);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.pointer.op, REMAPPR_MOUSE_MOVE);
	zassert_equal(out.u.pointer.code, REMAPPR_MDIR_UP);
	zassert_equal(out.u.pointer.magnitude, 12);
}

ZTEST(action, test_pointer_scroll_default_magnitude)
{
	struct remappr_action a =
		remappr_action_pointer(REMAPPR_MOUSE_SCROLL, REMAPPR_MDIR_DOWN, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.pointer.magnitude, 0, "0 => app default rate");
}

ZTEST(action, test_pointer_bad_button_invalid)
{
	struct remappr_action a =
		remappr_action_pointer(REMAPPR_MOUSE_KEY, REMAPPR_MBTN_MB5 + 1, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

ZTEST(action, test_pointer_bad_direction_invalid)
{
	struct remappr_action a =
		remappr_action_pointer(REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_RIGHT + 1, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

/* Regression: &dragscroll (op DRAGSCROLL) fell into the INVALID default. */
ZTEST(action, test_pointer_dragscroll_resolves)
{
	struct remappr_action a =
		remappr_action_pointer(REMAPPR_MOUSE_DRAGSCROLL, 0, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.pointer.op, REMAPPR_MOUSE_DRAGSCROLL);
}

ZTEST(action, test_pointer_bad_op_invalid)
{
	struct remappr_action a = {.kind = REMAPPR_ACT_POINTER, .code = 99};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

/* ---- SYSTEM ------------------------------------------------------------- */

ZTEST(action, test_system_verb)
{
	struct remappr_action a = remappr_action_system(REMAPPR_SYS_BOOTLOADER);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_SYSTEM);
	zassert_equal(out.u.system.action, REMAPPR_SYS_BOOTLOADER);
	zassert_equal(out.targets, REMAPPR_OUT_TGT_LOCAL);
}

ZTEST(action, test_system_out_of_range_invalid)
{
	struct remappr_action a = {.kind = REMAPPR_ACT_SYSTEM,
				   .code = REMAPPR_SYS_ACTION_LAST + 1};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);

	/* The §5.2-I device verbs are in range and resolve as SYSTEM. */
	struct remappr_action ok = {.kind = REMAPPR_ACT_SYSTEM,
				    .code = REMAPPR_SYS_SWAP_KEYS};

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &ok, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.system.action, REMAPPR_SYS_SWAP_KEYS);
}

/* Regression: the verbs appended after SWAP_KEYS (&unpair, &extpower_on/_off)
 * were rejected by a stale bound, so they did nothing on adapter builds. */
ZTEST(action, test_system_verbs_after_swap_keys_resolve)
{
	static const uint16_t verbs[] = {REMAPPR_SYS_UNPAIR,
					 REMAPPR_SYS_EXT_POWER_ON,
					 REMAPPR_SYS_EXT_POWER_OFF,
					 REMAPPR_SYS_PEER_PAIR,
					 REMAPPR_SYS_FACTORY_RESET};
	struct remappr_output_descriptor out;

	for (size_t i = 0; i < ARRAY_SIZE(verbs); i++) {
		struct remappr_action a = {.kind = REMAPPR_ACT_SYSTEM,
					   .code = verbs[i]};

		zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
			      REMAPPR_ACTION_OK, "system verb %u", verbs[i]);
		zassert_equal(out.u.system.action, verbs[i]);
	}
}

/* ---- OUTPUT (connectivity) ---------------------------------------------- */

ZTEST(action, test_output_verb_with_profile)
{
	struct remappr_action a = remappr_action_output(REMAPPR_OUT_BLE, 2);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_OUTPUT);
	zassert_equal(out.u.output.action, REMAPPR_OUT_BLE);
	zassert_equal(out.u.output.profile, 2);
	zassert_equal(out.targets, REMAPPR_OUT_TGT_LOCAL);
}

ZTEST(action, test_output_no_profile_sentinel)
{
	struct remappr_action a =
		remappr_action_output(REMAPPR_OUT_TOGGLE, REMAPPR_OUTPUT_NO_PROFILE);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.output.profile, REMAPPR_OUTPUT_NO_PROFILE);
}

ZTEST(action, test_output_out_of_range_invalid)
{
	struct remappr_action a = {.kind = REMAPPR_ACT_OUTPUT,
				   .code = REMAPPR_OUT_BT_DISCONNECT + 1};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

/* ---- LIGHTING: lossless round-trip of remappr_lighting_event ------------ */

ZTEST(action, test_lighting_color_lossless)
{
	struct remappr_lighting_event ev = {
		.action = REMAPPR_LIGHT_COLOR,
		.target = REMAPPR_LIGHT_PER_KEY,
		.hue    = 359,  /* needs > 8 bits */
		.sat    = 100,
		.val    = 80,
	};
	struct remappr_action a = remappr_action_lighting(&ev);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_LIGHTING);
	zassert_equal(out.u.lighting.action, REMAPPR_LIGHT_COLOR);
	zassert_equal(out.u.lighting.target, REMAPPR_LIGHT_PER_KEY);
	zassert_equal(out.u.lighting.hue, 359);
	zassert_equal(out.u.lighting.sat, 100);
	zassert_equal(out.u.lighting.val, 80);
	zassert_equal(out.targets, REMAPPR_OUT_TGT_LOCAL);
}

ZTEST(action, test_lighting_bare_verb)
{
	struct remappr_lighting_event ev = {
		.action = REMAPPR_LIGHT_EFFECT_NEXT,
		.target = REMAPPR_LIGHT_UNDERGLOW,
	};
	struct remappr_action a = remappr_action_lighting(&ev);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.lighting.action, REMAPPR_LIGHT_EFFECT_NEXT);
	zassert_equal(out.u.lighting.target, REMAPPR_LIGHT_UNDERGLOW);
}

ZTEST(action, test_lighting_bad_action_invalid)
{
	struct remappr_action a = {.kind = REMAPPR_ACT_LIGHTING,
				   .code = (uint16_t)(REMAPPR_LIGHT_SET + 1)};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

ZTEST(action, test_lighting_bad_target_invalid)
{
	uint16_t code = (uint16_t)(REMAPPR_LIGHT_TOGGLE |
				   ((REMAPPR_LIGHT_TARGET_LAST + 1) << 8));
	struct remappr_action a = {.kind = REMAPPR_ACT_LIGHTING, .code = code};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

/* Regression: &indicator (target INDICATOR) was rejected by a stale bound. */
ZTEST(action, test_lighting_indicator_target_resolves)
{
	struct remappr_lighting_event ev = {
		.action = REMAPPR_LIGHT_TOGGLE,
		.target = REMAPPR_LIGHT_INDICATOR,
	};
	struct remappr_action a = remappr_action_lighting(&ev);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.lighting.target, REMAPPR_LIGHT_INDICATOR);
}

/* ---- NONE: transparent no-op ------------------------------------------- */

ZTEST(action, test_none_is_transparent_ok)
{
	struct remappr_action a = {.kind = REMAPPR_ACT_NONE};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, false, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_NONE);
	zassert_equal(out.targets, 0, "no-op routes nowhere");
	zassert_false(out.pressed);
}

/* ---- personality gating (can_emit) ------------------------------------- */

ZTEST(action, test_can_emit_table)
{
	/* The default images: what each could emit before it was asked of the image. */
	zassert_true(remappr_personality_can_emit(KBD, &kbd_caps, REMAPPR_ACT_KEYBOARD));
	zassert_true(remappr_personality_can_emit(KBD, &kbd_caps, REMAPPR_ACT_CONSUMER));
	zassert_true(remappr_personality_can_emit(KBD, &kbd_caps, REMAPPR_ACT_SYSTEM));
	zassert_true(remappr_personality_can_emit(KBD, &kbd_caps, REMAPPR_ACT_OUTPUT));
	zassert_true(remappr_personality_can_emit(KBD, &kbd_caps, REMAPPR_ACT_LIGHTING));
	zassert_true(remappr_personality_can_emit(KBD, &kbd_caps, REMAPPR_ACT_POINTER));
	zassert_false(remappr_personality_can_emit(KBD, &kbd_caps, REMAPPR_ACT_DEVICE));

	zassert_true(remappr_personality_can_emit(MOUSE, &mouse_caps, REMAPPR_ACT_POINTER));
	zassert_true(remappr_personality_can_emit(MOUSE, &mouse_caps, REMAPPR_ACT_DEVICE));
	zassert_true(remappr_personality_can_emit(MOUSE, &mouse_caps, REMAPPR_ACT_SYSTEM));
	zassert_false(remappr_personality_can_emit(MOUSE, &mouse_caps, REMAPPR_ACT_KEYBOARD));
	zassert_false(remappr_personality_can_emit(MOUSE, &mouse_caps, REMAPPR_ACT_CONSUMER));
	zassert_false(remappr_personality_can_emit(MOUSE, &mouse_caps, REMAPPR_ACT_LIGHTING));

	zassert_true(remappr_personality_can_emit(JOY, &joy_caps, REMAPPR_ACT_SYSTEM));
	zassert_false(remappr_personality_can_emit(JOY, &joy_caps, REMAPPR_ACT_KEYBOARD));
	zassert_false(remappr_personality_can_emit(JOY, &joy_caps, REMAPPR_ACT_POINTER));

	/* The transparent no-op is always emittable; an unresolved personality
	 * emits nothing else, whatever the image has. */
	zassert_true(remappr_personality_can_emit(REMAPPR_PERSONALITY_UNKNOWN, &no_caps,
						  REMAPPR_ACT_NONE));
	zassert_false(remappr_personality_can_emit(REMAPPR_PERSONALITY_UNKNOWN, &all_caps,
						   REMAPPR_ACT_KEYBOARD));
}

/* The personality forbids nothing: every kind follows the one function or
 * service that carries it, on a keyboard, a mouse and a joystick alike. */
ZTEST(action, test_every_personality_follows_the_caps)
{
	static const enum remappr_personality nodes[] = {KBD, MOUSE, JOY};
	static const struct {
		enum remappr_action_kind kind;
		struct remappr_action_caps needs;
	} rows[] = {
		{REMAPPR_ACT_KEYBOARD, {.functions = REMAPPR_FN_KBD}},
		{REMAPPR_ACT_CONSUMER, {.functions = REMAPPR_FN_CONSUMER}},
		{REMAPPR_ACT_POINTER, {.functions = REMAPPR_FN_POINTER}},
		{REMAPPR_ACT_GAMEPAD_BUTTON, {.functions = REMAPPR_FN_GAMEPAD}},
		{REMAPPR_ACT_GAMEPAD_HAT, {.functions = REMAPPR_FN_GAMEPAD}},
		{REMAPPR_ACT_GAMEPAD_AXIS, {.functions = REMAPPR_FN_GAMEPAD}},
		{REMAPPR_ACT_OUTPUT, {.services = BIT(REMAPPR_ACT_OUTPUT)}},
		{REMAPPR_ACT_LIGHTING, {.services = BIT(REMAPPR_ACT_LIGHTING)}},
		{REMAPPR_ACT_DEVICE, {.services = BIT(REMAPPR_ACT_DEVICE)}},
		{REMAPPR_ACT_SYSTEM, {.verbs = BIT(REMAPPR_SYS_RESET)}},
	};

	for (size_t n = 0; n < ARRAY_SIZE(nodes); n++) {
		for (size_t r = 0; r < ARRAY_SIZE(rows); r++) {
			const struct remappr_action_caps lacks = {
				.functions = all_caps.functions & ~rows[r].needs.functions,
				.services = all_caps.services & ~rows[r].needs.services,
				.verbs = (rows[r].needs.verbs != 0U) ? 0U : all_caps.verbs,
			};

			zassert_true(remappr_personality_can_emit(nodes[n], &rows[r].needs,
								  rows[r].kind),
				     "personality %d kind %d", nodes[n], rows[r].kind);
			zassert_false(remappr_personality_can_emit(nodes[n], &lacks,
								   rows[r].kind),
				      "personality %d kind %d without its carrier", nodes[n],
				      rows[r].kind);
		}
	}
}

ZTEST(action, test_recovery_emits_keyboard_and_system)
{
	/* Recovery (§G) shares the keyboard emit surface, so the safe blob's letter
	 * keys and its bootloader (SYSTEM) verb route through the adapter instead of
	 * being silently dropped — recovery's re-flash entry must not go dark. */
	enum remappr_personality rec = REMAPPR_PERSONALITY_RECOVERY;

	zassert_true(remappr_personality_can_emit(rec, &kbd_caps, REMAPPR_ACT_KEYBOARD));
	zassert_true(remappr_personality_can_emit(rec, &kbd_caps, REMAPPR_ACT_SYSTEM));
	zassert_true(remappr_personality_can_emit(rec, &kbd_caps, REMAPPR_ACT_CONSUMER));
	zassert_true(remappr_personality_can_emit(rec, &kbd_caps, REMAPPR_ACT_NONE));
	/* It stays that small on an image that can do more. */
	zassert_false(remappr_personality_can_emit(rec, &all_caps, REMAPPR_ACT_DEVICE));
	zassert_false(remappr_personality_can_emit(rec, &all_caps, REMAPPR_ACT_GAMEPAD_BUTTON));

	struct remappr_action a = remappr_action_system(REMAPPR_SYS_BOOTLOADER);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(rec, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_SYSTEM);
	zassert_equal(out.u.system.action, REMAPPR_SYS_BOOTLOADER);
}

/* A mouse / joystick node shows its battery and forgets its dongle (unpair:
 * its only way back once the dongle forgot it); every other system verb
 * (reset, bootloader...) is UNSUPPORTED there, so the button keeps its default. */
ZTEST(action, test_node_system_verbs)
{
	static const enum remappr_personality nodes[] = {
		REMAPPR_PERSONALITY_MOUSE_NODE, REMAPPR_PERSONALITY_JOYSTICK_NODE};
	static const struct remappr_action_caps *const caps[] = {&mouse_caps, &joy_caps};
	static const uint16_t admitted[] = {REMAPPR_SYS_BATTERY_SHOW, REMAPPR_SYS_UNPAIR,
					    REMAPPR_SYS_PEER_PAIR, REMAPPR_SYS_FACTORY_RESET};
	struct remappr_output_descriptor out;

	for (size_t i = 0; i < ARRAY_SIZE(nodes); i++) {
		for (size_t v = 0; v < ARRAY_SIZE(admitted); v++) {
			struct remappr_action a = remappr_action_system(admitted[v]);

			zassert_equal(remappr_action_resolve(nodes[i], caps[i], &a, true, &out),
				      REMAPPR_ACTION_OK);
			zassert_equal(out.kind, REMAPPR_ACT_SYSTEM);
			zassert_equal(out.u.system.action, admitted[v]);
			zassert_equal(out.targets, REMAPPR_OUT_TGT_LOCAL);
		}

		struct remappr_action boot = remappr_action_system(REMAPPR_SYS_BOOTLOADER);

		zassert_equal(remappr_action_resolve(nodes[i], caps[i], &boot, true, &out),
			      REMAPPR_ACTION_UNSUPPORTED);
		zassert_equal(out.kind, REMAPPR_ACT_NONE);
	}
	zassert_true(remappr_personality_can_system(KBD, &kbd_caps, REMAPPR_SYS_BOOTLOADER));
	zassert_true(remappr_personality_can_system(KBD, &kbd_caps, REMAPPR_SYS_BATTERY_SHOW));
	/* Any verb a node handles, on any personality but an unresolved one. */
	zassert_true(remappr_personality_can_system(MOUSE, &all_caps, REMAPPR_SYS_BOOTLOADER));
	zassert_false(remappr_personality_can_system(KBD, &all_caps, REMAPPR_SYS_ACTION_LAST + 1));
	zassert_false(remappr_personality_can_system(REMAPPR_PERSONALITY_UNKNOWN, &all_caps,
						     REMAPPR_SYS_BATTERY_SHOW));
}

ZTEST(action, test_mouse_node_rejects_keyboard_unsupported)
{
	struct remappr_action a = remappr_action_keyboard(0x04, 0);
	struct remappr_output_descriptor out;

	int rc = remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out);

	zassert_equal(rc, REMAPPR_ACTION_UNSUPPORTED);
	/* out still fully written: a zeroed no-op carrying the edge. */
	zassert_equal(out.kind, REMAPPR_ACT_NONE);
	zassert_equal(out.targets, 0);
	zassert_true(out.pressed);
}

/* ---- DEVICE (input-layout plan §3): DPI stages and sniper -------------- */

ZTEST(action, test_device_stage_steps_resolve_local)
{
	struct remappr_action a = remappr_action_device(REMAPPR_DEV_DPI_CYCLE, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_DEVICE);
	zassert_equal(out.targets, REMAPPR_OUT_TGT_LOCAL, "never a host report");
	zassert_equal(out.u.device.action, REMAPPR_DEV_DPI_CYCLE);
	zassert_equal(out.u.device.value, 0);
	zassert_true(out.pressed);

	/* A stray arg on a step is dropped, not carried. */
	a = remappr_action_device(REMAPPR_DEV_DPI_DOWN, 1234);
	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, false, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.device.value, 0);
	zassert_false(out.pressed);
}

ZTEST(action, test_device_dpi_carries_its_value)
{
	struct remappr_action a = remappr_action_device(REMAPPR_DEV_SNIPER, 400);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.u.device.action, REMAPPR_DEV_SNIPER);
	zassert_equal(out.u.device.value, 400);

	a = remappr_action_device(REMAPPR_DEV_DPI_SET, 0);
	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID, "DPI_SET needs its DPI");
	a = remappr_action_device(REMAPPR_DEV_SNIPER, 0);
	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID, "SNIPER needs its DPI");
}

ZTEST(action, test_device_unknown_code_invalid)
{
	struct remappr_action a = remappr_action_device(0, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
	a.code = REMAPPR_DEV_ACTION_LAST + 1U;
	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

ZTEST(action, test_device_unsupported_without_the_service)
{
	struct remappr_action a = remappr_action_device(REMAPPR_DEV_DPI_UP, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_UNSUPPORTED);
	zassert_equal(out.kind, REMAPPR_ACT_NONE);
}

/* ---- GAMEPAD: the joystick's report (input-layout plan §4) -------------- */

ZTEST(action, test_gamepad_button_to_index)
{
	struct remappr_action a = remappr_action_gamepad_button(1);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out), REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_GAMEPAD_BUTTON);
	zassert_equal(out.u.gamepad.index, 0, "button 1 is index 0");
	zassert_equal(out.targets, REMAPPR_OUT_TGT_HID);
	zassert_true(out.pressed);

	a = remappr_action_gamepad_button(32);
	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, false, &out), REMAPPR_ACTION_OK);
	zassert_equal(out.u.gamepad.index, 31);
	zassert_false(out.pressed);
}

ZTEST(action, test_gamepad_button_out_of_range_invalid)
{
	struct remappr_output_descriptor out;
	struct remappr_action a = remappr_action_gamepad_button(0);

	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
	a = remappr_action_gamepad_button(33);
	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
	zassert_equal(out.kind, REMAPPR_ACT_NONE);
}

ZTEST(action, test_gamepad_hat_directions)
{
	struct remappr_output_descriptor out;
	struct remappr_action a = remappr_action_gamepad_hat(7);

	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out), REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_GAMEPAD_HAT);
	zassert_equal(out.u.gamepad.index, 7);

	a = remappr_action_gamepad_hat(8);
	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

ZTEST(action, test_gamepad_axis_value)
{
	struct remappr_output_descriptor out;
	struct remappr_action a = remappr_action_gamepad_axis(5, -1200);

	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out), REMAPPR_ACTION_OK);
	zassert_equal(out.kind, REMAPPR_ACT_GAMEPAD_AXIS);
	zassert_equal(out.u.gamepad.index, 5);
	zassert_equal(out.u.gamepad.value, -1200);

	/* -32768 is outside the report's logical range: it reads as -32767. */
	a = remappr_action_gamepad_axis(0, INT16_MIN);
	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out), REMAPPR_ACTION_OK);
	zassert_equal(out.u.gamepad.value, -32767);

	a = remappr_action_gamepad_axis(6, 0);
	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
}

ZTEST(action, test_gamepad_needs_the_function)
{
	struct remappr_output_descriptor out;
	struct remappr_action a = remappr_action_gamepad_button(1);

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_UNSUPPORTED);
	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, true, &out),
		      REMAPPR_ACTION_UNSUPPORTED);
	/* ... until the image has the function. */
	zassert_equal(remappr_action_resolve(MOUSE, &all_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
}

/* ---- reserved gamepad/audio kinds: primed but UNSUPPORTED today --------- */

ZTEST(action, test_reserved_gamepad_unsupported)
{
	struct remappr_action a = {.kind = REMAPPR_ACT_GAMEPAD_LAST_KNOWN + 1U};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out),
		      REMAPPR_ACTION_UNSUPPORTED);
	zassert_equal(out.kind, REMAPPR_ACT_NONE);
	a.kind = REMAPPR_ACT_RESERVED_GAMEPAD_LAST;
	zassert_equal(remappr_action_resolve(JOY, &joy_caps, &a, true, &out),
		      REMAPPR_ACTION_UNSUPPORTED);
}

ZTEST(action, test_reserved_audio_unsupported)
{
	struct remappr_action a = {.kind = REMAPPR_ACT_RESERVED_AUDIO_LAST};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(MOUSE, &mouse_caps, &a, false, &out),
		      REMAPPR_ACTION_UNSUPPORTED);
}

/* ---- out-of-namespace kind: INVALID ------------------------------------ */

ZTEST(action, test_kind_above_ceiling_invalid)
{
	struct remappr_action a = {.kind = REMAPPR_ACT_KIND_MAX + 1};
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_INVALID);
	zassert_equal(out.kind, REMAPPR_ACT_NONE);
}

/* ---- target filtering boundary ----------------------------------------- */

ZTEST(action, test_filter_targets_trims_to_live_transports)
{
	struct remappr_action a = remappr_action_keyboard(0x04, 0);
	struct remappr_output_descriptor out;

	zassert_equal(remappr_action_resolve(KBD, &kbd_caps, &a, true, &out),
		      REMAPPR_ACTION_OK);
	zassert_equal(out.targets, REMAPPR_OUT_TGT_HID);

	/* Only USB live (no BLE/radio): the HID action trims to USB. */
	zassert_equal(remappr_output_filter_targets(&out, REMAPPR_OUT_TGT_USB),
		      REMAPPR_OUT_TGT_USB);
	/* Nothing live: routes nowhere. */
	zassert_equal(remappr_output_filter_targets(&out, 0), 0);
	/* A LOCAL-only allow mask drops a HID action entirely. */
	zassert_equal(remappr_output_filter_targets(&out, REMAPPR_OUT_TGT_LOCAL), 0);
}

ZTEST_SUITE(action, NULL, NULL, NULL, NULL, NULL);
