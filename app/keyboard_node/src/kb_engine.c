/*
 * Remappr keyboard_node — engine keymap assembly.
 *
 * Split from main.c (see kb_internal.h). Builds the behavior engine's keymap and
 * brings the engine up: it lowers each board DT layer's `actions` token stream +
 * the &multitap_/&modswap_/&macro_/&type composites (keymap-dsl §5.2/§5.5) into
 * the engine cell grid + sub/macro pools via the pure lib/keymap_parse, prefers
 * the app-pushed stored blob over the built-in fallback (so the board always
 * types, §24), then registers the action sinks. The compile-time BUILD_ASSERTs
 * pin the DT vocabulary (RBH_, RO_, ...) to the engine enums. The engine instance
 * + its cell grid (engine, eng_cells) are defined in main.c and reached through
 * the internal header; this file fills them.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <zephyr/input/input_hid.h>      /* input_to_hid_code: no-DT-layers default labels */
#include <dt-bindings/remappr/layout.h>   /* REMAPPR_PLACE_* token discriminators */
#include <dt-bindings/remappr/behavior.h> /* RBH_* action behavior-type mirrors */
#include <dt-bindings/remappr/actions.h>  /* RO_/RMS_/RL_/RMAC_ value mirrors */
#include <remappr/keymap_parse.h>         /* act/comp tokens, map_action, build_composites */
#include <remappr/behavior.h>
#include <remappr/host_link.h>            /* register built-in transports with the arbiter */
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h>
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* ---- §5.2-B base-layer persistence --------------------------------------
 *
 * &setbasesaved is "switch the base layer AND remember it". The engine applies
 * the switch and calls a sink to record it; that sink was never registered, so
 * the behavior was indistinguishable from a plain &setbase — the user's choice
 * died at the next reboot. One byte in the settings store closes it, on the
 * same backend the radio bond and control-auth bonds already use.
 *
 * Without CONFIG_SETTINGS (a board with no storage partition) both halves
 * compile to no-ops and the behavior degrades exactly as it did before.
 */
#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

#define KB_SETTINGS_SUBTREE "remappr/kb"
#define KB_BASE_LAYER_KEY   KB_SETTINGS_SUBTREE "/base_layer"

/* §5.2-E unicode input method: which host input method a &unicode key types
 * with is a property of the HOST, not of the board or the keymap — the same
 * node moved between a Linux and a macOS machine needs a different sequence.
 * So it is a persisted device setting, set over the control plane, on the same
 * backend as the base layer above. */
#define KB_UNICODE_MODE_KEY KB_SETTINGS_SUBTREE "/unicode_mode"

/* Both bytes are read in ONE subtree scan at boot (each scan walks the whole
 * settings partition) and cached here, so a COMMIT can re-apply the saved base
 * layer without touching flash. 0xFF = nothing stored. The persist setters keep
 * the cache current; everything runs on the run-loop thread. */
static uint8_t kb_saved_base_layer = 0xFFU;
static uint8_t kb_saved_unicode_mode = 0xFFU;
static bool kb_settings_loaded;

static int kb_settings_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			       void *cb_arg, void *param)
{
	uint8_t *out;

	ARG_UNUSED(param);
	if (settings_name_steq(key, "base_layer", NULL)) {
		out = &kb_saved_base_layer;
	} else if (settings_name_steq(key, "unicode_mode", NULL)) {
		out = &kb_saved_unicode_mode;
	} else {
		return 0; /* not ours: skip, keep scanning */
	}
	if (len != sizeof(*out)) {
		return 0; /* wrong-sized record: ignore it, keep the default */
	}
	if (read_cb(cb_arg, out, sizeof(*out)) != (ssize_t)sizeof(*out)) {
		*out = 0xFFU;
	}
	return 0;
}

static void kb_settings_load(void)
{
	if (kb_settings_loaded) {
		return;
	}
	kb_settings_loaded = true;
	(void)settings_subsys_init();
	(void)settings_load_subtree_direct(KB_SETTINGS_SUBTREE, kb_settings_load_cb,
					   NULL);
}

void kb_base_layer_persist(void *user, uint8_t base_layer)
{
	ARG_UNUSED(user);

	if (base_layer == kb_saved_base_layer) {
		return; /* every &to_saved press lands here; flash only on a change */
	}

	int rc = settings_save_one(KB_BASE_LAYER_KEY, &base_layer,
				   sizeof(base_layer));

	if (rc != 0) {
		LOG_WRN("Base layer %u not persisted (%d)", base_layer, rc);
	} else {
		kb_saved_base_layer = base_layer;
		LOG_INF("Base layer %u persisted", base_layer);
	}
}

