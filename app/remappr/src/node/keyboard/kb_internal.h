/*
 * Remappr keyboard_node app — INTERNAL shared declarations (not a public API).
 *
 * The keyboard_node entry point is split across translation units for
 * navigability (the dongle uses the same idiom: dongle_internal.h). main.c is
 * the composition root (boot paths + run loop + transport bring-up); the kb_*.c
 * units own one responsibility each and reach shared state through these
 * declarations. Every file-scope object is DEFINED in exactly one owning TU and
 * reached elsewhere via the extern below — never duplicated.
 *
 * The DT-derived geometry macros (KB_NUM_POSITIONS, KB_MAX_LAYERS, …) are pure
 * devicetree queries: every TU that includes this header re-evaluates them to
 * the identical value, so an array sized by one in its owning TU matches an
 * extern of the same dimension elsewhere.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_KB_INTERNAL_H_
#define REMAPPR_KB_INTERNAL_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/devicetree.h>

#include <remappr/app_loop.h> /* wake the run loop from another thread */
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h> /* the follower routing predicates below */
#endif

/* ---- Physical layout + position mapping (owned by kb_layout.c) -----------
 *
 * Each board's `remappr,keymap` devicetree node is the single source for where
 * every engine position sits (placement -> geometry) and what it does (per-layer
 * actions). The matrix is wired by `wiring`/CELL, which generates the Zephyr
 * input-keymap with code = REMAPPR_KB_POS_BASE + position (keymap-dsl §7), so a
 * matrix event's code IS its position; off-matrix inputs (an onboard button)
 * keep an INPUT_KEY_* code listed in `extra-input-codes`. keymap[] holds the
 * off-matrix codes (const, from devicetree); the physical geometry is resolved at
 * boot into a separate table (kb_key_geom()); a position's no-config (§24)
 * default HID label is its built-in layer-0 action.
 */
struct keymap_entry {
	/* INPUT_KEY_* for an off-matrix position (onboard button, bench input);
	 * unused (0) for a matrix position, whose code is the position itself. */
	uint16_t input_code;
};

#define KB_KEYMAP_NODE DT_NODELABEL(remappr_keymap)

/* ---- Position counts (keymap-dsl §7) -------------------------------------
 *
 * The matrix position count is the entry count of the `scan` node's generated
 * input-keymap; DT positions are matrix THEN off-matrix, one placement KEY()
 * each. Counts use DT_PROP_LEN (not DT_FOREACH) so KB_NUM_MATRIX can index a
 * designated initializer without nesting a DT_FOREACH inside another. */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE)
#if DT_NODE_HAS_PROP(KB_KEYMAP_NODE, scan)
#define KB_NUM_MATRIX \
	DT_PROP_LEN(DT_CHILD(DT_PHANDLE(KB_KEYMAP_NODE, scan), keymap), keymap)
#else
/* Buttons-only node (no scan matrix): all positions are extra-input-codes. */
#define KB_NUM_MATRIX 0
#endif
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

/* Extra inputs: `remappr,extra-input` nodes (dts/bindings/remappr,extra-input.yaml)
 * declare off-matrix keys outside the keymap node — a board button, a test rig —
 * without editing the keymap. They take the positions after the keymap's, in
 * instance order, and type their own label until the config binds them. */
#define KB_NUM_EXTRA_NODES DT_NUM_INST_STATUS_OKAY(remappr_extra_input)

/* Total engine positions: DT positions (matrix + off-matrix) plus extra-input
 * nodes; at least one (the headless inert position). */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE) || KB_NUM_EXTRA_NODES > 0
#define KB_NUM_POSITIONS (KB_DT_POSITIONS + KB_NUM_EXTRA_NODES)
#else
#define KB_NUM_POSITIONS 1
#endif

/* This node's key space as the u8 rows x cols a HELLO and a side map carry:
 * exactly KB_NUM_POSITIONS up to 255 positions, rounded up past that. */
#define KB_GEOM_COLS ((uint8_t)(KB_NUM_POSITIONS < 255 ? KB_NUM_POSITIONS : 255))
#define KB_GEOM_ROWS ((uint8_t)DIV_ROUND_UP(KB_NUM_POSITIONS, KB_GEOM_COLS))

