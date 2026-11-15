/*
 * Remappr behavior engine config tables — pure, no Zephyr dependency.
 *
 * These describe WHAT the engine should do (the keymap, tap-hold behaviors,
 * combos) without any runtime state. They are the in-memory shape of the
 * binary config blob (§19/§28): the config codec (lib/config_blob, M3) decodes
 * a blob into these structs; the engine (lib/behavior) consumes them read-only.
 *
 * All v1 behavior_table fields exist here even where the feature ships later —
 * wire/blob compatibility is cheaper than a table migration (§28).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_BEHAVIOR_TABLE_H_
#define REMAPPR_BEHAVIOR_TABLE_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* HID keyboard modifier byte bits (left/right ctrl/shift/alt/gui). */
#define REMAPPR_MOD_LCTRL  (1U << 0)
#define REMAPPR_MOD_LSHIFT (1U << 1)
#define REMAPPR_MOD_LALT   (1U << 2)
#define REMAPPR_MOD_LGUI   (1U << 3)
#define REMAPPR_MOD_RCTRL  (1U << 4)
#define REMAPPR_MOD_RSHIFT (1U << 5)
#define REMAPPR_MOD_RALT   (1U << 6)
#define REMAPPR_MOD_RGUI   (1U << 7)

/** HID usages 0xE0..0xE7 are the modifier keys; map one to its modifier bit. */
#define REMAPPR_USAGE_IS_MOD(u) ((u) >= 0xE0U && (u) <= 0xE7U)
#define REMAPPR_USAGE_MOD_BIT(u) ((uint8_t)(1U << ((u) - 0xE0U)))

/** Behavior kind for one keymap cell or combo output. */
enum remappr_behavior_type {
	REMAPPR_BH_NONE = 0,    /* opaque no-op (stops layer fall-through)   */
	REMAPPR_BH_TRANS,       /* transparent: defer to the layer below     */
	REMAPPR_BH_KEY,         /* emit `tap` usage (may be a modifier usage) */
	REMAPPR_BH_MOD_TAP,     /* tap-hold: tap=`tap` usage, hold=`hold` mods */
	REMAPPR_BH_LAYER_TAP,   /* tap-hold: tap=`tap` usage, hold=layer `hold` */
	REMAPPR_BH_MOMENTARY,   /* momentary layer `hold` while held (MO)    */
	REMAPPR_BH_TO,          /* switch the base layer to `hold`           */
	REMAPPR_BH_STICKY_MOD,  /* one-shot modifier mask `hold`             */
	REMAPPR_BH_STICKY_LAYER,/* one-shot layer `hold` (next key only)     */
	REMAPPR_BH_MOD_MORPH,   /* composite: pick a sub-behavior by held mods */
	REMAPPR_BH_TAP_DANCE,   /* composite: tap N times => invoke sub[N-1]  */
	REMAPPR_BH_MACRO,       /* play keymap->macros[`tap`] on press (§43.5) */
	REMAPPR_BH_TOGGLE_LAYER,/* toggle layer `hold` in/out of the stack (TG) */
	REMAPPR_BH_KEY_TOGGLE,  /* toggle usage `tap` held/released (key-lock)  */
	REMAPPR_BH_KEY_REPEAT,  /* re-emit the last emitted key+mods (external-firmware repeat) */
	REMAPPR_BH_CAPS_WORD,   /* modal: auto-shift letters until a word boundary */
	REMAPPR_BH_SYSTEM,      /* fire a device system action (`tap`=action, §44.3) */
	REMAPPR_BH_MOUSE,       /* mouse op: `tap`=op, `hold`=code; press/rel edges */
	REMAPPR_BH_OUTPUT,      /* output route: `tap`=action, `hold`=profile (§44.3) */
	REMAPPR_BH_LIGHTING,    /* lighting verb: `tap`=action, `hold`=target (§44.3) */
	REMAPPR_BH_AUTO_SHIFT,  /* tap-hold: tap=usage, hold past term => mods+usage */
	REMAPPR_BH_LEADER,      /* open a leader sequence; tap=per-key window ms (§43.5) */
	REMAPPR_BH_KEY_MODS,    /* hold `hold` mods while `tap` is down (chord, §5.2-A) */
	REMAPPR_BH_ALT_REPEAT,  /* emit the directional opposite of the last key (§5.2-D) */
	REMAPPR_BH_LAYER_MOD,   /* momentary layer `hold` + held mods `tap` (§5.2-B) */
	REMAPPR_BH_LAYER_TAP_TOGGLE, /* tap-hold: hold=momentary layer, tap=toggle it */
	REMAPPR_BH_LAYER_LOCK,  /* pin the current top layer until re-pressed (§5.2-B) */
	REMAPPR_BH_TO_SAVED,    /* set base layer `hold` + persist across reboot (§5.2-B) */
	REMAPPR_BH_GUI_LOCK,    /* mask GUI mods from the report (lock action, §5.2-I) */
	REMAPPR_BH_SECURE,      /* swallow key input until unlocked (lock action, §5.2-I) */
	REMAPPR_BH_TUNE_TERM,   /* runtime override of the tap/hold term (§5.2-C) */
	REMAPPR_BH_UNICODE,     /* emit a Unicode codepoint via the unicode sink (§5.2-E) */
	REMAPPR_BH_AUTOCORRECT, /* toggle on-device autocorrect (lock action, §5.2-E) */
	REMAPPR_BH_AUTO_LAYER,  /* toggle auto mouse-layer `hold` (pointer-active, §5.2-B) */
	REMAPPR_BH_MACRO_RECORD,/* toggle recording into dynamic-macro slot `tap` (§5.2-D) */
	REMAPPR_BH_MACRO_PLAY,  /* replay dynamic-macro slot `tap` (§5.2-D) */
	REMAPPR_BH_PERIPHERAL,  /* fire a peripheral verb: kind=`tap`, code=`hold` (§5.2-J) */
	REMAPPR_BH_CONSUMER,    /* emit a Consumer-page usage `tap` (media keys); press + release edges */
	REMAPPR_BH_SYS_CTRL,    /* emit a GD System Control usage `tap` (power/sleep/wake); press + release edges */
	REMAPPR_BH_STICKY_KEY,  /* one-shot key: usage `tap` held until the next key releases */
};