void kb_unicode_mode_persist(uint8_t mode)
{
	int rc = settings_save_one(KB_UNICODE_MODE_KEY, &mode, sizeof(mode));

	if (rc != 0) {
		LOG_WRN("Unicode mode %u not persisted (%d)", mode, rc);
	} else {
		kb_saved_unicode_mode = mode;
		LOG_INF("Unicode mode %u persisted", mode);
	}
}

void kb_unicode_mode_restore(struct remappr_engine *e)
{
	kb_settings_load();
	if (kb_saved_unicode_mode == 0xFFU) {
		return; /* nothing stored — stay on REMAPPR_UNICODE_NONE */
	}
	remappr_engine_set_unicode_mode(e, (enum remappr_unicode_mode)kb_saved_unicode_mode);
	LOG_INF("Unicode mode %u restored", kb_saved_unicode_mode);
}

void kb_base_layer_restore(struct remappr_engine *e)
{
	kb_settings_load();
	if (kb_saved_base_layer == 0xFFU) {
		return; /* nothing stored — keep the keymap's own base layer */
	}
	/* A stored layer outside the loaded keymap (the config shrank since) is
	 * refused by the engine; keep the keymap default rather than a dead base. */
	if (!remappr_engine_set_base_layer(e, kb_saved_base_layer)) {
		LOG_WRN("Stored base layer %u is outside this keymap; ignoring",
			kb_saved_base_layer);
		return;
	}
	LOG_INF("Base layer %u restored", kb_saved_base_layer);
}
#else
void kb_base_layer_persist(void *user, uint8_t base_layer)
{
	ARG_UNUSED(user);
	ARG_UNUSED(base_layer);
}

void kb_base_layer_restore(struct remappr_engine *e)
{
	ARG_UNUSED(e);
}

void kb_unicode_mode_persist(uint8_t mode)
{
	ARG_UNUSED(mode); /* no storage: the mode holds until reboot */
}

void kb_unicode_mode_restore(struct remappr_engine *e)
{
	ARG_UNUSED(e);
}
#endif /* CONFIG_SETTINGS */

/* Composite actions (keymap-dsl §5.5): &multitap_/&modswap_ fill the engine
 * subs[] pool, &macro_ fills macros[]/macro_steps[]. Counts + pool caps are
 * computed exactly from the DT (+1 keeps an array non-zero-length when its
 * category is unused). DT_FOREACH_STATUS_OKAY enumerates by compatible. */
#define KB_COMP_ADD_ONE(node) +1
#define KB_COMP_SUBS_MT(node) + DT_PROP_LEN(node, steps)
#define KB_COMP_SUBS_MS(node) + 2
#define KB_COMP_MSTEPS(node)  + DT_PROP_LEN(node, steps)
/* &type (keymap-dsl §5.2-D): expands to a macro of up to 3 steps per glyph (a
 * Shift PRESS + TAP + RELEASE); sizeof the DT string literal = length + 1, a
 * safe upper bound for the step pool. */
#define KB_COMP_TYPE_MSTEPS(node) + (3 * (int)sizeof(DT_PROP(node, text)))
#define KB_NUM_COMPOSITES ( \
	0 DT_FOREACH_STATUS_OKAY(remappr_multitap, KB_COMP_ADD_ONE) \
	DT_FOREACH_STATUS_OKAY(remappr_modswap, KB_COMP_ADD_ONE) \
	DT_FOREACH_STATUS_OKAY(remappr_macro, KB_COMP_ADD_ONE) \
	DT_FOREACH_STATUS_OKAY(remappr_type, KB_COMP_ADD_ONE))
#define KB_NUM_MACROS \
	(0 DT_FOREACH_STATUS_OKAY(remappr_macro, KB_COMP_ADD_ONE) \
	DT_FOREACH_STATUS_OKAY(remappr_type, KB_COMP_ADD_ONE))
#define KB_SUBS_CAP (1 \
	DT_FOREACH_STATUS_OKAY(remappr_multitap, KB_COMP_SUBS_MT) \
	DT_FOREACH_STATUS_OKAY(remappr_modswap, KB_COMP_SUBS_MS))
