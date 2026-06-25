/*
 * Remappr Firmware — keyboard_node entry point.
 *
 * M1: hand-wired matrix (remappr_proto_matrix shield) -> Zephyr input subsystem
 * -> config-driven keymap -> USB keyboard. "It types."
 *
 * M2: the behavior engine (lib/behavior) now sits between the input callback
 * and the HID report builder. Raw key events are posted by physical position
 * into the engine; the engine applies the §28 pipeline (debounce, combos,
 * tap-hold, sticky, layers, keymap) and emits settled HID keyboard states,
 * which this file forwards to the HID interface. The keymap is config-driven,
 * not hardcoded: geometry + layers come from the board's `remappr,keymap`
 * devicetree node (keymap-dsl, per-board overlay), and a stored RMBC config
 * blob overrides them at boot (load_stored_config) — there is no fixed keymap
 * baked into this file.
 *
 * On boards without the HID path (e.g. native_sim, which has no USB controller
 * and no shield), this compiles down to the boot log only — keeping the CI
 * smoke build/run green.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_node, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID)

#include <remappr/hid.h>

#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h>
#endif

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_mode.h>
#include <remappr/safe_blob.h>
/* Recovery verdict, set by the boot path's pipelines phase (§G): read by
 * load_stored_config() to load the compiled-in safe blob instead of the suspect
 * stored config, and by the run loop to keep recovery sticky (no auto mark-good
 * until a host commits a new config or the device is power-cycled). */
bool kb_safe_mode; /* owned here (boot resolves it); read by kb_config + run loop */
#endif

#include <zephyr/input/input.h>
#include <zephyr/input/input_hid.h>
#include <zephyr/usb/class/hid.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/byteorder.h>
#include <dt-bindings/remappr/layout.h>   /* REMAPPR_PLACE_* token discriminators */
#include <dt-bindings/remappr/behavior.h> /* RBH_* action behavior-type mirrors */
#include <dt-bindings/remappr/actions.h>  /* RO_ RMS_ RL_ RMAC_ value mirrors */
#include <remappr/keymap_parse.h>         /* pure parser: layout/actions/composites */

#include "kb_internal.h"                  /* keymap[], code_to_position, DT geometry macros */

/* Onboard link-status LED, mirroring the dongle (app/dongle/src/led.c): a
 * k_timer blinks LD1 (~1 Hz) while the radio link is down — which doubles as a
 * "powered, alive" sign — and holds it solid once the link is up. Guarded so
 * boards without the alias (native_sim) still build. */
#if DT_NODE_EXISTS(DT_ALIAS(led0))
static const struct gpio_dt_spec status_led_link =
	GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#define HAVE_LINK_LED 1
#endif

#define LINK_BLINK_PERIOD_MS CONFIG_REMAPPR_KB_LINK_BLINK_MS

#ifdef HAVE_LINK_LED
/* Runs in the timer ISR; remappr_radio_ready() is a tearing-free read and nRF
 * GPIO writes are register-direct, so both are ISR-safe (as on the dongle). */
static void status_led_expiry(struct k_timer *t)
{
	ARG_UNUSED(t);

	bool linked = false;

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	linked = remappr_radio_ready();
#endif
	if (gpio_is_ready_dt(&status_led_link)) {
		if (linked) {
			(void)gpio_pin_set_dt(&status_led_link, 1); /* solid */
		} else {
			(void)gpio_pin_toggle_dt(&status_led_link); /* blink */
		}
	}
}

K_TIMER_DEFINE(status_led_timer, status_led_expiry, NULL);
#endif /* HAVE_LINK_LED */

static void status_leds_init(void)
{
#ifdef HAVE_LINK_LED
	if (gpio_is_ready_dt(&status_led_link)) {
		(void)gpio_pin_configure_dt(&status_led_link,
					    GPIO_OUTPUT_INACTIVE);
		k_timer_start(&status_led_timer, K_MSEC(LINK_BLINK_PERIOD_MS),
			      K_MSEC(LINK_BLINK_PERIOD_MS));
	}
#endif
}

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

#if defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h>
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h> /* run-loop active-layer follow + kb_rgb_boot_seed effect */
#endif

/* Built-in fallback keymap: position -> plain KEY behavior. Used when no valid
 * stored config is present — the keyboard always types (§24). */
