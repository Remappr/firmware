/*
 * Remappr semantic action resolver (§F, Phase F) — pure C, no Zephyr, no
 * allocation, no time. Maps (personality, action) -> concrete output descriptor,
 * mapping onto the frozen output enums without collapsing them. See action.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/action.h>

/* The action record body IS the TBL_ACTION_BINDING wire record (§F): pin its
 * size so the blob decoder (lib/config_blob/action_decode.c) and any producer
 * stay in lock-step with this layout. */
_Static_assert(sizeof(struct remappr_action) == 8,
	       "struct remappr_action must stay an 8-byte POD blob record");

/* The reserved gamepad/audio blocks must sit above the shipped classes and below
 * the namespace ceiling, or can_emit()'s range checks below are wrong. */
_Static_assert(REMAPPR_ACT_MAX_KNOWN < REMAPPR_ACT_RESERVED_GAMEPAD_BASE,
	       "shipped action kinds must not overlap the reserved blocks");
_Static_assert(REMAPPR_ACT_GAMEPAD_BUTTON == REMAPPR_ACT_RESERVED_GAMEPAD_BASE &&
		       REMAPPR_ACT_GAMEPAD_LAST_KNOWN <= REMAPPR_ACT_RESERVED_GAMEPAD_LAST,
	       "gamepad kinds must sit inside the gamepad block");
_Static_assert(REMAPPR_ACT_RESERVED_AUDIO_LAST == REMAPPR_ACT_KIND_MAX,
	       "reserved audio block must end at the namespace ceiling");

/* The code bounds below come from the *_LAST macros beside each verb enum. Pin
 * the verbs the engine emits today so a stale bound cannot silently reject one
 * of them again (the §F adapter routes every engine verb through here). */
_Static_assert(REMAPPR_SYS_ACTION_LAST >= REMAPPR_SYS_FACTORY_RESET &&
		       REMAPPR_SYS_ACTION_LAST >= REMAPPR_SYS_UNPAIR,
	       "system bound must admit every shipped system verb");
_Static_assert(REMAPPR_LIGHT_TARGET_LAST >= REMAPPR_LIGHT_INDICATOR,
	       "lighting target bound must admit &indicator");
_Static_assert(REMAPPR_MOUSE_OP_LAST >= REMAPPR_MOUSE_DRAGSCROLL,
	       "pointer op bound must admit &dragscroll");

/* A kind this firmware realizes: the shipped classes and the shipped part of
 * the gamepad block. */
static bool kind_known(unsigned int kind)
{
	return kind <= REMAPPR_ACT_MAX_KNOWN ||
	       (kind >= REMAPPR_ACT_GAMEPAD_BUTTON &&
		kind <= REMAPPR_ACT_GAMEPAD_LAST_KNOWN);
}

static bool is_gamepad(enum remappr_action_kind kind)
{
	return kind >= REMAPPR_ACT_GAMEPAD_BUTTON &&
	       kind <= REMAPPR_ACT_GAMEPAD_LAST_KNOWN;
}

bool remappr_personality_can_emit(enum remappr_personality pers,
				  enum remappr_action_kind kind)
{
	/* The transparent no-op is always emittable (it emits nothing). */
	if (kind == REMAPPR_ACT_NONE) {
		return true;
	}
	/* Reserved / unknown kinds are never emittable. */
	if (!kind_known((unsigned int)kind)) {
		return false;
	}