/* Engine positions: the per-position state remappr_engine is given (main.c).
 * A node's engine only ever sees its own positions (code_to_position), plus
 * the slot an encoder tap borrows past the keymap. A mode-A build can be the
 * coordinator, whose engine runs the whole cluster's keymap with positions
 * forwarded by its followers, so it keeps room for the widest keymap the
 * decoder accepts. */
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
#define KB_ENGINE_POSITIONS REMAPPR_BEHAVIOR_POSITIONS_MAX
#else
#define KB_ENGINE_POSITIONS (KB_NUM_POSITIONS + 1)
#endif

/* Engine layer capacity (keymap-dsl §5.4) and the count of layer_* child nodes
 * actually defined on the keymap node. A board with a keymap node sizes the
 * layer store from its max-layers; headless builds have one layer. */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE)
#define KB_MAX_LAYERS DT_PROP(KB_KEYMAP_NODE, max_layers)
#define KB_LAYER_ADD_ONE(child) +1
#define KB_NUM_LAYER_NODES \
	(0 DT_FOREACH_CHILD_STATUS_OKAY(KB_KEYMAP_NODE, KB_LAYER_ADD_ONE))
#else
#define KB_MAX_LAYERS 1
#define KB_NUM_LAYER_NODES 0
#endif

/* Encoders and sliders the devicetree declares: each gpio-qdec node is an
 * ENCODER part (drivers/input/remappr_qdec_adapter.c), each remappr,slider node
 * a SLIDER part. They size the config's encoder and slider binding pools. */
#define KB_DT_ENCODERS DT_NUM_INST_STATUS_OKAY(gpio_qdec)
#define KB_DT_SLIDERS  DT_NUM_INST_STATUS_OKAY(remappr_slider)

/* Rotary encoders this node owns: its ENCODER parts. Used to declare our own
 * geometry at join and as the floor of the cluster encoder space — a follower's
 * encoders are placed above the ones we own. */
uint8_t kb_num_encoders(void);

/* An encoder detent reaches the run loop through kb_msgq like a key, in a code
 * space of its own: code = REMAPPR_KB_ENCODER_BASE + cluster encoder index, with
 * the DIRECTION in kb_event.value (enum remappr_encoder_dir). Chosen above the
 * §N4c cluster-position space so the three ranges cannot alias. The index is a
 * u8, so only REMAPPR_KB_ENCODER_BASE + 0..255 is ever used. */
#define REMAPPR_KB_ENCODER_BASE 0xC000U
/* A follower's detent the coordinator resolved to a cluster encoder index sits
 * 0x100 above, so the run loop offsets only this node's own detents (§5.3). */
#define REMAPPR_KB_CLUSTER_ENCODER_BASE (REMAPPR_KB_ENCODER_BASE + 0x100U)

/* A mode-A follower's slider move (slider cluster proposal A1) reaches the run
 * loop the same way: code = REMAPPR_KB_SLIDER_BASE + cluster slider index, the
 * position 0..255 in kb_event.value. Above the encoder range (a u8 index there
 * ends at 0xC0FF), below the pointer code. */
#define REMAPPR_KB_SLIDER_BASE 0xD000U

/* A follower-forwarded §F pointer edge (node-bus RX thread) reaches the pointer
 * state on the run-loop thread through kb_msgq too, so that state has exactly one
 * owner. One reserved code, far above every encoder index; kb_event.value packs
 * op << 16 | code << 8 | pressed (KB_POINTER_EVT_* below). */
#define REMAPPR_KB_POINTER_CODE 0xFFFFU
#define KB_POINTER_EVT_PACK(op, code, pressed)                                 \
	((int32_t)(((uint32_t)(op) << 16) | ((uint32_t)(code) << 8) |          \
		   ((pressed) ? 1U : 0U)))