struct remappr_behavior eng_cells[KB_MAX_LAYERS * KB_NUM_POSITIONS]; /* shared: control_keymap_get reads layer-0 labels */
static struct remappr_keymap eng_keymap;
struct remappr_engine engine; /* shared: kb_sinks register/report, control, run loop */

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC) && defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#include <remappr/boot.h>
/* Captured boot verdict (role/personality/config flags) so GET_DIAGNOSTICS can
 * report what the spine resolved at boot (§20). */
struct remappr_boot_state kb_boot_state; /* shared: kb_control kb_diag_fill reads it */
#define KB_BOOT_STATE_OUT (&kb_boot_state)
#else
#define KB_BOOT_STATE_OUT NULL
#endif

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)

#include <remappr/config_store.h>
#include <remappr/config_blob.h>

#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */

/* Poll cadence so tap-hold / debounce deadlines fire without a new key. */
#define KB_TICK_MS CONFIG_REMAPPR_KB_TICK_MS

uint32_t now_us(void) /* shared: kb_control control_emit_input timestamps */
{
	return (uint32_t)k_uptime_get_32() * 1000U;
}

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Personality the output adapter resolves actions for. The boot path sets it
 * from the resolved role before engine_setup() so recovery labels the adapter
 * RECOVERY (not the app default) and the safe blob's verbs route correctly
 * through remappr_personality_can_emit(). */
static enum remappr_personality kb_adapter_personality =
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
		     RBH_SYS_CTRL == REMAPPR_BH_SYS_CTRL,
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
	.ord = DT_DEP_ORD(node), .type = RBH_TAP_DANCE, \
	.subs = (const struct remappr_act_tok[]){ \
		DT_FOREACH_PROP_ELEM(node, steps, KB_ACT_TOK) }, \
	.nsubs = DT_PROP_LEN(node, steps), \
},
#define KB_COMP_MODSWAP(node) { \
	.ord = DT_DEP_ORD(node), .type = RBH_MOD_MORPH, .mods = DT_PROP(node, mods), \
	.subs = (const struct remappr_act_tok[]){ \
		KB_ACT_TOK(node, normal, 0) KB_ACT_TOK(node, swapped, 0) }, \
	.nsubs = 2, \
},
#define KB_COMP_MACRO(node) { \
	.ord = DT_DEP_ORD(node), .type = RBH_MACRO, \
	.musages = (const uint16_t[]){ \
		DT_FOREACH_PROP_ELEM(node, steps, KB_COMP_MUSAGE) }, \
	.nmusages = DT_PROP_LEN(node, steps), \
	.mops = (const uint8_t[]){ \
		DT_FOREACH_PROP_ELEM(node, steps, KB_COMP_MOP) }, \
},
/* &type (§5.2-D): a literal that build_composites expands into TAP steps. */
#define KB_COMP_TYPE(node) { \
	.ord = DT_DEP_ORD(node), .type = RBH_MACRO, .text = DT_PROP(node, text), \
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

#endif /* KB_NUM_COMPOSITES > 0 */

#endif /* KB_NUM_LAYER_NODES > 0 */

static void engine_setup(void)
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
#else
	/* No DT layers: each key types its own label so the board always types
	 * (§24). Bench / headless lands here too. */
	for (size_t i = 0; i < KB_NUM_POSITIONS; i++) {
		int16_t hid = input_to_hid_code(keymap[i].input_code);

		eng_cells[i].type = REMAPPR_BH_KEY;
		eng_cells[i].tap = (hid > 0) ? (uint8_t)hid : 0U;
	}
#endif
#if defined(BENCH_INPUTS) && defined(CONFIG_REMAPPR_RGB_LED)
	/* Rebind the synthetic encoder positions to RGB brightness so an EC11/EC25
	 * turn exercises the §44.3 lighting sink end-to-end on real hardware. */
	{
		int cw = code_to_position(BENCH_ENC_CW_CODE);
		int ccw = code_to_position(BENCH_ENC_CCW_CODE);

		if (cw >= 0) {
			eng_cells[cw].type = REMAPPR_BH_LIGHTING;
			eng_cells[cw].tap = REMAPPR_LIGHT_BRI_UP;
			eng_cells[cw].hold = REMAPPR_LIGHT_UNDERGLOW;
		}
		if (ccw >= 0) {
			eng_cells[ccw].type = REMAPPR_BH_LIGHTING;
			eng_cells[ccw].tap = REMAPPR_LIGHT_BRI_DOWN;
			eng_cells[ccw].hold = REMAPPR_LIGHT_UNDERGLOW;
		}
	}
