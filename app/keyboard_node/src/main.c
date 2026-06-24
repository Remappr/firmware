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
static bool kb_safe_mode;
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

/*
 * Keymap + physical layout: NOT defined here. Each board's `remappr,keymap`
 * devicetree node (overlay now, the JSON->RMBC blob later) is the single source
 * for where every engine position sits (placement -> geometry) and what it does
 * (per-layer actions). The matrix is wired by `wiring`/CELL, which generates the
 * Zephyr input-keymap with code = REMAPPR_KB_POS_BASE + position (keymap-dsl
 * §7), so a matrix event's code IS its position; off-matrix inputs (an onboard
 * button) keep an INPUT_KEY_* code listed in `extra-input-codes`. The array
 * below holds geometry (filled at boot) plus the off-matrix codes; a position's
 * no-config (§24) default HID label is its built-in layer-0 action.
 */
struct keymap_entry {
	/* INPUT_KEY_* for an off-matrix position (onboard button, bench input);
	 * unused (0) for a matrix position, whose code is the position itself. */
	uint16_t input_code;
	/* Physical geometry (keymap-dsl §6), in 1/100 key-unit except rotation in
	 * 1/100 degree. Filled at boot by layout_build() from the `placement` token
	 * stream; GET_KEY_LAYOUT ships these so the app can render the board. */
	uint16_t x;          /* keycap top-left X */
	uint16_t y;          /* keycap top-left Y */
	uint16_t w;          /* width  (0 until layout_build; default 1.0u = 100) */
	uint16_t h;          /* height (0 until layout_build; default 1.0u = 100) */
	uint16_t rotation;   /* rotation 1/100 degree, 0..35999, clockwise */
	uint16_t rotx;       /* rotation pivot X (default = key centre) */
	uint16_t roty;       /* rotation pivot Y (default = key centre) */
};

/* ---- Tier 0 HIL bench inputs (§44.3 sink validation on real hardware) ------
 * Compiled only when the bench overlay defines the input nodes (built via
 * EXTRA_DTC_OVERLAY_FILE=bench/...). A normal build defines none of this. */
#if DT_NODE_EXISTS(DT_NODELABEL(bench_qdec)) || \
	DT_NODE_EXISTS(DT_NODELABEL(bench_keys))
#define BENCH_INPUTS 1
/* Synthetic input codes for the two encoder rotation directions, in a private
 * range above the real INPUT_KEY_* space, so the position engine can bind a
 * turn like any key. */
#define BENCH_ENC_CW_CODE  0x0F00U
#define BENCH_ENC_CCW_CODE 0x0F01U
#endif

#define KB_KEYMAP_NODE DT_NODELABEL(remappr_keymap)

/* ---- Position counts (keymap-dsl §7) -------------------------------------
 *
 * The matrix is wired by `wiring`/CELL in the board overlay, which generates the
 * Zephyr input-keymap with code = REMAPPR_KB_POS_BASE + position; off-matrix
 * inputs (an onboard button, etc.) are listed in `extra-input-codes` and keep
 * their INPUT_KEY_* code. The matrix position count is the entry count of that
 * generated input-keymap; DT positions are matrix THEN off-matrix, one
 * placement KEY() each (the build below asserts the placement count matches).
 *
 * Counts here use DT_PROP_LEN (not DT_FOREACH) so KB_NUM_MATRIX can index a
 * designated initializer without nesting a DT_FOREACH inside another. */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE)
#define KB_NUM_MATRIX \
	DT_PROP_LEN(DT_CHILD(DT_PHANDLE(KB_KEYMAP_NODE, scan), keymap), keymap)
#if DT_NODE_HAS_PROP(KB_KEYMAP_NODE, extra_input_codes)
#define KB_EXTRA_COUNT DT_PROP_LEN(KB_KEYMAP_NODE, extra_input_codes)
#else
#define KB_EXTRA_COUNT 0
#endif
#define KB_DT_POSITIONS (KB_NUM_MATRIX + KB_EXTRA_COUNT)
#else /* no keymap node (headless / bench) */
#define KB_NUM_MATRIX 0
#define KB_EXTRA_COUNT 0
#define KB_DT_POSITIONS 0
#endif

#if defined(BENCH_INPUTS)
#define KB_BENCH_COUNT 8 /* must equal the bench entries in keymap[] below */
#else
#define KB_BENCH_COUNT 0
#endif

/* Total engine positions: DT positions (matrix + off-matrix) plus bench; at
 * least one (the headless inert position). */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE)
#define KB_NUM_POSITIONS (KB_DT_POSITIONS + KB_BENCH_COUNT)
#elif defined(BENCH_INPUTS)
#define KB_NUM_POSITIONS KB_BENCH_COUNT
#else
#define KB_NUM_POSITIONS 1
#endif

/* One off-matrix position entry: its INPUT_KEY_* code, placed right after the
 * matrix positions (matrix slots stay zero — their position is in the event
 * code itself, and geometry is filled by layout_build()). */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE) && \
	DT_NODE_HAS_PROP(KB_KEYMAP_NODE, extra_input_codes)
#define KB_EXTRA_ENTRY(node, prop, idx) \
	[KB_NUM_MATRIX + idx] = { .input_code = DT_PROP_BY_IDX(node, prop, idx) },
#endif

static struct keymap_entry keymap[KB_NUM_POSITIONS] = {
	/* Element 0 (and, by zero-init, every matrix slot) starts cleared;
	 * layout_build() fills geometry and matrix positions need no input_code. */
	{0},
#if DT_NODE_EXISTS(KB_KEYMAP_NODE) && \
	DT_NODE_HAS_PROP(KB_KEYMAP_NODE, extra_input_codes)
	/* Off-matrix inputs (e.g. the onboard USER button): keep their code so
	 * code_to_position() can find them. */
	DT_FOREACH_PROP_ELEM(KB_KEYMAP_NODE, extra_input_codes, KB_EXTRA_ENTRY)
#endif
#if defined(BENCH_INPUTS)
	/* Tier-0 HIL bench inputs (§44.3) appended after the DT positions; they
	 * keep their INPUT_KEY_* / synthetic codes and type their label via the
	 * no-DT-layers fallback (input_to_hid_code) in engine_setup. The two
	 * synthetic encoder codes are rebound to RGB brightness there. */
	[KB_DT_POSITIONS +0] = {INPUT_KEY_UP},
	[KB_DT_POSITIONS +1] = {INPUT_KEY_DOWN},
	[KB_DT_POSITIONS +2] = {INPUT_KEY_LEFT},
	[KB_DT_POSITIONS +3] = {INPUT_KEY_RIGHT},
	[KB_DT_POSITIONS +4] = {INPUT_KEY_ENTER},
	[KB_DT_POSITIONS +5] = {INPUT_KEY_SPACE},
	[KB_DT_POSITIONS +6] = {BENCH_ENC_CW_CODE},
	[KB_DT_POSITIONS +7] = {BENCH_ENC_CCW_CODE},
#endif
};

/* Engine layer capacity (keymap-dsl §5.4) and the count of layer_* child nodes
 * actually defined on the keymap node. A board with a keymap node sizes the
 * layer store from its max-layers; bench / headless builds have one layer. */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE)
#define KB_MAX_LAYERS DT_PROP(KB_KEYMAP_NODE, max_layers)
#define KB_LAYER_ADD_ONE(child) +1
#define KB_NUM_LAYER_NODES \
	(0 DT_FOREACH_CHILD_STATUS_OKAY(KB_KEYMAP_NODE, KB_LAYER_ADD_ONE))
#else
#define KB_MAX_LAYERS 1
#define KB_NUM_LAYER_NODES 0
#endif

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

/* ---- Physical layout from `placement` (keymap-dsl §6) --------------------
 *
 * The placement phandle-array is a flat token stream: each KEY() leads with an
 * &at marker, optionally followed by &x/&y/&w/&h/&rot/&rotx/&roty overrides;
 * GAP is a bare &skip. Each token carries one cell (`val`) plus a `kind`
 * discriminator (REMAPPR_PLACE_*). layout_build() walks it into one geometry
 * record per key, indexed by position (position == the ordinal &at). */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE)