#define KB_POINTER_EVT_OP(v)      ((uint8_t)(((uint32_t)(v) >> 16) & 0xFFU))
#define KB_POINTER_EVT_CODE(v)    ((uint8_t)(((uint32_t)(v) >> 8) & 0xFFU))
#define KB_POINTER_EVT_PRESSED(v) (((uint32_t)(v) & 1U) != 0U)

/* Which encoder the input device @p src is: its rank among the board's
 * ENCODER parts (devicetree order), or -1 when @p src is not an encoder. The
 * device names the encoder, not the axis code it reports, so two encoders on
 * the same axis stay two encoders. */
int kb_encoder_index(const void *src);

/* §15 TBL_MOUSE pointer settings from the active blob (owned by kb_config.c).
 * An absent table reads as all-zero = keep the built-in ramp; NULL on a board
 * with no config store, read the same way. */
struct remappr_mouse_config;
#if defined(CONFIG_REMAPPR_HID_MOUSE)
const struct remappr_mouse_config *kb_mouse_config(void);
#endif

#if defined(CONFIG_REMAPPR_HID_MOUSE) && defined(CONFIG_REMAPPR_BEHAVIOR)
/* §F pointer output (kb_pointer.c). kb_pointer_action() takes one key EDGE of a
 * REMAPPR_ACT_POINTER binding — a button, or a held move/scroll direction;
 * kb_pointer_tick() is called every run-loop iteration and turns a held direction
 * into motion once per KB tick period. Both run on the run-loop thread only (a
 * follower's forwarded edge is marshalled there via REMAPPR_KB_POINTER_CODE). A
 * departed follower's held edges are released by node_bus's synthesized
 * releases, so no separate release-all path is needed. */
void kb_pointer_action(uint8_t op, uint8_t code, bool pressed, uint16_t magnitude);
void kb_pointer_tick(void);
/* True while a move/scroll direction is held: the run loop then ticks. */
bool kb_pointer_busy(void);
#else
static inline void kb_pointer_action(uint8_t op, uint8_t code, bool pressed,
				     uint16_t magnitude)
{
	(void)op;
	(void)code;
	(void)pressed;
	(void)magnitude;
}
static inline void kb_pointer_tick(void) { }
static inline bool kb_pointer_busy(void) { return false; }
#endif

/* §5.2-B base-layer persistence (owned by kb_engine.c). &setbasesaved switches
 * the base layer and calls kb_base_layer_persist() to record it; kb_base_layer_
 * restore() applies the stored layer at boot and again after every COMMIT (a
 * keymap swap resets the engine's base layer). Both are no-ops without
 * CONFIG_SETTINGS. */
struct remappr_engine;
void kb_base_layer_persist(void *user, uint8_t base_layer);
void kb_base_layer_restore(struct remappr_engine *e);
/* §5.2-E unicode input method: same store, set over the control plane
 * (GET/SET_UNICODE_MODE) rather than by a behavior. Both are no-ops without
 * CONFIG_SETTINGS, where the selection simply does not survive a reboot. */
void kb_unicode_mode_persist(uint8_t mode);
void kb_unicode_mode_restore(struct remappr_engine *e);

/* keymap[] is owned by kb_layout.c. layout_build() resolves each position's
 * physical geometry at boot; kb_key_geom() returns it (keymap-dsl §6, for
 * GET_KEY_LAYOUT). code_to_position() maps a raw input code back to its engine
 * position. */