/* ---- behavior families (lib/behavior/Kconfig) ----------------------------
 *
 * A keyboard image may build a family of behaviors out
 * (CONFIG_REMAPPR_BEHAVIOR_<FAMILY>=n): its engine code and state are not
 * built, its behavior types do nothing, and the store gate refuses a config
 * that uses them (remappr_config_check_families). An image without the engine
 * (a mouse, a dongle, a host build) has no family to build out, so every
 * family reads as present there. Each is 0 or 1, usable in #if and in C. */
// pattern-check: skip compile-time family flags and one type-to-flag switch
#if !defined(CONFIG_REMAPPR_BEHAVIOR) || defined(CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD)
#define REMAPPR_BEHAVIOR_HAS_TAP_HOLD 1
#else
#define REMAPPR_BEHAVIOR_HAS_TAP_HOLD 0
#endif
#if !defined(CONFIG_REMAPPR_BEHAVIOR) || defined(CONFIG_REMAPPR_BEHAVIOR_COMBOS)
#define REMAPPR_BEHAVIOR_HAS_COMBOS 1
#else
#define REMAPPR_BEHAVIOR_HAS_COMBOS 0
#endif
#if !defined(CONFIG_REMAPPR_BEHAVIOR) || defined(CONFIG_REMAPPR_BEHAVIOR_MACROS)
#define REMAPPR_BEHAVIOR_HAS_MACROS 1
#else
#define REMAPPR_BEHAVIOR_HAS_MACROS 0
#endif
#if !defined(CONFIG_REMAPPR_BEHAVIOR) || defined(CONFIG_REMAPPR_BEHAVIOR_SEQUENCES)
#define REMAPPR_BEHAVIOR_HAS_SEQUENCES 1
#else
#define REMAPPR_BEHAVIOR_HAS_SEQUENCES 0
#endif
#if !defined(CONFIG_REMAPPR_BEHAVIOR) || defined(CONFIG_REMAPPR_BEHAVIOR_UNICODE)
#define REMAPPR_BEHAVIOR_HAS_UNICODE 1
#else
#define REMAPPR_BEHAVIOR_HAS_UNICODE 0
#endif
#if !defined(CONFIG_REMAPPR_BEHAVIOR) || defined(CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS)
#define REMAPPR_BEHAVIOR_HAS_CONDITIONALS 1
#else
#define REMAPPR_BEHAVIOR_HAS_CONDITIONALS 0
#endif
#if !defined(CONFIG_REMAPPR_BEHAVIOR) || defined(CONFIG_REMAPPR_BEHAVIOR_KEY_OVERRIDES)
#define REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES 1
#else
#define REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES 0
#endif
/* The step player macros, Unicode sequences and autocorrect corrections play
 * through (hidden; selected by each of them). */
#if !defined(CONFIG_REMAPPR_BEHAVIOR) || defined(CONFIG_REMAPPR_BEHAVIOR_MACRO_PLAYER)
#define REMAPPR_BEHAVIOR_HAS_MACRO_PLAYER 1
#else
#define REMAPPR_BEHAVIOR_HAS_MACRO_PLAYER 0
#endif

/** Every family is built (the default): nothing for the store gate to refuse. */
#define REMAPPR_BEHAVIOR_ALL_FAMILIES                                          \
	(REMAPPR_BEHAVIOR_HAS_TAP_HOLD && REMAPPR_BEHAVIOR_HAS_COMBOS &&       \
	 REMAPPR_BEHAVIOR_HAS_MACROS && REMAPPR_BEHAVIOR_HAS_SEQUENCES &&      \
	 REMAPPR_BEHAVIOR_HAS_UNICODE && REMAPPR_BEHAVIOR_HAS_CONDITIONALS &&  \
	 REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES)