#define KB_PLACE_TOK(node, prop, idx) { \
	.kind = (uint8_t)DT_PROP(DT_PHANDLE_BY_IDX(node, prop, idx), kind), \
	.val  = (uint16_t)DT_PHA_BY_IDX(node, prop, idx, val), \
},

static const struct remappr_place_tok kb_place_tokens[] = {
	DT_FOREACH_PROP_ELEM(KB_KEYMAP_NODE, placement, KB_PLACE_TOK)
};

/* placement must carry exactly one KEY() per DT position: matrix (the `scan`
 * node's generated input-keymap) plus the off-matrix extra-input-codes. Catches
 * a placement / wiring / extra-codes mismatch. */
#define KB_PLACE_COUNT_AT(node, prop, idx) \
	+ (DT_PROP(DT_PHANDLE_BY_IDX(node, prop, idx), kind) == \
	   REMAPPR_PLACE_AT ? 1 : 0)
BUILD_ASSERT((0 DT_FOREACH_PROP_ELEM(KB_KEYMAP_NODE, placement,
				     KB_PLACE_COUNT_AT)) == KB_DT_POSITIONS,
	     "remappr,keymap: placement KEY() count must equal matrix wiring + "
	     "extra-input-codes");

#define KB_COLUMNS DT_PROP(KB_KEYMAP_NODE, columns)
#if DT_NODE_HAS_PROP(KB_KEYMAP_NODE, rows)
static const uint16_t kb_rows[] = DT_PROP(KB_KEYMAP_NODE, rows);
#define KB_NUM_ROWS ARRAY_SIZE(kb_rows)
#endif

/* Resolve the `placement` token stream into keymap[] geometry via the pure
 * parser (lib/keymap_parse), then copy each record into the keymap entries.
 * Runs once at boot, before any GET_KEY_LAYOUT request. */
static void layout_build(void)
{
	static struct remappr_key_geom geoms[KB_NUM_POSITIONS];
	const struct remappr_layout_grid grid = {
		.columns = KB_COLUMNS,
#if DT_NODE_HAS_PROP(KB_KEYMAP_NODE, rows)
		.rows = kb_rows,
		.nrows = KB_NUM_ROWS,
#endif
	};

	remappr_layout_build(kb_place_tokens, ARRAY_SIZE(kb_place_tokens), &grid,
			     geoms, KB_NUM_POSITIONS);

	for (size_t k = 0; k < KB_NUM_POSITIONS; k++) {
		keymap[k].x = geoms[k].x;
		keymap[k].y = geoms[k].y;
		keymap[k].w = geoms[k].w;
		keymap[k].h = geoms[k].h;
		keymap[k].rotation = geoms[k].rotation;
		keymap[k].rotx = geoms[k].rotx;
		keymap[k].roty = geoms[k].roty;
	}
}

#else /* no keymap node (bench / headless): geometry stays zero */
static inline void layout_build(void) { }
#endif /* DT_NODE_EXISTS(KB_KEYMAP_NODE) */

struct kb_event {
	uint16_t code;
	int32_t value;
};

K_MSGQ_DEFINE(kb_msgq, sizeof(struct kb_event), 8, 4);

static int code_to_position(uint16_t code)
{
	/* Matrix events carry their position in the code (REMAPPR_KB_POS_BASE +
	 * index, generated by the overlay `wiring`); map it back directly. */
	if (code >= REMAPPR_KB_POS_BASE) {
		uint16_t p = (uint16_t)(code - REMAPPR_KB_POS_BASE);

		return (p < KB_NUM_MATRIX) ? (int)p : -1;
	}
	/* Off-matrix inputs (onboard button, bench) keep an INPUT_KEY_* code and
	 * live after the matrix positions; find them by code. */
	for (size_t i = KB_NUM_MATRIX; i < KB_NUM_POSITIONS; i++) {
		if (keymap[i].input_code == code) {
			return (int)i;
		}
	}
	return -1;
}

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)

/* ---- Phase E: shared UI input service (opt-in) --------------------------
 *
 * The shared subsys/remappr/ui/input ingress owns the INPUT_CALLBACK + queue.
 * This pump thread drains a neutral remappr_ui_raw and refills the existing
 * kb_msgq exactly as the legacy input_cb did, so kb_run_loop and the direct-M1
 * loop stay byte-identical. Encoder detents are decoded by the pure
 * lib/ui/input normalizer. Enabled with CONFIG_REMAPPR_UI_INPUT_SVC=y. */

#include <remappr/ui_input.h>
#include <remappr/ui_input_svc.h>

static void kb_input_pump(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

#if defined(BENCH_INPUTS)
	struct remappr_ui_encoder enc = {0};
#endif

	while (true) {
		struct remappr_ui_raw raw;

		if (remappr_ui_input_get(&raw, K_FOREVER) != 0) {
			continue;
		}

#if defined(BENCH_INPUTS)
		/* HIL bring-up: mirror the legacy per-raw serial trace so a
		 * turn/press is visible regardless of binding / enumeration. */
		LOG_INF("input: type=%u code=%u val=%d sync=%u", raw.type,
			raw.code, raw.value, raw.sync);
#endif

#if defined(BENCH_INPUTS)
		/* Encoder relative axis -> synthesized CW/CCW key taps, one
		 * press+release per detent (pure detent decode). */
		if (raw.type == REMAPPR_UI_EV_REL) {
			struct remappr_ui_detents det;
			uint16_t code;

			remappr_ui_encoder_feed(&enc, raw.value, 1, &det);
			code = (det.dir == REMAPPR_UI_CW) ? BENCH_ENC_CW_CODE
							  : BENCH_ENC_CCW_CODE;

			for (uint32_t i = 0; i < det.steps; i++) {
				struct kb_event press = {.code = code, .value = 1};
				struct kb_event release = {.code = code, .value = 0};

				if (k_msgq_put(&kb_msgq, &press, K_NO_WAIT) != 0 ||
				    k_msgq_put(&kb_msgq, &release, K_NO_WAIT) != 0) {
					LOG_WRN("Input queue full, dropping encoder step");
				}
			}
			continue;
		}
#endif

		if (raw.type != REMAPPR_UI_EV_KEY) {
			continue;
		}

		struct kb_event kb_evt = {.code = raw.code, .value = raw.value};

		if (k_msgq_put(&kb_msgq, &kb_evt, K_NO_WAIT) != 0) {
			LOG_WRN("Input queue full, dropping event");
		}
	}
}

K_THREAD_DEFINE(kb_input_pump_tid, 768, kb_input_pump, NULL, NULL, NULL,
		K_PRIO_PREEMPT(7), 0, 0);

#else /* legacy hand-rolled input callback (default) */

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

#if defined(BENCH_INPUTS)
	/* HIL bring-up: log every raw input so a turn/press is visible on serial
	 * regardless of binding or USB-HID enumeration. */
	LOG_INF("input: type=%u code=%u val=%d sync=%u", evt->type, evt->code,
		evt->value, evt->sync);
#endif

#if defined(BENCH_INPUTS)
	/* Bridge the encoder's relative axis onto the position engine: emit one
	 * synthesized CW/CCW tap (press+release) per detent step so a rotation
	 * drives a key-position behavior like any switch. */
	if (evt->type == INPUT_EV_REL) {
		uint16_t code = (evt->value >= 0) ? BENCH_ENC_CW_CODE
						  : BENCH_ENC_CCW_CODE;
		int32_t steps = (evt->value >= 0) ? evt->value : -evt->value;

		for (int32_t i = 0; i < steps; i++) {
			struct kb_event press = {.code = code, .value = 1};
			struct kb_event release = {.code = code, .value = 0};

			if (k_msgq_put(&kb_msgq, &press, K_NO_WAIT) != 0 ||
			    k_msgq_put(&kb_msgq, &release, K_NO_WAIT) != 0) {
				LOG_WRN("Input queue full, dropping encoder step");
			}
		}
		return;
	}
#endif

	if (evt->type != INPUT_EV_KEY) {
		return;
	}

	struct kb_event kb_evt = {.code = evt->code, .value = evt->value};

	if (k_msgq_put(&kb_msgq, &kb_evt, K_NO_WAIT) != 0) {
		LOG_WRN("Input queue full, dropping event");
	}
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