extern const struct keymap_entry keymap[KB_NUM_POSITIONS];
struct remappr_key_geom; /* <remappr/keymap_parse.h> */
void layout_build(void);
const struct remappr_key_geom *kb_key_geom(uint16_t position);
int code_to_position(uint16_t code);

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A: an absolute whole-cluster position the coordinator RX path
 * (kb_node_bus.c) resolved from a follower's raw event rides kb_msgq as
 * REMAPPR_KB_CLUSTER_POS_BASE + position, so it reaches the engine on the run-loop
 * thread like a local key; code_to_position maps it straight back to the position
 * (the engine bounds-checks it against the loaded cluster keymap's num_positions).
 * Chosen above the matrix code space (REMAPPR_KB_POS_BASE = 0x1000) and every
 * INPUT_KEY_* code so a real input code can never alias a cluster position. */
#define REMAPPR_KB_CLUSTER_POS_BASE 0x8000U

/* §N4c mode-A: the coordinator's decoded + validated cluster address map
 * (TBL_CLUSTER), or NULL when this node declares no cluster or its map failed the
 * §21 keymap-fit/overlap gate (degraded to mode B). Owned by kb_config.c
 * (decoded at config-load beside the keymap); the node-bus RX path reads it to
 * resolve a mode-A follower's raw position against the whole-cluster keymap. */
struct remappr_cluster_config; /* fwd-decl: consumers pull <remappr/config_blob.h> */
const struct remappr_cluster_config *kb_cluster_config(void);

/* §N4c self-describing join: PLACE a follower the static map never mentioned. Given
 * what the follower declared about itself in its HELLO (its UID and the matrix it
 * scans), assign it a range in this node's cluster address space — after this
 * node's own key space and after every range already claimed — and activate the
 * map. Idempotent per UID (a re-join keeps the range it already holds), so the
 * coordinator needs no per-follower config: plug a node in and its keys resolve.
 *
 * @return true when the follower holds a range afterwards; false when it declares
 * no key space, when the cluster table is full, or when the range would not fit
 * the loaded cluster keymap (§21) — the caller then retracts mode A so the
 * follower self-resolves to HID rather than forwarding positions that cannot land.
 */
/* §5.3: a follower whose @p side (REMAPPR_SIDE_*, from its HELLO) is in the side
 * map is placed at that side's range in every address space, so the numbering
 * does not depend on who coordinates. */
bool kb_cluster_place(const uint8_t *uid, uint8_t uid_len, uint8_t rows, uint8_t cols,
		      uint16_t encoder_count, uint8_t slider_count, uint8_t side);

struct remappr_cluster_node; /* <remappr/config_blob.h> */

/* Slider cluster proposal A2: give a placed (or statically mapped) follower a
 * range of the cluster slider space for the @p slider_count sliders its HELLO
 * declared: its @p side's range, else above the side map (above this node's
 * own when side numbering is off). @return true when it holds one afterwards
 * (or declared none). */
bool kb_cluster_place_sliders(struct remappr_cluster_node *node, uint8_t slider_count,
			      uint8_t side);

/* §5.3: where THIS node's own inputs sit in the cluster keymap: its side's
 * range while side numbering is on and the active keymap covers that range,
 * else all zero (its own keymap, unshifted). Run-loop thread. */
struct remappr_cluster_side_range; /* <remappr/config_blob.h> */
void kb_own_range(struct remappr_cluster_side_range *out);

/* §N4c: release the range a departed follower was PLACED in (node-bus departure
 * observer), so swapping modules does not slowly exhaust the cluster address
 * space. A statically mapped node is left alone — its entry is the config's. */
void kb_cluster_release(const uint8_t *uid, uint8_t uid_len);

/* §N4c mode-A per-reason RX drop counters (owned by kb_node_bus.c): NO_NODE (a
 * source absent from the cluster map) and OOB (a position past the follower's
 * rows*cols). Read by the GET_CLUSTER_DIAG source so a bench sees why a mode-A key
 * did not resolve. Either out pointer may be NULL. */
void kb_cluster_modea_drops(uint32_t *no_node, uint32_t *oob);

/* The cluster map is written on the main loop (a COMMIT re-decodes it) and read
 * on the node_bus thread (the mode-A RX resolve, placement, release). Hold this
 * lock around either; it is recursive, so a resolve may place under it. */
void kb_cluster_lock(void);
void kb_cluster_unlock(void);
#endif

/* ---- Raw input ingress (owned by kb_input.c) -----------------------------
 *
 * The input callback (or, under CONFIG_REMAPPR_UI_INPUT_SVC, the pump thread)
 * posts physical key/encoder events into kb_msgq; the run loop and the direct-M1
 * loop drain it. struct k_msgq is left incomplete here — every consumer of
 * kb_msgq already includes <zephyr/kernel.h> for the queue ops. */
struct kb_event {
	uint16_t code;
	int32_t value;
	/* Capture time (µs, now_us() domain), so the engine times a key by when it
	 * was pressed, not when the run loop got to it: kb_input.c stamps local keys
	 * at the input callback, and a forwarded mode-A cluster event (§N4c) carries
	 * the follower's press time. 0 = unstamped (e.g. a synthesized bench tap),
	 * where the run loop substitutes its own arrival time. */
	uint32_t time_us;
};

extern struct k_msgq kb_msgq;
/* kb_msgq as this node's own input producers see it (kb_input.c): the put that
 * never blocks, and the positions whose release found the queue full, which
 * the run loop releases after it drains the queue. */
struct remappr_device_runtime_input;
extern struct remappr_device_runtime_input kb_input;

/* ---- Stored config (owned by kb_config.c) --------------------------------
 *
 * The config store and control core are the device config service's
 * (remappr/device_config.h): load_stored_config() hands it the keyboard's
 * descriptor and returns the keymap decoded from the active app-pushed blob (or
 * the compiled-in safe blob in recovery), or NULL for the built-in fallback.
 * Under CONFIG_REMAPPR_CONFIG_STORE_FLASH the decode pools are exposed so the
 * RGB and diagnostics paths can read them; without it the function is a stub.
 * The externs use incomplete struct types on purpose — every consumer already
 * pulls the matching <remappr/config_*.h>. */
#if defined(CONFIG_REMAPPR_BEHAVIOR)
const struct remappr_keymap *load_stored_config(void);
/* The unified boot path's config_load hook: the active stored config (opens
 * the device config store), or -ENOENT. Decodes and applies nothing. */
int kb_boot_config_load(const uint8_t **blob, size_t *len);

/* §20: hand @p km's matrix scan timing (TBL_LAYER's tail) to the matrix parts
 * as their lowest config layer; the parts apply it with the config. */
void kb_apply_matrix_timing(const struct remappr_keymap *km);

/* kb_screen.c: redraw the screens when the active layer changed (run loop). */
void kb_screen_follow(void);

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
/* cfg_cells[] capacity, shared so the per-key RGB map sizes its color array to
 * match without seeing the file-static cfg_cells array. Never below the board's
 * own built-in grid, so the §24 seed of the built-in keymap (one BEHAVIOR record
 * per cell) fits the decode pools; the seed (kb_config.c) still trial-decodes
 * itself before it is written, for the pools this does not scale. */
#define KB_BUILTIN_CELLS (KB_MAX_LAYERS * KB_NUM_POSITIONS)
#define KB_CFG_CELLS_CAP                                                       \
	((CONFIG_REMAPPR_KB_CFG_CELLS > KB_BUILTIN_CELLS) ? CONFIG_REMAPPR_KB_CFG_CELLS \
							   : KB_BUILTIN_CELLS)
extern const struct remappr_config_pools cfg_pools;
extern struct remappr_keymap cfg_keymap;
/* The keyboard's other tables (TBL_MOUSE, TBL_RADIO, TBL_ACTION_BINDING,
 * TBL_AUTOCORRECT, the cluster tables) are config consumers in kb_config.c
 * (kb_tbl_*): device_config applies them on the boot load and every COMMIT,
 * and NULL returns each to its defaults. */
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
/* The same bind against whatever blob is active now. Boot calls this AFTER
 * remappr_engine_init(), which would otherwise zero the binding. */
void kb_bind_active_autocorrect(void);
#endif
#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */
#endif /* CONFIG_REMAPPR_BEHAVIOR */

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
/* Recovery verdict: the boot path (main.c) resolves and owns it; load_stored_
 * config() and the run loop read it. */
extern bool kb_safe_mode;
#endif

/* ---- Per-key RGB map (owned by kb_rgb.c) ---------------------------------
 *
 * The config-blob -> per-key color map path: control re-applies a freshly
 * committed blob via rgb_apply_blob(), the boot seed re-applies the stored one
 * via rgb_apply_from_store(), and the run loop / boot seed track the engine's
 * active layer through rgb_last_layer. The effect-driven lighting sink stays in
 * main.c. Guarded to match the definitions (per-key map needs the cfg pools). */
#if defined(CONFIG_REMAPPR_BEHAVIOR) && \
	defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH) && defined(CONFIG_REMAPPR_RGB_LED)