/** Is behavior @p type built into this image? False only for a type whose
 *  family the image built out; a core or unknown type is "present" (the engine
 *  treats an unknown type as a no-op, as it always has). */
static inline bool remappr_behavior_type_present(uint8_t type)
{
	switch (type) {
	case REMAPPR_BH_MOD_TAP:
	case REMAPPR_BH_LAYER_TAP:
	case REMAPPR_BH_AUTO_SHIFT:
	case REMAPPR_BH_LAYER_TAP_TOGGLE:
	case REMAPPR_BH_TUNE_TERM:
		return REMAPPR_BEHAVIOR_HAS_TAP_HOLD;
	case REMAPPR_BH_MACRO:
	case REMAPPR_BH_MACRO_RECORD:
	case REMAPPR_BH_MACRO_PLAY:
		return REMAPPR_BEHAVIOR_HAS_MACROS;
	case REMAPPR_BH_TAP_DANCE:
	case REMAPPR_BH_LEADER:
		return REMAPPR_BEHAVIOR_HAS_SEQUENCES;
	case REMAPPR_BH_UNICODE:
		return REMAPPR_BEHAVIOR_HAS_UNICODE;
	default:
		return true;
	}
}

/** Peripheral verb kind for REMAPPR_BH_PERIPHERAL (the behavior's `tap`); the
 *  verb's argument rides in `hold`. The engine only forwards (kind, code) to the
 *  peripheral callback — the app owns the driver (§5.2-J; mostly HW-gated). The
 *  &joystick / &audio routes here for a keyboard node; a dedicated joystick /
 *  audio personality uses the reserved GAMEPAD / AUDIO action kinds (§0.7). */
enum remappr_peripheral_kind {
	REMAPPR_PERIPH_ENCODER = 0,
	REMAPPR_PERIPH_DIPSWITCH,
	REMAPPR_PERIPH_HAPTIC,
	REMAPPR_PERIPH_AUDIO,
	REMAPPR_PERIPH_JOYSTICK,
	REMAPPR_PERIPH_MIDI,
	REMAPPR_PERIPH_STENO,
	REMAPPR_PERIPH_SEQUENCER,
	REMAPPR_PERIPH_WPM,
	REMAPPR_PERIPH_RAWHID,
};

/** Lock-action argument for REMAPPR_BH_GUI_LOCK / _SECURE (the behavior's `tap`).
 *  OFF/ON set the state directly; TOGGLE flips it. */
enum remappr_lock_action {
	REMAPPR_LOCK_OFF = 0,
	REMAPPR_LOCK_ON,
	REMAPPR_LOCK_TOGGLE,
};

/** System actions for REMAPPR_BH_SYSTEM (carried in the behavior's `tap`).
 *  Momentary triggers — fired on press via the engine's system callback; the
 *  app maps them to platform ops (reboot, DFU, power-down). */
enum remappr_system_action {
	REMAPPR_SYS_RESET = 0,        /* reboot the device                       */
	REMAPPR_SYS_BOOTLOADER,       /* reboot into the bootloader / DFU        */
	REMAPPR_SYS_SOFT_OFF,         /* power down until external wake / reset  */
	REMAPPR_SYS_EXT_POWER_TOGGLE, /* &extpower: toggle VCC to peripherals    */
	REMAPPR_SYS_CLEAR_STORAGE,    /* &cleareeprom: wipe stored config        */
	REMAPPR_SYS_DEBUG_TOGGLE,     /* &debug: toggle debug/console output     */
	REMAPPR_SYS_NKRO_TOGGLE,      /* &nkro: toggle N-key rollover report mode */
	REMAPPR_SYS_SWAP_KEYS,        /* &swapkeys: apply runtime key-position swaps */
	REMAPPR_SYS_UNPAIR,           /* &unpair: forget the dongle, re-pair afresh (P1) */
	REMAPPR_SYS_EXT_POWER_ON,     /* &extpower_on:  drive the VCC rail on  (absolute) */
	REMAPPR_SYS_EXT_POWER_OFF,    /* &extpower_off: drive the VCC rail off (absolute) */
	REMAPPR_SYS_BATTERY_SHOW,     /* &battery: show the charge on the device's LEDs / display */
};

/* Each verb enum in this header has a *_LAST macro right after it naming its
 * last value. Validators (lib/action) bound codes with these, so APPENDING A
 * VERB MEANS MOVING ITS _LAST — otherwise the new verb is silently rejected on
 * the §F personality-adapter path. */
#define REMAPPR_SYS_ACTION_LAST REMAPPR_SYS_BATTERY_SHOW

/** REMAPPR_BH_MOUSE operation (the behavior's `tap`). The engine reports
 *  press/release edges through its mouse callback; the app drives the actual
 *  pointer (button down/up for KEY; start/stop repeating motion for MOVE /
 *  SCROLL — the motion rate lives app-side, near the mouse driver). */