#endif
	eng_keymap.cells = eng_cells;
	eng_keymap.num_layers = KB_MAX_LAYERS;
	eng_keymap.num_positions = KB_NUM_POSITIONS;
	eng_keymap.default_tapping_term_ms = 200;
	eng_keymap.release_debounce_ms = 5; /* §28 defer-release default */
#if KB_NUM_LAYER_NODES > 0 && KB_NUM_COMPOSITES > 0
	/* Composite (§5.5) sub-behavior + macro pools, built above. */
	eng_keymap.subs = eng_subs;
	eng_keymap.num_subs = kb_num_subs;
	eng_keymap.macros = eng_macros;
	eng_keymap.num_macros = kb_num_macros;
#endif

	/* Prefer the app-pushed config in flash; fall back to the built-in
	 * keymap so the keyboard always types (§24). */
	const struct remappr_keymap *stored = load_stored_config();

	if (stored != NULL) {
		LOG_INF("Loaded stored config (keymap from flash)");
		remappr_engine_init(&engine, stored, engine_report, NULL);
	} else {
		LOG_INF("No stored config; using built-in keymap");
		remappr_engine_init(&engine, &eng_keymap, engine_report, NULL);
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
}

/* ---- Tier 1 HIL bench: ADC slide fader (§44 sensor bring-up) -------------
 *
 * A linear slide potentiometer (e.g. B10K: wiper -> Arduino A5 / PC0 = adc1
 * channel 1, the two ends -> 3V3 and GND) drives the RGB master brightness, so
 * an analog input is proven end-to-end on real hardware. Compiled only when the
 * bench overlay defines a zephyr,user io-channels phandle (a normal build has
 * none, so this is inert). */
#if defined(CONFIG_ADC) && \
	DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)
#define BENCH_ADC_FADER 1
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
/* The input pump thread lives in kb_input.c, but the run-loop fader poll and the
 * boot-time service init below still call the shared UI input API directly. */
#include <remappr/ui_input.h>
#include <remappr/ui_input_svc.h>
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC) && defined(CONFIG_REMAPPR_RGB_LED)

/* svc mode: the shared subsys/remappr/ui/input ADC poller reads the wiper
 * through the pure remappr_ui_slider normalizer; this sink applies each
 * published 0..255 value to the RGB master brightness (the bench fader path,
 * with the read + deadband math now lifted out of this file). */
#include <remappr/rgb_led.h>

#define KB_SVC_FADER_POLL_MS 50U /* ~20 Hz, matching the legacy fader cadence */

static void kb_fader_sink(uint8_t val, void *user)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	if (remappr_rgb_led_current(&s)) {
		s.val = val;
		(void)remappr_rgb_led_set(&s);
	}
	LOG_INF("Fader -> brightness=%u", val);
}

#elif defined(BENCH_ADC_FADER) && !defined(CONFIG_REMAPPR_UI_INPUT_SVC)

/* legacy: poll the wiper inline (default). */
#include <zephyr/drivers/adc.h>
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif

#define FADER_POLL_MS  50U  /* ~20 Hz: smooth without flooding the RGB set */
#define FADER_DEADBAND 4    /* ignore <4/255 jitter so the strip is steady */

static const struct adc_dt_spec fader_adc =
	ADC_DT_SPEC_GET(DT_PATH(zephyr_user));

static int fader_init(void)
{
	if (!adc_is_ready_dt(&fader_adc)) {
		LOG_ERR("ADC fader channel not ready");
		return -ENODEV;
	}
	return adc_channel_setup_dt(&fader_adc);
}

/* Read the wiper, map full-scale -> 0..255, and push it to RGB brightness when
 * it moves past the deadband. */