extern uint8_t rgb_last_layer;
void rgb_apply_blob(const uint8_t *blob, size_t len);
void rgb_apply_from_store(void);
#endif

/* ---- Engine + behavior action sinks (owned by main.c / kb_sinks.c) -------
 *
 * The one engine instance + its layer-0 cell grid (eng_cells, filled by
 * engine_setup) are defined in main.c, the composition root. engine_setup()
 * wires the action sinks via engine_register_sinks() — or, under the personality
 * adapter, routes them through adapter_route() — and registers engine_report()
 * as the engine's settled-state output callback. extpower_init() brings the
 * switched peripheral rail up at boot. */
#if defined(CONFIG_REMAPPR_BEHAVIOR)
#include <remappr/behavior.h> /* remappr_engine / remappr_behavior / remappr_kbd_state */
/* adapter_route's descriptor type is defined in <remappr/personality_adapter.h>;
 * forward-declared so its pointer parameter doesn't first-declare the tag in a
 * parameter list (-Werror) on builds that don't pull that header. */
struct remappr_output_descriptor;
extern struct remappr_engine engine;
extern struct remappr_behavior eng_cells[KB_MAX_LAYERS * KB_NUM_POSITIONS];
void extpower_init(void);
void engine_report(void *user, const struct remappr_kbd_state *state);
/* Re-drive the engine's current settled report once the host-link arbiter says
 * a report no host took left the host stale (remappr_host_link_replay_due) — a
 * dropped release must not stay held on the host until the next key event.
 * Owned by kb_sinks.c; the run loop calls it every tick (cheap when idle). */