enum remappr_mouse_op {
	REMAPPR_MOUSE_KEY = 0,   /* `code` = button (enum remappr_mouse_button) */
	REMAPPR_MOUSE_MOVE,      /* `code` = direction (enum remappr_mouse_dir) */
	REMAPPR_MOUSE_SCROLL,    /* `code` = direction (enum remappr_mouse_dir) */
	REMAPPR_MOUSE_DRAGSCROLL,/* hold: pointer motion -> scroll (§5.2-F)     */
};
#define REMAPPR_MOUSE_OP_LAST REMAPPR_MOUSE_DRAGSCROLL

/** REMAPPR_MOUSE_KEY button codes (the behavior's `hold`). */
enum remappr_mouse_button {
	REMAPPR_MBTN_LEFT = 0,
	REMAPPR_MBTN_RIGHT,
	REMAPPR_MBTN_MIDDLE,
	REMAPPR_MBTN_MB4,
	REMAPPR_MBTN_MB5,
};
#define REMAPPR_MBTN_LAST REMAPPR_MBTN_MB5

/** REMAPPR_MOUSE_MOVE / SCROLL direction codes (the behavior's `hold`). */
enum remappr_mouse_dir {
	REMAPPR_MDIR_UP = 0,
	REMAPPR_MDIR_DOWN,
	REMAPPR_MDIR_LEFT,
	REMAPPR_MDIR_RIGHT,
};
#define REMAPPR_MDIR_LAST REMAPPR_MDIR_RIGHT

/** REMAPPR_BH_OUTPUT actions (the behavior's `tap`). The app maps them onto its
 *  USB/BLE connectivity. `hold` carries a BLE profile index, or
 *  REMAPPR_OUTPUT_NO_PROFILE when unspecified. */
enum remappr_output_action {
	REMAPPR_OUT_USB = 0,
	REMAPPR_OUT_BLE,
	REMAPPR_OUT_TOGGLE,
	REMAPPR_OUT_NONE,
	REMAPPR_OUT_BT_CLEAR,
	REMAPPR_OUT_BT_NEXT,
	REMAPPR_OUT_BT_PREV,
	REMAPPR_OUT_BT_DISCONNECT,
};
#define REMAPPR_OUT_ACTION_LAST REMAPPR_OUT_BT_DISCONNECT

#define REMAPPR_OUTPUT_NO_PROFILE 0xFFU

/** REMAPPR_BH_LIGHTING target (the behavior's `hold`). */
enum remappr_lighting_target {
	REMAPPR_LIGHT_UNDERGLOW = 0,
	REMAPPR_LIGHT_BACKLIGHT,
	REMAPPR_LIGHT_PER_KEY,
	REMAPPR_LIGHT_INDICATOR, /* lock-state / status LEDs (§5.2-G &indicator) */
};
#define REMAPPR_LIGHT_TARGET_LAST REMAPPR_LIGHT_INDICATOR

/** REMAPPR_BH_LIGHTING action (the behavior's `tap`). Order matches the
 *  canonical config LightingAction enum so the TS target maps 1:1. COLOR carries
 *  hue/sat/val; SET carries val (level); the rest are bare verbs. */
enum remappr_lighting_action {
	REMAPPR_LIGHT_TOGGLE = 0,
	REMAPPR_LIGHT_ON,
	REMAPPR_LIGHT_OFF,
	REMAPPR_LIGHT_BRI_UP,
	REMAPPR_LIGHT_BRI_DOWN,
	REMAPPR_LIGHT_HUE_UP,
	REMAPPR_LIGHT_HUE_DOWN,
	REMAPPR_LIGHT_SAT_UP,
	REMAPPR_LIGHT_SAT_DOWN,
	REMAPPR_LIGHT_EFFECT_NEXT,
	REMAPPR_LIGHT_EFFECT_PREV,
	REMAPPR_LIGHT_SPEED_UP,
	REMAPPR_LIGHT_SPEED_DOWN,
	REMAPPR_LIGHT_CYCLE,
	REMAPPR_LIGHT_COLOR,
	REMAPPR_LIGHT_SET,
};
#define REMAPPR_LIGHT_ACTION_LAST REMAPPR_LIGHT_SET

/** A macro step opcode (§43.5). `arg` is a HID usage (TAP/PRESS/RELEASE) or a
 *  delay in milliseconds (WAIT). */
enum remappr_macro_op {
	REMAPPR_MACRO_TAP = 0,  /* press then release `arg` (a complete tap)   */
	REMAPPR_MACRO_PRESS,    /* press and hold `arg` (usage or modifier)    */
	REMAPPR_MACRO_RELEASE,  /* release `arg`                               */
	REMAPPR_MACRO_WAIT,     /* pause `arg` ms before the next step         */
	REMAPPR_MACRO_PAUSE_FOR_RELEASE, /* pause until the invoking key is
					  * released (no arg); a no-op when it
					  * already lifted / dyn-replay (§43.5) */
};