#endif /* CONFIG_REMAPPR_UI_INPUT_SVC */

#if defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h>

/* Built-in fallback keymap: position -> plain KEY behavior. Used when no valid
 * stored config is present — the keyboard always types (§24). */
static struct remappr_behavior eng_cells[KB_MAX_LAYERS * KB_NUM_POSITIONS];
static struct remappr_keymap eng_keymap;
static struct remappr_engine engine;

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC) && defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#include <remappr/boot.h>
/* Captured boot verdict (role/personality/config flags) so GET_DIAGNOSTICS can
 * report what the spine resolved at boot (§20). */
static struct remappr_boot_state kb_boot_state;
#define KB_BOOT_STATE_OUT (&kb_boot_state)
#else
#define KB_BOOT_STATE_OUT NULL
#endif

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)

#include <remappr/config_store.h>
#include <remappr/config_blob.h>

/* Decode storage for an app-pushed config blob (§19). Sized for a
 * single-keyboard config; the active blob is held in cfg_scratch. */
#define CFG_SCRATCH_BYTES 8192
static struct remappr_config_store cfg_store;
static uint8_t cfg_scratch[CFG_SCRATCH_BYTES];
static struct remappr_behavior cfg_behaviors[128];
static struct remappr_behavior cfg_cells[256];
static struct remappr_combo cfg_combos[32];
static uint16_t cfg_combo_pos[128];
static uint16_t cfg_trigger_pos[128];
static struct remappr_behavior cfg_subs[64];
static struct remappr_macro cfg_macros[32];
static struct remappr_macro_step cfg_macro_steps[256];
static struct remappr_conditional cfg_conditionals[16];
static uint8_t cfg_cond_if[64];
static struct remappr_key_override cfg_key_overrides[32];
static struct remappr_leader_seq cfg_leaders[16];
static uint8_t cfg_leader_usages[80];
static struct remappr_keymap cfg_keymap;
static const struct remappr_config_pools cfg_pools = {
	.behaviors = cfg_behaviors, .behaviors_cap = ARRAY_SIZE(cfg_behaviors),
	.cells = cfg_cells, .cells_cap = ARRAY_SIZE(cfg_cells),
	.combos = cfg_combos, .combos_cap = ARRAY_SIZE(cfg_combos),
	.combo_positions = cfg_combo_pos,
	.combo_positions_cap = ARRAY_SIZE(cfg_combo_pos),
	.trigger_positions = cfg_trigger_pos,
	.trigger_positions_cap = ARRAY_SIZE(cfg_trigger_pos),
	.subs = cfg_subs, .subs_cap = ARRAY_SIZE(cfg_subs),
	.macros = cfg_macros, .macros_cap = ARRAY_SIZE(cfg_macros),
	.macro_steps = cfg_macro_steps,
	.macro_steps_cap = ARRAY_SIZE(cfg_macro_steps),
	.conditionals = cfg_conditionals,
	.conditionals_cap = ARRAY_SIZE(cfg_conditionals),
	.conditional_if = cfg_cond_if,
	.conditional_if_cap = ARRAY_SIZE(cfg_cond_if),
	.key_overrides = cfg_key_overrides,
	.key_overrides_cap = ARRAY_SIZE(cfg_key_overrides),
	.leaders = cfg_leaders, .leaders_cap = ARRAY_SIZE(cfg_leaders),
	.leader_usages = cfg_leader_usages,
	.leader_usages_cap = ARRAY_SIZE(cfg_leader_usages),
};

/* Load + decode the active stored config. Returns the decoded keymap, or NULL
 * to use the built-in fallback. */
static const struct remappr_keymap *load_stored_config(void)
{
	const uint8_t *buf;
	size_t len;

	/* Initialize the store FIRST, unconditionally: even in recovery the control
	 * core needs the backend wired so a host can re-flash (the whole point of
	 * recovery). An absent/invalid slot (ERR_NO_ACTIVE) still leaves the store
	 * usable for staging. */
	if (remappr_config_store_init(&cfg_store,
				      remappr_config_store_flash_backend(),
				      cfg_scratch, sizeof(cfg_scratch)) !=
	    REMAPPR_STORE_OK) {
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
		/* In recovery a missing slot is expected and irrelevant — the engine
		 * runs the safe blob below — so don't bail; keep the wired store for
		 * re-flash. */
		if (!kb_safe_mode)
#endif
		return NULL;
	}

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	if (kb_safe_mode) {
		/* Recovery: drive the engine from the compiled-in safe blob (the stored
		 * config is suspect) while the initialized store stays wired for a host
		 * re-flash over control_usb. */
		buf = remappr_safe_blob(&len);
		if (remappr_config_decode_keymap(buf, len, &cfg_pools, &cfg_keymap) ==
		    REMAPPR_CONFIG_OK) {
			return &cfg_keymap;
		}
		return NULL; /* fall back to the built-in keymap */
	}
#endif

	if (remappr_config_store_active(&cfg_store, &buf, &len) !=
	    REMAPPR_STORE_OK) {
		return NULL;
	}
	if (remappr_config_decode_keymap(buf, len, &cfg_pools, &cfg_keymap) !=
	    REMAPPR_CONFIG_OK) {
		LOG_WRN("Stored config failed to decode; using built-in keymap");
		return NULL;
	}
	return &cfg_keymap;
}

#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>

/* Per-key RGB map decoded from the active config blob's TBL_RGB (§7/M12.5).
 * Colors are local to this node — no flood — so the LED service just renders
 * them for the engine's active layer. */
static struct remappr_rgb         rgb_colors[ARRAY_SIZE(cfg_cells)];
static struct remappr_rgb_keymap  rgb_map;
static uint8_t                    rgb_last_layer;

static void rgb_apply_blob(const uint8_t *blob, size_t len)
{
	if (remappr_config_decode_rgb(blob, len, rgb_colors,
				      ARRAY_SIZE(rgb_colors), &rgb_map) ==
		    REMAPPR_CONFIG_OK &&
	    rgb_map.colors != NULL) {
		remappr_rgb_led_set_keymap(&rgb_map);
		LOG_INF("Per-key RGB map active (%u layers x %u keys)",
			rgb_map.num_layers, rgb_map.num_positions);
	} else {
		/* No per-key table (or decode failed): fall back to effects. */
		remappr_rgb_led_set_keymap(NULL);
	}
}

/* Apply whatever per-key map the currently-active stored blob carries. */
static void rgb_apply_from_store(void)
{
	const uint8_t *buf;
	size_t len;

	if (remappr_config_store_active(&cfg_store, &buf, &len) ==
	    REMAPPR_STORE_OK) {
		rgb_apply_blob(buf, len);
	} else {
		remappr_rgb_led_set_keymap(NULL);
	}
}
#endif /* CONFIG_REMAPPR_RGB_LED */

#if defined(CONFIG_REMAPPR_CONTROL_USB) || defined(CONFIG_REMAPPR_BLE_CONTROL)
#define REMAPPR_HAVE_CONTROL 1
#endif
/* A relay-only node (wireless, no USB/BLE control transport of its own) still
 * serves control over the 2.4 GHz dongle relay (RUCP §6): compile the control
 * core + radio dispatch in when CONTROL is configured and the radio link is
 * present, even without a local transport. control_setup() guards its USB init
 * separately and the relay branch in control_poll() keys off
 * CONFIG_REMAPPR_RADIO_LINK_SVC, so no local transport is required here. */
#if !defined(REMAPPR_HAVE_CONTROL) && defined(CONFIG_REMAPPR_CONTROL) && \
	defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#define REMAPPR_HAVE_CONTROL 1
#endif

/* Live-input fan-out (control_emit_input) targets only LOCAL control transports
 * (USB/BLE). A relay-only node streams input to the app over the radio link's
 * own path, so it needs neither this fan-out nor its node_proto INPUT_EVENT
 * codec (which only control_usb/ble/node_bus select). */
#if defined(CONFIG_REMAPPR_CONTROL_USB) || defined(CONFIG_REMAPPR_BLE_CONTROL)
#define REMAPPR_HAVE_LOCAL_CONTROL_TX 1
#endif