void kb_report_retry(void);
/* Re-drive the engine's current report through the arbiter now (a link switch). */
void kb_report_redrive(void);

/* §5.5: adopt, on the run loop, the config the node bus pulled from the
 * coordinator (kb_config.c). No-op when nothing is pending. */
#if defined(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) && defined(CONFIG_REMAPPR_CLUSTER) && \
	defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH) && defined(CONFIG_REMAPPR_NODE_BUS)
void kb_config_sync_poll(void);
#else
static inline void kb_config_sync_poll(void) {}
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
/* The cluster uplink (kb_uplink.c, §5.4). */
void kb_uplink_register(void);
bool kb_uplink_active(void);
void kb_uplink_poll(void);
void kb_uplink_set_mode(uint8_t cluster_mode);
void kb_uplink_apply_config(const uint8_t *buf, size_t len);
/* §5.8 cluster_power (TBL_PERSONALITY byte 4); CONFIG_REMAPPR_CLUSTER_POWER. */
void kb_uplink_set_power(uint8_t cluster_power);
void kb_uplink_apply_power(const uint8_t *buf, size_t len);
#endif

/* A follower that forwards its input itself, not through the arbiter: a
 * node-bus build without the cluster uplink. */
/* Pointer edges are forwarded as edges, not through the arbiter: on a follower
 * while coordinated (or always, without the uplink). */
static inline bool kb_pointer_forwards(void)
{
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	return kb_uplink_active();
#elif defined(CONFIG_REMAPPR_NODE_BUS)
	return !remappr_node_bus_is_main();
#else
	return false;
#endif
}

/* Mode-A raw positions go upstream only while coordinated: alone, this node's
 * own engine types them. */
static inline bool kb_positions_forward(void)
{
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	return kb_uplink_active();
#else
	return true;
#endif
}

#define KB_FOLLOWER_FORWARDS()                                                   \
	(IS_ENABLED(CONFIG_REMAPPR_NODE_BUS) && !IS_ENABLED(CONFIG_REMAPPR_CLUSTER_UPLINK) && \
	 !remappr_node_bus_is_main())