/** One macro step (4 bytes on the wire: u8 op, u8 pad, u16 arg). */
struct remappr_macro_step {
	uint8_t  op;   /* enum remappr_macro_op */
	uint16_t arg;  /* HID usage or delay-ms, op-dependent */
};

/** A macro: an ordered step list played to completion when invoked (§43.5). */
struct remappr_macro {
	const struct remappr_macro_step *steps;
	uint16_t num_steps;
	uint8_t  flags;   /* REMAPPR_MACRO_FLAG_* (§17); 0 on legacy v1 tables */
};

/** Macro flags (TBL_MACRO v2, §17 "macro secrets"). */
#define REMAPPR_MACRO_FLAG_PRIVATE (1u << 0) /* write-only: never read back over control */

/** Tap-hold decision flavor (§28). */
enum remappr_th_flavor {
	REMAPPR_TH_HOLD_PREFERRED = 0, /* other-key press OR term => hold      */
	REMAPPR_TH_BALANCED,           /* other-key press+release OR term => hold */
	REMAPPR_TH_TAP_PREFERRED,      /* only term => hold (presses ignored)  */
	REMAPPR_TH_TAP_UNLESS_INTR,    /* other-key press => hold; term => tap */
};

/* remappr_behavior.flags bits. */
#define REMAPPR_BHF_RETRO_TAP            (1U << 0) /* held-alone past term, no
						    * interrupt, then released
						    * => emit a tap */
#define REMAPPR_BHF_HOLD_WHILE_UNDECIDED (1U << 1) /* send hold immediately,
						    * convert to tap if resolved
						    * as tap */
#define REMAPPR_BHF_MORPH_SUPPRESS_MODS  (1U << 2) /* mod-morph: drop the trigger
						    * mods (or the explicit `tap`
						    * mask, when non-zero) from
						    * the report while the
						    * morphed sub is active */
#define REMAPPR_BHF_MORPH_ANY_MOD        (1U << 3) /* mod-morph: morph when ANY
						    * trigger mod is held (external-firmware
						    * grave-escape shape) instead
						    * of requiring all of them */
#define REMAPPR_BHF_HOLD_TRIGGER_ON_RELEASE (1U << 4) /* tap-hold: an interrupting
						    * key resolves the hold on its
						    * RELEASE edge, not its press
						    * (positional-hold companion,
						    * §28). Older firmware ignores
						    * the unknown bit. */