#define KB_MSTEPS_CAP \
	(1 DT_FOREACH_STATUS_OKAY(remappr_macro, KB_COMP_MSTEPS) \
	DT_FOREACH_STATUS_OKAY(remappr_type, KB_COMP_TYPE_MSTEPS))
#define KB_MACROS_CAP (KB_NUM_MACROS + 1)

static struct remappr_keymap eng_keymap;
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Personality the output adapter resolves actions for. The boot path sets it
 * from the resolved role before engine_setup() so recovery labels the adapter
 * RECOVERY (not the app default) and the safe blob's verbs route correctly
 * through remappr_personality_can_emit(). */
enum remappr_personality kb_adapter_personality =
	REMAPPR_PERSONALITY_KEYBOARD_NODE;
#endif

/* ---- Keymap layers from `actions` (keymap-dsl §5.2/§5.4) ------------------
 *
 * Each layer_* child of the keymap node carries an `actions` phandle-array — one
 * action token per engine position. A token's bh-type (RBH_*, asserted equal to
 * REMAPPR_BH_*) becomes the cell type; its param cells fill tap/hold per the
 * §5.2 field semantics. layout assembles eng_cells[layer*positions + pos];
 * undefined layers (< max-layers, no node) stay transparent (&pass). */

/* RBH_* (devicetree) must equal REMAPPR_BH_* (engine) — one vocabulary (§0.5). */
BUILD_ASSERT(RBH_NONE == REMAPPR_BH_NONE && RBH_TRANS == REMAPPR_BH_TRANS &&
		     RBH_KEY == REMAPPR_BH_KEY &&
		     RBH_MOD_TAP == REMAPPR_BH_MOD_TAP &&
		     RBH_LAYER_TAP == REMAPPR_BH_LAYER_TAP &&
		     RBH_MOMENTARY == REMAPPR_BH_MOMENTARY &&
		     RBH_TO == REMAPPR_BH_TO &&
		     RBH_STICKY_MOD == REMAPPR_BH_STICKY_MOD &&
		     RBH_STICKY_LAYER == REMAPPR_BH_STICKY_LAYER &&
		     RBH_TOGGLE_LAYER == REMAPPR_BH_TOGGLE_LAYER &&
		     RBH_KEY_TOGGLE == REMAPPR_BH_KEY_TOGGLE &&
		     RBH_KEY_REPEAT == REMAPPR_BH_KEY_REPEAT &&
		     RBH_CAPS_WORD == REMAPPR_BH_CAPS_WORD &&
		     RBH_SYSTEM == REMAPPR_BH_SYSTEM &&
		     RBH_AUTO_SHIFT == REMAPPR_BH_AUTO_SHIFT &&
		     RBH_LEADER == REMAPPR_BH_LEADER &&
		     RBH_MOUSE == REMAPPR_BH_MOUSE &&
		     RBH_OUTPUT == REMAPPR_BH_OUTPUT &&
		     RBH_LIGHTING == REMAPPR_BH_LIGHTING &&
		     RBH_KEY_MODS == REMAPPR_BH_KEY_MODS &&
		     RBH_ALT_REPEAT == REMAPPR_BH_ALT_REPEAT &&
		     RBH_LAYER_MOD == REMAPPR_BH_LAYER_MOD &&
		     RBH_TAP_TOGGLE == REMAPPR_BH_LAYER_TAP_TOGGLE &&
		     RBH_LAYER_LOCK == REMAPPR_BH_LAYER_LOCK &&
		     RBH_TO_SAVED == REMAPPR_BH_TO_SAVED &&
		     RBH_GUI_LOCK == REMAPPR_BH_GUI_LOCK &&
		     RBH_SECURE == REMAPPR_BH_SECURE &&
		     RBH_TUNE_TERM == REMAPPR_BH_TUNE_TERM &&
		     RBH_UNICODE == REMAPPR_BH_UNICODE &&
		     RBH_AUTOCORRECT == REMAPPR_BH_AUTOCORRECT &&
		     RBH_AUTO_LAYER == REMAPPR_BH_AUTO_LAYER &&
		     RBH_MACRO_RECORD == REMAPPR_BH_MACRO_RECORD &&
		     RBH_MACRO_PLAY == REMAPPR_BH_MACRO_PLAY &&
		     RBH_PERIPHERAL == REMAPPR_BH_PERIPHERAL &&
		     RBH_CONSUMER == REMAPPR_BH_CONSUMER &&
		     RBH_SYS_CTRL == REMAPPR_BH_SYS_CTRL &&
		     RBH_STICKY_KEY == REMAPPR_BH_STICKY_KEY,
	     "RBH_* (dt-bindings) must mirror enum remappr_behavior_type");