/* ---- Node-bus HID forwarding (P7 universal node; owned by kb_node_bus.c) ----
 *
 * A follower forwards its settled keyboard report UPSTREAM as per-key input
 * events (resolved HID usage in input_id); engine_report calls kb_node_bus_forward
 * instead of a local host link. The master registers an upstream input sink that
 * drives each forwarded key onto the shared USB report. kb_node_bus_start() inits
 * the bus and arms the role-appropriate half. */
#if defined(CONFIG_REMAPPR_NODE_BUS)
int kb_node_bus_start(void);
/* Both role halves are declared in every node-bus build; the active role is a
 * runtime choice (remappr_node_bus_is_main) made per-report in engine_report.
 *
 * Coordinator side (owned by kb_sinks.c; called from the node_bus RX thread):
 * merge a follower-forwarded key into the report + re-drive the active host link, */
void kb_coordinator_apply_remote(uint8_t src, uint8_t usage, bool pressed);
/* and apply a follower-forwarded Consumer-page usage (0 = release): the last
 * press owns the channel, and only its source's release clears it. */
void kb_coordinator_apply_remote_consumer(uint8_t src, uint16_t usage);
/* and likewise a follower-forwarded GD System Control usage (0 = release). */
void kb_coordinator_apply_remote_sysctrl(uint8_t src, uint16_t usage);
/* This node's own usage (0 = release), merged with the followers' on the same link. */
void kb_coordinator_apply_local_consumer(uint16_t usage);
void kb_coordinator_apply_local_sysctrl(uint16_t usage);
/* Follower side (owned by kb_node_bus.c): forward this node's settled report, */
void kb_node_bus_forward(const struct remappr_kbd_state *state);
/* and its resolved Consumer-page usage (0 = release), upstream to the coordinator. */
void kb_node_bus_forward_consumer(uint16_t usage);
/* and its resolved GD System Control usage (0 = release) the same way — a
 * follower has no local host link, so a &syscontrol key is otherwise inert. */
void kb_node_bus_forward_sysctrl(uint16_t usage);
/* Keep those forward values current while this node drives its own link, so a
 * demotion re-emits only what is still held. */
void kb_node_bus_track_consumer(uint16_t usage);
void kb_node_bus_track_sysctrl(uint16_t usage);

/* §F: forward one pointer-action edge (button / move / scroll) upstream, so a
 * follower's mouse binding lands on the coordinator's host link. */
void kb_node_bus_forward_pointer(uint8_t op, uint8_t code, bool pressed);
/* Retry every forward edge the bus refused (upstream not READY during a
 * (re)join, TX queue full). The forward caches commit an edge only once it is
 * accepted; the run loop calls this every iteration (cheap when nothing is
 * pending). Run-loop thread. */
void kb_node_bus_forward_retry(void);
/* True while kb_node_bus_forward_retry() has something to re-send: the run loop
 * then keeps ticking instead of sleeping until the next event. */
bool kb_node_bus_forward_pending(void);
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode A: forward one raw local position edge upstream (the run loop calls
 * it while remappr_node_bus_position_mode_active()), stamped with its capture
 * time @p time_us (now_us() clock; 0 = unstamped, use the send time). A refused
 * edge is retried by kb_node_bus_forward_retry(); a press and release both
 * refused cancel. */
void kb_node_bus_forward_position(uint16_t pos, bool pressed, uint32_t time_us);
#endif
/* §N5a role failover: clear the forward edge-cache (kb_node_bus.c) and the merge
 * buffer (kb_sinks.c) on a runtime role change, so a rejoined follower re-syncs
 * its upstream forwarding and a freshly-degraded node starts from a clean report. */
void kb_node_bus_reset_forward(void);
void kb_coordinator_reset_remote(void);
#endif
/* Register the GD System Control sink. Called on BOTH sink paths: the §F action
 * model has no system-control kind, so the personality adapter does not cover
 * this behavior and would otherwise leave power/sleep/wake keys inert. */
void kb_register_sysctrl_sink(void);

/* Register the &peripheral sink (§5.2-J). Called on BOTH sink paths, like the
 * system-control sink: the adapter has no peripheral action kind. */
void kb_register_peripheral_sink(void);