/**
 * One keymap cell / combo output. Static, read-only config.
 *
 * Field meaning is type-dependent:
 *   KEY                -> tap = HID usage
 *   MOD_TAP            -> tap = HID usage,  hold = modifier mask
 *   LAYER_TAP          -> tap = HID usage,  hold = layer index
 *   MOMENTARY / TO     -> hold = layer index
 *   STICKY_MOD         -> hold = modifier mask
 *   STICKY_LAYER       -> hold = layer index
 *   STICKY_KEY         -> tap = HID usage. One-shot key: pressed into the
 *                         report immediately and held until the next key
 *                         that consumes it releases (sticky-mod semantics
 *                         for an arbitrary usage). A modifier usage routes
 *                         to the sticky-mod path
 *   MOD_MORPH          -> hold = trigger modifier mask; sub_index/sub_count
 *                         reference exactly two subs in keymap->subs
 *                         (sub[0] = unmorphed, sub[1] = morphed). Morphs when
 *                         ALL trigger mods are held, or ANY of them with
 *                         REMAPPR_BHF_MORPH_ANY_MOD (grave-escape). With
 *                         REMAPPR_BHF_MORPH_SUPPRESS_MODS, `tap` (when
 *                         non-zero) is the explicit suppress mask (external-firmware
 *                         keep-mods = trigger & ~kept); tap = 0 suppresses
 *                         the whole trigger mask (legacy)
 *   TAP_DANCE          -> sub_index/sub_count reference the per-tap-count subs
 *                         (sub[0] = 1 tap, sub[1] = 2 taps, …; tap counts past
 *                         sub_count clamp to the last); tapping_term_ms = the
 *                         inter-tap window (0 => keymap default)
 *   MACRO              -> tap = index into keymap->macros (played on press)
 *   TOGGLE_LAYER       -> hold = layer index (toggled in/out, persists)
 *   KEY_TOGGLE         -> tap = HID usage (toggled down/up, persists)
 *   AUTO_SHIFT         -> tap = HID usage, hold = modifier mask (e.g.
 *                         REMAPPR_MOD_LSHIFT). A quick tap emits the usage;
 *                         holding past the tapping term emits mods+usage (the
 *                         shifted form), held until release. Decide on time
 *                         only — pair with flavor TAP_PREFERRED so fast typing
 *                         never shifts.
 *   LEADER             -> tap = per-key capture window in ms (0 => keymap
 *                         default_tapping_term_ms). On press it opens a leader
 *                         sequence; the following keys' usages are matched
 *                         against keymap->leaders[] (§43.5).
 *   KEY_MODS           -> tap = HID usage, hold = modifier mask. On press emits
 *                         mods+usage in one report, both owned by the position
 *                         so its release retracts them (one-slot chord).
 *   ALT_REPEAT         -> no fields. Emits the directional opposite of the last
 *                         emitted key (Left<->Right, Up<->Down, PgUp<->PgDn,
 *                         Home<->End, Backspace<->Delete) with the mods that were
 *                         live alongside it; a no-op when the key has no pair.
 *   LAYER_MOD          -> hold = layer index, tap = modifier mask. Press pushes
 *                         the momentary layer AND asserts the mods; both owned by
 *                         the position so its release pops / clears them.
 *   LAYER_TAP_TOGGLE   -> hold = layer index. A hold past the term is momentary
 *                         (pushed, released on key-up); a tap toggles the layer
 *                         on/off (persists, like TOGGLE_LAYER).
 *   LAYER_LOCK         -> no fields. Pins the current top layer (toggles it into
 *                         the stack); re-pressing unpins.
 *   TO_SAVED           -> hold = layer index. Sets the base layer like TO and
 *                         fires the base-persist callback so the app can store it.
 *   GUI_LOCK / SECURE  -> tap = lock action (enum remappr_lock_action). GUI_LOCK
 *                         masks LGUI|RGUI from the report (gaming); SECURE
 *                         swallows all key input until unlocked.
 *   TUNE_TERM          -> tap = new tap/hold term in ms (0 = keymap default).
 *                         Overrides the engine's tap/hold threshold at runtime.
 *   UNICODE            -> tap = a BMP codepoint (<= 0xFFFF). On press it fires the
 *                         unicode callback (an observer), then the engine types
 *                         the per-OS sequence for remappr_engine_set_unicode_mode()
 *                         through the macro player (nothing in mode NONE).
 *                         Astral-plane codepoints are a future extension.
 *   AUTOCORRECT        -> tap = lock action. Toggles the engine's autocorrect flag
 *                         and fires the autocorrect callback; with
 *                         CONFIG_REMAPPR_AUTOCORRECT the engine corrects typed
 *                         words against the bound dictionary while it is on.
 *   AUTO_LAYER         -> hold = layer index. Press toggles the auto mouse-layer:
 *                         while on, remappr_engine_pointer_active() pushes the
 *                         layer and arms an idle timeout that pops it on tick.
 *   MACRO_RECORD       -> tap = dynamic-macro slot. Press toggles recording: the
 *                         emitted key usages are captured as TAP steps until a
 *                         second press stops it (mods/timing are not captured).
 *   MACRO_PLAY         -> tap = dynamic-macro slot. Replays the recorded steps.
 *   PERIPHERAL         -> tap = enum remappr_peripheral_kind, hold = verb arg. On
 *                         press it fires the peripheral callback (kind, code); the
 *                         app drives the encoder/haptic/audio/… (§5.2-J).
 */
// pattern-check: skip reordering a POD config struct's fields to drop padding
struct remappr_behavior {
	/* Positional hold: when non-NULL, only an interrupting key whose
	 * position is in this list counts toward a hold decision (§28). The
	 * count is num_trigger_positions below. (Fields are ordered widest-first:
	 * one record per keymap cell / sub / combo / leader / encoder output, so
	 * the 4 bytes of padding the natural order cost add up; initialize by
	 * designator only.) */
	const uint16_t *trigger_positions;

	uint16_t tap;
	uint16_t hold;

	/* Tap-hold timing. 0 tapping_term_ms => use keymap default. On a
	 * STICKY_* cell this same field is reused as the one-shot release-after
	 * timeout in ms (0 => keymap->sticky_release_default_ms). */
	uint16_t tapping_term_ms;
	uint16_t quick_tap_ms;
	uint16_t require_prior_idle_ms;

	/* Composite behaviors (mod-morph now; tap-dance / macro later, §43.3)
	 * reference sub-behaviors in keymap->subs[sub_index .. +sub_count). */
	uint16_t sub_index;
	uint8_t  sub_count;

	uint8_t  type;    /* enum remappr_behavior_type   */
	uint8_t  flavor;  /* enum remappr_th_flavor       */
	uint8_t  flags;   /* REMAPPR_BHF_*                */
	uint8_t  num_trigger_positions;
};

/** A combo: all `positions` pressed within `timeout_ms` => `output` fires. */
struct remappr_combo {
	const uint16_t *positions;
	uint8_t         num_positions;
	uint16_t        timeout_ms;
	uint8_t         layer;   /* required active layer, or 0xFF for any */
	struct remappr_behavior output;
};

#define REMAPPR_COMBO_ANY_LAYER 0xFFU

/** A rotary-encoder binding (§4a): a clockwise/counter-clockwise detent or a
 *  press fires the matching `output` behavior as one complete tap. A direction
 *  or press left unbound carries a REMAPPR_BH_NONE output (wire index 0xFFFF)
 *  and is a no-op. `layer` gates the binding to one active layer, or 0xFF/any. */