/* §5.2-F/G/H + §5.5: the action VALUE mirrors (dt-bindings/remappr/actions.h)
 * must equal their C enums so devicetree, the blob and the engine share one
 * vocabulary (keymap-dsl §0.5). */
BUILD_ASSERT(RO_USB == REMAPPR_OUT_USB && RO_BLE == REMAPPR_OUT_BLE &&
		     RO_TOGGLE == REMAPPR_OUT_TOGGLE && RO_NONE == REMAPPR_OUT_NONE &&
		     RO_BT_CLEAR == REMAPPR_OUT_BT_CLEAR &&
		     RO_BT_NEXT == REMAPPR_OUT_BT_NEXT &&
		     RO_BT_PREV == REMAPPR_OUT_BT_PREV &&
		     RO_BT_DISCONNECT == REMAPPR_OUT_BT_DISCONNECT,
	     "RO_* must mirror enum remappr_output_action");
BUILD_ASSERT(RMS_KEY == REMAPPR_MOUSE_KEY && RMS_MOVE == REMAPPR_MOUSE_MOVE &&
		     RMS_SCROLL == REMAPPR_MOUSE_SCROLL &&
		     RMS_DRAGSCROLL == REMAPPR_MOUSE_DRAGSCROLL &&
		     RMB_LEFT == REMAPPR_MBTN_LEFT && RMB_RIGHT == REMAPPR_MBTN_RIGHT &&
		     RMB_MIDDLE == REMAPPR_MBTN_MIDDLE && RMB_MB4 == REMAPPR_MBTN_MB4 &&
		     RMB_MB5 == REMAPPR_MBTN_MB5 &&
		     RMD_UP == REMAPPR_MDIR_UP && RMD_DOWN == REMAPPR_MDIR_DOWN &&
		     RMD_LEFT == REMAPPR_MDIR_LEFT && RMD_RIGHT == REMAPPR_MDIR_RIGHT,
	     "RMS_/RMB_/RMD_ must mirror the mouse enums");
BUILD_ASSERT(RL_TOGGLE == REMAPPR_LIGHT_TOGGLE && RL_COLOR == REMAPPR_LIGHT_COLOR &&
		     RL_SET == REMAPPR_LIGHT_SET &&
		     RLT_UNDERGLOW == REMAPPR_LIGHT_UNDERGLOW &&
		     RLT_BACKLIGHT == REMAPPR_LIGHT_BACKLIGHT &&
		     RLT_PER_KEY == REMAPPR_LIGHT_PER_KEY &&
		     RLT_INDICATOR == REMAPPR_LIGHT_INDICATOR,
	     "RL_/RLT_ must mirror the lighting enums");
BUILD_ASSERT(RMAC_TAP == REMAPPR_MACRO_TAP && RMAC_PRESS == REMAPPR_MACRO_PRESS &&
		     RMAC_RELEASE == REMAPPR_MACRO_RELEASE &&
		     RMAC_WAIT == REMAPPR_MACRO_WAIT,
	     "RMAC_* must mirror enum remappr_macro_op");

/* DSL-only granular tokens (§5.2-F/G/I) carry no engine mirror — keymap_parse
 * lowers each to a canonical REMAPPR_BH_* — so just pin them to the reserved
 * high band, distinct from every real RBH_* (== enum remappr_behavior_type). */
BUILD_ASSERT(RBH_LEADER < RBH_DSL_BASE,
	     "real RBH_* must stay below the DSL pseudo band");