static void fader_poll(void)
{
	static int last_val = -1;
	uint16_t raw = 0;
	struct adc_sequence seq = {
		.buffer = &raw,
		.buffer_size = sizeof(raw),
		/* 16x hardware oversampling + per-read self-calibration smooth the
		 * analog jitter a breadboarded wiper picks up (result is averaged
		 * back to `resolution` bits). */
		.oversampling = 4U,
		.calibrate = true,
	};
	int max, val, delta;

	(void)adc_sequence_init_dt(&fader_adc, &seq);
	if (adc_read_dt(&fader_adc, &seq) != 0) {
		return;
	}

	max = (1 << fader_adc.resolution) - 1;
	val = ((int)raw * 255) / (max > 0 ? max : 4095);
	delta = (val > last_val) ? (val - last_val) : (last_val - val);

	if (last_val >= 0 && delta < FADER_DEADBAND) {
		return;
	}
	last_val = val;
	LOG_INF("Fader raw=%u -> brightness=%d", raw, val);

#if defined(CONFIG_REMAPPR_RGB_LED)
	{
		struct remappr_rgb_sync s;

		if (remappr_rgb_led_current(&s)) {
			s.val = (uint8_t)val;
			(void)remappr_rgb_led_set(&s);
		}
	}
#endif
}
#endif /* fader path */

/* The settled-event loop: pull queued key events into the engine, fire due
 * deadlines, follow the active layer for per-key RGB, and service control +
 * bench inputs. Shared verbatim by the legacy and unified-boot entry points. */
static void kb_run_loop(void)
{
	while (true) {
		struct kb_event kb_evt;
		int ret = k_msgq_get(&kb_msgq, &kb_evt, K_MSEC(KB_TICK_MS));

		if (ret == 0) {
			int pos = code_to_position(kb_evt.code);

			if (pos < 0) {
				LOG_DBG("Unmapped input code %u", kb_evt.code);
			} else {
				struct remappr_key_event ev = {
					.position = (uint16_t)pos,
					.pressed = kb_evt.value != 0,
					.time_us = now_us(),
				};
				(void)remappr_engine_post(&engine, &ev);
#if defined(REMAPPR_HAVE_LOCAL_CONTROL_TX)
				/* Mirror the physical press to the app's live view. */
				control_emit_input((uint16_t)pos, kb_evt.value != 0);
#endif
			}
		}

		/* Drain the queue and fire any due deadlines. */
		remappr_engine_pump(&engine, now_us());

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
		/* Mark this boot good once it has run stably for a while — but NEVER in
		 * recovery (recovery stays sticky until a host commits a new config or
		 * the device is power-cycled), so a persistently bad config cannot
		 * auto-clear its own trip. "Stable" is a delayed uptime milestone, not
		 * "transports came up", so a config that faults seconds after boot is
		 * still caught by the counter on the next reboot. */
		{
			static bool kb_marked_good;

			if (!kb_safe_mode && !kb_marked_good &&
			    k_uptime_get_32() >= CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS) {
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
				uint32_t good_ver = cfg_store.active_version;
#else
				uint32_t good_ver = 0U;
#endif
				(void)remappr_safe_mode_mark_good(
					remappr_safe_mode_retained_backend(),
					good_ver);
				kb_marked_good = true;
			}
		}
#endif

#if defined(CONFIG_REMAPPR_RGB_LED)
		/* Follow the engine's active layer so per-key colors track layer
		 * changes (momentary holds, app SET_BASE_LAYER, etc.). */
		{
			uint8_t al = remappr_engine_active_layer(&engine);

			if (al != rgb_last_layer) {
				rgb_last_layer = al;
				remappr_rgb_led_set_layer(al);
			}
		}
#endif

#if defined(BENCH_ADC_FADER) && !defined(CONFIG_REMAPPR_UI_INPUT_SVC)
		/* Sample the slide fader at ~20 Hz, decoupled from the key tick. */
		{
			static uint32_t last_poll_ms;
			uint32_t now_ms = k_uptime_get_32();

			if (now_ms - last_poll_ms >= FADER_POLL_MS) {
				last_poll_ms = now_ms;
				fader_poll();
			}
		}
#elif defined(CONFIG_REMAPPR_UI_INPUT_SVC) && defined(CONFIG_REMAPPR_RGB_LED)
		/* svc mode: poll the shared ADC normalizer on THIS (engine)
		 * thread at the same ~20 Hz cadence, so the brightness sink's
		 * RGB read-modify-write stays serialized with engine lighting
		 * (the read is a no-op -ENOTSUP on a board without a fader). */
		{
			static uint32_t last_poll_ms;
			uint32_t now_ms = k_uptime_get_32();

			if (now_ms - last_poll_ms >= KB_SVC_FADER_POLL_MS) {
				last_poll_ms = now_ms;
				(void)remappr_ui_input_adc_poll(kb_fader_sink,
								NULL);
			}
		}
#endif

#if defined(REMAPPR_HAVE_CONTROL)
		/* Service any app control request between events (same thread as
		 * the engine, so a COMMIT can activate a keymap safely). */
		control_poll();
#endif
	}
}