struct remappr_encoder {
	uint8_t encoder_index;         /* physical encoder ordinal              */
	uint8_t layer;                 /* required active layer, or 0xFF = any  */
	struct remappr_behavior cw;    /* clockwise detent output               */
	struct remappr_behavior ccw;   /* counter-clockwise detent output       */
	struct remappr_behavior press; /* encoder-switch press output           */
};

#define REMAPPR_ENCODER_ANY_LAYER 0xFFU
#define REMAPPR_ENCODER_BH_NONE   0xFFFFU /* wire sentinel: direction unbound */

/** A slider binding (slider part design §4b; TBL_SLIDER): what slider `slider`
 *  (its rank among the SLIDER parts) does on layer `layer` (or 0xFF = any
 *  layer without its own entry). Two kinds, every meaning compiles to one:
 *  LEVEL sets one of the device's own values (`arg` = REMAPPR_SLIDER_TARGET_*)
 *  to the position mapped onto min..max (min > max = reversed); STEPS splits
 *  the travel into `arg` steps and fires `up` / `down` as one complete tap per
 *  step the position crosses. An unbound direction is a REMAPPR_BH_NONE no-op. */
struct remappr_slider_binding {
	uint8_t slider;               /* rank among the SLIDER parts           */
	uint8_t layer;                /* required active layer, or 0xFF = any  */
	uint8_t kind;                 /* REMAPPR_SLIDER_KIND_*                 */
	uint8_t arg;                  /* LEVEL: target; STEPS: step count      */
	uint8_t min;                  /* LEVEL: output at the bottom (0)       */
	uint8_t max;                  /* LEVEL: output at the top (255)        */
	struct remappr_behavior up;   /* STEPS: fired per step up              */
	struct remappr_behavior down; /* STEPS: fired per step down            */
};

#define REMAPPR_SLIDER_ANY_LAYER 0xFFU
#define REMAPPR_SLIDER_BH_NONE   0xFFFFU /* wire sentinel: direction unbound */
#define REMAPPR_SLIDER_STEPS_MAX 100U
#define REMAPPR_SLIDER_TBL_ENTRY_LEN 10U

enum remappr_slider_kind {
	REMAPPR_SLIDER_KIND_LEVEL = 1, /* the device's own value follows it */
	REMAPPR_SLIDER_KIND_STEPS = 2, /* behaviors fire as it crosses steps */
};

/** What a LEVEL slider sets (TBL_SLIDER `arg`). */
enum remappr_slider_target {
	REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS = 1,
	REMAPPR_SLIDER_TARGET_RGB_HUE = 2,
	REMAPPR_SLIDER_TARGET_COUNT, /* first unknown target */
};

/** A conditional layer (external-firmware tri-layer): while every layer in `if_layers` is
 *  active, `then_layer` is auto-activated; removed once the set no longer holds.
 *  `then_layer` may itself satisfy another conditional (chaining). */
struct remappr_conditional {
	const uint8_t *if_layers;
	uint8_t        num_if;
	uint8_t        then_layer;
};

/**
 * A key override (§43.5 Track B; external-firmware key_overrides). When `trigger` is pressed
 * with every bit of `trigger_mods` held and no bit of `negative_mods` held, and
 * the active layer is enabled by `layers` (0 = any layer), the engine emits
 * `replacement` + `replacement_mods` instead of the trigger usage, with
 * `suppressed_mods` masked out of the report while the override key is down.
 * Replacement 0 = emit nothing (a pure mod-suppression / mod-swap rule). Held by
 * the triggering position, so its release retracts the replacement, the added
 * mods, and the suppression together.
 */
struct remappr_key_override {
	uint8_t  trigger;          /* HID usage that triggers the override     */
	uint8_t  trigger_mods;     /* all of these mods must be held           */
	uint8_t  negative_mods;    /* none of these mods may be held           */
	uint8_t  suppressed_mods;  /* mods masked out of the report while on   */
	uint8_t  replacement;      /* HID usage emitted instead (0 = none)     */
	uint8_t  replacement_mods; /* mods asserted with the replacement       */
	uint16_t layers;           /* enabled-layer bitmask (0 = any layer)    */
};

/**
 * A leader sequence (§43.5; external-firmware/external-firmware leader key). After a REMAPPR_BH_LEADER press
 * opens leader capture, the usages of the next presses are matched against each
 * sequence's `usages`; an exact match fires `output` (as a complete tap) and
 * closes leader. `usages` are HID usages (so the same sequence works regardless
 * of which cell maps each key).
 */
struct remappr_leader_seq {
	const uint8_t          *usages;     /* the trigger usage sequence */
	uint8_t                 num_usages;
	struct remappr_behavior output;     /* fired on an exact match    */
};