	switch (pers) {
	case REMAPPR_PERSONALITY_KEYBOARD_NODE:
	case REMAPPR_PERSONALITY_RECOVERY:
		/* Recovery (§G) is a minimal keyboard: it types a few keys and fires the
		 * bootloader/system verb of the safe blob, so it shares the keyboard
		 * emit surface. Mouse-keys are common on keyboards, so POINTER too. */
		return kind == REMAPPR_ACT_KEYBOARD ||
		       kind == REMAPPR_ACT_CONSUMER ||
		       kind == REMAPPR_ACT_SYSTEM ||
		       kind == REMAPPR_ACT_OUTPUT ||
		       kind == REMAPPR_ACT_LIGHTING ||
		       kind == REMAPPR_ACT_POINTER;
	case REMAPPR_PERSONALITY_MOUSE_NODE:
		/* DEVICE: the DPI stage and sniper buttons (input-layout plan §3).
		 * SYSTEM: only the verbs can_system() admits. */
		return kind == REMAPPR_ACT_POINTER ||
		       kind == REMAPPR_ACT_OUTPUT ||
		       kind == REMAPPR_ACT_DEVICE ||
		       kind == REMAPPR_ACT_SYSTEM;
	case REMAPPR_PERSONALITY_JOYSTICK_NODE:
		/* The gamepad report (input-layout plan §4). */
		return is_gamepad(kind) ||
		       kind == REMAPPR_ACT_OUTPUT ||
		       kind == REMAPPR_ACT_DEVICE ||
		       kind == REMAPPR_ACT_SYSTEM;
	default:
		/* UNKNOWN / unsupported personality: only the no-op above. */
		return false;
	}
}

bool remappr_personality_can_system(enum remappr_personality pers,
				    uint16_t verb)
{
	switch (pers) {
	case REMAPPR_PERSONALITY_KEYBOARD_NODE:
	case REMAPPR_PERSONALITY_RECOVERY:
		return verb <= REMAPPR_SYS_ACTION_LAST;
	case REMAPPR_PERSONALITY_MOUSE_NODE:
	case REMAPPR_PERSONALITY_JOYSTICK_NODE:
		/* Show the charge, forget the bonded dongle to pair afresh (a node
		 * whose dongle forgot it has no other way back by itself), and pair
		 * with an ESB peer, and go back to the factory state. */
		return verb == REMAPPR_SYS_BATTERY_SHOW || verb == REMAPPR_SYS_UNPAIR ||
		       verb == REMAPPR_SYS_PEER_PAIR || verb == REMAPPR_SYS_FACTORY_RESET;
	default:
		return false;
	}
}

uint8_t remappr_output_filter_targets(const struct remappr_output_descriptor *d,
				      uint8_t allowed_targets)
{
	return (uint8_t)(d->targets & allowed_targets);
}

/* Fill @p out with the keyboard split hid_report.h mandates: modifier usages
 * 0xE0..0xE7 go to the modifier byte, never the NKRO bitmap. @return OK or a
 * negative result. */
static int resolve_keyboard(const struct remappr_action *act,
			    struct remappr_output_descriptor *out)
{
	uint16_t usage = act->code;
	uint8_t  mods  = (uint8_t)(act->arg0 & 0xFFU);

	if (REMAPPR_USAGE_IS_MOD(usage)) {
		out->u.kbd.usage = 0U;
		out->u.kbd.mods  = (uint8_t)(REMAPPR_USAGE_MOD_BIT(usage) | mods);
	} else if (usage == 0U || usage <= REMAPPR_KBD_USAGE_MAX) {
		/* usage 0 with mods != 0 is a legal modifier-only action;
		 * usages 0x01..0x03 (reserved/ErrorRollOver) are not keys. */
		if (usage != 0U && usage < 0x04U) {
			return REMAPPR_ACTION_INVALID;
		}
		out->u.kbd.usage = (uint8_t)usage;
		out->u.kbd.mods  = mods;
	} else {
		return REMAPPR_ACTION_INVALID;
	}

	out->kind    = REMAPPR_ACT_KEYBOARD;
	out->targets = REMAPPR_OUT_TGT_HID;
	return REMAPPR_ACTION_OK;
}

static int resolve_pointer(const struct remappr_action *act,
			   struct remappr_output_descriptor *out)
{
	enum remappr_mouse_op op = (enum remappr_mouse_op)act->code;