BUILD_ASSERT(RBH_MOUSE_BTN >= RBH_DSL_BASE && RBH_MOUSE_MOVE >= RBH_DSL_BASE &&
		     RBH_MOUSE_SCROLL >= RBH_DSL_BASE &&
		     RBH_BACKLIGHT >= RBH_DSL_BASE && RBH_LEDMATRIX >= RBH_DSL_BASE &&
		     RBH_SOFTOFF >= RBH_DSL_BASE && RBH_EXTPOWER >= RBH_DSL_BASE &&
		     RBH_CLEARSTORAGE >= RBH_DSL_BASE && RBH_DEBUG >= RBH_DSL_BASE &&
		     RBH_NKRO >= RBH_DSL_BASE && RBH_SWAPKEYS >= RBH_DSL_BASE &&
		     RBH_DRAGSCROLL >= RBH_DSL_BASE && RBH_ENCODER >= RBH_DSL_BASE &&
		     RBH_DIPSWITCH >= RBH_DSL_BASE && RBH_HAPTIC >= RBH_DSL_BASE &&
		     RBH_AUDIO >= RBH_DSL_BASE && RBH_JOYSTICK >= RBH_DSL_BASE &&
		     RBH_MIDI >= RBH_DSL_BASE && RBH_STENO >= RBH_DSL_BASE &&
		     RBH_SEQUENCER >= RBH_DSL_BASE && RBH_WPM >= RBH_DSL_BASE &&
		     RBH_RAWHID >= RBH_DSL_BASE && RBH_INDICATOR >= RBH_DSL_BASE,
	     "DSL pseudo-tokens must sit in the >= RBH_DSL_BASE band");

/* §5.2-I lock-action value mirror (actions.h). The RK_SYS_* mirrors live in
 * keys.h (DT-overlay vocabulary); the &extpower/&nkro/… sugar names them by C
 * enum directly in keymap_parse, so they cannot drift. */
BUILD_ASSERT(RLK_OFF == REMAPPR_LOCK_OFF && RLK_ON == REMAPPR_LOCK_ON &&
		     RLK_TOGGLE == REMAPPR_LOCK_TOGGLE,
	     "RLK_* must mirror enum remappr_lock_action");

#if KB_NUM_LAYER_NODES > 0

/* Build one remappr_act_tok (lib/keymap_parse) from an action phandle: bh-type,
 * up to two params, optional tap-hold tuning (§5.6), positional-hold trigger list
 * (§28) and the DT_DEP_ORD that links a composite reference
 * (&macro_/&multitap_/&modswap_) to its built pool entry. */
#define KB_ACT_TOK(node, prop, idx) { \
	.type = (uint8_t)DT_PROP(DT_PHANDLE_BY_IDX(node, prop, idx), bh_type), \
	.p0 = COND_CODE_1(DT_PHA_HAS_CELL_AT_IDX(node, prop, idx, param0), \
			  (DT_PHA_BY_IDX(node, prop, idx, param0)), (0)), \
	.p1 = COND_CODE_1(DT_PHA_HAS_CELL_AT_IDX(node, prop, idx, param1), \
			  (DT_PHA_BY_IDX(node, prop, idx, param1)), (0)), \
	.term_ms = DT_PROP_OR(DT_PHANDLE_BY_IDX(node, prop, idx), term_ms, 0), \
	.quick_tap_ms = \
		DT_PROP_OR(DT_PHANDLE_BY_IDX(node, prop, idx), quick_tap_ms, 0), \
	.prior_idle_ms = \
		DT_PROP_OR(DT_PHANDLE_BY_IDX(node, prop, idx), prior_idle_ms, 0), \
	.flavor = (uint8_t)DT_ENUM_IDX_OR(DT_PHANDLE_BY_IDX(node, prop, idx), \
					  flavor, 0), \
	.trigger_positions = COND_CODE_1( \
		DT_NODE_HAS_PROP(DT_PHANDLE_BY_IDX(node, prop, idx), \
				 hold_trigger_key_positions), \
		((const uint16_t[])DT_PROP(DT_PHANDLE_BY_IDX(node, prop, idx), \
					  hold_trigger_key_positions)), \
		(NULL)), \
	.num_trigger_positions = DT_PROP_LEN_OR( \
		DT_PHANDLE_BY_IDX(node, prop, idx), hold_trigger_key_positions, 0), \
	.hue = DT_PROP_OR(DT_PHANDLE_BY_IDX(node, prop, idx), hue, 0), \
	.sat = DT_PROP_OR(DT_PHANDLE_BY_IDX(node, prop, idx), sat, 0), \
	.val = DT_PROP_OR(DT_PHANDLE_BY_IDX(node, prop, idx), val, 0), \
	.ref_ord = DT_DEP_ORD(DT_PHANDLE_BY_IDX(node, prop, idx)), \
},

struct layer_def {
	uint8_t                       index;
	const struct remappr_act_tok *toks;
	uint16_t                      ntoks;
};