#if defined(REMAPPR_HAVE_CONTROL)

#include <remappr/control.h>
#include <remappr/capabilities.h> /* board hw-caps for the universal GET_PERSONALITY_MAP */
#include <remappr/control_usb.h> /* event-frame constants, shared by all transports */
#include <remappr/control_frag.h> /* §9.2 FRAG: fragment an oversized universal reply */
#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
#include <remappr/control_auth.h> /* §19 session, bond store, rebind window */
#endif
#include <remappr/node_proto.h>
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
#include <remappr/ble_control.h>
#endif
#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
#include <remappr/diagnostics_svc.h> /* GET_DIAGNOSTICS source (§20) */
#endif

#include <app_version.h>

/* One frame cap serves every transport (USB report = BLE frame = 64 B). */
#define CONTROL_FRAME_CAP 64

/* Assembly buffer for a universal (0xE2) reply before §9.2 fragmentation: a
 * GET_MANIFEST / GET_PERSONALITY_MAP response can exceed one frame, so the core
 * builds the whole reply here and remappr_control_frag_send() splits it into
 * CONTROL_FRAME_CAP frames. Legacy and sealed replies are kept to one frame (the
 * dispatch calls below pass CONTROL_FRAME_CAP, not this), so only universal
 * frames ever fragment. */
#define CONTROL_DISPATCH_CAP 192

static uint32_t now_us(void); /* defined below; used by the event timestamp */

static struct remappr_control control;

#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
/* One auth session shared by every control transport (§19). */
static struct remappr_control_auth control_auth;

/* Transport-agnostic owner of the live auth session. Because the session is one
 * global struct, a handshake (BEGIN/FINISH) arriving on one transport must not
 * tear down a session another transport established. Each transport passes a
 * distinct sentinel token; while a session is active only its owner may drive a
 * new handshake. NULL = no owner (session idle), so any transport may claim it. */
/* __maybe_unused: a given build wires only the transports it has (e.g. a
 * USB-only STM32 node never expands CTRL_OWNER_BLE/RADIO), so some tags are
 * legitimately unreferenced — but all three must exist for the macros below. */
static const char ctrl_owner_usb_tag __maybe_unused;
static const char ctrl_owner_ble_tag __maybe_unused;
static const char ctrl_owner_radio_tag __maybe_unused;
#define CTRL_OWNER_USB (&ctrl_owner_usb_tag)
#define CTRL_OWNER_BLE (&ctrl_owner_ble_tag)
/* One token for all host-via-dongle control traffic (§6.4): a node reached
 * through the dongle sees exactly one session, since per-(origin,target) token
 * minting belongs on the DONGLE — the node IS the single endpoint here. */
#define CTRL_OWNER_RADIO (&ctrl_owner_radio_tag)
static const void *ctrl_session_owner;
#else
/* No auth: the owner guard is compiled out, but the transports still pass a
 * token to control_dispatch_one, so give the macros a harmless value. */
#define CTRL_OWNER_USB NULL
#define CTRL_OWNER_BLE NULL
#define CTRL_OWNER_RADIO NULL
#endif

#if defined(CONFIG_REMAPPR_CONTROL_AUTH_SVC)
/* FINISH bond policy. A presence-authorized rebind window, or a factory-fresh
 * device with no bond, allows a TOFU bind; otherwise the stored host bond is
 * enforced. If the bond store cannot be read (transient NVS/flash fault) the
 * gate FAILS CLOSED (DENY) — never downgrade a bonded device to accept-any-host. */
static enum remappr_control_bond_verdict kb_auth_bond_policy(void *ctx,
							    uint8_t out[32])
{
	ARG_UNUSED(ctx);
	if (remappr_control_bind_active()) {
		return REMAPPR_CONTROL_BOND_TOFU; /* presence rebind: fresh identity */
	}

	int rc = remappr_control_auth_bond_load(out);

	if (rc == 1) {
		return REMAPPR_CONTROL_BOND_ENFORCE; /* pin the stored host */
	}
	if (rc == 0) {
		return REMAPPR_CONTROL_BOND_TOFU; /* factory-fresh: bind first host */
	}
	return REMAPPR_CONTROL_BOND_DENY; /* rc < 0: store unreadable -> fail closed */
}

static void kb_auth_on_bound(void *ctx, const uint8_t peer[32])
{
	ARG_UNUSED(ctx);
	/* A TOFU bind spends the presence window regardless of whether the store
	 * succeeds — otherwise a flaky write would leave the window open for a
	 * second rebind (one rebind per window). A no-op on the factory path. */
	remappr_control_bind_consumed();
	if (remappr_control_auth_bond_store(peer) == 0) {
		LOG_INF("Control host bonded");
	} else {
		/* The bond did not persist. Do NOT keep an established-but-unpersisted
		 * session: after a reboot bond_load() would return "no bond" and the
		 * device would TOFU-bind the next host (silent accept-any-host). Fail
		 * closed by dropping the session so the host must re-FINISH once the
		 * store works — the invariant "a bonded session has a persisted bond"
		 * holds across reboots. */
		LOG_ERR("Control bond store failed; rejecting session (fail closed)");
		remappr_control_auth_reset(&control_auth);
	}
}

static const struct remappr_control_auth_hooks kb_auth_hooks = {
	.bond_policy = kb_auth_bond_policy,
	.on_bound = kb_auth_on_bound,
	.ctx = NULL,
};
#endif

/* COMMIT activation (§19): decode the freshly committed blob and hand the new
 * keymap to the engine. Runs in the main loop (where dispatch happens), so
 * remappr_engine_set_keymap()'s single-thread contract holds. */
static int control_activate(void *user, const uint8_t *blob, size_t len)
{
	struct remappr_engine *e = user;

	if (remappr_config_decode_keymap(blob, len, &cfg_pools, &cfg_keymap) !=
	    REMAPPR_CONFIG_OK) {
		return -1;
	}
	remappr_engine_set_keymap(e, &cfg_keymap);
#if defined(CONFIG_REMAPPR_RGB_LED)
	/* Re-decode the per-key RGB map from the same freshly-committed blob. */
	rgb_apply_blob(blob, len);
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* A freshly committed config is presumed good: clear any boot-counter trip
	 * (so a host re-flash exits recovery on the next boot) and record its
	 * config_version as last-known-good. If the new config is also bad, the
	 * counter simply re-trips. config_version sits at blob offset 8. */
	{
		uint32_t cfg_ver = (len >= 12U) ? sys_get_le32(&blob[8]) : 0U;

		(void)remappr_safe_mode_mark_good(
			remappr_safe_mode_retained_backend(), cfg_ver);
	}
#endif
	LOG_INF("Activated app-pushed config (engine gen %u)",
		remappr_engine_generation(e));
	return 0;
}

/* Runtime layer ops (§28, M12.4): the app switches the base layer and reads the
 * live layer state straight off the one engine instance. Runs on the main loop
 * thread (where dispatch happens), so the engine's single-thread contract holds. */
static int control_layer_set_base(void *user, uint8_t layer)
{
	struct remappr_engine *e = user;

	return remappr_engine_set_base_layer(e, layer) ? 0 : -1;
}

static void control_layer_get_state(void *user, uint8_t *base, uint8_t *active,
				    uint8_t *count)
{
	struct remappr_engine *e = user;

	*base = remappr_engine_base_layer(e);
	*active = remappr_engine_active_layer(e);
	*count = remappr_engine_num_layers(e);
}

static const struct remappr_control_layer_ops control_layer_ops = {
	.set_base = control_layer_set_base,
	.get_state = control_layer_get_state,
};

/* Keymap/layout ops (§5.3): expose the board's devicetree keymap so the app can
 * fetch GET_KEY_LAYOUT and render the physical board. The data is the file-static
 * keymap[] generated from the remappr,keymap DT node (position == array index),
 * so @p user is unused. Runs on the main loop thread where dispatch happens. */
static uint16_t control_keymap_count(void *user)
{
	ARG_UNUSED(user);
	return (uint16_t)KB_NUM_POSITIONS;
}

static int control_keymap_get(void *user, uint16_t idx,
			      struct remappr_keymap_pos *out)
{
	ARG_UNUSED(user);