/* Bring up the control plane + output transports in the order the shared usbd
 * device requires: the control vendor-HID interface must register BEFORE
 * remappr_hid_init() enables the device. BLE/radio are non-fatal (the wired USB
 * path still types). Shared by both entry points. */
static int kb_start_transports(void)
{
#if defined(REMAPPR_HAVE_CONTROL)
	control_setup();
#endif

	/* Bring the board's switched peripheral rail up before anything that may
	 * sit behind it (no-op where the board declares no ext_power node). */
	extpower_init();

	int err = remappr_hid_init();

	if (err) {
		LOG_ERR("HID init failed (%d)", err);
		return err;
	}

#if defined(CONFIG_REMAPPR_BLE)
	err = remappr_ble_init();
	if (err) {
		LOG_ERR("BLE init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still types. */
	}
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_init();
	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still types. */
	}
#endif

	return 0;
}

#if defined(CONFIG_REMAPPR_RGB_LED)
/* Start the LED render loop, apply the per-key map from the stored config, and
 * seed a visible boot effect. Must run after the engine is up (reads the active
 * layer) and after cfg_store is initialized (read by rgb_apply_from_store).
 * remappr_rgb_led_init() is idempotent, so a prior module-manager init is fine.
 * Shared by both entry points. */
static void kb_rgb_boot_seed(void)
{
	(void)remappr_rgb_led_init();
	rgb_apply_from_store();
	rgb_last_layer = remappr_engine_active_layer(&engine);
	remappr_rgb_led_set_layer(rgb_last_layer);

	/* Seed a default effect so the strip is visibly alive on boot even with
	 * no pushed config. A per-key map (when present) takes render priority,
	 * so this only shows on a fresh / config-less node. */
	{
		const struct remappr_rgb_sync boot_fx = {
			.effect = REMAPPR_RGB_RAINBOW,
			.hue = 0U,
			.sat = 255U,
			.val = 24U, /* dim default — 14 WS2812 at full are bright/draw a lot */
			.speed = 2U, /* ~5 s per full hue cycle (phase = dt*(speed+1)>>6) */
		};

		(void)remappr_rgb_led_set(&boot_fx);
	}
}
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
/* Phase E svc mode: purge the shared input ingress and, when this board has a
 * fader channel + RGB, start the shared ADC slider poller feeding the
 * brightness sink. The input pump thread is already live (K_THREAD_DEFINE).
 * Shared by both entry points; idempotent. */
static void kb_input_start(void)
{
	(void)remappr_ui_input_svc_init();
#if defined(CONFIG_REMAPPR_RGB_LED)
	(void)remappr_ui_input_adc_init();
#endif
}
#endif

#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)

/* ---- Phase D: unified boot path (opt-in) --------------------------------
 *
 * keyboard_node is the reference migration to remappr_boot_run(): the same init
 * steps as the legacy path, but sequenced by the boot core (HAL -> caps ->
 * config -> role -> modules -> pipelines -> transports). The personality is the
 * app's KEYBOARD_NODE default (a stored config may declare it explicitly once
 * config_load is wired into boot). Enabled with CONFIG_REMAPPR_BOOT_SEQUENCE=y.
 */

#include <remappr/boot.h>
#include <remappr/capabilities.h>

static int kb_boot_hal(void)
{
	status_leds_init();
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* Latch a forced recovery before the boot path reads the counter, so holding
	 * the safe-boot button at power-on always lands in recovery. */
	if (remappr_safe_boot_button_pressed()) {
		(void)remappr_safe_mode_force_recovery(
			remappr_safe_mode_retained_backend());
	}
#endif
#if defined(BENCH_ADC_FADER) && !defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	(void)fader_init();
#endif
	return 0;
}

/* Capabilities derived from the compiled feature set, until a board declares a
 * remappr,capabilities devicetree node (CONFIG_REMAPPR_CAPABILITIES_DT). */
static const struct remappr_capabilities *kb_boot_caps(void)
{
	static struct remappr_capabilities caps;

	caps.bits = REMAPPR_CAP_BUTTONS | REMAPPR_CAP_MATRIX;
#if defined(CONFIG_REMAPPR_HID)
	caps.bits |= REMAPPR_CAP_USB | REMAPPR_CAP_USB_HID;
#endif
#if defined(CONFIG_REMAPPR_BLE)
	caps.bits |= REMAPPR_CAP_BLE;
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	caps.bits |= REMAPPR_CAP_RADIO_2G4;
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	caps.bits |= REMAPPR_CAP_RGB;
#endif
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
	caps.bits |= REMAPPR_CAP_FLASH_STORAGE;
#endif
	return &caps;
}