/* Each layer's tokens live in their own file-static compound-literal array. */
#define KB_LAYER_DEF(child) { \
	.index = DT_PROP(child, index), \
	.toks = (const struct remappr_act_tok[]){ \
		DT_FOREACH_PROP_ELEM(child, actions, KB_ACT_TOK) }, \
	.ntoks = DT_PROP_LEN(child, actions), \
},

static const struct layer_def kb_layers[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(KB_KEYMAP_NODE, KB_LAYER_DEF)
};

/* One action per position; index within the compiled capacity. */
#define KB_LAYER_ASSERT(child) \
	BUILD_ASSERT(DT_PROP_LEN(child, actions) == KB_DT_POSITIONS, \
		     "remappr,keymap-layer: actions count must equal positions"); \
	BUILD_ASSERT(DT_PROP(child, index) < KB_MAX_LAYERS, \
		     "remappr,keymap-layer: index must be < max-layers");
DT_FOREACH_CHILD_STATUS_OKAY(KB_KEYMAP_NODE, KB_LAYER_ASSERT)

/* ---- Composite actions (keymap-dsl §5.5) --------------------------------
 *
 * &multitap_/&modswap_ become engine subs[] (tap-dance / mod-morph); &macro_
 * becomes a macros[]/macro_steps[] entry. Each composite node is enumerated by
 * compatible and keyed by DT_DEP_ORD into a remappr_comp_def array; at boot
 * remappr_build_composites() lays them into the pools and records each one's
 * resolved offset, and remappr_fill_composite() patches a referencing cell. */
#if KB_NUM_COMPOSITES > 0

#define KB_COMP_MUSAGE(node, prop, idx) DT_PHA_BY_IDX(node, prop, idx, param0),

/* Per-step macro op (§5.5): a bare &key step has no `macro-op` => TAP. */
#define KB_COMP_MOP(node, prop, idx) \
	(uint8_t)DT_PROP_OR(DT_PHANDLE_BY_IDX(node, prop, idx), macro_op, 0),

#define KB_COMP_MULTITAP(node) { \
	.ord = DT_DEP_ORD(node), .type = RBH_TAP_DANCE, .name = DT_NODE_FULL_NAME(node), \
	.subs = (const struct remappr_act_tok[]){ \
		DT_FOREACH_PROP_ELEM(node, steps, KB_ACT_TOK) }, \
	.nsubs = DT_PROP_LEN(node, steps), \
},
#define KB_COMP_MODSWAP(node) { \
	.ord = DT_DEP_ORD(node), .type = RBH_MOD_MORPH, .mods = DT_PROP(node, mods), \
	.name = DT_NODE_FULL_NAME(node), \
	.subs = (const struct remappr_act_tok[]){ \
		KB_ACT_TOK(node, normal, 0) KB_ACT_TOK(node, swapped, 0) }, \
	.nsubs = 2, \
},
#define KB_COMP_MACRO(node) { \
	.ord = DT_DEP_ORD(node), .type = RBH_MACRO, .name = DT_NODE_FULL_NAME(node), \
	.musages = (const uint16_t[]){ \
		DT_FOREACH_PROP_ELEM(node, steps, KB_COMP_MUSAGE) }, \
	.nmusages = DT_PROP_LEN(node, steps), \
	.mops = (const uint8_t[]){ \
		DT_FOREACH_PROP_ELEM(node, steps, KB_COMP_MOP) }, \
},
/* &type (§5.2-D): a literal that build_composites expands into TAP steps. */
#define KB_COMP_TYPE(node) { \
	.ord = DT_DEP_ORD(node), .type = RBH_MACRO, .text = DT_PROP(node, text), \
	.name = DT_NODE_FULL_NAME(node), \
},

static const struct remappr_comp_def kb_comp_defs[] = {
	DT_FOREACH_STATUS_OKAY(remappr_multitap, KB_COMP_MULTITAP)
	DT_FOREACH_STATUS_OKAY(remappr_modswap, KB_COMP_MODSWAP)
	DT_FOREACH_STATUS_OKAY(remappr_macro, KB_COMP_MACRO)
	DT_FOREACH_STATUS_OKAY(remappr_type, KB_COMP_TYPE)
};

/* Engine pools filled from the composites (exact-sized + 1, see the caps). */
static struct remappr_behavior   eng_subs[KB_SUBS_CAP];
static struct remappr_macro      eng_macros[KB_MACROS_CAP];
static struct remappr_macro_step eng_macro_steps[KB_MSTEPS_CAP];

/* Per-composite resolved offset, keyed by ord (filled at boot by
 * remappr_build_composites(), then used by remappr_fill_composite()). */