	if (idx >= KB_NUM_POSITIONS) {
		return -1;
	}
	/* keycode = the position's default (built-in layer 0) HID usage — the key's
	 * label for the app to render (one keycode namespace, §5.3). It comes from
	 * the engine cell grid built at boot (eng_cells[0..positions) is layer 0);
	 * 0 when the layer-0 action carries no tap usage (a layer / composite key).
	 * Geometry was filled by layout_build() from the `placement` array. */
	out->keycode = eng_cells[idx].tap;
	out->x = keymap[idx].x;
	out->y = keymap[idx].y;
	out->w = keymap[idx].w;
	out->h = keymap[idx].h;
	out->rotation = keymap[idx].rotation;
	out->rotx = keymap[idx].rotx;
	out->roty = keymap[idx].roty;
	return 0;
}

/* GET_KEYMAP_BOUNDS (§5.4): the engine layer capacity, the count of layers the
 * board actually defines, and the position count — so the app knows how many
 * layers it may fill. A board with no layer nodes still runs one (the §24
 * always-types fallback), so report at least 1 active. */
static void control_keymap_bounds(void *user, uint8_t *max_layers,
				  uint8_t *active_layers, uint16_t *num_positions)
{
	ARG_UNUSED(user);
	*max_layers = (uint8_t)KB_MAX_LAYERS;
	*active_layers = (KB_NUM_LAYER_NODES > 0) ? (uint8_t)KB_NUM_LAYER_NODES : 1U;
	*num_positions = (uint16_t)KB_NUM_POSITIONS;
}

static const struct remappr_control_keymap_ops control_keymap_ops = {
	.count = control_keymap_count,
	.get = control_keymap_get,
	.bounds = control_keymap_bounds,
};

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
/* GET_DIAGNOSTICS source (§20): gather the live values into a snapshot. Runs on
 * the dispatch thread, so it reports that thread's stack high-water. */
static int kb_diag_fill(void *user, struct remappr_diagnostics *out)
{
	ARG_UNUSED(user);

	struct remappr_diag_sources src = {
		.store = &cfg_store,
		.watch_thread = k_current_get(),
	};

#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
	src.boot = &kb_boot_state;
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	src.safe = remappr_safe_mode_retained_backend();
#endif

	remappr_diagnostics_collect(&src, out);
	return 0;
}
#endif

/* Wire the control dispatch core to every compiled transport. cfg_store is
 * already initialized by load_stored_config(); the USB interface must be
 * registered before remappr_hid_init() enables the shared usbd device (the BLE
 * GATT service is static, so it needs no setup here). */
/* Hardware-capability bitmask from the compiled feature set, for the universal
 * GET_PERSONALITY_MAP (RUCP §7.2). Mirrors the boot path's kb_boot_caps() bit
 * logic but lives in the control block so it is available regardless of
 * CONFIG_REMAPPR_BOOT_SEQUENCE (kb_boot_caps is compiled only under that option). */
static uint32_t kb_caps_bits(void)
{
	uint32_t bits = REMAPPR_CAP_BUTTONS | REMAPPR_CAP_MATRIX;

#if defined(CONFIG_REMAPPR_HID)
	bits |= REMAPPR_CAP_USB | REMAPPR_CAP_USB_HID;
#endif
#if defined(CONFIG_REMAPPR_BLE)
	bits |= REMAPPR_CAP_BLE;
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	bits |= REMAPPR_CAP_RADIO_2G4;
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	bits |= REMAPPR_CAP_RGB;
#endif
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
	bits |= REMAPPR_CAP_FLASH_STORAGE;
#endif
	return bits;
}

static void control_setup(void)
{
	/* Non-const so the universal GET_PERSONALITY_MAP (RUCP §7.2) can report this
	 * node's identity: a keyboard NODE, with the board's hardware-capability
	 * bitmask. These fields feed only that verb — the 16-byte GET_DEVICE_INFO
	 * reply is unchanged. */
	static struct remappr_device_info info = {
		.schema_version = REMAPPR_BLOB_READER_VERSION,
		.fw_major = APP_VERSION_MAJOR,
		.fw_minor = APP_VERSION_MINOR,
		.fw_patch = APP_PATCHLEVEL,
		.hw_rev = 0,
		.role = REMAPPR_ROLE_NODE,
		.personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	};

	info.hw_caps = kb_caps_bits();

	remappr_control_init(&control, &info, &cfg_store, control_activate,
			     &engine);
	remappr_control_set_layer_ops(&control, &control_layer_ops, &engine);
	remappr_control_set_keymap_ops(&control, &control_keymap_ops, NULL);
#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
	remappr_control_set_diag_source(&control, kb_diag_fill, NULL);
#endif
#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
	remappr_control_auth_reset(&control_auth);
	remappr_control_set_auth(&control, &control_auth);
#if defined(CONFIG_REMAPPR_CONTROL_AUTH_SVC)
	remappr_control_set_auth_hooks(&control, &kb_auth_hooks);
	/* Open the §19 rebind window if the safe-boot button is held at power-on.
	 * Done here (shared by both boot paths, before the first control_poll())
	 * rather than in the boot-sequence-only HAL hook. The presence reader is the
	 * safe-mode glue; a board without it has no presence source, so rebind is
	 * disabled there (a factory-fresh device still TOFU-binds the first host). */
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	remappr_control_bind_bootstrap(remappr_safe_boot_button_pressed());
#else
	remappr_control_bind_bootstrap(false);
#endif
#endif
#endif

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	{
		int err = remappr_control_usb_init();

		if (err) {
			LOG_ERR("Control USB transport init failed (%d)", err);
		}
	}
#endif
}

/* Dispatch one request from @p req/@p n and send the reply via @p send.
 * @p owner_token identifies the originating transport (CTRL_OWNER_USB/BLE) for
 * the cross-transport session-owner guard; ignored on no-auth builds. */