/**
 * One display-name entry: a human label for a macro or composite, captured from
 * the DT node name at build time. Advisory metadata — the engine never reads it;
 * the encoder emits TBL_NAMES from it so the app shows real DT names ("macro_hi")
 * instead of the synthetic macro_0 / td_3 ids (§24 round-trip). `ref` keys the
 * named pool entry: a macro index for REMAPPR_BH_MACRO, else the composite's
 * sub_index (matching how the decoder keys its ids).
 */
struct remappr_name_entry {
	const char *name; /* DT node name, e.g. "macro_hi"; NULL => skipped */
	uint16_t    ref;  /* macro_index (MACRO) | sub_index (TAP_DANCE/MOD_MORPH) */
	uint8_t     type; /* REMAPPR_BH_MACRO / _TAP_DANCE / _MOD_MORPH */
};

/**
 * The full keymap: `num_layers` × `num_positions` behavior cells (row-major,
 * cell[layer * num_positions + position]) plus combos and timing defaults.
 */
struct remappr_keymap {
	const struct remappr_behavior *cells;
	uint8_t  num_layers;
	uint16_t num_positions;

	const struct remappr_combo *combos;
	uint8_t                     num_combos;

	/* Sub-behaviors referenced by composite cells (mod-morph, §43.3).
	 * NULL when no composite behavior is used. */
	const struct remappr_behavior *subs;
	uint16_t                       num_subs;

	/* Macros referenced by REMAPPR_BH_MACRO cells (§43.5). NULL when none. */
	const struct remappr_macro    *macros;
	uint16_t                       num_macros;

	/* Conditional layers (§44.3 tri-layer). NULL when none. */
	const struct remappr_conditional *conditionals;
	uint8_t                           num_conditionals;

	/* Key overrides (§43.5; external-firmware key_overrides). NULL when none. */
	const struct remappr_key_override *key_overrides;
	uint8_t                            num_key_overrides;

	/* Leader sequences (§43.5). NULL when none. */
	const struct remappr_leader_seq *leaders;
	uint8_t                          num_leaders;

	/* Rotary-encoder bindings (§4a; TBL_ENCODER). NULL when the blob has no
	 * encoder table. Consumed by remappr_engine_encoder(), not the key path. */
	const struct remappr_encoder *encoders;
	uint8_t                       num_encoders;

	/* Slider bindings (slider part design §4b; TBL_SLIDER). NULL when the
	 * blob has no slider table. Consumed by remappr_engine_slider(). */
	const struct remappr_slider_binding *sliders;
	uint8_t                              num_sliders;

	/* Display names for macros + composites (§24 app round-trip). NULL when
	 * the keymap has no named composites; advisory, engine-ignored. */
	const struct remappr_name_entry *names;
	uint16_t                         num_names;

	uint16_t default_tapping_term_ms; /* applied when a cell's is 0 */
	uint16_t release_debounce_ms;     /* defer-release window (§28)  */
	uint16_t press_debounce_ms;       /* eager-press: normally 0     */

	/* Matrix scan-level debounce (§20): consumed by the board glue, not
	 * the engine — pushed into the matrix driver on config activation.
	 * 0 = keep the board's devicetree default. */
	uint16_t matrix_press_debounce_ms;
	uint16_t matrix_release_debounce_ms;

	/* Engine timing defaults (LAYER tail v3, dlen >= 24). 0 = the built-in
	 * behavior (never / firmware default), so an old blob without the tail
	 * keeps today's semantics. */
	uint16_t caps_word_idle_ms;        /* caps-word auto-exits after this idle
					    * gap; 0 = never time out            */
	uint16_t sticky_release_default_ms; /* default one-shot lifetime for a
					    * STICKY_* cell whose own
					    * tapping_term_ms is 0; 0 = never    */
	uint16_t macro_default_wait_ms;    /* inter-step wait when a macro step
					    * specifies none; 0 = no wait        */
	uint16_t macro_default_tap_ms;     /* tap hold-time when a macro step
					    * specifies none; 0 = engine minimum */

	/* Matrix scan poll period (§20): board glue, pushed into the driver on
	 * activation like the matrix debounce above. 0 = keep the devicetree
	 * value. */
	uint16_t matrix_poll_period_ms;
};

/** Look up a cell. Returns NULL for out-of-range indices. */
static inline const struct remappr_behavior *
remappr_keymap_cell(const struct remappr_keymap *km, uint8_t layer,
		    uint16_t position)
{
	if (layer >= km->num_layers || position >= km->num_positions) {
		return NULL;
	}
	return &km->cells[(size_t)layer * km->num_positions + position];
}

/** Look up the @p nth sub-behavior of a composite cell. NULL if out of range. */
static inline const struct remappr_behavior *
remappr_keymap_sub(const struct remappr_keymap *km,
		   const struct remappr_behavior *bh, uint8_t nth)
{
	uint32_t idx;

	if (km->subs == NULL || nth >= bh->sub_count) {
		return NULL;
	}
	idx = (uint32_t)bh->sub_index + nth;
	if (idx >= km->num_subs) {
		return NULL;
	}
	return &km->subs[idx];
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BEHAVIOR_TABLE_H_ */