/* The enum remappr_peripheral_kind values this build drives, as a bitmask
 * (bit = kind): what the store gate lets a config bind (audit 2026-11 E #34). */
uint32_t kb_peripheral_kinds(void);
#if !defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
void engine_register_sinks(void);
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/role.h> /* enum remappr_personality */
void adapter_route(void *user, const struct remappr_output_descriptor *desc);
/* Personality the output adapter resolves/gates actions for; the boot path sets
 * it from the resolved role before engine_setup(). Owned by kb_engine.c. */
extern enum remappr_personality kb_adapter_personality;
#endif

/* engine_setup(): resolve the layout, assemble the keymap from the DT layers +
 * composites (or the stored blob), and bring the engine up with its sinks. Owned
 * by kb_engine.c; the boot paths call it. */
void engine_setup(void);

/* The built-in (devicetree) keymap engine_setup() assembled. The COMMIT path
 * falls back to it when a freshly committed blob fails to decode. Owned by
 * kb_engine.c. */
const struct remappr_keymap *kb_builtin_keymap(void);

/* Hardware-capability bitmask from the compiled feature set (REMAPPR_CAP_*), the
 * one source for both the boot caps and the control GET_PERSONALITY_MAP. Owned
 * by main.c. */
uint32_t kb_caps_bits(void);

/* 1 ms-resolution uptime in microseconds. main.c owns it (the run loop stamps
 * key events + pumps the engine with it); kb_control reads it for input events. */
uint32_t now_us(void);
#endif /* CONFIG_REMAPPR_BEHAVIOR */

/* ---- Control plane (owned by kb_control.c) -------------------------------
 *
 * REMAPPR_HAVE_CONTROL: this node serves app control — over a local USB/BLE
 * transport, OR (relay-only) over the 2.4 GHz dongle relay (RUCP §6) when CONTROL
 * + the radio link are configured without a local transport. REMAPPR_HAVE_LOCAL_
 * CONTROL_TX: a local USB/BLE transport exists, so live input is fanned to it via
 * control_emit_input(). Computed here so main.c (run loop + boot) and kb_control.c
 * agree; both stay defined file-wide once set. kb_boot_state is the captured boot
 * verdict the GET_DIAGNOSTICS source (§20) reports. */
#if defined(CONFIG_REMAPPR_BEHAVIOR) && defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
#if defined(CONFIG_REMAPPR_CONTROL_USB) || defined(CONFIG_REMAPPR_BLE_CONTROL)
#define REMAPPR_HAVE_CONTROL 1
#endif
#if !defined(REMAPPR_HAVE_CONTROL) && defined(CONFIG_REMAPPR_CONTROL) && \
	defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#define REMAPPR_HAVE_CONTROL 1
#endif
#if defined(CONFIG_REMAPPR_CONTROL_USB) || defined(CONFIG_REMAPPR_BLE_CONTROL)
#define REMAPPR_HAVE_LOCAL_CONTROL_TX 1
#endif
#endif /* CONFIG_REMAPPR_BEHAVIOR && CONFIG_REMAPPR_CONFIG_STORE_FLASH */

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC) && defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
extern struct remappr_boot_state kb_boot_state;
#endif
#if defined(REMAPPR_HAVE_CONTROL)
void control_setup(void);
void control_poll(void);
#if defined(CONFIG_REMAPPR_BLE)
/* Wire the BLE glue's profile-slot manager (§13) into the control core, enabling
 * GET_PROFILE_STATUS / SELECT_PROFILE / CLEAR_PROFILE. Separate from
 * control_setup() because remappr_ble_profiles() is NULL until remappr_ble_init()
 * has run, and the control core must be up first (it registers the vendor-HID
 * control interface before the usbd device is enabled). Call after a successful
 * BLE init; a no-op if that init failed. */
void control_wire_profiles(void);
#endif
#endif
#if defined(REMAPPR_HAVE_LOCAL_CONTROL_TX)
void control_emit_input(uint16_t position, bool pressed);
#endif

#endif /* REMAPPR_KB_INTERNAL_H_ */
