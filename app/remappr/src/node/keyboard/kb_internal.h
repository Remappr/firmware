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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_KB_INTERNAL_H_
#define REMAPPR_KB_INTERNAL_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/devicetree.h>

#include <remappr/app_loop.h> /* wake the run loop from another thread */
#include <remappr/mouse.h> /* REMAPPR_MOUSE_BUTTONS */
#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
#include "joystick/joystick_app.h" /* JOYSTICK_KEY_COUNT */
#endif
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h> /* each encoder is an ENCODER part */
#endif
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

/* A pointer in the same node (a trackball): its buttons come next, one position per
 * HID button like on a mouse, whichever the board has. So the keymap node's
 * positions are the same with and without it. */
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
#define KB_POINTER_BUTTONS REMAPPR_MOUSE_BUTTONS
#else
#define KB_POINTER_BUTTONS 0
#endif

/* Extra inputs: `remappr,extra-input` nodes (dts/bindings/remappr,extra-input.yaml)
 * declare off-matrix keys outside the keymap node — a board button, a test rig —
 * without editing the keymap. They come next, in instance order, and type their own
 * label until the config binds them. */
#define KB_NUM_EXTRA_NODES DT_NUM_INST_STATUS_OKAY(remappr_extra_input)
#define KB_EXTRA_BASE      (KB_DT_POSITIONS + KB_POINTER_BUTTONS)

/* A gamepad in the same node: the buttons the board declares come last, so adding
 * them moves no position a stored keymap names. */
#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
#define KB_GAMEPAD_BUTTONS JOYSTICK_KEY_COUNT
#else
#define KB_GAMEPAD_BUTTONS 0
#endif
#define KB_GAMEPAD_BASE (KB_EXTRA_BASE + KB_NUM_EXTRA_NODES)

/* A pointer's and a gamepad's buttons have a native control; a key has none. */
#if defined(CONFIG_REMAPPR_NODE_MOUSE) || defined(CONFIG_REMAPPR_NODE_JOYSTICK)
#define KB_HAS_NATIVE 1
#endif

/* Total engine positions: DT positions (matrix + off-matrix), pointer buttons,
 * extra-input nodes and gamepad buttons; at least one (the headless inert position). */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE) || KB_POINTER_BUTTONS > 0 || KB_NUM_EXTRA_NODES > 0
#define KB_NUM_POSITIONS (KB_GAMEPAD_BASE + KB_GAMEPAD_BUTTONS)
#elif defined(CONFIG_REMAPPR_NODE_JOYSTICK)
#define KB_NUM_POSITIONS MAX(KB_GAMEPAD_BUTTONS, 1)
#else
#define KB_NUM_POSITIONS 1
#endif

/* This node's key space as the u8 rows x cols a HELLO and a side map carry:
 * exactly KB_NUM_POSITIONS up to 255 positions, rounded up past that. */
#define KB_GEOM_COLS ((uint8_t)(KB_NUM_POSITIONS < 255 ? KB_NUM_POSITIONS : 255))
#define KB_GEOM_ROWS ((uint8_t)DIV_ROUND_UP(KB_NUM_POSITIONS, KB_GEOM_COLS))

/* Engine positions: the per-position state remappr_engine is given (main.c).
 * A node's engine only ever sees its own positions (kb_input_position), plus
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
 * ENCODER part (drivers/input/qdec/remappr_qdec_adapter.c), each remappr,slider node
 * a SLIDER part. They size the config's encoder and slider binding pools. */
#define KB_DT_ENCODERS DT_NUM_INST_STATUS_OKAY(gpio_qdec)
#define KB_DT_SLIDERS  DT_NUM_INST_STATUS_OKAY(remappr_slider)

/* The encoders and sliders a config can name here: the board's own and, on a
 * cluster coordinator, its followers'. */
#if defined(CONFIG_REMAPPR_KB_CFG_CLUSTER_ENCODERS)
#define KB_ENCODER_SPACE (KB_DT_ENCODERS + CONFIG_REMAPPR_KB_CFG_CLUSTER_ENCODERS)
#else
#define KB_ENCODER_SPACE KB_DT_ENCODERS
#endif
#if defined(CONFIG_REMAPPR_SLIDER_SVC)
#define KB_SLIDER_SPACE (KB_DT_SLIDERS + CONFIG_REMAPPR_SLIDER_REMOTE_MAX)
#else
#define KB_SLIDER_SPACE 0
#endif

/* Rotary encoders this node owns: its ENCODER parts. Used to declare our own
 * geometry at join and as the floor of the cluster encoder space — a follower's
 * encoders are placed above the ones we own. */
static inline uint8_t kb_num_encoders(void)
{
#if defined(CONFIG_REMAPPR_PART)
	return remappr_part_class_count(REMAPPR_SENSOR_CLASS_ENCODER);
#else
	return 0U; /* no part registry: no encoder adapter, so no encoder */
#endif
}