static void control_dispatch_one(const uint8_t *req, int n,
				 int (*send)(const uint8_t *, size_t),
				 const void *owner_token)
{
	uint8_t resp[CONTROL_DISPATCH_CAP];
	size_t rlen;

#if !defined(CONFIG_REMAPPR_CONTROL_AUTH)
	ARG_UNUSED(owner_token);
#endif

#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
	/* A handshake (BEGIN/FINISH) from a foreign transport may not tear down a
	 * session another transport owns: the session is one global struct, and a
	 * BEGIN resets it unconditionally. Refuse with ERR_AUTH while a session is
	 * active and owned by someone else; a foreign sealed/read frame cannot claim
	 * ownership (only a handshake does) and a foreign sealed frame fails to open
	 * anyway (it lacks the session key).
	 *
	 * A relayed handshake (§6) arrives universal-wrapped ([0xE2][UCH][0x60/0x61…]),
	 * so the guard must peek INSIDE the UCH, not just at req[0] — the pure
	 * predicate recognises both framings (and excludes the sealed forms). */
	bool is_handshake = remappr_ctrl_frame_is_handshake(req, (size_t)n);

	if (remappr_ctrl_owner_guard_blocks(
		    ctrl_session_owner, owner_token,
		    remappr_control_auth_active(&control_auth), is_handshake)) {
		resp[0] = req[0];
		resp[1] = (n >= 2) ? req[1] : 0U;
		resp[2] = REMAPPR_CTRL_ERR_AUTH;
		resp[3] = 0;
		resp[4] = 0;
		resp[5] = 0;
		(void)send(resp, REMAPPR_CONTROL_RESP_HDR_LEN);
		return;
	}

	if (n >= 1 && (uint8_t)req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG) {
		/* Universal (RUCP) frame: the router peels the UCH and self-frames the
		 * reply (0xE2[+0xE1] prefix included). A plaintext 0xE2 frame MAY carry a
		 * handshake over the relay (§6) — the owner guard above already accounted
		 * for that by peeking inside the UCH (remappr_ctrl_frame_is_handshake), so
		 * a relayed BEGIN/FINISH claims/defends ownership just like the legacy
		 * path; a sealed 0xE2 frame is not a handshake and fails to open without
		 * the session key. */
		rlen = remappr_control_dispatch_universal(&control, req, (size_t)n, resp,
							  sizeof(resp));
	} else if (n >= 1 && (uint8_t)req[0] == REMAPPR_CONTROL_SEALED_TAG) {
		/* Sealed envelope follows the tag. dispatch_sealed returns either a real
		 * sealed reply (>= envelope overhead) or, on an open failure, a short
		 * PLAINTEXT ERR_AUTH. Tag only the former so a host never mistakes the
		 * un-sealable error frame for a (mal-sized) envelope; the plaintext error
		 * goes back as-is (byte 0 == 0, distinct from any opcode/tag). */
		size_t s = remappr_control_dispatch_sealed(&control, req + 1,
							   (size_t)n - 1, resp + 1,
							   CONTROL_FRAME_CAP - 1);

		if (s >= REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD) {
			resp[0] = REMAPPR_CONTROL_SEALED_TAG;
			rlen = s + 1U;
		} else if (s > 0U) {
			memmove(resp, resp + 1, s); /* untagged plaintext ERR_AUTH */
			rlen = s;
		} else {
			rlen = 0U;
		}
	} else {
		/* Plaintext: reads + handshake pass, mutating verbs report ERR_AUTH. */
		rlen = remappr_control_dispatch_gated(&control, req, (size_t)n, resp,
						      CONTROL_FRAME_CAP);
	}
#else
	if (n >= 1 && (uint8_t)req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG) {
		rlen = remappr_control_dispatch_universal(&control, req, (size_t)n, resp,
							  sizeof(resp));
	} else {
		rlen = remappr_control_dispatch(&control, req, (size_t)n, resp,
						CONTROL_FRAME_CAP);
	}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
	/* Resync the session owner: a handshake that ran claims the session for its
	 * transport; any path that left the session inactive (IDLE/FAILED) releases
	 * it so another transport may claim. A foreign read/sealed frame never
	 * claims — only a handshake does. */
	ctrl_session_owner = remappr_ctrl_owner_after_dispatch(
		ctrl_session_owner, owner_token,
		remappr_control_auth_active(&control_auth), is_handshake);
#endif

	if (rlen > 0U) {
		/* One frame if it fits, else a §9.2 FRAG chain over @p send. Legacy
		 * and sealed replies are always single-frame (capped above), so only
		 * an oversized universal reply fragments. */
		int err = remappr_control_frag_send(resp, rlen, CONTROL_FRAME_CAP,
						    send);

		if (err && err != -EAGAIN && err != -ENOTCONN) {
			LOG_WRN("Control response send failed (%d)", err);
		}
	}
}

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
/* Send a control reply back to the app via the dongle (RUCP §6 reply leg). */
static int radio_send_control_reply(const uint8_t *resp, size_t len)
{
	return remappr_radio_send_ctrl_reply(resp, len);
}

/* A plaintext frame relayed through the dongle arrives addressed to this node's
 * short-id (target_node != 0), but the universal router's plaintext path enforces
 * the direct-attach invariant (target == 0). The node IS the endpoint, so rewrite
 * the outer-UCH target to 0. Sealed relay frames ([0xE2][UCH][0xE1]…, §6.3) keep
 * their target — that path proves it via the AEAD-tagged inner UCH copy. */
static void radio_normalize_relayed_target(uint8_t *req, int n)
{
	if (n >= (int)(1 + REMAPPR_UCH_LEN + 1) &&
	    req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG &&
	    req[1] == REMAPPR_UCH_VERSION &&
	    req[1 + REMAPPR_UCH_LEN] != REMAPPR_CONTROL_SEALED_TAG) {
		req[5] = 0; /* UCH target_node LE = tag(1) + UCH offset 4 */
		req[6] = 0;
	}
}
#endif

/* Service one pending control request per transport (non-blocking). */
static void control_poll(void)
{
	uint8_t req[CONTROL_FRAME_CAP];
	int n;

#if defined(CONFIG_REMAPPR_BLE_CONTROL) && defined(CONFIG_REMAPPR_CONTROL_AUTH)
	/* The BLE control owner dropped (see ble_control.c): reset the session it
	 * owned, here on the dispatch thread — resetting the PSA session in the BLE
	 * disconnect callback would race the open/seal/handshake calls below. Only
	 * reset if BLE actually OWNED the auth session: a BLE peer that merely held
	 * the transport slot (e.g. issued a read) must not tear down a USB-owned
	 * session. Done before any dispatch so a USB host can claim the freed session
	 * this same tick. */
	if (remappr_ble_control_take_pending_reset() &&
	    ctrl_session_owner == CTRL_OWNER_BLE) {
		remappr_control_auth_reset(&control_auth);
		ctrl_session_owner = NULL;
	}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	n = remappr_control_usb_poll(req, sizeof(req));
	if (n > 0) {
		control_dispatch_one(req, n, remappr_control_usb_send,
				     CTRL_OWNER_USB);
	}
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	n = remappr_ble_control_poll(req, sizeof(req));
	if (n > 0) {
		control_dispatch_one(req, n, remappr_ble_control_send,
				     CTRL_OWNER_BLE);
	}
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* App->dongle->node relayed control (RUCP §6): the link core decrypted a
	 * CTRL frame off the radio session; dispatch it and seal the reply uplink. */
	n = remappr_radio_poll_ctrl(req, sizeof(req));
	if (n > 0) {
		radio_normalize_relayed_target(req, n);
		control_dispatch_one(req, n, radio_send_control_reply,
				     CTRL_OWNER_RADIO);
	}
#endif
}

#if defined(REMAPPR_HAVE_LOCAL_CONTROL_TX)
/* Stream a live input event to the app (so it can show keys as they are pressed),
 * fanned to every connected transport. Encoded as a node_proto INPUT_EVENT
 * record — the same wire format the 2.4 GHz relay path carries — so the host
 * decodes one layout on every transport. */
static void control_emit_input(uint16_t position, bool pressed)
{
	static uint8_t evt_seq;

	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_KEY,
		.pressed = pressed,
		.seq = (uint8_t)(evt_seq++ & 0x7U),
		.src = 0U, /* local node */
		.input_id = position,
		.timestamp = (uint16_t)(now_us() >> 4), /* 16 µs ticks */
	};
	uint8_t rec[REMAPPR_INPUT_EVENT_LEN];

	if (remappr_input_event_encode(&ev, rec) != REMAPPR_NP_OK) {
		return;
	}
#if defined(CONFIG_REMAPPR_CONTROL_USB)
	(void)remappr_control_usb_send_event(REMAPPR_CONTROL_USB_EVT_INPUT, rec,
					     sizeof(rec));
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	(void)remappr_ble_control_send_event(REMAPPR_CONTROL_USB_EVT_INPUT, rec,
					     sizeof(rec));
#endif
}
#endif /* REMAPPR_HAVE_LOCAL_CONTROL_TX */

#endif /* REMAPPR_HAVE_CONTROL */

#else

static const struct remappr_keymap *load_stored_config(void)
{
	return NULL;
}

#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */

/* Poll cadence so tap-hold / debounce deadlines fire without a new key. */
#define KB_TICK_MS CONFIG_REMAPPR_KB_TICK_MS

static uint32_t now_us(void)
{
	return (uint32_t)k_uptime_get_32() * 1000U;
}

/* ---- §44.3 behavior action sinks ----------------------------------------
 *
 * The engine is platform-pure: non-HID behaviors (system / output / lighting)
 * report through callbacks and the app maps them onto real ops. Each sink is
 * compiled only where its transport exists; until registered the behavior is a
 * no-op (engine contract). Mouse is intentionally NOT wired here — keyboard_node
 * carries no mouse HID interface on any board; that needs a composite USB
 * descriptor + per-board hid_mouse node + an app motion-repeat timer (follow-up).
 */

#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log_ctrl.h> /* runtime log level for the &debug verb */
#if defined(CONFIG_POWEROFF)
#include <zephyr/sys/poweroff.h>
#endif
#if defined(CONFIG_RETENTION_BOOT_MODE)
#include <zephyr/retention/bootmode.h>
#endif

/* §5.2-I &extpower: toggle a board-declared peripheral-power rail. The GPIO is
 * config-driven — a devicetree node labelled `ext_power` with a `gpios` phandle,
 * per the universal-config mandate (no hardcoded pins). Boards with no switched
 * rail omit the node and the verb is a logged no-op. */