static int kb_boot_pipelines(const struct remappr_role_output *role)
{
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* The boot path resolved RECOVERY iff the safe-mode counter tripped (or a
	 * forced request latched); record it before engine_setup() so the engine
	 * loads the safe blob. */
	kb_safe_mode = (role->personality == REMAPPR_PERSONALITY_RECOVERY);
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* Label the output adapter with the personality the boot path resolved
	 * (RECOVERY in a recovery boot), so its action gate matches the keymap. */
	kb_adapter_personality = role->personality;
#endif
#if !defined(CONFIG_REMAPPR_SAFE_MODE_SVC) && !defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	ARG_UNUSED(role);
#endif
	engine_setup();
	return 0;
}

static int kb_boot_transports(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

	int err = kb_start_transports();

	if (err) {
		return err;
	}
#if defined(CONFIG_REMAPPR_RGB_LED)
	/* The module manager already brought rgb_led's core up in the modules
	 * phase; this adds the app-specific per-key map + boot effect. */
	kb_rgb_boot_seed();
#endif
#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	kb_input_start();
#endif
	return 0;
}

static const struct remappr_boot_ops kb_boot_ops = {
	.hal_init = kb_boot_hal,
	.board_caps = kb_boot_caps,
	.pipelines_start = kb_boot_pipelines,
	.transports_start = kb_boot_transports,
	.default_personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
};

int main(void)
{
	LOG_INF("Remappr keyboard_node boot (unified)");

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* Wire the retained-RAM boot counter at runtime (the backend pointer is not
	 * a compile-time constant). boot_run then counts this attempt and resolves
	 * RECOVERY on a trip. */
	struct remappr_boot_ops ops = kb_boot_ops;

	ops.safe_mode_backend = remappr_safe_mode_retained_backend();
	(void)remappr_boot_run(&ops, KB_BOOT_STATE_OUT);
#else
	(void)remappr_boot_run(&kb_boot_ops, KB_BOOT_STATE_OUT);
#endif
	kb_run_loop();
	return 0;
}

#else /* legacy hand-rolled boot (default) */

int main(void)
{
	int err;

	LOG_INF("Remappr keyboard_node boot");

	/* Engine first: it initializes cfg_store (load_stored_config), which the
	 * control core needs, and must precede the control transport. */
	engine_setup();

	err = kb_start_transports();
	if (err) {
		return err;
	}

	status_leds_init();

#if defined(CONFIG_REMAPPR_RGB_LED)
	kb_rgb_boot_seed();
#endif

#if defined(BENCH_ADC_FADER) && !defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	(void)fader_init();
#endif
#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	kb_input_start();
#endif

	kb_run_loop();
	return 0;
}

#endif /* CONFIG_REMAPPR_BOOT_SEQUENCE */

#else /* !CONFIG_REMAPPR_BEHAVIOR — direct M1 path */

int main(void)
{
	int err;

	LOG_INF("Remappr keyboard_node boot");

	err = remappr_hid_init();
	if (err) {
		LOG_ERR("HID init failed (%d)", err);
		return err;
	}

	while (true) {
		struct kb_event kb_evt;
		int pos;

		k_msgq_get(&kb_msgq, &kb_evt, K_FOREVER);

		pos = code_to_position(kb_evt.code);
		if (pos < 0) {
			LOG_DBG("Unmapped input code %u", kb_evt.code);
			continue;
		}

		int16_t hid = input_to_hid_code(keymap[pos].input_code);

		remappr_hid_set_key((hid > 0) ? (uint8_t)hid : 0U, kb_evt.value != 0);

		err = remappr_hid_submit();
		if (err == -EAGAIN) {
			continue; /* host not ready yet */
		} else if (err) {
			LOG_WRN("HID report submit failed (%d)", err);
		}
	}

	return 0;
}

#endif /* CONFIG_REMAPPR_BEHAVIOR */

#else /* !CONFIG_REMAPPR_HID */

int main(void)
{
	LOG_INF("Remappr keyboard_node boot");
	return 0;
}

#endif /* CONFIG_REMAPPR_HID */