	switch (op) {
	case REMAPPR_MOUSE_KEY:
		if (act->arg0 > REMAPPR_MBTN_LAST) {
			return REMAPPR_ACTION_INVALID;
		}
		break;
	case REMAPPR_MOUSE_MOVE:
	case REMAPPR_MOUSE_SCROLL:
		if (act->arg0 > REMAPPR_MDIR_LAST) {
			return REMAPPR_ACTION_INVALID;
		}
		break;
	case REMAPPR_MOUSE_DRAGSCROLL:
		break; /* a held mode, no code: whether it applies is the sink's call */
	default:
		return REMAPPR_ACTION_INVALID;
	}

	out->u.pointer.op        = (uint8_t)op;
	out->u.pointer.code      = (uint8_t)act->arg0;
	out->u.pointer.magnitude = act->arg1; /* 0 => app default */
	out->kind                = REMAPPR_ACT_POINTER;
	out->targets             = REMAPPR_OUT_TGT_HID;
	return REMAPPR_ACTION_OK;
}

static int resolve_lighting(const struct remappr_action *act,
			    struct remappr_output_descriptor *out)
{
	uint8_t action = (uint8_t)(act->code & 0xFFU);
	uint8_t target = (uint8_t)((act->code >> 8) & 0xFFU);

	if (action > REMAPPR_LIGHT_ACTION_LAST || target > REMAPPR_LIGHT_TARGET_LAST) {
		return REMAPPR_ACTION_INVALID;
	}

	out->u.lighting.action = action;
	out->u.lighting.target = target;
	out->u.lighting.hue    = act->arg0;
	out->u.lighting.sat    = (uint8_t)(act->arg1 & 0xFFU);
	out->u.lighting.val    = (uint8_t)((act->arg1 >> 8) & 0xFFU);
	out->kind              = REMAPPR_ACT_LIGHTING;
	out->targets           = REMAPPR_OUT_TGT_LOCAL;
	return REMAPPR_ACTION_OK;
}

/* DEVICE (input-layout plan §3): a known code; DPI_SET and SNIPER need their
 * DPI, the stage steps take none. Routed on the device itself. */
static int resolve_device(const struct remappr_action *act,
			  struct remappr_output_descriptor *out)
{
	uint16_t code = act->code;
	bool takes_dpi = code == REMAPPR_DEV_DPI_SET || code == REMAPPR_DEV_SNIPER;

	if (code == 0U || code > REMAPPR_DEV_ACTION_LAST) {
		return REMAPPR_ACTION_INVALID;
	}
	if (takes_dpi && act->arg0 == 0U) {
		return REMAPPR_ACTION_INVALID;
	}

	out->u.device.action = (uint8_t)code;
	out->u.device.value  = takes_dpi ? act->arg0 : 0U;
	out->kind            = REMAPPR_ACT_DEVICE;
	out->targets         = REMAPPR_OUT_TGT_LOCAL;
	return REMAPPR_ACTION_OK;
}

/* Highest code of each gamepad kind: button 1..32 (0 is not one), hat 0..7,
 * axis 0..5. */
static const uint16_t gamepad_code_max[] = {
	[REMAPPR_ACT_GAMEPAD_BUTTON - REMAPPR_ACT_GAMEPAD_BUTTON] = REMAPPR_GAMEPAD_BUTTONS,
	[REMAPPR_ACT_GAMEPAD_HAT - REMAPPR_ACT_GAMEPAD_BUTTON] = REMAPPR_GAMEPAD_HAT_DIRS - 1U,
	[REMAPPR_ACT_GAMEPAD_AXIS - REMAPPR_ACT_GAMEPAD_BUTTON] = REMAPPR_GAMEPAD_AXES - 1U,
};

/* GAMEPAD_* (input-layout plan §4): a button as its 0-based index, a hat
 * direction, or an axis and the value it holds. To the HID report. */