/* ---- A cluster member's events in the input queue ------------------------
 *
 * The node-bus RX thread queues what a follower sent as NODE_INPUT_REMOTE
 * (node_input.h), so the engine and the pointer state have one owner, the run
 * loop. The code says what it is; the ranges below do not overlap.
 *
 * A follower's encoder detent: the base + its cluster encoder index (a u8),
 * the DIRECTION in value (enum remappr_encoder_dir). */
#define REMAPPR_KB_CLUSTER_ENCODER_BASE 0xC000U

/* A mode-A follower's slider move (slider cluster proposal A1): the base + its
 * cluster slider index, the position 0..255 in value. */
#define REMAPPR_KB_SLIDER_BASE 0xD000U

/* A follower-forwarded §F pointer edge: one reserved code; value packs
 * op << 16 | code << 8 | pressed (KB_POINTER_EVT_* below). */
#define REMAPPR_KB_POINTER_CODE 0xFFFFU
#define KB_POINTER_EVT_PACK(op, code, pressed)                                 \
	((int32_t)(((uint32_t)(op) << 16) | ((uint32_t)(code) << 8) |          \
		   ((pressed) ? 1U : 0U)))
#define KB_POINTER_EVT_OP(v)      ((uint8_t)(((uint32_t)(v) >> 16) & 0xFFU))
#define KB_POINTER_EVT_CODE(v)    ((uint8_t)(((uint32_t)(v) >> 8) & 0xFFU))
#define KB_POINTER_EVT_PRESSED(v) (((uint32_t)(v) & 1U) != 0U)
#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
/* With D5's per-source buttons the edge also carries its source short id in
 * the top byte. */
#define KB_POINTER_EVT_PACK_SRC(src, op, code, pressed)                        \
	((int32_t)(((uint32_t)(src) << 24) |                                   \
		   (uint32_t)KB_POINTER_EVT_PACK(op, code, pressed)))
#define KB_POINTER_EVT_SRC(v) ((uint8_t)((uint32_t)(v) >> 24))
#endif

/* §15 TBL_MOUSE pointer settings from the active blob (owned by kb_config.c).
 * An absent table reads as all-zero = keep the built-in ramp; NULL on a board
 * with no config store, read the same way. With a pointer in the node the table is
 * the pointer's (../mouse/mouse_config.c). */
struct remappr_mouse_config;
#if defined(CONFIG_REMAPPR_HID_MOUSE) && !defined(CONFIG_REMAPPR_NODE_MOUSE)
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
#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
struct remappr_input_event;
/* D5 (§9.2): a member's pointer edge, on the run-loop thread. A button is held
 * per source, so another source's release never clears it; a move / scroll
 * direction goes to kb_pointer_action. */
void kb_pointer_remote_edge(uint8_t src, uint8_t op, uint8_t code, bool pressed);
/* A member's MOTION or SCROLL record, on the node_bus RX thread: summed under a
 * spinlock and taken by the run loop's next kb_pointer_tick(), never queued. */
void kb_pointer_remote_motion(const struct remappr_input_event *ev);
/* A runtime role change (the §N5a observer, node_bus thread): drop the members'
 * pending motion now, and have the run loop release every member's held button
 * and send the report, as a departure's synthesized releases would. */
void kb_pointer_reset_remote(void);
#endif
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
 * GET_KEY_LAYOUT). kb_input_position() maps a raw input code back to its engine
 * position, or -1. */
extern const struct keymap_entry keymap[KB_NUM_POSITIONS];
struct remappr_key_geom; /* <remappr/keymap_parse.h> */
void layout_build(void);
const struct remappr_key_geom *kb_key_geom(uint16_t position);
int kb_input_position(uint16_t code);
#if defined(KB_HAS_NATIVE)
/* The native control of cluster position @p pos: none but one of this node's own
 * pointer or gamepad buttons has one (keyboard.c). */
void kb_native(uint16_t pos, bool pressed);
#endif

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A: an absolute whole-cluster position the coordinator RX path
 * (kb_node_bus.c) resolved from a follower's raw event is queued as
 * REMAPPR_KB_CLUSTER_POS_BASE + position (NODE_INPUT_REMOTE). The engine
 * bounds-checks it against the loaded cluster keymap's num_positions. */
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

/* ---- Stored config (owned by kb_config.c) --------------------------------
 *
 * The config store and control core are the device config service's
 * (remappr/device_config.h): load_stored_config() hands it the keyboard's
 * descriptor, which puts the active app-pushed config (or the compiled-in safe
 * blob in recovery) on the running engine. Without a config store the function
 * is a stub and the built-in keymap runs. */