#if DT_NODE_EXISTS(DT_NODELABEL(ext_power)) &&                                  \
	DT_NODE_HAS_PROP(DT_NODELABEL(ext_power), gpios)
#define KB_HAVE_EXT_POWER 1
static const struct gpio_dt_spec kb_ext_power =
	GPIO_DT_SPEC_GET(DT_NODELABEL(ext_power), gpios);
static bool kb_ext_power_on;
#endif

/* Configure the peripheral-power rail as an output driven ON, so peripherals
 * power up at boot. No-op where the board declares no rail. */
static void extpower_init(void)
{
#if defined(KB_HAVE_EXT_POWER)
	if (!gpio_is_ready_dt(&kb_ext_power)) {
		LOG_WRN("ext-power GPIO not ready");
		return;
	}
	if (gpio_pin_configure_dt(&kb_ext_power, GPIO_OUTPUT_ACTIVE) == 0) {
		kb_ext_power_on = true;
	}
#endif
}

/* §5.2-I &debug: flip verbose logging at runtime. The level change needs
 * CONFIG_LOG_RUNTIME_FILTERING (off by default to save RAM); the flag is tracked
 * regardless so a build that opts in — or future tooling — can read it. */
static atomic_t kb_debug_on;

static void engine_debug_toggle(void)
{
	bool on = atomic_get(&kb_debug_on) == 0;

	atomic_set(&kb_debug_on, on ? 1 : 0);
#if defined(CONFIG_LOG_RUNTIME_FILTERING)
	uint32_t n = log_src_cnt_get(Z_LOG_LOCAL_DOMAIN_ID);

	for (uint32_t i = 0; i < n; i++) {
		(void)log_filter_set(NULL, Z_LOG_LOCAL_DOMAIN_ID, (int16_t)i,
				     on ? LOG_LEVEL_DBG : LOG_LEVEL_INF);
	}
#endif
	LOG_INF("Debug logging %s", on ? "on" : "off");
}

/* REMAPPR_BH_SYSTEM: reset / bootloader / soft-off. */
static void engine_system_action(void *user, enum remappr_system_action action)
{
	ARG_UNUSED(user);

	switch (action) {
	case REMAPPR_SYS_RESET:
		LOG_INF("System behavior: reset");
		sys_reboot(SYS_REBOOT_COLD);
		break;
	case REMAPPR_SYS_BOOTLOADER:
		LOG_INF("System behavior: bootloader");
#if defined(CONFIG_RETENTION_BOOT_MODE)
		(void)bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
#endif
		sys_reboot(SYS_REBOOT_COLD);
		break;
	case REMAPPR_SYS_SOFT_OFF:
		LOG_INF("System behavior: soft-off");
#if defined(CONFIG_POWEROFF)
		sys_poweroff(); /* does not return */
#else
		LOG_WRN("soft-off: CONFIG_POWEROFF disabled — ignoring");
#endif
		break;
	/* §5.2-I device verbs — dispatched here; the platform op is board-specific
	 * and wired incrementally (the behavior + callback path is complete). */
	case REMAPPR_SYS_EXT_POWER_TOGGLE:
#if defined(KB_HAVE_EXT_POWER)
		kb_ext_power_on = !kb_ext_power_on;
		(void)gpio_pin_set_dt(&kb_ext_power, kb_ext_power_on ? 1 : 0);
		LOG_INF("System behavior: ext-power -> %s",
			kb_ext_power_on ? "on" : "off");
#else
		LOG_INF("System behavior: ext-power toggle — no ext_power rail "
			"in devicetree; no-op");
#endif
		break;
	case REMAPPR_SYS_CLEAR_STORAGE: {
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
		int rc = remappr_config_store_wipe(&cfg_store);

		LOG_INF("System behavior: clear storage (%s; built-in defaults "
			"apply on next boot)",
			rc == REMAPPR_STORE_OK ? "ok" : "io-error");
#else
		LOG_INF("System behavior: clear storage — no persistent store; "
			"no-op");
#endif
		break;
	}
	case REMAPPR_SYS_DEBUG_TOGGLE:
		engine_debug_toggle();
		break;
	case REMAPPR_SYS_NKRO_TOGGLE:
		remappr_hid_set_nkro(!remappr_hid_nkro_enabled());
		break;
	case REMAPPR_SYS_SWAP_KEYS:
		/* Runtime key-position swaps need an app-provided swap table in
		 * the config blob (not yet emitted by the compiler); surfaced,
		 * not silently dropped. */
		LOG_INF("System behavior: swap keys — no swap table in config; "
			"no-op");
		break;
	default:
		break;
	}
}

#if defined(CONFIG_REMAPPR_BLE)
/* REMAPPR_BH_OUTPUT: host/transport select. The keyboard report fans to every
 * compiled transport in engine_report(), so USB/BLE muxing is mostly a host-
 * pick on the BLE side; the BT_* verbs drive the profile-slot manager. */
static void engine_output_action(void *user, enum remappr_output_action action,
				 uint8_t profile)
{
	ARG_UNUSED(user);

	switch (action) {
	case REMAPPR_OUT_BLE:
		if (profile != REMAPPR_OUTPUT_NO_PROFILE) {
			(void)remappr_ble_select_profile(profile);
		}
		break;
	case REMAPPR_OUT_BT_NEXT:
		(void)remappr_ble_next_profile();
		break;
	case REMAPPR_OUT_BT_PREV:
		(void)remappr_ble_prev_profile();
		break;
	case REMAPPR_OUT_BT_CLEAR:
		(void)remappr_ble_clear_profile(
			profile == REMAPPR_OUTPUT_NO_PROFILE ? 0U : profile);
		break;
	case REMAPPR_OUT_USB:
	case REMAPPR_OUT_TOGGLE:
	case REMAPPR_OUT_NONE:
	case REMAPPR_OUT_BT_DISCONNECT:
	default:
		/* No explicit USB/BLE output mux yet (both fan in engine_report);
		 * no host-disconnect API exposed. Surfaced, not silently dropped. */
		LOG_INF("Output behavior %d (profile %u): unhandled — no-op",
			(int)action, profile);
		break;
	}
}
#endif /* CONFIG_REMAPPR_BLE */

#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>

/* Step size for the relative lighting verbs (hue/sat/val/speed nudges). */
#define RGB_STEP 16U

static uint8_t rgb_add_sat(uint8_t v, uint8_t step)
{
	return (v > (uint8_t)(255U - step)) ? 255U : (uint8_t)(v + step);
}

static uint8_t rgb_sub_sat(uint8_t v, uint8_t step)
{
	return (v < step) ? 0U : (uint8_t)(v - step);
}

/* REMAPPR_BH_LIGHTING: drive the §7 RGB effect state. A per-key static map (when
 * present) takes render priority over effects, so effect verbs may not be
 * visible on a per-key-mapped node — the verb still latches. `target` is logged
 * but not yet honored (single strip). */