static int resolve_gamepad(const struct remappr_action *act,
			   struct remappr_output_descriptor *out)
{
	bool button = act->kind == REMAPPR_ACT_GAMEPAD_BUTTON;
	int16_t value = (int16_t)act->arg0;

	if (act->code > gamepad_code_max[act->kind - REMAPPR_ACT_GAMEPAD_BUTTON] ||
	    (button && act->code == 0U)) {
		return REMAPPR_ACTION_INVALID;
	}

	out->u.gamepad.index = (uint8_t)(button ? act->code - 1U : act->code);
	out->u.gamepad.value = 0;
	if (act->kind == REMAPPR_ACT_GAMEPAD_AXIS) {
		out->u.gamepad.value = (value == INT16_MIN) ? -INT16_MAX : value;
	}
	out->kind    = act->kind;
	out->targets = REMAPPR_OUT_TGT_HID;
	return REMAPPR_ACTION_OK;
}

int remappr_action_resolve(enum remappr_personality pers,
			   const struct remappr_action *act, bool pressed,
			   struct remappr_output_descriptor *out)
{
	struct remappr_output_descriptor zero = {0};

	/* out is ALWAYS fully written (role_resolve idiom): default to a zeroed
	 * transparent no-op carrying the press edge. */
	*out = zero;
	out->kind    = REMAPPR_ACT_NONE;
	out->pressed = pressed;

	if (act->kind == REMAPPR_ACT_NONE) {
		return REMAPPR_ACTION_OK; /* transparent */
	}
	if ((unsigned int)act->kind > REMAPPR_ACT_KIND_MAX) {
		return REMAPPR_ACTION_INVALID;
	}
	if (!remappr_personality_can_emit(pers,
					  (enum remappr_action_kind)act->kind)) {
		/* Covers both reserved/future kinds and personality mismatch. */
		return REMAPPR_ACTION_UNSUPPORTED;
	}

	switch ((enum remappr_action_kind)act->kind) {
	case REMAPPR_ACT_KEYBOARD:
		return resolve_keyboard(act, out);
	case REMAPPR_ACT_CONSUMER:
		out->u.consumer.usage = act->code;
		out->kind             = REMAPPR_ACT_CONSUMER;
		out->targets          = REMAPPR_OUT_TGT_HID;
		return REMAPPR_ACTION_OK;
	case REMAPPR_ACT_POINTER:
		return resolve_pointer(act, out);
	case REMAPPR_ACT_SYSTEM:
		if (act->code > REMAPPR_SYS_ACTION_LAST) {
			return REMAPPR_ACTION_INVALID;
		}
		if (!remappr_personality_can_system(pers, act->code)) {
			return REMAPPR_ACTION_UNSUPPORTED;
		}
		out->u.system.action = (uint8_t)act->code;
		out->kind            = REMAPPR_ACT_SYSTEM;
		out->targets         = REMAPPR_OUT_TGT_LOCAL;
		return REMAPPR_ACTION_OK;
	case REMAPPR_ACT_OUTPUT:
		if (act->code > REMAPPR_OUT_ACTION_LAST) {
			return REMAPPR_ACTION_INVALID;
		}
		out->u.output.action  = (uint8_t)act->code;
		out->u.output.profile = (uint8_t)(act->arg0 & 0xFFU);
		out->kind             = REMAPPR_ACT_OUTPUT;
		out->targets          = REMAPPR_OUT_TGT_LOCAL;
		return REMAPPR_ACTION_OK;
	case REMAPPR_ACT_LIGHTING:
		return resolve_lighting(act, out);
	case REMAPPR_ACT_DEVICE:
		return resolve_device(act, out);
	case REMAPPR_ACT_GAMEPAD_BUTTON:
	case REMAPPR_ACT_GAMEPAD_HAT:
	case REMAPPR_ACT_GAMEPAD_AXIS:
		return resolve_gamepad(act, out);
	default:
		/* Unreachable: can_emit() already rejected reserved kinds. */
		return REMAPPR_ACTION_UNSUPPORTED;
	}
}