#if defined(CONFIG_REMAPPR_BEHAVIOR)
struct remappr_keymap; /* <remappr/behavior.h> */
void load_stored_config(void);
/* The unified boot path's config_load hook: the active stored config (opens
 * the device config store), or -ENOENT. Decodes and applies nothing. */
int kb_boot_config_load(const uint8_t **blob, size_t *len);

/* §20: hand @p km's matrix scan timing (TBL_LAYER's tail) to the matrix parts
 * as their lowest config layer; the parts apply it with the config. */
void kb_apply_matrix_timing(const struct remappr_keymap *km);

/* kb_screen.c: redraw the screens when the active layer changed (run loop). */
void kb_screen_follow(void);

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
/* Cells a config's keymap may have (node_counts.h), also the size of the
 * per-key RGB color map. Never below the board's
 * own built-in grid, so the §24 seed of the built-in keymap (one BEHAVIOR record
 * per cell) fits the decode pools; the seed (kb_config.c) still trial-decodes
 * itself before it is written, for the pools this does not scale. */
#define KB_BUILTIN_CELLS (KB_MAX_LAYERS * KB_NUM_POSITIONS)
#define KB_CFG_CELLS_CAP                                                       \
	((CONFIG_REMAPPR_KB_CFG_CELLS > KB_BUILTIN_CELLS) ? CONFIG_REMAPPR_KB_CFG_CELLS \
							   : KB_BUILTIN_CELLS)
/* The keyboard's other tables (TBL_MOUSE, TBL_RADIO, TBL_ACTION_BINDING,
 * TBL_AUTOCORRECT, the cluster tables) are config consumers in kb_config.c
 * (kb_tbl_*): device_config applies them on the boot load and every COMMIT,
 * and NULL returns each to its defaults. */
#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */
#endif /* CONFIG_REMAPPR_BEHAVIOR */

/* ---- Behavior action sinks (owned by kb_sinks.c) --------------------------
 *
 * The engine is the node's (../engine/node_engine.c). engine_setup() gives it the
 * built-in keymap (eng_cells) to fall back to, engine_report() as its report
 * callback and kb_engine_sinks(), which registers the keyboard's own action
 * sinks, or under the personality adapter routes them through adapter_route(). */
#if defined(CONFIG_REMAPPR_BEHAVIOR)
#include <remappr/behavior.h> /* remappr_engine / remappr_behavior / remappr_kbd_state */
/* adapter_route's descriptor type is defined in <remappr/personality_adapter.h>;
 * forward-declared so its pointer parameter doesn't first-declare the tag in a
 * parameter list (-Werror) on builds that don't pull that header. */
struct remappr_output_descriptor;
extern struct remappr_behavior eng_cells[KB_MAX_LAYERS * KB_NUM_POSITIONS];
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

/* The follower forwarder and the cluster uplink (§5.4, §9.1) live in
 * subsys/remappr/cluster (cluster_fwd.c, cluster_uplink.c). */
#include <remappr/cluster_fwd.h>

/* A follower that forwards its input itself, not through the arbiter: a
 * node-bus build without the cluster uplink. */
/* Pointer edges are forwarded as edges, not through the arbiter: on a follower
 * while coordinated (or always, without the uplink). */
static inline bool kb_pointer_forwards(void)
{
#if defined(CONFIG_REMAPPR_NODE_MOUSE) && defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE)
	/* One pointer report, the ball's and the keys', and the uplink takes it. */
	return false;
#elif defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	return remappr_cluster_uplink_active();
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
	return remappr_cluster_uplink_active();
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
 * events (resolved HID usage in input_id); engine_report calls
 * remappr_cluster_fwd_kbd (<remappr/cluster_fwd.h>) instead of a local host link. The master registers an upstream input sink that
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
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode A: forward one raw local position edge upstream (the run loop calls
 * it while remappr_node_bus_position_mode_active()), stamped with its capture
 * time @p time_us (now_us() clock; 0 = unstamped, use the send time). A refused
 * edge is retried by remappr_cluster_fwd_retry(); a press and release both
 * refused cancel. */
void kb_node_bus_forward_position(uint16_t pos, bool pressed, uint32_t time_us);
#endif
/* §N5a role failover: clear the merge buffer (kb_sinks.c) on a runtime role
 * change, with the forward edge-cache (remappr_cluster_fwd_reset), so a rejoined
 * follower re-syncs its upstream forwarding and a freshly-degraded node starts
 * from a clean report. */
void kb_coordinator_reset_remote(void);
#endif
/* The keyboard's own engine sinks (struct node_engine_desc sinks). */
void kb_engine_sinks(struct remappr_engine *e);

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
/* The events this node owes its hosts. */
void kb_control_events(void);
#endif
#if defined(REMAPPR_HAVE_LOCAL_CONTROL_TX)
void control_emit_input(uint16_t position, bool pressed);
#endif

#endif /* REMAPPR_KB_INTERNAL_H_ */