static void engine_lighting_action(void *user,
				   const struct remappr_lighting_event *ev)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	if (!remappr_rgb_led_current(&s)) {
		s = (struct remappr_rgb_sync){ .effect = REMAPPR_RGB_SOLID,
					       .hue = 0U, .sat = 255U,
					       .val = 128U, .speed = 2U };
	}

	switch (ev->action) {
	case REMAPPR_LIGHT_OFF:
		s.effect = REMAPPR_RGB_OFF;
		break;
	case REMAPPR_LIGHT_ON:
		if (s.effect == REMAPPR_RGB_OFF) {
			s.effect = REMAPPR_RGB_SOLID;
		}
		break;
	case REMAPPR_LIGHT_TOGGLE:
		s.effect = (s.effect == REMAPPR_RGB_OFF) ? REMAPPR_RGB_SOLID
							 : REMAPPR_RGB_OFF;
		break;
	case REMAPPR_LIGHT_BRI_UP:
		s.val = rgb_add_sat(s.val, RGB_STEP);
		break;
	case REMAPPR_LIGHT_BRI_DOWN:
		s.val = rgb_sub_sat(s.val, RGB_STEP);
		break;
	case REMAPPR_LIGHT_HUE_UP:
		s.hue = (uint8_t)(s.hue + RGB_STEP); /* hue wraps the circle */
		break;
	case REMAPPR_LIGHT_HUE_DOWN:
		s.hue = (uint8_t)(s.hue - RGB_STEP);
		break;
	case REMAPPR_LIGHT_SAT_UP:
		s.sat = rgb_add_sat(s.sat, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SAT_DOWN:
		s.sat = rgb_sub_sat(s.sat, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SPEED_UP:
		s.speed = rgb_add_sat(s.speed, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SPEED_DOWN:
		s.speed = rgb_sub_sat(s.speed, RGB_STEP);
		break;
	case REMAPPR_LIGHT_EFFECT_NEXT:
		s.effect = (uint8_t)((s.effect + 1U) % REMAPPR_RGB_EFFECT_COUNT);
		break;
	case REMAPPR_LIGHT_EFFECT_PREV:
		s.effect = (s.effect == 0U)
				   ? (uint8_t)(REMAPPR_RGB_EFFECT_COUNT - 1U)
				   : (uint8_t)(s.effect - 1U);
		break;
	case REMAPPR_LIGHT_CYCLE:
		s.effect = REMAPPR_RGB_CYCLE;
		break;
	case REMAPPR_LIGHT_COLOR:
		/* canonical hue 0..360, sat/val 0..100 -> 0..255 */
		s.effect = REMAPPR_RGB_SOLID;
		s.hue = (uint8_t)(((uint32_t)ev->hue * 255U) / 360U);
		s.sat = (uint8_t)(((uint32_t)ev->sat * 255U) / 100U);
		s.val = (uint8_t)(((uint32_t)ev->val * 255U) / 100U);
		break;
	case REMAPPR_LIGHT_SET:
		s.val = (uint8_t)(((uint32_t)ev->val * 255U) / 100U);
		break;
	default:
		break;
	}

	if (ev->target != REMAPPR_LIGHT_UNDERGLOW) {
		LOG_DBG("Lighting target %u not yet routed (single strip)",
			ev->target);
	}

	LOG_INF("Lighting sink: action=%u -> effect=%u hue=%u sat=%u val=%u",
		ev->action, s.effect, s.hue, s.sat, s.val);

	(void)remappr_rgb_led_set(&s);
}
#endif /* CONFIG_REMAPPR_RGB_LED */

#if !defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Register the §44.3 action sinks against the engine. Call after engine init.
 * The §F personality adapter replaces this (it registers the same engine
 * callbacks through the action resolver), so it is compiled out when the adapter
 * owns the discrete sinks — avoiding an unused-function warning. */
/* REMAPPR_BH_UNICODE: emit a codepoint per the host's Unicode input method. The
 * per-OS sequence is wired incrementally; the behavior + callback are complete. */
static void engine_unicode_action(void *user, uint32_t codepoint)
{
	ARG_UNUSED(user);
	LOG_INF("Unicode behavior: U+%04X (TODO: host input-method sequence)",
		(unsigned int)codepoint);
}

/* REMAPPR_BH_AUTOCORRECT: the on-device corrector toggled on/off (the corrector
 * module itself is a separate feature). */
static void engine_autocorrect_action(void *user, bool enabled)
{
	ARG_UNUSED(user);
	LOG_INF("Autocorrect behavior: %s", enabled ? "on" : "off");
}

/* REMAPPR_BH_PERIPHERAL (§5.2-J): forward to the device driver. Most peripherals
 * are HW-gated / app-side; this logs the dispatch so the path is observable. */
static void engine_peripheral_action(void *user, enum remappr_peripheral_kind kind,
				     uint16_t code)
{
	ARG_UNUSED(user);
	LOG_INF("Peripheral behavior: kind=%u code=%u (TODO: drive the device)",
		(unsigned int)kind, (unsigned int)code);
}

/* REMAPPR_BH_CONSUMER: forward the Consumer-page usage (0 on release) to the USB
 * consumer-control interface. Returns -ENODEV on a board with no such interface,
 * where the media key is simply a no-op. */
static void engine_consumer_action(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	(void)remappr_hid_consumer(usage);
}

/* REMAPPR_BH_SYS_CTRL: forward the GD System Control usage (0 on release) to the
 * USB system-control interface. Returns -ENODEV on a board with no such
 * interface, where the power/sleep/wake key is simply a no-op. */
static void engine_sysctrl_action(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	(void)remappr_hid_sysctrl(usage);
}

static void engine_register_sinks(void)
{
	remappr_engine_set_system_cb(&engine, engine_system_action, NULL);
	remappr_engine_set_unicode_cb(&engine, engine_unicode_action, NULL);
	remappr_engine_set_autocorrect_cb(&engine, engine_autocorrect_action, NULL);
	remappr_engine_set_peripheral_cb(&engine, engine_peripheral_action, NULL);
	remappr_engine_set_consumer_cb(&engine, engine_consumer_action, NULL);
	remappr_engine_set_sysctrl_cb(&engine, engine_sysctrl_action, NULL);
#if defined(CONFIG_REMAPPR_BLE)
	remappr_engine_set_output_cb(&engine, engine_output_action, NULL);
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	remappr_engine_set_lighting_cb(&engine, engine_lighting_action, NULL);
#endif
}
#endif /* !CONFIG_REMAPPR_PERSONALITY_ADAPTER */

/* Engine output sink: fan the settled keyboard state to every compiled output
 * transport (USB HID, BLE HOGP, 2.4 GHz radio). Each submit no-ops with
 * -EAGAIN when its host is not ready, so the report goes wherever a host is
 * currently listening. */
static void engine_report(void *user, const struct remappr_kbd_state *state)
{
	int err;

	ARG_UNUSED(user);

	remappr_hid_set_modifiers(state->modifiers);
#if defined(CONFIG_REMAPPR_BLE)
	remappr_ble_set_modifiers(state->modifiers);
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	remappr_radio_set_modifiers(state->modifiers);
#endif
	for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
		bool down = (state->bitmap[usage >> 3] &
			     (1U << (usage & 0x7))) != 0;

		remappr_hid_set_key(usage, down);
#if defined(CONFIG_REMAPPR_BLE)
		remappr_ble_set_key(usage, down);
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
		remappr_radio_set_key(usage, down);
#endif
	}

	err = remappr_hid_submit();
	if (err && err != -EAGAIN) {
		LOG_WRN("HID report submit failed (%d)", err);
	}
#if defined(CONFIG_REMAPPR_BLE)
	err = remappr_ble_submit();
	if (err && err != -EAGAIN) {
		LOG_WRN("BLE report submit failed (%d)", err);
	}
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_submit();
	if (err && err != -EAGAIN) {
		LOG_WRN("Radio report submit failed (%d)", err);
	}
#endif
}

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Route sink for the §F personality adapter: a RESOLVED descriptor demuxed back
 * to the same per-kind transport handlers used by the direct path — no transport
 * code is duplicated. The adapter has already personality-gated and validated the
 * action, so this only dispatches. keyboard_node has no pointer interface yet
 * (§F OQ2), so that kind is surfaced and dropped. */
static void adapter_route(void *user,
			  const struct remappr_output_descriptor *desc)
{
	ARG_UNUSED(user);

	switch (desc->kind) {
	case REMAPPR_ACT_SYSTEM:
		engine_system_action(
			NULL, (enum remappr_system_action)desc->u.system.action);
		break;
	case REMAPPR_ACT_CONSUMER:
		(void)remappr_hid_consumer(desc->u.consumer.usage);
		break;
#if defined(CONFIG_REMAPPR_BLE)
	case REMAPPR_ACT_OUTPUT:
		engine_output_action(
			NULL, (enum remappr_output_action)desc->u.output.action,
			desc->u.output.profile);
		break;
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	case REMAPPR_ACT_LIGHTING:
		engine_lighting_action(NULL, &desc->u.lighting);
		break;
#endif
	default:
		LOG_DBG("adapter: unrouted descriptor kind %u", desc->kind);
		break;
	}
}
#endif /* CONFIG_REMAPPR_PERSONALITY_ADAPTER */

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