static struct remappr_comp_res kb_comp_res[KB_NUM_COMPOSITES];
static uint16_t                kb_num_subs;
static uint16_t                kb_num_macros;

/* §24: per-composite DT display names, indexed 1:1 with kb_comp_defs[] (and so
 * with kb_comp_res[]). Fed to the keymap so the encoder emits TBL_NAMES. */
static struct remappr_name_entry eng_names[KB_NUM_COMPOSITES];

#endif /* KB_NUM_COMPOSITES > 0 */

#endif /* KB_NUM_LAYER_NODES > 0 */

/* Per-position engine state for the positions this image can see. */
static struct remappr_pos_state eng_pos[KB_ENGINE_POSITIONS];
BUILD_ASSERT(KB_ENGINE_POSITIONS <= REMAPPR_BEHAVIOR_POSITIONS_MAX,
	     "the board has more positions than CONFIG_REMAPPR_BEHAVIOR_POSITIONS_MAX");

void engine_setup(void)
{
	/* Resolve the physical layout (keymap-dsl §6) from the `placement` token
	 * stream into keymap[] geometry, before any GET_KEY_LAYOUT request. */
	layout_build();

	/* Seed every cell transparent so undefined layers fall through (§5.4). */
	for (size_t i = 0; i < ARRAY_SIZE(eng_cells); i++) {
		eng_cells[i] = (struct remappr_behavior){ .type = REMAPPR_BH_TRANS };
	}

#if KB_NUM_LAYER_NODES > 0
#if KB_NUM_COMPOSITES > 0
	/* Build the composite pools first so layer cells can resolve their refs. */
	const struct remappr_comp_pools comp_pools = {
		.subs = eng_subs,
		.subs_cap = ARRAY_SIZE(eng_subs),
		.macros = eng_macros,
		.macros_cap = ARRAY_SIZE(eng_macros),
		.steps = eng_macro_steps,
		.steps_cap = ARRAY_SIZE(eng_macro_steps),
	};

	remappr_build_composites(kb_comp_defs, ARRAY_SIZE(kb_comp_defs), &comp_pools,
				 kb_comp_res, &kb_num_subs, &kb_num_macros);

	/* §24: capture each composite's DT node name into the keymap names table
	 * (res[i] pairs with defs[i] by construction). `ref` keys the macro index
	 * for a macro, else the composite's sub_index — exactly how the decoder
	 * keys its macro_N / td_N / mm_N ids. */
	for (size_t i = 0; i < ARRAY_SIZE(kb_comp_defs); i++) {
		const struct remappr_comp_res *r = &kb_comp_res[i];

		eng_names[i].name = kb_comp_defs[i].name;
		eng_names[i].type = r->type;
		eng_names[i].ref =
			(r->type == RBH_MACRO) ? r->macro_index : r->sub_index;
	}
#endif

	/* Assemble the DT-defined layers (keymap-dsl §5.2) into the cell grid. */
	for (size_t l = 0; l < ARRAY_SIZE(kb_layers); l++) {
		const struct layer_def *L = &kb_layers[l];
		size_t base = (size_t)L->index * KB_NUM_POSITIONS;

		for (uint16_t pos = 0; pos < L->ntoks && pos < KB_NUM_POSITIONS;
		     pos++) {
			struct remappr_behavior b = remappr_map_action(&L->toks[pos]);

			if (remappr_is_composite(b.type)) {
#if KB_NUM_COMPOSITES > 0
				remappr_fill_composite(&b, L->toks[pos].ref_ord,
						       kb_comp_res,
						       ARRAY_SIZE(kb_comp_res));
#endif
			}
			eng_cells[base + pos] = b;
		}
	}
	/* Extra-input nodes sit past the layers' actions: on the base layer each
	 * types its own label until the config binds it. */
	for (size_t i = KB_DT_POSITIONS; i < KB_NUM_POSITIONS; i++) {
		int16_t hid = input_to_hid_code(keymap[i].input_code);

		eng_cells[i].type = REMAPPR_BH_KEY;
		eng_cells[i].tap = (hid > 0) ? (uint8_t)hid : 0U;
	}
#else
	/* No DT layers: each key types its own label so the board always types
	 * (§24). Headless boards land here too. */
	for (size_t i = 0; i < KB_NUM_POSITIONS; i++) {
		int16_t hid = input_to_hid_code(keymap[i].input_code);

		eng_cells[i].type = REMAPPR_BH_KEY;
		eng_cells[i].tap = (hid > 0) ? (uint8_t)hid : 0U;
	}
#endif
	eng_keymap.cells = eng_cells;
	eng_keymap.num_layers = KB_MAX_LAYERS;
	eng_keymap.num_positions = KB_NUM_POSITIONS;
	eng_keymap.default_tapping_term_ms = 200;
	/* §28 defer-release. A remappr,kbd-matrix already debounces each release
	 * itself; the engine's own window on top only added latency to every key.
	 * Other inputs (gpio-keys debounce in their driver too, but not all of
	 * them) keep the 5 ms default. A pushed config sets its own value. */
	eng_keymap.release_debounce_ms = IS_ENABLED(CONFIG_REMAPPR_KBD_MATRIX) ? 0U : 5U;
#if KB_NUM_LAYER_NODES > 0 && KB_NUM_COMPOSITES > 0
	/* Composite (§5.5) sub-behavior + macro pools, built above. */
	eng_keymap.subs = eng_subs;
	eng_keymap.num_subs = kb_num_subs;
	eng_keymap.macros = eng_macros;
	eng_keymap.num_macros = kb_num_macros;
	eng_keymap.names = eng_names;
	eng_keymap.num_names = ARRAY_SIZE(kb_comp_defs);
#endif

	/* Prefer the app-pushed config in flash; fall back to the built-in
	 * keymap so the keyboard always types (§24). */
	const struct remappr_keymap *stored = load_stored_config();

	remappr_engine_set_positions(&engine, eng_pos, ARRAY_SIZE(eng_pos));

	if (stored != NULL) {
		LOG_INF("Loaded stored config (keymap from flash)");
		remappr_engine_init(&engine, stored, engine_report, NULL);
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
		/* §5.2-E: AFTER the init, which memsets the engine. Binding during
		 * the config load (where every other table is decoded) left the
		 * dictionary pointer and the enable flag zeroed a moment later, so a
		 * stored dictionary silently never reached the matcher. */
		kb_bind_active_autocorrect();
#endif
	} else {
		LOG_INF("No stored config; using built-in keymap");
		remappr_engine_init(&engine, &eng_keymap, engine_report, NULL);
		/* §24: materialize the built-in keymap into the store so the app can
		 * read + round-trip it (a fresh node otherwise looks empty and a save
		 * would clobber the real keys). Store-only; the engine already runs the
		 * identical eng_keymap above, so this does not re-activate. */
		kb_seed_builtin_config(&eng_keymap);
	}

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* §F opt-in: the adapter registers the discrete sinks (system/mouse/output/
	 * lighting), routing each through the action resolver + personality gate.
	 * It REPLACES engine_register_sinks() so exactly one path registers — no
	 * double-emit. The keyboard bitmap path (engine_report) is unchanged. */
	remappr_personality_adapter_init(&engine, kb_adapter_personality,
					 adapter_route, NULL);
#else
	engine_register_sinks();
#endif
	/* Registered on BOTH paths for the same reason as the base-layer sink below:
	 * system control is not one of the discrete ACTION sinks the adapter
	 * replaces (there is no system-control action kind), so without this a
	 * &syscontrol key is silently inert on an adapter build. */
	kb_register_sysctrl_sink();
	kb_register_peripheral_sink(); /* &haptic; same reason as the sysctrl sink */

	/* §5.2-B base-layer persistence. Registered on BOTH paths: the personality
	 * adapter replaces the discrete ACTION sinks, and this is not one of them —
	 * &setbasesaved is a layer operation the engine applies itself, and this sink
	 * only records the result. Without it the behavior silently degrades to a
	 * plain &setbase: the layer switches and the choice is gone on the next boot.
	 * Restore runs before this, so the stored layer is the engine's start state. */
	kb_base_layer_restore(&engine);
	kb_unicode_mode_restore(&engine);
	remappr_engine_set_base_persist_cb(&engine, kb_base_layer_persist, NULL);

	/* Register the compiled-in USB/BLE/radio transports with the host-link
	 * arbiter (engine_report / remappr_host_link_consumer drive it). A no-op on
	 * a follower build, which forwards upstream instead of driving a local
	 * host. */
	remappr_host_link_register_builtins();
}

const struct remappr_keymap *kb_builtin_keymap(void)
{
	return &eng_keymap;
}

#endif /* CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
